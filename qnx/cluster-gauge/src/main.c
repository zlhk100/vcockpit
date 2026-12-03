/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * cluster-gauge: platform layer. Owns the Screen window, the EGL context
 * and the frame loop.
 *
 * State and threads: one thread runs all of the program. struct platform
 * lives on main's stack; struct renderer is a block-scope static in main
 * (64 KB kept off the stack) reached only through the pointer main passes.
 * SIGINT and SIGTERM are blocked before Screen or EGL start (threads they
 * create inherit the mask) and polled once per frame with sigtimedwait();
 * there is no signal handler. Screen events are drained once per frame
 * without blocking.
 *
 * Pause control: a left-button press on the window or a Space key-down
 * (not a repeat) toggles a pause of the drive cycle. The pause state and
 * the last button state are automatic objects of the frame loop (run),
 * passed by pointer to the event drain and the pause functions.
 *
 * Commanded telltale state: main creates the shared object
 * TELLTALE_STATE_SHM_NAME (telltale_layout.h) and maps it read-write; the
 * frame loop stores one atomic word per frame (publish_frame), after the
 * drive cycle and before rendering; main unlinks the object at exit.
 * struct publisher lives on main's stack.
 *
 * Vehicle signals (--source vehicle or auto): main owns struct
 * vehicle_input, the read-only mapping of the vehicle-state object
 * (vehicle_state.h) and what was last seen in it. The frame loop loads the
 * word once per frame and shows vehicle_map() of it. While there is no
 * live word the loop looks for the object every 100 ms; the gauge opens no
 * socket and reads no bus.
 *
 * Fault injection (FAULT_INJECTION=1 builds only, absent from the default
 * build): --inject-telltale-fault <name>@<seconds> draws telltale <name>
 * inverted from that time on, while the published state stays correct.
 * --inject-on-trigger does the same on demand: once per second it looks for
 * the file INJECT_TRIGGER_FILE and reads a telltale name from it.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <screen/screen.h>
#include <sys/keycodes.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include "drive_cycle.h"
#include "render.h"
#include "vehicle_map.h"
#include "vehicle_state.h"

#ifndef CLUSTER_GAUGE_VERSION
#define CLUSTER_GAUGE_VERSION "unknown"
#endif

#define FPS_INTERVAL_FRAMES 300
#define FRAME_BUDGET_S (1.0 / 60.0)	/* one display period at 60 Hz */
#define OVERRUN_S (2.0 * FRAME_BUDGET_S)
#define MAX_EVENTS_PER_FRAME 64
#define MAX_EGL_CONFIGS 256
#define VEHICLE_RETRY_S 0.1	/* look for the vehicle-state object this often */
#define AUTO_LIMIT_S 10.0	/* --source auto decides by then */

#define EXIT_USAGE 2

/* The published word is shared between processes: its atomic operations
 * must not depend on a lock inside this process. */
_Static_assert(ATOMIC_LONG_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2,
	       "64-bit atomics are not lock-free");
_Static_assert(sizeof(uint64_t) == 8, "uint64_t is not 8 bytes");

struct platform {
	screen_context_t ctx;
	screen_window_t win;
	screen_event_t ev;
	EGLDisplay dpy;
	EGLContext egl_ctx;
	EGLSurface surf;
	int width;
	int height;
};

#ifdef FAULT_INJECTION
/* --inject-telltale-fault <name>@<seconds> */
struct fault_injection {
	const struct telltale_def *tt;	/* NULL: no injection */
	double at_s;
};
#endif

enum source { SOURCE_DRIVE_CYCLE, SOURCE_VEHICLE, SOURCE_AUTO };

#ifdef FAULT_INJECTION
#define INJECT_TRIGGER_FILE "/tmp/vcockpit-inject-fault"
#define INJECT_CHECK_S 1.0	/* look for the file this often */

/* --inject-on-trigger: kept by the frame loop */
struct inject_trigger {
	int enabled;
	int seen;			/* the file was there at the last check */
	const struct telltale_def *tt;	/* drawn inverted; NULL: none */
	double t_next;			/* next check, seconds since start */
};
#endif

struct options {
	enum source source;
	double limit_s;		/* 0: run until stopped */
	int priority;
	int set_priority;	/* 1: --priority given */
#ifdef FAULT_INJECTION
	struct fault_injection fault;
	int inject_on_trigger;		/* 1: --inject-on-trigger given */
#endif
};

/* The commanded-state publisher: the mapping of the shared object. */
struct publisher {
	void *map;		/* the mapping; NULL: not mapped */
	_Atomic uint64_t *word;	/* the word at the start of the mapping */
	uint32_t seq;		/* seq of the last published word */
};

/* The vehicle-state input: the read-only mapping of the shared object and
 * what was last seen in its word. Times are seconds since the gauge
 * started. */
struct vehicle_input {
	void *map;			/* NULL: not mapped; mapped PROT_READ */
	const _Atomic uint64_t *word;
	uint32_t last_seq;		/* 0: no published word seen yet */
	double t_change;		/* when last_seq was first seen */
	double t_retry;			/* when to look for the object next */
	int error_logged;		/* an open error other than "absent" was reported */
};

enum stop_reason { STOP_SECONDS, STOP_SIGINT, STOP_SIGTERM, STOP_CLOSE, STOP_ERROR };

static void log_out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Informational output to stdout, flushed per line. */
static void log_out(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	/* stdout carries status lines only; a failed write changes nothing the
	 * program does, so the results are not acted on */
	(void)vprintf(fmt, ap);
	va_end(ap);
	(void)fflush(stdout);
}

/* Error output to stderr. */
static void log_err(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	/* stderr is the only error channel; if it fails, nothing else can report */
	(void)vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static void fail_errno(const char *call)
{
	log_err("cluster-gauge: %s failed: %s\n", call, strerror(errno));
}

static void fail_code(const char *call, int code)
{
	log_err("cluster-gauge: %s failed: %s\n", call, strerror(code));
}

static void fail_egl(const char *call)
{
	log_err("cluster-gauge: %s failed: EGL error 0x%04x\n", call, (unsigned)eglGetError());
}

static double now_s(void)
{
	struct timespec ts;

	/* CLOCK_MONOTONIC is always present and ts is valid: cannot fail */
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* ---- command line ---- */

static void usage(FILE *f, const char *argv0)
{
	/* usage text; nothing to do if the write fails */
	(void)fprintf(f,
		      "usage: %s [--source S] [--seconds N] [--priority N] [--help] [--version]\n"
		      "  --source S    drive-cycle (default), vehicle (the vehicle-state object) or\n"
		      "                auto (vehicle if the object appears within 10 s)\n"
		      "  --seconds N   exit with status 0 after N seconds (N finite, > 0)\n"
		      "  --priority N  run at SCHED_RR priority N (default: inherited)\n",
		      argv0);
#ifdef FAULT_INJECTION
	/* usage text; nothing to do if the write fails */
	(void)fprintf(f,
		      "  --inject-telltale-fault NAME@S\n"
		      "                draw telltale NAME inverted from S seconds on (S finite,\n"
		      "                >= 0); the published state stays correct. NAME is one of\n"
		      "                turn_left brake seatbelt high_beam check_engine\n"
		      "                turn_right\n"
		      "  --inject-on-trigger\n"
		      "                while the file " INJECT_TRIGGER_FILE " exists,\n"
		      "                draw the telltale named in it inverted\n");
#endif
}

/* A finite positive number of seconds, no range error. */
static int parse_seconds(const char *s, double *out_s)
{
	char *end;
	double v;

	errno = 0;
	v = strtod(s, &end);
	if (end == s || *end != '\0' || errno == ERANGE || !isfinite(v) || v <= 0.0)
		return -1;
	*out_s = v;
	return 0;
}

#ifdef FAULT_INJECTION
/* "<name>@<seconds>": name a telltale of telltale_table, seconds finite and
 * >= 0, no range error. */
static int parse_fault(const char *s, struct fault_injection *fi)
{
	const char *at = strchr(s, '@');
	size_t len, i;
	char *end;
	double v;

	if (at == NULL)
		return -1;
	len = (size_t)(at - s);
	fi->tt = NULL;
	for (i = 0; i < TELLTALE_COUNT; i++) {
		const char *name = telltale_table[i].name;

		if (strlen(name) == len && strncmp(name, s, len) == 0)
			fi->tt = &telltale_table[i];
	}
	if (fi->tt == NULL)
		return -1;
	errno = 0;
	v = strtod(at + 1, &end);
	if (end == at + 1 || *end != '\0' || errno == ERANGE || !isfinite(v) || v < 0.0) {
		fi->tt = NULL;
		return -1;
	}
	fi->at_s = v;
	return 0;
}
#endif

static const char *source_name(enum source s)
{
	switch (s) {
	case SOURCE_VEHICLE:
		return "vehicle";
	case SOURCE_AUTO:
		return "auto";
	default:
		return "drive-cycle";
	}
}

static int parse_source(const char *s, enum source *out_src)
{
	static const enum source all[] = { SOURCE_DRIVE_CYCLE, SOURCE_VEHICLE, SOURCE_AUTO };
	size_t i;

	for (i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		if (strcmp(s, source_name(all[i])) == 0) {
			*out_src = all[i];
			return 0;
		}
	}
	return -1;
}

/* A decimal int. Whether the priority is valid is decided by the OS. */
static int parse_int(const char *s, int *out_i)
{
	char *end;
	long v;

	errno = 0;
	v = strtol(s, &end, 10);
	if (end == s || *end != '\0' || errno == ERANGE || v < INT_MIN || v > INT_MAX)
		return -1;
	*out_i = (int)v;
	return 0;
}

enum args_result { ARGS_RUN, ARGS_DONE, ARGS_BAD };

static enum args_result parse_args(int argc, char **argv, struct options *o)
{
	int i;

	o->source = SOURCE_DRIVE_CYCLE;
	o->limit_s = 0.0;
	o->priority = 0;
	o->set_priority = 0;
#ifdef FAULT_INJECTION
	o->fault.tt = NULL;
	o->fault.at_s = 0.0;
	o->inject_on_trigger = 0;
#endif
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0) {
			usage(stdout, argv[0]);
			return ARGS_DONE;
		} else if (strcmp(argv[i], "--version") == 0) {
			log_out("cluster-gauge %s\n", CLUSTER_GAUGE_VERSION);
			return ARGS_DONE;
		} else if (strcmp(argv[i], "--source") == 0 && i + 1 < argc) {
			if (parse_source(argv[++i], &o->source) != 0)
				return ARGS_BAD;
		} else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
			if (parse_seconds(argv[++i], &o->limit_s) != 0)
				return ARGS_BAD;
		} else if (strcmp(argv[i], "--priority") == 0 && i + 1 < argc) {
			if (parse_int(argv[++i], &o->priority) != 0)
				return ARGS_BAD;
			o->set_priority = 1;
#ifdef FAULT_INJECTION
		} else if (strcmp(argv[i], "--inject-telltale-fault") == 0 && i + 1 < argc) {
			if (parse_fault(argv[++i], &o->fault) != 0)
				return ARGS_BAD;
		} else if (strcmp(argv[i], "--inject-on-trigger") == 0) {
			o->inject_on_trigger = 1;
#endif
		} else {
			return ARGS_BAD;
		}
	}
	return ARGS_RUN;
}

/* ---- signals and scheduling ---- */

/* Block SIGINT and SIGTERM in this thread; threads created later inherit
 * the mask. They are then received only through poll_signals(). */
static int block_signals(sigset_t *set)
{
	int rc;

	if (sigemptyset(set) != 0 || sigaddset(set, SIGINT) != 0 ||
	    sigaddset(set, SIGTERM) != 0) {
		fail_errno("sigemptyset/sigaddset");
		return -1;
	}
	rc = pthread_sigmask(SIG_BLOCK, set, NULL);
	if (rc != 0) {
		fail_code("pthread_sigmask", rc);
		return -1;
	}
	return 0;
}

/* The pending signal of set, 0 if none, -1 on error. Never blocks. */
static int poll_signals(const sigset_t *set)
{
	const struct timespec zero = { 0, 0 };
	int sig = sigtimedwait(set, NULL, &zero);

	if (sig > 0)
		return sig;
	if (errno == EAGAIN || errno == EINTR)
		return 0;
	fail_errno("sigtimedwait");
	return -1;
}

static const char *policy_name(int policy)
{
	switch (policy) {
	case SCHED_FIFO:
		return "SCHED_FIFO";
	case SCHED_RR:
		return "SCHED_RR";
	case SCHED_OTHER:
		return "SCHED_OTHER";
	default:
		return "policy";
	}
}

/* Scheduling policy and priority in effect. */
struct sched_info {
	int policy;
	int priority;
};

/* Set SCHED_RR at the given priority if requested; report the policy and
 * priority in effect into si. */
static int sched_setup(const struct options *o, struct sched_info *si)
{
	struct sched_param sp;
	int rc;

	if (o->set_priority) {
		memset(&sp, 0, sizeof(sp));
		sp.sched_priority = o->priority;
		rc = pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
		if (rc != 0) {
			log_err("cluster-gauge: pthread_setschedparam(SCHED_RR, %d) failed: %s\n",
			    o->priority, strerror(rc));
			return -1;
		}
	}
	rc = pthread_getschedparam(pthread_self(), &si->policy, &sp);
	if (rc != 0) {
		fail_code("pthread_getschedparam", rc);
		return -1;
	}
	si->priority = sp.sched_priority;
	return 0;
}

/* ---- Screen and EGL ---- */

static void platform_shutdown(struct platform *p)
{
	/* Shutdown: a failure here leaves nothing further to release, so the
	 * results are not acted on. */
	if (p->dpy != EGL_NO_DISPLAY) {
		(void)eglMakeCurrent(p->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		if (p->surf != EGL_NO_SURFACE)
			(void)eglDestroySurface(p->dpy, p->surf);
		if (p->egl_ctx != EGL_NO_CONTEXT)
			(void)eglDestroyContext(p->dpy, p->egl_ctx);
		(void)eglTerminate(p->dpy);
	}
	if (p->ev)
		(void)screen_destroy_event(p->ev);
	if (p->win)
		(void)screen_destroy_window(p->win);
	if (p->ctx)
		(void)screen_destroy_context(p->ctx);
	p->surf = EGL_NO_SURFACE;
	p->egl_ctx = EGL_NO_CONTEXT;
	p->dpy = EGL_NO_DISPLAY;
	p->ev = NULL;
	p->win = NULL;
	p->ctx = NULL;
}

/* Pick the first window-capable OpenGL ES 2 config whose native visual is
 * the window's Screen format. eglChooseConfig() is not used: for 8-bit
 * colour sizes it can return a 10-bit config first, and a window buffer in
 * that format cannot be allocated on the virtio GPU. */
static int choose_config(EGLDisplay dpy, int format, EGLConfig *cfg_out)
{
	EGLConfig cfgs[MAX_EGL_CONFIGS];
	EGLint n = 0;
	EGLint i;

	if (!eglGetConfigs(dpy, cfgs, MAX_EGL_CONFIGS, &n) || n < 1) {
		fail_egl("eglGetConfigs");
		return -1;
	}
	if (n > MAX_EGL_CONFIGS)
		n = MAX_EGL_CONFIGS;
	for (i = 0; i < n; i++) {
		EGLint surface = 0, renderable = 0, visual = 0;

		if (!eglGetConfigAttrib(dpy, cfgs[i], EGL_SURFACE_TYPE, &surface) ||
		    !eglGetConfigAttrib(dpy, cfgs[i], EGL_RENDERABLE_TYPE, &renderable) ||
		    !eglGetConfigAttrib(dpy, cfgs[i], EGL_NATIVE_VISUAL_ID, &visual)) {
			fail_egl("eglGetConfigAttrib");
			return -1;
		}
		if ((surface & EGL_WINDOW_BIT) && (renderable & EGL_OPENGL_ES2_BIT) &&
		    visual == format) {
			*cfg_out = cfgs[i];
			return 0;
		}
	}
	log_err("cluster-gauge: eglGetConfigs: no OpenGL ES 2 window config "
		"with native visual %d\n", format);
	return -1;
}

/* Initialisation in the order the design fixes. On any failure, print the
 * call, release what was created, and return -1. */
static int platform_init(struct platform *p)
{
	const int usage_bits = SCREEN_USAGE_OPENGL_ES2;
	const int format = SCREEN_FORMAT_RGBX8888;
	const int swap_interval = 1;
	static const char id_string[] = "cluster-gauge";
	static const EGLint ctx_attrs[] = {
		EGL_CONTEXT_CLIENT_VERSION, 2,
		EGL_NONE
	};
	EGLConfig cfg;
	int size[2];

	memset(p, 0, sizeof(*p));
	p->dpy = EGL_NO_DISPLAY;
	p->egl_ctx = EGL_NO_CONTEXT;
	p->surf = EGL_NO_SURFACE;

	/* 1. Screen context */
	if (screen_create_context(&p->ctx, SCREEN_APPLICATION_CONTEXT) != 0) {
		p->ctx = NULL;
		fail_errno("screen_create_context");
		goto fail;
	}

	/* 2. Screen window and its properties */
	if (screen_create_window(&p->win, p->ctx) != 0) {
		p->win = NULL;
		fail_errno("screen_create_window");
		goto fail;
	}
	if (screen_set_window_property_iv(p->win, SCREEN_PROPERTY_USAGE, &usage_bits) != 0) {
		fail_errno("screen_set_window_property_iv(SCREEN_PROPERTY_USAGE)");
		goto fail;
	}
	if (screen_set_window_property_iv(p->win, SCREEN_PROPERTY_FORMAT, &format) != 0) {
		fail_errno("screen_set_window_property_iv(SCREEN_PROPERTY_FORMAT)");
		goto fail;
	}
	if (screen_set_window_property_iv(p->win, SCREEN_PROPERTY_SWAP_INTERVAL,
					  &swap_interval) != 0) {
		fail_errno("screen_set_window_property_iv(SCREEN_PROPERTY_SWAP_INTERVAL)");
		goto fail;
	}
	if (screen_set_window_property_cv(p->win, SCREEN_PROPERTY_ID_STRING,
					  (int)(sizeof(id_string) - 1u), id_string) != 0) {
		fail_errno("screen_set_window_property_cv(SCREEN_PROPERTY_ID_STRING)");
		goto fail;
	}
	if (screen_create_window_buffers(p->win, 2) != 0) {
		fail_errno("screen_create_window_buffers");
		goto fail;
	}

	/* 3. EGL */
	p->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (p->dpy == EGL_NO_DISPLAY) {
		fail_egl("eglGetDisplay");
		goto fail;
	}
	if (!eglInitialize(p->dpy, NULL, NULL)) {
		fail_egl("eglInitialize");
		p->dpy = EGL_NO_DISPLAY;
		goto fail;
	}
	if (choose_config(p->dpy, format, &cfg) != 0)
		goto fail;
	p->egl_ctx = eglCreateContext(p->dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
	if (p->egl_ctx == EGL_NO_CONTEXT) {
		fail_egl("eglCreateContext");
		goto fail;
	}
	p->surf = eglCreateWindowSurface(p->dpy, cfg, (EGLNativeWindowType)p->win, NULL);
	if (p->surf == EGL_NO_SURFACE) {
		fail_egl("eglCreateWindowSurface");
		goto fail;
	}
	if (!eglMakeCurrent(p->dpy, p->surf, p->surf, p->egl_ctx)) {
		fail_egl("eglMakeCurrent");
		goto fail;
	}

	/* 4. Viewport from the buffer size */
	if (screen_get_window_property_iv(p->win, SCREEN_PROPERTY_BUFFER_SIZE, size) != 0) {
		fail_errno("screen_get_window_property_iv(SCREEN_PROPERTY_BUFFER_SIZE)");
		goto fail;
	}
	p->width = size[0];
	p->height = size[1];
	glViewport(0, 0, p->width, p->height);

	/* The event object the frame loop drains into */
	if (screen_create_event(&p->ev) != 0) {
		p->ev = NULL;
		fail_errno("screen_create_event");
		goto fail;
	}
	return 0;

fail:
	platform_shutdown(p);
	return -1;
}

/* 1 if the pointer event in ev is a press of the left button (set now,
 * clear in *buttons_prev); stores the buttons in *buttons_prev. -1 on error. */
static int pointer_left_press(screen_event_t ev, int *buttons_prev)
{
	int buttons = 0;
	int press;

	if (screen_get_event_property_iv(ev, SCREEN_PROPERTY_BUTTONS, &buttons) != 0) {
		fail_errno("screen_get_event_property_iv(SCREEN_PROPERTY_BUTTONS)");
		return -1;
	}
	press = (buttons & SCREEN_LEFT_MOUSE_BUTTON) &&
		!(*buttons_prev & SCREEN_LEFT_MOUSE_BUTTON);
	*buttons_prev = buttons;
	return press;
}

/* 1 if the keyboard event in ev is a Space key-down that is not a repeat,
 * 0 if not, -1 on error. */
static int key_space_down(screen_event_t ev)
{
	int flags = 0;
	int sym = 0;

	if (screen_get_event_property_iv(ev, SCREEN_PROPERTY_FLAGS, &flags) != 0) {
		fail_errno("screen_get_event_property_iv(SCREEN_PROPERTY_FLAGS)");
		return -1;
	}
	if (screen_get_event_property_iv(ev, SCREEN_PROPERTY_SYM, &sym) != 0) {
		fail_errno("screen_get_event_property_iv(SCREEN_PROPERTY_SYM)");
		return -1;
	}
	return (flags & KEY_DOWN) && !(flags & KEY_REPEAT) && sym == KEYCODE_SPACE;
}

/* Drain pending Screen events without blocking, at most
 * MAX_EVENTS_PER_FRAME per call. Counts pause toggle requests (left-button
 * press, Space key-down) into *toggles; *buttons_prev is the button state
 * of the last pointer event, kept by the caller across calls. Returns 1 if
 * a close event was seen, 0 if not, -1 on error. Other events are
 * discarded. */
static int platform_drain_events(struct platform *p, int *buttons_prev, unsigned *toggles)
{
	int close_seen = 0;
	int n;

	*toggles = 0u;
	for (n = 0; n < MAX_EVENTS_PER_FRAME; n++) {
		int type = SCREEN_EVENT_NONE;
		int req = 0;

		if (screen_get_event(p->ctx, p->ev, 0) != 0) {
			fail_errno("screen_get_event");
			return -1;
		}
		if (screen_get_event_property_iv(p->ev, SCREEN_PROPERTY_TYPE, &type) != 0) {
			fail_errno("screen_get_event_property_iv(SCREEN_PROPERTY_TYPE)");
			return -1;
		}
		if (type == SCREEN_EVENT_NONE)
			break;
		if (type == SCREEN_EVENT_CLOSE)
			close_seen = 1;
		else if (type == SCREEN_EVENT_POINTER)
			req = pointer_left_press(p->ev, buttons_prev);
		else if (type == SCREEN_EVENT_KEYBOARD)
			req = key_space_down(p->ev);
		if (req < 0)
			return -1;
		if (req > 0)
			(*toggles)++;
	}
	return close_seen;
}

/* ---- commanded telltale state ---- */

/* Create (or reuse) the shared object, size it, map it read-write and store
 * 0 (nothing published). Returns 0, or -1 after printing the failing call;
 * on failure nothing is left mapped or linked. */
static int publish_open(struct publisher *pb)
{
	void *m;
	int fd;

	pb->map = NULL;
	pb->word = NULL;
	pb->seq = 0;
	fd = shm_open(TELLTALE_STATE_SHM_NAME, O_RDWR | O_CREAT, 0644);
	if (fd < 0) {
		fail_errno("shm_open(" TELLTALE_STATE_SHM_NAME ")");
		return -1;
	}
	if (ftruncate(fd, (off_t)TELLTALE_STATE_SHM_SIZE) != 0) {
		fail_errno("ftruncate(" TELLTALE_STATE_SHM_NAME ")");
		/* failure path: the descriptor and name are released; nothing
		 * further to do if that fails */
		(void)close(fd);
		(void)shm_unlink(TELLTALE_STATE_SHM_NAME);
		return -1;
	}
	m = mmap(NULL, TELLTALE_STATE_SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) {
		fail_errno("mmap(" TELLTALE_STATE_SHM_NAME ")");
		/* failure path, as above */
		(void)close(fd);
		(void)shm_unlink(TELLTALE_STATE_SHM_NAME);
		return -1;
	}
	/* the mapping stays valid without the descriptor; a failed close
	 * leaks one descriptor and changes nothing else */
	(void)close(fd);
	pb->map = m;
	pb->word = m;
	atomic_store_explicit(pb->word, 0u, memory_order_release);
	return 0;
}

/* Publish the commanded telltale bits of st, the state of the frame at t
 * seconds after start: one atomic store of the packed word. Precondition:
 * publish_open succeeded. Cannot fail. */
static void publish_frame(struct publisher *pb, double t, const struct gauge_state *st)
{
	uint32_t t_ms = (uint32_t)fmod(t * 1000.0, 65536.0);
	unsigned bits = st->telltales | (st->signals_lost ? TT_STATUS_SIGNALS_LOST : 0u);

	pb->seq++;
	if (pb->seq == 0u)
		pb->seq = 1u;	/* 0 means "nothing published" */
	atomic_store_explicit(pb->word, telltale_state_pack(pb->seq, t_ms, bits),
			      memory_order_release);
}

/* Unmap and unlink the shared object. Safe after a failed publish_open. */
static void publish_close(struct publisher *pb)
{
	if (pb->map == NULL)
		return;
	/* shutdown: nothing further to release if these fail */
	(void)munmap(pb->map, TELLTALE_STATE_SHM_SIZE);
	(void)shm_unlink(TELLTALE_STATE_SHM_NAME);
	pb->map = NULL;
	pb->word = NULL;
}

#ifdef FAULT_INJECTION
/* From fi->at_s on, invert the injected telltale's bit in the state to be
 * drawn. Returns 1 if it inverted the bit, 0 if not. Kept out of line so
 * that its symbol marks a fault-injection build. */
static int __attribute__((noinline)) fault_injection_apply(const struct fault_injection *fi,
							    double t, struct gauge_state *drawn)
{
	if (fi->tt == NULL || t < fi->at_s)
		return 0;
	drawn->telltales ^= fi->tt->bit;
	return 1;
}
#endif

#ifdef FAULT_INJECTION
/* The telltale named by the n bytes of name (not terminated; trailing line
 * ends and spaces are ignored), or NULL if there is none. */
static const struct telltale_def *inject_lookup(const char *name, size_t n)
{
	size_t i;

	while (n > 0u && (name[n - 1u] == '\n' || name[n - 1u] == '\r' || name[n - 1u] == ' '))
		n--;
	for (i = 0; i < TELLTALE_COUNT; i++) {
		if (strlen(telltale_table[i].name) == n &&
		    strncmp(telltale_table[i].name, name, n) == 0)
			return &telltale_table[i];
	}
	return NULL;
}

/* Once per INJECT_CHECK_S: start when the file appears with content, stop
 * when it is gone. An empty file counts as not there yet: the writer
 * creates it before it writes. */
static void inject_trigger_check(struct inject_trigger *it, double t)
{
	char buf[64];
	ssize_t n;
	int fd;

	if (!it->enabled || t < it->t_next)
		return;
	it->t_next = t + INJECT_CHECK_S;
	fd = open(INJECT_TRIGGER_FILE, O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		it->seen = 0;
		it->tt = NULL;
		return;
	}
	n = it->seen ? 0 : read(fd, buf, sizeof(buf));
	/* read-only descriptor: nothing is lost if close fails */
	(void)close(fd);
	if (n <= 0)
		return;
	it->seen = 1;
	it->tt = inject_lookup(buf, (size_t)n);
	if (it->tt != NULL)
		log_out("cluster-gauge: injecting fault %s t=%lu\n", it->tt->name,
			(unsigned long)(t * 1000.0));
	else
		log_err("cluster-gauge: " INJECT_TRIGGER_FILE ": no such telltale, ignored\n");
}
#endif

/* ---- vehicle signals ---- */

static void vehicle_input_init(struct vehicle_input *vi)
{
	memset(vi, 0, sizeof(*vi));
	vi->map = NULL;
	vi->word = NULL;
}

static void vehicle_input_close(struct vehicle_input *vi)
{
	if (vi->map == NULL)
		return;
	/* nothing further to release if this fails */
	(void)munmap(vi->map, VEHICLE_STATE_SHM_SIZE);
	vi->map = NULL;
	vi->word = NULL;
}

/* Report the first failure of an open attempt. It is not fatal: the
 * attempt is repeated and the gauge shows "signals lost" meanwhile. */
static void vehicle_input_error(struct vehicle_input *vi, const char *call)
{
	if (!vi->error_logged)
		fail_errno(call);
	vi->error_logged = 1;
}

/* Try once to map the object read-only, replacing the mapping held.
 * Returns 1 when mapped, 0 when there is no usable object. Never blocks. */
static int vehicle_input_open(struct vehicle_input *vi)
{
	struct stat st;
	void *m;
	int fd = shm_open(VEHICLE_STATE_SHM_NAME, O_RDONLY, 0);

	vehicle_input_close(vi);
	if (fd < 0) {
		if (errno != ENOENT)
			vehicle_input_error(vi, "shm_open(" VEHICLE_STATE_SHM_NAME ", O_RDONLY)");
		return 0;
	}
	if (fstat(fd, &st) != 0) {
		vehicle_input_error(vi, "fstat(" VEHICLE_STATE_SHM_NAME ")");
		/* failure path: nothing further to release if close fails */
		(void)close(fd);
		return 0;
	}
	if (st.st_size < (off_t)VEHICLE_STATE_SHM_SIZE) {
		/* created but not yet sized; as above */
		(void)close(fd);
		return 0;
	}
	m = mmap(NULL, VEHICLE_STATE_SHM_SIZE, PROT_READ, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) {
		vehicle_input_error(vi, "mmap(" VEHICLE_STATE_SHM_NAME ", PROT_READ)");
		/* failure path, as above */
		(void)close(fd);
		return 0;
	}
	/* the mapping stays valid without the descriptor; a failed close
	 * leaks one descriptor and changes nothing else */
	(void)close(fd);
	vi->map = m;
	vi->word = m;
	return 1;
}

/* The word for the frame at t seconds after start. */
static struct vehicle_reading vehicle_input_read(struct vehicle_input *vi, double t)
{
	struct vehicle_reading in = { 0u, 0u, 0.0, t };
	uint32_t seq;

	if (vi->word != NULL)
		in.word = atomic_load_explicit(vi->word, memory_order_acquire);
	seq = vehicle_state_seq(in.word);
	if (seq != 0u && seq != vi->last_seq) {
		vi->last_seq = seq;
		vi->t_change = t;
	}
	in.present = seq != 0u;
	in.age_ms = (t - vi->t_change) * 1000.0;
	return in;
}

/* ---- frame loop ---- */

/* Where the frames' state comes from, kept by the frame loop. */
struct frame_source {
	enum source source;		/* SOURCE_AUTO: not decided yet */
	struct vehicle_input *vi;
	struct drive_cycle_pause pause;
	int vehicle_started;		/* a frame was shown in vehicle mode */
	unsigned commanded;		/* telltale bits last logged */
	unsigned lost;			/* signals_lost last logged */
	int dead;			/* nobody published the word in the last frame */
};

/* t in whole milliseconds, for log lines. */
static unsigned long ms_of(double t)
{
	return (unsigned long)(t * 1000.0);
}

/* --source auto: look for the object until AUTO_LIMIT_S, then decide. The
 * choice holds for the rest of the run. */
static void auto_choose(struct frame_source *fr, double t)
{
	if (t < fr->vi->t_retry)
		return;
	fr->vi->t_retry = t + VEHICLE_RETRY_S;
	if (t < AUTO_LIMIT_S && vehicle_input_open(fr->vi)) {
		fr->source = SOURCE_VEHICLE;
		drive_cycle_pause_init(&fr->pause);
		log_out("cluster-gauge: source vehicle (auto) t=%lu\n", ms_of(t));
	} else if (t >= AUTO_LIMIT_S) {
		fr->source = SOURCE_DRIVE_CYCLE;
		log_out("cluster-gauge: source drive-cycle (auto, no vehicle state) t=%lu\n", ms_of(t));
	}
}

/* Vehicle mode: the state for the frame at req.at_s; logs its changes. */
static void vehicle_frame(struct frame_source *fr, struct drive_cycle_toggles req,
			  struct gauge_state *st)
{
	const double t = req.at_s;
	struct vehicle_reading in;
	unsigned i;

	for (i = 0; i < req.count; i++)
		log_out("cluster-gauge: pause request ignored in vehicle mode t=%lu\n", ms_of(t));
	if ((!fr->vehicle_started || fr->dead) && t >= fr->vi->t_retry) {
		fr->vi->t_retry = t + VEHICLE_RETRY_S;
		/* the result is in vi: without an object the word is missing */
		(void)vehicle_input_open(fr->vi);
	}
	in = vehicle_input_read(fr->vi, t);
	fr->dead = vehicle_word_dead(&in);
	vehicle_map(&in, st);
	if (!fr->vehicle_started || st->signals_lost != fr->lost)
		log_out("cluster-gauge: vehicle signals %s t=%lu\n",
			st->signals_lost ? "lost" : "valid", ms_of(t));
	if (!fr->vehicle_started || st->telltales != fr->commanded)
		log_out("cluster-gauge: commanded 0x%04x t=%lu\n", st->telltales, ms_of(t));
	fr->vehicle_started = 1;
	fr->lost = st->signals_lost;
	fr->commanded = st->telltales;
}

/* Drive-cycle mode: the state for the frame at req.at_s. */
static void drive_cycle_frame(struct frame_source *fr, struct drive_cycle_toggles req,
			      struct gauge_state *st)
{
	if (drive_cycle_pause_apply(&fr->pause, req)) {
		if (fr->pause.paused)
			log_out("cluster-gauge: drive cycle paused at t=%.3f s\n",
				drive_cycle_pause_time(&fr->pause, req.at_s));
		else
			log_out("cluster-gauge: drive cycle resumed, paused %.3f s\n",
				req.at_s - fr->pause.pause_started_s);
	}
	drive_cycle_state(drive_cycle_pause_time(&fr->pause, req.at_s), st);
	st->paused = fr->pause.paused;
}

struct frame_stats {
	unsigned long frames;
	unsigned long overruns;
	double longest_s;	/* longest frame in the current FPS interval */
	double longest_total_s;
};

static const char *stop_name(enum stop_reason why)
{
	switch (why) {
	case STOP_SECONDS:
		return "--seconds elapsed";
	case STOP_SIGINT:
		return "SIGINT";
	case STOP_SIGTERM:
		return "SIGTERM";
	case STOP_CLOSE:
		return "Screen close event";
	default:
		return "error";
	}
}

static enum stop_reason run(struct platform *p, struct renderer *r, struct publisher *pb,
			    struct vehicle_input *vi, const struct options *o,
			    const sigset_t *sigs, struct frame_stats *fs)
{
	double t0 = now_s();
	double t_prev = t0, t_fps = t0;
	struct frame_source fr;
	int buttons_prev = 0;
#ifdef FAULT_INJECTION
	int injecting = 0;
	struct inject_trigger trig = { o->inject_on_trigger, 0, NULL, 0.0 };
#endif

	memset(&fr, 0, sizeof(fr));
	fr.source = o->source;
	fr.vi = vi;
	drive_cycle_pause_init(&fr.pause);
	for (;;) {
		double t = now_s();
		double dt = t - t_prev;
		struct gauge_state st;
		size_t dropped;
		struct drive_cycle_toggles req;
		unsigned toggles = 0u;
		int sig, ev;

		t_prev = t;
		if (dt > fs->longest_s)
			fs->longest_s = dt;
		if (dt > fs->longest_total_s)
			fs->longest_total_s = dt;
		if (dt > OVERRUN_S)
			fs->overruns++;

		sig = poll_signals(sigs);
		if (sig < 0)
			return STOP_ERROR;
		if (sig == SIGINT)
			return STOP_SIGINT;
		if (sig == SIGTERM)
			return STOP_SIGTERM;
		ev = platform_drain_events(p, &buttons_prev, &toggles);
		if (ev < 0)
			return STOP_ERROR;
		if (ev > 0)
			return STOP_CLOSE;
		if (o->limit_s > 0.0 && t - t0 >= o->limit_s)
			return STOP_SECONDS;

		req = (struct drive_cycle_toggles){ toggles, t - t0 };
		if (fr.source == SOURCE_AUTO)
			auto_choose(&fr, req.at_s);
		if (fr.source == SOURCE_VEHICLE)
			vehicle_frame(&fr, req, &st);
		else
			drive_cycle_frame(&fr, req, &st);
		publish_frame(pb, t - t0, &st);
#ifdef FAULT_INJECTION
		if (fault_injection_apply(&o->fault, t - t0, &st) && !injecting) {
			injecting = 1;
			log_out("cluster-gauge: fault injection: drawing %s inverted from t=%.3f s\n",
				o->fault.tt->name, t - t0);
		}
		inject_trigger_check(&trig, t - t0);
		if (trig.tt != NULL)
			st.telltales ^= trig.tt->bit;
#endif
		dropped = render_frame(r, &st);
		if (dropped > 0)
			log_err("cluster-gauge: frame %lu: vertex buffer full, "
				"%zu vertices dropped\n", fs->frames + 1u, dropped);

		if (!eglSwapBuffers(p->dpy, p->surf)) {
			fail_egl("eglSwapBuffers");
			return STOP_ERROR;
		}

		if (++fs->frames % FPS_INTERVAL_FRAMES == 0) {
			double tn = now_s();

			log_out("cluster-gauge: frames %lu, %.1f fps, overruns %lu, "
				"longest frame %.1f ms\n", fs->frames,
				FPS_INTERVAL_FRAMES / (tn - t_fps), fs->overruns,
				fs->longest_s * 1e3);
			t_fps = tn;
			fs->longest_s = 0.0;
		}
	}
}

int main(int argc, char **argv)
{
	/* The renderer: 64 KB of vertex buffer kept off the main thread's
	 * stack. Written only through the pointer passed below. */
	static struct renderer renderer;
	struct platform p;
	struct publisher pb;
	struct vehicle_input vi;
	struct options opt;
	struct frame_stats fs = { 0, 0, 0.0, 0.0 };
	struct render_viewport vp;
	sigset_t sigs;
	enum stop_reason why;
	struct sched_info si = { 0, 0 };
	int mlock_rc, mlock_errno = 0;

	switch (parse_args(argc, argv, &opt)) {
	case ARGS_DONE:
		return 0;
	case ARGS_BAD:
		usage(stderr, argv[0]);
		return EXIT_USAGE;
	default:
		break;
	}

	if (block_signals(&sigs) != 0)
		return 1;
	if (sched_setup(&opt, &si) != 0)
		return 1;

	if (platform_init(&p) != 0)
		return 1;
	vp.width = p.width;
	vp.height = p.height;
	if (render_init(&renderer, vp) != 0) {
		platform_shutdown(&p);
		return 1;
	}
	if (publish_open(&pb) != 0) {
		render_shutdown(&renderer);
		platform_shutdown(&p);
		return 1;
	}

	mlock_rc = mlockall(MCL_CURRENT | MCL_FUTURE);
	if (mlock_rc != 0)
		mlock_errno = errno;

	log_out("cluster-gauge %s: %dx%d, %s priority %d (%s), mlockall %s%s, source %s\n",
	    CLUSTER_GAUGE_VERSION, p.width, p.height, policy_name(si.policy), si.priority,
	    opt.set_priority ? "set by --priority" : "inherited",
	    mlock_rc == 0 ? "ok" : "failed: ", mlock_rc == 0 ? "" : strerror(mlock_errno),
	    source_name(opt.source));
	log_out("cluster-gauge: publishing telltale state to %s\n", TELLTALE_STATE_SHM_NAME);
#ifdef FAULT_INJECTION
	if (opt.fault.tt != NULL)
		log_out("cluster-gauge: FAULT INJECTION BUILD: %s drawn inverted from %.3f s\n",
			opt.fault.tt->name, opt.fault.at_s);
	else if (opt.inject_on_trigger)
		log_out("cluster-gauge: FAULT INJECTION BUILD: waiting for "
			INJECT_TRIGGER_FILE "\n");
	else
		log_out("cluster-gauge: FAULT INJECTION BUILD: no fault requested\n");
#endif

	vehicle_input_init(&vi);
	why = run(&p, &renderer, &pb, &vi, &opt, &sigs, &fs);

	vehicle_input_close(&vi);
	publish_close(&pb);
	render_shutdown(&renderer);
	platform_shutdown(&p);
	log_out("cluster-gauge: stopped (%s): frames %lu, overruns %lu, longest frame %.1f ms\n",
	    stop_name(why), fs.frames, fs.overruns, fs.longest_total_s * 1e3);
	return why == STOP_ERROR ? 1 : 0;
}
