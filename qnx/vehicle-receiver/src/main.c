/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * vehicle-receiver: receives vehicle signals as UDP datagrams, checks each
 * completely (vehicle_rx.c) and publishes them as one atomic word in shared
 * memory (vehicle_state.h). It also reads the telltale monitor's fault word
 * (monitor_faults.h, read-only) and sends fault notices to the host.
 *
 * State and threads: one thread runs all of the program; it creates none.
 * All state is automatic in main and reached through pointers main passes.
 * SIGINT and SIGTERM are blocked at start and polled once per cycle with
 * sigtimedwait(); there is no signal handler. A cycle waits at most 50 ms
 * for a datagram, reads at most 32 without blocking, publishes, and sends
 * at most one fault notice without blocking.
 */
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "monitor_faults.h"
#include "vehicle_rx.h"
#include "vehicle_state.h"

#ifndef VEHICLE_RECEIVER_VERSION
#define VEHICLE_RECEIVER_VERSION "unknown"
#endif

#define LISTEN_PORT 29900
#define FAULT_HOST "10.0.2.2"		/* the host, as QEMU user networking presents it */
#define FAULT_PORT 29901
#define CYCLE_MS 50			/* longest wait, and the publish period */
#define MAX_PER_CYCLE 32
#define STATUS_MS 10000
#define RETRY_MS 1000			/* look for the fault word this often */
#define EXIT_USAGE 2

_Static_assert(ATOMIC_LONG_LOCK_FREE == 2 && ATOMIC_LLONG_LOCK_FREE == 2,
	       "64-bit atomics are not lock-free");

struct options {
	int priority;
	int set_priority;	/* 1: --priority given */
};

/* The published vehicle-state word. */
struct publisher {
	void *map;		/* NULL: not created yet */
	_Atomic uint64_t *word;
	uint32_t seq;		/* seq of the last published word */
	int64_t last_ms;	/* when it was published */
};

/* The read-only view of the monitor's fault word. */
struct fault_view {
	void *map;		/* NULL: not mapped */
	const _Atomic uint64_t *word;
	int64_t next_open_ms;
	int absent_logged;
};

struct counters {
	unsigned long results[VRX_RESULTS];
	unsigned long recv_errors;
	unsigned long stale;		/* signals that became not valid */
	unsigned long notices;
	unsigned long notice_failures;
	int64_t longest_ns;		/* longest cycle */
};

/* Everything the loop works on. Owner: main. */
struct receiver {
	int sock;			/* bound, receives */
	int fault_sock;			/* only sends */
	struct sockaddr_in fault_addr;
	struct vrx_state rx;
	struct publisher pub;
	struct fault_view faults;
	struct vrx_fault_leg leg;
	struct counters n;
	unsigned shown_valid;		/* valid mask last logged */
	int64_t t0_ms;
};

static void log_out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_err(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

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
	log_err("vehicle-receiver: %s failed: %s\n", call, strerror(errno));
}

static void fail_code(const char *call, int code)
{
	log_err("vehicle-receiver: %s failed: %s\n", call, strerror(code));
}

static int64_t now_ns(void)
{
	struct timespec ts;

	/* CLOCK_MONOTONIC is always present and ts is valid: cannot fail */
	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static int64_t now_ms(void)
{
	return now_ns() / 1000000LL;
}

/* ---- command line ---- */

static void usage(FILE *f, const char *argv0)
{
	/* usage text; nothing to do if the write fails */
	(void)fprintf(f,
		      "usage: %s [--priority N] [--help] [--version]\n"
		      "  --priority N  run at SCHED_RR priority N (default: inherited)\n",
		      argv0);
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
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0) {
			usage(stdout, argv[0]);
			return ARGS_DONE;
		} else if (strcmp(argv[i], "--version") == 0) {
			log_out("vehicle-receiver %s\n", VEHICLE_RECEIVER_VERSION);
			return ARGS_DONE;
		} else if (strcmp(argv[i], "--priority") == 0 && i + 1 < argc) {
			/* whether the priority is valid is decided by the OS */
			if (parse_int(argv[++i], &o->priority) != 0)
				return ARGS_BAD;
			o->set_priority = 1;
		} else {
			return ARGS_BAD;
		}
	}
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
	log_out("vehicle-receiver %s: UDP port %d, %s priority %d (%s), fault notices to %s:%d\n",
		VEHICLE_RECEIVER_VERSION, LISTEN_PORT,
		policy == SCHED_RR ? "SCHED_RR" : "other policy", sp.sched_priority,
		o->set_priority ? "set by --priority" : "inherited", FAULT_HOST, FAULT_PORT);
	return 0;
}

/* ---- sockets ---- */

/* Address 0.0.0.0 (any) with the given port. */
static struct sockaddr_in any_address(uint16_t port)
{
	struct sockaddr_in sa;

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
	sa.sin_addr.s_addr = htonl(INADDR_ANY);
	return sa;
}

static void sockets_close(struct receiver *r)
{
	/* shutdown: nothing further to release if these fail */
	if (r->sock >= 0)
		(void)close(r->sock);
	if (r->fault_sock >= 0)
		(void)close(r->fault_sock);
	r->sock = -1;
	r->fault_sock = -1;
}

static int sockets_open(struct receiver *r)
{
	const struct sockaddr_in any = any_address(LISTEN_PORT);

	r->sock = socket(AF_INET, SOCK_DGRAM, 0);
	r->fault_sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (r->sock < 0 || r->fault_sock < 0) {
		fail_errno("socket");
		goto fail;
	}
	if (bind(r->sock, (const struct sockaddr *)&any, sizeof(any)) != 0) {
		fail_errno("bind(UDP)");
		goto fail;
	}
	r->fault_addr = any_address(FAULT_PORT);
	if (inet_pton(AF_INET, FAULT_HOST, &r->fault_addr.sin_addr) != 1) {
		log_err("vehicle-receiver: inet_pton(" FAULT_HOST ") failed\n");
		goto fail;
	}
	return 0;

fail:
	sockets_close(r);
	return -1;
}

/* ---- the published word ---- */

/* Create (or reuse) the object, size it and map it read-write. Returns 0,
 * or -1 after printing the failing call; then nothing is left mapped or
 * linked. */
static int publish_open(struct publisher *pb)
{
	void *m;
	int fd = shm_open(VEHICLE_STATE_SHM_NAME, O_RDWR | O_CREAT, 0644);

	if (fd < 0) {
		fail_errno("shm_open(" VEHICLE_STATE_SHM_NAME ")");
		return -1;
	}
	if (ftruncate(fd, (off_t)VEHICLE_STATE_SHM_SIZE) != 0) {
		fail_errno("ftruncate(" VEHICLE_STATE_SHM_NAME ")");
		/* failure path: the descriptor and name are released; nothing
		 * further to do if that fails */
		(void)close(fd);
		(void)shm_unlink(VEHICLE_STATE_SHM_NAME);
		return -1;
	}
	m = mmap(NULL, VEHICLE_STATE_SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) {
		fail_errno("mmap(" VEHICLE_STATE_SHM_NAME ")");
		/* failure path, as above */
		(void)close(fd);
		(void)shm_unlink(VEHICLE_STATE_SHM_NAME);
		return -1;
	}
	/* the mapping stays valid without the descriptor; a failed close
	 * leaks one descriptor and changes nothing else */
	(void)close(fd);
	pb->map = m;
	pb->word = m;
	return 0;
}

static void publish_close(struct publisher *pb)
{
	if (pb->map == NULL)
		return;
	/* shutdown: nothing further to release if these fail */
	(void)munmap(pb->map, VEHICLE_STATE_SHM_SIZE);
	(void)shm_unlink(VEHICLE_STATE_SHM_NAME);
	pb->map = NULL;
	pb->word = NULL;
}

/* Log the signals whose validity changed since the last call. */
static void log_validity(struct receiver *r, int64_t t)
{
	unsigned lost = r->shown_valid & ~r->rx.valid;
	unsigned found = r->rx.valid & ~r->shown_valid;
	unsigned i;

	for (i = 0; i < VRX_SIGNALS; i++) {
		if (lost & (1u << i))
			r->n.stale++;
	}
	if (lost)
		log_out("vehicle-receiver: stale mask=0x%02x t=%lld\n", lost,
			(long long)(t - r->t0_ms));
	if (found)
		log_out("vehicle-receiver: valid mask=0x%02x t=%lld\n", found,
			(long long)(t - r->t0_ms));
	r->shown_valid = r->rx.valid;
}

/* Publish the state at time t; creates the object the first time. Returns
 * 0, or -1 after printing why. */
static int publish(struct receiver *r, int64_t t)
{
	struct publisher *pb = &r->pub;

	if (pb->map == NULL && publish_open(pb) != 0)
		return -1;
	pb->seq++;
	if (pb->seq == 0u)
		pb->seq = 1u;	/* 0 means "nothing published" */
	atomic_store_explicit(pb->word, vrx_word(&r->rx, pb->seq), memory_order_release);
	pb->last_ms = t;
	log_validity(r, t);
	return 0;
}

/* ---- the fault leg ---- */

static void fault_view_close(struct fault_view *v)
{
	if (v->map == NULL)
		return;
	/* nothing further to release if this fails */
	(void)munmap(v->map, MONITOR_FAULTS_SHM_SIZE);
	v->map = NULL;
	v->word = NULL;
}

/* Once per RETRY_MS map the monitor's fault word anew, so that one the
 * monitor replaced is followed. Without it the view stays unmapped. */
static void fault_view_refresh(struct fault_view *v, int64_t t)
{
	struct stat st;
	void *m;
	int fd;

	if (t < v->next_open_ms)
		return;
	v->next_open_ms = t + RETRY_MS;
	fault_view_close(v);
	fd = shm_open(MONITOR_FAULTS_SHM_NAME, O_RDONLY, 0);
	if (fd >= 0) {
		if (fstat(fd, &st) == 0 && st.st_size >= (off_t)MONITOR_FAULTS_SHM_SIZE) {
			m = mmap(NULL, MONITOR_FAULTS_SHM_SIZE, PROT_READ, MAP_SHARED, fd, 0);
			if (m != MAP_FAILED) {
				v->map = m;
				v->word = m;
			}
		}
		/* the mapping stays valid without the descriptor; a failed close
		 * leaks one descriptor and changes nothing else */
		(void)close(fd);
	}
	if (v->map == NULL && !v->absent_logged)
		log_out("vehicle-receiver: " MONITOR_FAULTS_SHM_NAME " absent, retrying\n");
	v->absent_logged = v->map == NULL;
}

/* Send a fault notice if one is due. Never blocks. */
static void fault_leg(struct receiver *r, int64_t t)
{
	struct vrx_fault_reading in;
	uint8_t out[VRX_FAULT_LEN];
	uint64_t w;
	ssize_t n;

	fault_view_refresh(&r->faults, t);
	if (r->faults.word == NULL)
		return;
	w = atomic_load_explicit(r->faults.word, memory_order_acquire);
	in = (struct vrx_fault_reading){ monitor_faults_seq(w), monitor_faults_mask(w), t };
	if (!vrx_fault_due(&r->leg, &in, out))
		return;
	n = sendto(r->fault_sock, out, sizeof(out), MSG_DONTWAIT,
		   (const struct sockaddr *)&r->fault_addr, sizeof(r->fault_addr));
	if (n == (ssize_t)sizeof(out))
		r->n.notices++;
	else
		r->n.notice_failures++;
}

/* ---- the cycle ---- */

/* Read at most MAX_PER_CYCLE datagrams without blocking; publish after
 * each accepted one. Returns 0, or -1 after printing why. */
static int drain(struct receiver *r)
{
	uint8_t buf[VRX_LEN + 24u];	/* longer than valid, so a long datagram shows */
	int i;

	for (i = 0; i < MAX_PER_CYCLE; i++) {
		ssize_t n = recv(r->sock, buf, sizeof(buf), MSG_DONTWAIT);
		struct vrx_packet p;
		enum vrx_result res;

		if (n < 0) {
			if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
				r->n.recv_errors++;
			return 0;
		}
		p = (struct vrx_packet){ buf, (size_t)n, now_ms() };
		res = vrx_accept(&r->rx, &p);
		r->n.results[res]++;
		if (res == VRX_OK && publish(r, p.now_ms) != 0)
			return -1;
	}
	return 0;
}

static void status_line(const struct receiver *r)
{
	const struct counters *n = &r->n;

	log_out("vehicle-receiver: accepted %lu, dropped length %lu magic %lu version %lu count %lu "
		"reserved %lu flags %lu speed %lu seq %lu, receive errors %lu, stale %lu, "
		"notices %lu, notice failures %lu, longest cycle %.1f ms\n",
		n->results[VRX_OK], n->results[VRX_BAD_LENGTH], n->results[VRX_BAD_MAGIC],
		n->results[VRX_BAD_VERSION], n->results[VRX_BAD_COUNT],
		n->results[VRX_BAD_RESERVED], n->results[VRX_BAD_FLAGS],
		n->results[VRX_BAD_SPEED], n->results[VRX_BAD_SEQ], n->recv_errors, n->stale,
		n->notices, n->notice_failures, (double)n->longest_ns / 1e6);
}

/* How long to wait for a datagram, so that the next publish is on time. */
static int wait_ms(const struct receiver *r, int64_t t)
{
	int64_t left = CYCLE_MS;

	if (r->pub.map != NULL)
		left = r->pub.last_ms + CYCLE_MS - t;
	if (left < 0)
		left = 0;
	return left > CYCLE_MS ? CYCLE_MS : (int)left;
}

/* Runs until SIGINT or SIGTERM (returns 0) or an error (returns 1). */
static int run(struct receiver *r, const sigset_t *sigs)
{
	int64_t next_status = r->t0_ms + STATUS_MS;

	for (;;) {
		int64_t start = now_ns();
		struct pollfd pfd = { r->sock, POLLIN, 0 };
		int64_t t;
		int rc = poll_signals(sigs);

		if (rc != 0)
			return rc > 0 ? 0 : 1;
		rc = poll(&pfd, 1, wait_ms(r, now_ms()));
		if (rc < 0 && errno != EINTR) {
			fail_errno("poll");
			return 1;
		}
		if (rc > 0 && drain(r) != 0)
			return 1;

		t = now_ms();
		vrx_tick(&r->rx, t);
		if (r->rx.accepted && t - r->pub.last_ms >= CYCLE_MS && publish(r, t) != 0)
			return 1;
		fault_leg(r, t);
		if (now_ns() - start > r->n.longest_ns)
			r->n.longest_ns = now_ns() - start;
		if (t >= next_status) {
			status_line(r);
			next_status = t + STATUS_MS;
		}
	}
}

int main(int argc, char **argv)
{
	struct options opt;
	struct receiver r;
	sigset_t sigs;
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
	memset(&r, 0, sizeof(r));
	r.pub.map = NULL;
	r.faults.map = NULL;
	vrx_init(&r.rx);
	vrx_fault_init(&r.leg);
	if (sched_setup(&opt) != 0 || sockets_open(&r) != 0)
		return 1;
	if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)
		fail_errno("mlockall (continuing)");

	r.t0_ms = now_ms();
	status = run(&r, &sigs);
	status_line(&r);
	fault_view_close(&r.faults);
	publish_close(&r.pub);
	sockets_close(&r);
	log_out("vehicle-receiver: stopped (%s)\n", status ? "error" : "signal");
	return status;
}
