/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * vehicle-receiver: validation, stale rule, fault notice.
 *
 * Datagram, 40 bytes, little-endian: magic (4), version (2), signal count
 * (2), seq (4), sender's clock in ns (8, not used), speed in km/h (float),
 * flags (1), reserved (1), age of each signal in ms (5 x 2), reserved (4).
 *
 * Build with -DVEHICLE_RX_HOST_TEST and a host compiler for the host test
 * ("make host-test").
 */
#include <math.h>
#include <string.h>

#include "vehicle_rx.h"

#define OFF_MAGIC     0u
#define OFF_VERSION   4u
#define OFF_COUNT     6u
#define OFF_SEQ       8u
#define OFF_SPEED    20u
#define OFF_FLAGS    24u
#define OFF_RESERVED 25u
#define OFF_AGES     26u
#define OFF_RESERVED2 36u

#define SPEED_MAX_KMH 250.0f
#define VALID_SHIFT 5u		/* VS_VALID_* start at this bit, in signal order */

static uint32_t get16(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
	return get16(p) | (get16(p + 2) << 16);
}

static float get_float(const uint8_t *p)
{
	uint32_t u = get32(p);
	float f;

	memcpy(&f, &u, sizeof(f));
	return f;
}

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v & 0xffu);
	p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, v & 0xffffu);
	put16(p + 2, v >> 16);
}

void vrx_init(struct vrx_state *s)
{
	memset(s, 0, sizeof(*s));
}

/* Everything but the sequence number. */
static enum vrx_result check_fields(const struct vrx_packet *p)
{
	const uint8_t *d = p->data;
	float speed;

	if (p->len != VRX_LEN)
		return VRX_BAD_LENGTH;
	if (get32(d + OFF_MAGIC) != VRX_MAGIC)
		return VRX_BAD_MAGIC;
	if (get16(d + OFF_VERSION) != VRX_VERSION)
		return VRX_BAD_VERSION;
	if (get16(d + OFF_COUNT) != VRX_SIGNALS)
		return VRX_BAD_COUNT;
	if (d[OFF_RESERVED] != 0u || get32(d + OFF_RESERVED2) != 0u)
		return VRX_BAD_RESERVED;
	if ((d[OFF_FLAGS] & ~VS_VALUES_ALL) != 0u)
		return VRX_BAD_FLAGS;
	speed = get_float(d + OFF_SPEED);
	if (!isfinite(speed) || speed < 0.0f || speed > SPEED_MAX_KMH)
		return VRX_BAD_SPEED;
	return VRX_OK;
}

enum vrx_result vrx_accept(struct vrx_state *s, const struct vrx_packet *p)
{
	enum vrx_result r = check_fields(p);
	uint32_t seq;
	size_t i;

	if (r != VRX_OK)
		return r;
	seq = get32(p->data + OFF_SEQ);
	if (s->accepted && seq == s->last_seq)
		return VRX_BAD_SEQ;

	s->accepted = 1;
	s->last_seq = seq;
	s->accept_ms = p->now_ms;
	s->values = p->data[OFF_FLAGS];
	s->speed = (uint32_t)lroundf(get_float(p->data + OFF_SPEED) * 100.0f);
	s->valid = 0u;
	for (i = 0; i < VRX_SIGNALS; i++) {
		if (get16(p->data + OFF_AGES + i * 2u) <= (uint32_t)VRX_STALE_MS)
			s->valid |= 1u << i;
	}
	return VRX_OK;
}

void vrx_tick(struct vrx_state *s, int64_t now_ms)
{
	if (s->accepted && now_ms - s->accept_ms >= VRX_STALE_MS)
		s->valid = 0u;
}

uint64_t vrx_word(const struct vrx_state *s, uint32_t seq)
{
	/* signal 0 is the speed; signals 1.. have value bits 0.. */
	unsigned values = s->values & (s->valid >> 1) & VS_VALUES_ALL;

	return vehicle_state_pack((struct vehicle_state_fields){
		seq, s->speed, (s->valid << VALID_SHIFT) | values });
}

const char *vrx_result_name(enum vrx_result r)
{
	static const char names[VRX_RESULTS][10] = {
		[VRX_OK] = "accepted", [VRX_BAD_LENGTH] = "length", [VRX_BAD_MAGIC] = "magic",
		[VRX_BAD_VERSION] = "version", [VRX_BAD_COUNT] = "count",
		[VRX_BAD_RESERVED] = "reserved", [VRX_BAD_FLAGS] = "flags",
		[VRX_BAD_SPEED] = "speed", [VRX_BAD_SEQ] = "seq",
	};

	return (unsigned)r < (unsigned)VRX_RESULTS ? names[r] : "?";
}

void vrx_fault_init(struct vrx_fault_leg *f)
{
	memset(f, 0, sizeof(*f));
}

int vrx_fault_due(struct vrx_fault_leg *f, const struct vrx_fault_reading *r,
		  uint8_t out[VRX_FAULT_LEN])
{
	int resend = r->mask != 0u && r->now_ms - f->sent_ms >= VRX_FAULT_RESEND_MS;

	if (r->mask == f->mask && !resend)
		return 0;
	f->seq++;
	f->mask = r->mask;
	f->sent_ms = r->now_ms;
	memset(out, 0, VRX_FAULT_LEN);
	put32(out, VRX_FAULT_MAGIC);
	put16(out + 4, VRX_FAULT_VERSION);
	put32(out + 8, f->seq);
	put32(out + 12, r->monitor_seq);
	put16(out + 16, r->mask & 0xffffu);
	return 1;
}

#ifdef VEHICLE_RX_HOST_TEST
#include <stdio.h>

static void expect(int *failures, int cond, const char *what)
{
	if (!cond) {
		printf("FAIL: %s\n", what);
		(*failures)++;
	}
}

/* A valid datagram: seq 7, 50 km/h, left lamp on, every age 0. */
static void good(uint8_t d[VRX_LEN])
{
	const float v = 50.0f;
	uint32_t u;

	memset(d, 0, VRX_LEN);
	put32(d + OFF_MAGIC, VRX_MAGIC);
	put16(d + OFF_VERSION, VRX_VERSION);
	put16(d + OFF_COUNT, VRX_SIGNALS);
	put32(d + OFF_SEQ, 7u);
	memcpy(&u, &v, sizeof(u));
	put32(d + OFF_SPEED, u);
	d[OFF_FLAGS] = 1u;
}

static void put_speed(uint8_t d[VRX_LEN], float v)
{
	uint32_t u;

	memcpy(&u, &v, sizeof(u));
	put32(d + OFF_SPEED, u);
}

/* Offer d to a fresh state; the result must be want, and a dropped
 * datagram must change nothing. */
static void offer(int *failures, const uint8_t *d, size_t len, enum vrx_result want)
{
	struct vrx_state s, before;
	struct vrx_packet p = { d, len, 1000 };
	enum vrx_result r;

	vrx_init(&s);
	before = s;
	r = vrx_accept(&s, &p);
	expect(failures, r == want, vrx_result_name(want));
	expect(failures, want == VRX_OK || memcmp(&s, &before, sizeof(s)) == 0, "dropped: state kept");
}

static void rejections(int *failures)
{
	uint8_t d[VRX_LEN + 1u];
	size_t i;
	unsigned bit;

	memset(d, 0, sizeof(d));
	good(d);
	offer(failures, d, VRX_LEN, VRX_OK);
	offer(failures, d, 0u, VRX_BAD_LENGTH);
	offer(failures, d, VRX_LEN - 1u, VRX_BAD_LENGTH);
	offer(failures, d, VRX_LEN + 1u, VRX_BAD_LENGTH);
	for (i = 0; i < 4u; i++) {
		good(d);
		d[OFF_MAGIC + i] ^= 1u;
		offer(failures, d, VRX_LEN, VRX_BAD_MAGIC);
		good(d);
		d[OFF_RESERVED2 + i] = 1u;
		offer(failures, d, VRX_LEN, VRX_BAD_RESERVED);
	}
	good(d);
	put16(d + OFF_VERSION, 2u);
	offer(failures, d, VRX_LEN, VRX_BAD_VERSION);
	good(d);
	put16(d + OFF_VERSION, 0u);
	offer(failures, d, VRX_LEN, VRX_BAD_VERSION);
	good(d);
	put16(d + OFF_COUNT, 4u);
	offer(failures, d, VRX_LEN, VRX_BAD_COUNT);
	good(d);
	d[OFF_RESERVED] = 1u;
	offer(failures, d, VRX_LEN, VRX_BAD_RESERVED);
	for (bit = 4u; bit < 8u; bit++) {
		good(d);
		d[OFF_FLAGS] = (uint8_t)(1u << bit);
		offer(failures, d, VRX_LEN, VRX_BAD_FLAGS);
	}
	good(d);
	put_speed(d, NAN);
	offer(failures, d, VRX_LEN, VRX_BAD_SPEED);
	put_speed(d, INFINITY);
	offer(failures, d, VRX_LEN, VRX_BAD_SPEED);
	put_speed(d, -INFINITY);
	offer(failures, d, VRX_LEN, VRX_BAD_SPEED);
	put_speed(d, -0.01f);
	offer(failures, d, VRX_LEN, VRX_BAD_SPEED);
	put_speed(d, 250.01f);
	offer(failures, d, VRX_LEN, VRX_BAD_SPEED);
	put_speed(d, 0.0f);
	offer(failures, d, VRX_LEN, VRX_OK);
	put_speed(d, 250.0f);
	offer(failures, d, VRX_LEN, VRX_OK);
}

static void sequence(int *failures)
{
	struct vrx_state s;
	uint8_t d[VRX_LEN];
	struct vrx_packet p = { d, VRX_LEN, 1000 };

	vrx_init(&s);
	good(d);
	put32(d + OFF_SEQ, 0u);
	expect(failures, vrx_accept(&s, &p) == VRX_OK, "seq: first may be any value");
	p.now_ms = 1100;
	expect(failures, vrx_accept(&s, &p) == VRX_BAD_SEQ && s.accept_ms == 1000,
	       "seq: repeated, time kept");
	put32(d + OFF_SEQ, 1u);
	expect(failures, vrx_accept(&s, &p) == VRX_OK && s.accept_ms == 1100, "seq: next");
	put32(d + OFF_SEQ, 0xffffffffu);
	expect(failures, vrx_accept(&s, &p) == VRX_OK, "seq: wrap");
	put32(d + OFF_SEQ, 0u);
	expect(failures, vrx_accept(&s, &p) == VRX_OK, "seq: after wrap");
}

static void stale(int *failures)
{
	struct vrx_state s;
	uint8_t d[VRX_LEN];
	struct vrx_packet p = { d, VRX_LEN, 1000 };
	size_t i;

	vrx_init(&s);
	vrx_tick(&s, 99999);
	expect(failures, s.valid == 0u, "stale: nothing received");
	for (i = 0; i < VRX_SIGNALS; i++) {
		static const struct { uint32_t age; int valid; } ages[] = {
			{ 299u, 1 }, { 300u, 1 }, { 301u, 0 }, { 0xfffeu, 0 }, { 0xffffu, 0 }
		};
		size_t k;

		for (k = 0; k < sizeof(ages) / sizeof(ages[0]); k++) {
			unsigned want = ages[k].valid ? 0x1fu : 0x1fu & ~(1u << i);

			good(d);
			put16(d + OFF_AGES + i * 2u, ages[k].age);
			vrx_init(&s);
			expect(failures, vrx_accept(&s, &p) == VRX_OK && s.valid == want,
			       "stale: age of one signal");
		}
	}
	good(d);
	vrx_init(&s);
	(void)vrx_accept(&s, &p);	/* a valid datagram, checked above */
	vrx_tick(&s, 1299);
	expect(failures, s.valid == 0x1fu, "stale: silent for 299 ms");
	vrx_tick(&s, 1300);
	expect(failures, s.valid == 0u, "stale: silent for 300 ms");
	vrx_tick(&s, 1301);
	expect(failures, s.valid == 0u, "stale: silent for 301 ms");
}

static void words(int *failures)
{
	struct vrx_state s;
	unsigned sig;

	vrx_init(&s);
	s.speed = 12345u;
	s.values = VS_VALUES_ALL;
	s.valid = 0x1fu;
	expect(failures, vrx_word(&s, 9u) == 0x00000009303903efULL, "word: all valid");
	s.valid = 0u;
	expect(failures, vrx_word(&s, 9u) == 0x00000009ffff0000ULL, "word: none valid");
	s.valid = 1u;
	expect(failures, vrx_word(&s, 1u) == 0x0000000130390020ULL, "word: speed only");
	for (sig = 1u; sig < VRX_SIGNALS; sig++) {
		s.valid = 1u << sig;
		expect(failures, vehicle_state_flags(vrx_word(&s, 1u)) ==
		       ((1u << (sig + 5u)) | (1u << (sig - 1u))), "word: one lamp or brake signal");
	}
	s.speed = 25000u;
	s.valid = 1u;
	expect(failures, vehicle_state_speed(vrx_word(&s, 1u)) == 25000u, "word: 250 km/h");
}

static void fault_leg(int *failures)
{
	struct vrx_fault_leg f;
	struct vrx_fault_reading r = { 5u, 0u, 1000 };
	uint8_t out[VRX_FAULT_LEN];
	static const uint8_t want[VRX_FAULT_LEN] = {
		0x31, 0x46, 0x43, 0x56, 1, 0, 0, 0, 1, 0, 0, 0, 6, 0, 0, 0, 0x20, 0x40, 0, 0, 0, 0, 0, 0
	};

	vrx_fault_init(&f);
	expect(failures, !vrx_fault_due(&f, &r, out), "fault: mask 0 at start is not sent");
	r = (struct vrx_fault_reading){ 6u, 0x4020u, 1050 };
	expect(failures, vrx_fault_due(&f, &r, out) && memcmp(out, want, sizeof(want)) == 0,
	       "fault: sent on change, every byte");
	r.now_ms = 2049;
	expect(failures, !vrx_fault_due(&f, &r, out), "fault: 999 ms later");
	r.now_ms = 2050;
	expect(failures, vrx_fault_due(&f, &r, out) && out[8] == 2u, "fault: 1000 ms later");
	r = (struct vrx_fault_reading){ 7u, 0x4021u, 2051 };
	expect(failures, vrx_fault_due(&f, &r, out), "fault: changed again");
	r = (struct vrx_fault_reading){ 8u, 0u, 2052 };
	expect(failures, vrx_fault_due(&f, &r, out) && out[16] == 0u, "fault: change to 0 is sent");
	r.now_ms = 9000;
	expect(failures, !vrx_fault_due(&f, &r, out), "fault: 0 is not repeated");
}

int main(void)
{
	int failures = 0;

	rejections(&failures);
	sequence(&failures);
	stale(&failures);
	words(&failures);
	fault_leg(&failures);
	printf("%s (%d failures)\n", failures ? "receiver host test FAIL" : "receiver host test PASS",
	       failures);
	return failures ? 1 : 0;
}
#endif
