/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * vcockpit-state: prints the three words the cockpit programs share: the
 * telltale state cluster-gauge commands (telltale_layout.h), the vehicle
 * signals (vehicle_state.h) and telltale-monitor's faults
 * (monitor_faults.h). One line and exit, or sampled every N ms.
 *
 * State and threads: one thread runs all of the program; it creates none.
 * All state is automatic in main and reached through pointers main passes.
 * Every shared object is opened and mapped read-only. SIGINT and SIGTERM
 * are blocked at start and polled once per sample with sigtimedwait();
 * there is no signal handler. Sampling is paced by
 * clock_nanosleep(TIMER_ABSTIME) on CLOCK_MONOTONIC.
 *
 * Build with -DVCOCKPIT_STATE_HOST_TEST and a host compiler for the host
 * test of the line and of the late rule ("make host-test").
 */
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_BYTES 256u

enum word_id { WORD_COMMANDED, WORD_VEHICLE, WORD_FAULTS, WORD_COUNT };

/* One word as sampled. */
struct word_sample {
	unsigned present;	/* 0: the object is absent */
	uint64_t value;
};

struct sample {
	int64_t mono_ns;	/* CLOCK_MONOTONIC */
	int64_t real_ns;	/* CLOCK_REALTIME */
	struct word_sample words[WORD_COUNT];
	unsigned late;
};

/* When a sample was due and when it ran, CLOCK_MONOTONIC ns. */
struct timing {
	int64_t deadline;
	int64_t now;
	int64_t period;
};

/* ==== line and late rule: no platform dependency ==== */

/* "0x<16 hex>" or "absent". out holds 19 bytes. */
static void word_text(char out[19], const struct word_sample *w)
{
	/* 19 bytes hold the longest result: cannot be truncated */
	if (w->present)
		(void)snprintf(out, 19, "0x%016" PRIx64, w->value);
	else
		(void)snprintf(out, 19, "absent");
}

/* The line for sample s, with its line end. Returns its length, or 0 if it
 * does not fit (it always does). */
static size_t line_text(char out[LINE_MAX_BYTES], const struct sample *s)
{
	char w[WORD_COUNT][19];
	size_t i;
	int n;

	for (i = 0; i < (size_t)WORD_COUNT; i++)
		word_text(w[i], &s->words[i]);
	n = snprintf(out, LINE_MAX_BYTES,
		     "t_mono_ns=%" PRId64 " t_real_ns=%" PRId64
		     " commanded=%s vehicle=%s faults=%s late=%u\n",
		     s->mono_ns, s->real_ns, w[WORD_COMMANDED], w[WORD_VEHICLE],
		     w[WORD_FAULTS], s->late);
	return n > 0 && (size_t)n < LINE_MAX_BYTES ? (size_t)n : 0u;
}

/* 1 if the sample ran more than half a period after its deadline. */
static unsigned is_late(const struct timing *t)
{
	return t->now - t->deadline > t->period / 2 ? 1u : 0u;
}

/* The next deadline: the first one after t->now on the grid of periods. */
static int64_t next_deadline(const struct timing *t)
{
	int64_t behind = t->now - t->deadline;
	int64_t steps = behind > 0 ? behind / t->period : 0;

	return t->deadline + (steps + 1) * t->period;
}

/* 1 if any word differs between a and b. */
static int words_differ(const struct sample *a, const struct sample *b)
{
	size_t i;

	for (i = 0; i < (size_t)WORD_COUNT; i++) {
		if (a->words[i].present != b->words[i].present ||
		    a->words[i].value != b->words[i].value)
			return 1;
	}
	return 0;
}

#ifndef VCOCKPIT_STATE_HOST_TEST
/* ==== the program ==== */

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "monitor_faults.h"
#include "telltale_layout.h"
#include "vehicle_state.h"

#ifndef VCOCKPIT_STATE_VERSION
#define VCOCKPIT_STATE_VERSION "unknown"
#endif

#define EVERY_MS_MIN 10
#define EVERY_MS_MAX 1000
#define SECOND_NS 1000000000LL
#define OUTPUT_LIMIT (64LL * 1024LL * 1024LL)
#define EXIT_USAGE 2

/* QNX defines TIMER_ABSTIME as an unsigned bit (0x80000000); the flags
 * argument of clock_nanosleep() is an int with that bit pattern. */
#define ABSTIME_FLAGS ((int)TIMER_ABSTIME)

_Static_assert(ATOMIC_LONG_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2,
	       "64-bit atomics are not lock-free");

/* A shared object: its name and size, and its read-only mapping. */
struct view {
	const char *name;
	size_t size;
	void *map;			/* NULL: not mapped */
	const _Atomic uint64_t *word;
};

struct options {
	int every_ms;		/* 0: one line and exit */
	int priority;
	int set_priority;	/* 1: --priority given */
	const char *out;	/* NULL: stdout */
};

/* Where lines go. */
struct output {
	int fd;
	int64_t bytes;	/* size of the output so far */
};

static void log_err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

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
	log_err("vcockpit-state: %s failed: %s\n", call, strerror(errno));
}

static void fail_code(const char *call, int code)
{
	log_err("vcockpit-state: %s failed: %s\n", call, strerror(code));
}

static int64_t clock_ns(clockid_t id)
{
	struct timespec ts;

	/* both clocks used are always present and ts is valid: cannot fail */
	(void)clock_gettime(id, &ts);
	return (int64_t)ts.tv_sec * SECOND_NS + (int64_t)ts.tv_nsec;
}

/* ---- command line ---- */

static void usage(FILE *f, const char *argv0)
{
	/* usage text; nothing to do if the write fails */
	(void)fprintf(f,
		      "usage: %s [--every N [--out FILE] [--priority P]] [--help] [--version]\n"
		      "  (no option)   print one line and exit\n"
		      "  --every N     sample every N ms, %d..%d; a line when a word changed\n"
		      "                and one per second, until SIGINT or SIGTERM\n"
		      "  --out FILE    append to FILE (default: standard output)\n"
		      "  --priority P  run at SCHED_RR priority P (default: inherited)\n",
		      argv0, EVERY_MS_MIN, EVERY_MS_MAX);
}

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

	memset(o, 0, sizeof(*o));
	o->out = NULL;
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0) {
			usage(stdout, argv[0]);
			return ARGS_DONE;
		} else if (strcmp(argv[i], "--version") == 0) {
			/* version text; nothing to do if the write fails */
			(void)printf("vcockpit-state %s\n", VCOCKPIT_STATE_VERSION);
			return ARGS_DONE;
		} else if (strcmp(argv[i], "--every") == 0 && i + 1 < argc) {
			if (parse_int(argv[++i], &o->every_ms) != 0 ||
			    o->every_ms < EVERY_MS_MIN || o->every_ms > EVERY_MS_MAX)
				return ARGS_BAD;
		} else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
			o->out = argv[++i];
		} else if (strcmp(argv[i], "--priority") == 0 && i + 1 < argc) {
			/* whether the priority is valid is decided by the OS */
			if (parse_int(argv[++i], &o->priority) != 0)
				return ARGS_BAD;
			o->set_priority = 1;
		} else {
			return ARGS_BAD;
		}
	}
	if (o->every_ms == 0 && (o->out != NULL || o->set_priority))
		return ARGS_BAD;
	return ARGS_RUN;
}

/* ---- signals and scheduling ---- */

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

/* Set SCHED_RR at the given priority if requested; report the policy and
 * priority in effect. */
static int sched_setup(const struct options *o)
{
	struct sched_param sp;
	int policy = 0;
	int rc;

	if (o->set_priority) {
		memset(&sp, 0, sizeof(sp));
		sp.sched_priority = o->priority;
		rc = pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
		if (rc != 0) {
			fail_code("pthread_setschedparam(SCHED_RR)", rc);
			return -1;
		}
	}
	rc = pthread_getschedparam(pthread_self(), &policy, &sp);
	if (rc != 0) {
		fail_code("pthread_getschedparam", rc);
		return -1;
	}
	log_err("vcockpit-state %s: every %d ms, %s priority %d (%s)\n", VCOCKPIT_STATE_VERSION,
		o->every_ms, policy == SCHED_RR ? "SCHED_RR" : "other policy", sp.sched_priority,
		o->set_priority ? "set by --priority" : "inherited");
	return 0;
}

/* ---- shared objects ---- */

static void view_close(struct view *v)
{
	if (v->map == NULL)
		return;
	/* nothing further to release if this fails */
	(void)munmap(v->map, v->size);
	v->map = NULL;
	v->word = NULL;
}

/* Try once to map v read-only, replacing the mapping held. Without a
 * usable object v stays unmapped, which samples as absent. */
static void view_open(struct view *v)
{
	struct stat st;
	void *m;
	int fd = shm_open(v->name, O_RDONLY, 0);

	view_close(v);
	if (fd < 0)
		return;
	if (fstat(fd, &st) == 0 && st.st_size >= (off_t)v->size) {
		m = mmap(NULL, v->size, PROT_READ, MAP_SHARED, fd, 0);
		if (m != MAP_FAILED) {
			v->map = m;
			v->word = m;
		}
	}
	/* the mapping stays valid without the descriptor; a failed close
	 * leaks one descriptor and changes nothing else */
	(void)close(fd);
}

static void views_init(struct view v[WORD_COUNT])
{
	memset(v, 0, sizeof(*v) * (size_t)WORD_COUNT);
	v[WORD_COMMANDED].name = TELLTALE_STATE_SHM_NAME;
	v[WORD_COMMANDED].size = TELLTALE_STATE_SHM_SIZE;
	v[WORD_VEHICLE].name = VEHICLE_STATE_SHM_NAME;
	v[WORD_VEHICLE].size = VEHICLE_STATE_SHM_SIZE;
	v[WORD_FAULTS].name = MONITOR_FAULTS_SHM_NAME;
	v[WORD_FAULTS].size = MONITOR_FAULTS_SHM_SIZE;
}

/* Sample all words. reopen 1: map every object anew first, so that one
 * that was replaced is followed; 0: only those not mapped. */
static void take_sample(struct view v[WORD_COUNT], int reopen, struct sample *s)
{
	size_t i;

	s->mono_ns = clock_ns(CLOCK_MONOTONIC);
	s->real_ns = clock_ns(CLOCK_REALTIME);
	s->late = 0u;
	for (i = 0; i < (size_t)WORD_COUNT; i++) {
		if (reopen || v[i].map == NULL)
			view_open(&v[i]);
		s->words[i].present = v[i].word != NULL;
		s->words[i].value = v[i].word != NULL ?
			atomic_load_explicit(v[i].word, memory_order_acquire) : 0u;
	}
}

/* ---- output ---- */

/* Write the len bytes of text. Returns 0, or -1 after printing why. */
static int write_text(struct output *out, const char *text, size_t len)
{
	ssize_t n = write(out->fd, text, len);

	if (n < 0) {
		fail_errno("write");
		return -1;
	}
	if ((size_t)n != len) {
		log_err("vcockpit-state: write failed: %zd of %zu bytes written\n", n, len);
		return -1;
	}
	out->bytes += (int64_t)n;
	return 0;
}

/* Write the line of s. Returns 0; 1 when the output limit is reached and
 * the final line is written; -1 after printing why. */
static int write_sample(struct output *out, const struct sample *s)
{
	static const char final_line[] = "vcockpit-state: 64 MiB written, output ends\n";
	char line[LINE_MAX_BYTES];
	size_t len = line_text(line, s);

	if (len == 0u) {
		log_err("vcockpit-state: line does not fit\n");
		return -1;
	}
	if (out->bytes + (int64_t)len + (int64_t)sizeof(final_line) > OUTPUT_LIMIT)
		return write_text(out, final_line, sizeof(final_line) - 1u) == 0 ? 1 : -1;
	return write_text(out, line, len);
}

static int output_open(struct output *out, const struct options *o)
{
	struct stat st;

	out->fd = STDOUT_FILENO;
	out->bytes = 0;
	if (o->out == NULL)
		return 0;
	out->fd = open(o->out, O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (out->fd < 0) {
		fail_errno("open(--out)");
		return -1;
	}
	if (fstat(out->fd, &st) != 0) {
		fail_errno("fstat(--out)");
		/* failure path: nothing further to release if close fails */
		(void)close(out->fd);
		return -1;
	}
	out->bytes = (int64_t)st.st_size;
	return 0;
}

/* Sample until a signal, the output limit or an error. Returns the exit
 * status. */
static int sample_loop(struct view v[WORD_COUNT], struct output *out, const struct options *o,
		       const sigset_t *sigs)
{
	struct timing t;
	struct sample prev, s;
	int64_t next_second;
	int first = 1;

	memset(&prev, 0, sizeof(prev));
	t.period = (int64_t)o->every_ms * 1000000LL;
	t.deadline = clock_ns(CLOCK_MONOTONIC);
	next_second = t.deadline;
	for (;;) {
		struct timespec ts = { (time_t)(t.deadline / SECOND_NS),
				       (long)(t.deadline % SECOND_NS) };
		int rc = clock_nanosleep(CLOCK_MONOTONIC, ABSTIME_FLAGS, &ts, NULL);
		int second;

		if (rc != 0 && rc != EINTR) {
			fail_code("clock_nanosleep", rc);
			return 1;
		}
		rc = poll_signals(sigs);
		if (rc != 0)
			return rc > 0 ? 0 : 1;

		second = t.deadline >= next_second;
		take_sample(v, second, &s);
		t.now = s.mono_ns;
		s.late = is_late(&t);
		if (first || second || words_differ(&prev, &s)) {
			rc = write_sample(out, &s);
			if (rc != 0)
				return rc > 0 ? 0 : 1;
		}
		if (second)
			next_second = t.deadline + SECOND_NS;
		first = 0;
		prev = s;
		t.now = clock_ns(CLOCK_MONOTONIC);
		t.deadline = next_deadline(&t);
	}
}

int main(int argc, char **argv)
{
	struct options opt;
	struct view views[WORD_COUNT];
	struct output out = { STDOUT_FILENO, 0 };
	struct sample s;
	sigset_t sigs;
	size_t i;
	int status;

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
	views_init(views);
	if (opt.every_ms == 0) {
		take_sample(views, 1, &s);
		status = write_sample(&out, &s) < 0 ? 1 : 0;
	} else {
		if (sched_setup(&opt) != 0 || output_open(&out, &opt) != 0)
			return 1;
		if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
			fail_errno("mlockall (continuing)");
		status = sample_loop(views, &out, &opt, &sigs);
		if (out.fd != STDOUT_FILENO && close(out.fd) != 0) {
			fail_errno("close(--out)");
			status = 1;
		}
	}
	for (i = 0; i < (size_t)WORD_COUNT; i++)
		view_close(&views[i]);
	return status;
}

#else
/* ==== host test of the line and of the late rule ==== */

static void expect(int *failures, int cond, const char *what)
{
	if (!cond) {
		printf("FAIL: %s\n", what);
		(*failures)++;
	}
}

static void check_line(int *failures, const struct sample *s, const char *want)
{
	char line[LINE_MAX_BYTES];
	size_t len = line_text(line, s);

	expect(failures, len == strlen(want) && strcmp(line, want) == 0, want);
}

int main(void)
{
	const int64_t ms = 1000000LL;
	struct sample a = { 1, 2, { { 1u, 0x1234u }, { 0u, 0u }, { 1u, 0u } }, 0u };
	struct sample b = { INT64_MIN, INT64_MIN,
			    { { 1u, UINT64_MAX }, { 1u, UINT64_MAX }, { 1u, UINT64_MAX } }, 1u };
	struct sample none = { 5, 6, { { 0u, 0u }, { 0u, 0u }, { 0u, 0u } }, 0u };
	struct timing t = { 100 * ms, 105 * ms, 10 * ms };
	char line[LINE_MAX_BYTES];
	int failures = 0;

	check_line(&failures, &a, "t_mono_ns=1 t_real_ns=2 commanded=0x0000000000001234 "
		   "vehicle=absent faults=0x0000000000000000 late=0\n");
	check_line(&failures, &none, "t_mono_ns=5 t_real_ns=6 commanded=absent vehicle=absent "
		   "faults=absent late=0\n");
	expect(&failures, line_text(line, &b) > 0u, "longest line fits");

	expect(&failures, is_late(&t) == 0u, "late: exactly half a period is not");
	t.now++;
	expect(&failures, is_late(&t) == 1u, "late: just over half a period is");
	t.now = 99 * ms;
	expect(&failures, is_late(&t) == 0u, "late: early is not");

	t.now = 101 * ms;
	expect(&failures, next_deadline(&t) == 110 * ms, "next: on time");
	t.now = 110 * ms;
	expect(&failures, next_deadline(&t) == 120 * ms, "next: at the next deadline, skip it");
	t.now = 137 * ms;
	expect(&failures, next_deadline(&t) == 140 * ms, "next: behind, stays on the grid");
	t.now = 99 * ms;
	expect(&failures, next_deadline(&t) == 110 * ms, "next: early");

	b = a;
	expect(&failures, !words_differ(&a, &b), "differ: same");
	b.late = 1u;
	b.mono_ns = 9;
	expect(&failures, !words_differ(&a, &b), "differ: only words count");
	b.words[WORD_FAULTS].value = 1u;
	expect(&failures, words_differ(&a, &b), "differ: value");
	b = a;
	b.words[WORD_VEHICLE].present = 1u;
	expect(&failures, words_differ(&a, &b), "differ: presence");

	printf("%s (%d failures)\n", failures ? "state host test FAIL" : "state host test PASS", failures);
	return failures ? 1 : 0;
}
#endif
