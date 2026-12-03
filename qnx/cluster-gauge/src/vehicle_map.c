/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * cluster-gauge: from the vehicle-state word to what the gauge shows.
 *
 * Build with -DVEHICLE_MAP_HOST_TEST and a host compiler, together with
 * drive_cycle.c, for the host test ("make host-test").
 */
#include "vehicle_map.h"
#include "vehicle_state.h"

/* 1 if every bit of mask is set in flags. */
static int has(unsigned flags, unsigned mask)
{
	return (flags & mask) == mask;
}

int vehicle_word_dead(const struct vehicle_reading *in)
{
	return !in->present || vehicle_state_seq(in->word) == 0u || in->age_ms >= VEHICLE_LOST_MS;
}

void vehicle_map(const struct vehicle_reading *in, struct gauge_state *s)
{
	unsigned flags = vehicle_state_flags(in->word);
	uint32_t speed = vehicle_state_speed(in->word);

	s->paused = 0u;
	s->signals_lost = 0u;
	if (vehicle_word_dead(in) || (flags & VS_VALID_ALL) == 0u) {
		s->signals_lost = 1u;
		flags = 0u;
	}

	s->speed_valid = has(flags, VS_VALID_SPEED) && speed <= VS_SPEED_MAX;
	s->speed_kmh = s->speed_valid ? (float)speed / 100.0f : 0.0f;
	if (s->speed_kmh > SPEED_MAX_KMH)
		s->speed_kmh = SPEED_MAX_KMH;
	s->rpm = drive_cycle_rpm(s->speed_kmh);

	s->telltales = 0u;
	if (has(flags, VS_VALID_TURN_LEFT | VS_TURN_LEFT))
		s->telltales |= TT_TURN_LEFT;
	if (has(flags, VS_VALID_TURN_RIGHT | VS_TURN_RIGHT))
		s->telltales |= TT_TURN_RIGHT;
	/* Off only when both inputs are valid and off */
	if (!has(flags, VS_VALID_PARKING_BRAKE | VS_VALID_FLUID_LOW) ||
	    (flags & (VS_PARKING_BRAKE | VS_FLUID_LOW)) != 0u)
		s->telltales |= TT_BRAKE;
	if (in->t_s < BULB_CHECK_S)
		s->telltales = TT_ALL;
}

#ifdef VEHICLE_MAP_HOST_TEST
#include <stdio.h>

static void expect(int *failures, int cond, const char *what, unsigned flags)
{
	if (!cond) {
		printf("FAIL flags=0x%03x: %s\n", flags, what);
		(*failures)++;
	}
}

static struct gauge_state map(uint64_t word, double age_ms, double t_s)
{
	const struct vehicle_reading in = { word, 1u, age_ms, t_s };
	struct gauge_state s;

	vehicle_map(&in, &s);
	return s;
}

static uint64_t word_of(uint32_t speed, unsigned flags)
{
	return vehicle_state_pack((struct vehicle_state_fields){ 7u, speed, flags });
}

/* Every combination of valid bits and values. */
static void all_flags(int *failures)
{
	unsigned f;

	for (f = 0; f < 1024u; f++) {
		struct gauge_state s = map(word_of(5000u, f), 0.0, 10.0);
		int left = (f & 0x040u) && (f & 1u), right = (f & 0x080u) && (f & 2u);
		int park_ok = (f & 0x100u) != 0u, fluid_ok = (f & 0x200u) != 0u;
		int brake = (f & 4u) || (f & 8u) || !park_ok || !fluid_ok;
		unsigned want = (left ? TT_TURN_LEFT : 0u) | (right ? TT_TURN_RIGHT : 0u) |
				(brake ? TT_BRAKE : 0u);

		/* an input that is not valid lights the brake telltale in any case */
		expect(failures, s.telltales == want, "telltales", f);
		expect(failures, s.signals_lost == ((f & 0x3e0u) == 0u) && s.paused == 0u, "status", f);
		expect(failures, s.speed_valid == ((f & 0x20u) != 0u), "speed valid", f);
		expect(failures, s.speed_kmh == ((f & 0x20u) ? 50.0f : 0.0f), "speed", f);
		s = map(word_of(5000u, f), 0.0, 1.99);
		expect(failures, s.telltales == TT_ALL, "bulb check", f);
		s = map(word_of(5000u, f), 500.0, 10.0);
		expect(failures, s.signals_lost == 1u && s.telltales == TT_BRAKE &&
		       s.speed_valid == 0u && s.speed_kmh == 0.0f, "stale", f);
	}
}

/* Lost, and dead or not, for each way the signals can go missing. */
static void lost_and_dead(int *failures)
{
	const unsigned values = VS_VALUES_ALL;
	struct vehicle_reading in = { word_of(5000u, values), 1u, 0.0, 10.0 };
	struct gauge_state s;
	unsigned bit;

	/* Published, none valid: lost, but not dead (no need to re-open) */
	vehicle_map(&in, &s);
	expect(failures, s.signals_lost == 1u && s.telltales == TT_BRAKE && s.speed_valid == 0u,
	       "none valid: lost", values);
	expect(failures, vehicle_word_dead(&in) == 0, "none valid: not dead", values);
	/* One valid, four not: not lost, each signal has its safe state */
	for (bit = VS_VALID_SPEED; bit <= VS_VALID_FLUID_LOW; bit <<= 1) {
		in.word = word_of(5000u, bit);
		vehicle_map(&in, &s);
		expect(failures, s.signals_lost == 0u && (s.telltales & TT_BRAKE) != 0u,
		       "one valid: not lost, brake on", bit);
		expect(failures, s.speed_valid == (bit == VS_VALID_SPEED), "one valid: speed", bit);
		expect(failures, vehicle_word_dead(&in) == 0, "one valid: not dead", bit);
	}
	/* Stalled or missing: lost and dead, whatever is valid */
	in = (struct vehicle_reading){ word_of(5000u, VS_VALID_ALL), 1u, 500.0, 10.0 };
	vehicle_map(&in, &s);
	expect(failures, s.signals_lost == 1u && vehicle_word_dead(&in) == 1, "stalled", VS_VALID_ALL);
	in.age_ms = 499.9;
	vehicle_map(&in, &s);
	expect(failures, s.signals_lost == 0u && vehicle_word_dead(&in) == 0, "not yet stalled",
	       VS_VALID_ALL);
	in = (struct vehicle_reading){ 0u, 0u, 0.0, 10.0 };
	vehicle_map(&in, &s);
	expect(failures, s.signals_lost == 1u && vehicle_word_dead(&in) == 1, "missing", 0u);
	in = (struct vehicle_reading){ word_of(5000u, VS_VALID_ALL) & 0xffffffffULL, 1u, 0.0, 10.0 };
	expect(failures, vehicle_word_dead(&in) == 1, "seq 0: dead", VS_VALID_ALL);
}

int main(void)
{
	const unsigned ok = VS_VALID_ALL;
	struct vehicle_reading none = { 0u, 0u, 0.0, 10.0 };
	struct gauge_state s;
	int failures = 0;

	all_flags(&failures);
	lost_and_dead(&failures);

	/* Speed limits: shown up to the scale's end; 0xFFFF and above the
	 * field's limit are not valid even with the valid bit set */
	s = map(word_of(0u, ok), 0.0, 10.0);
	expect(&failures, s.speed_valid && s.speed_kmh == 0.0f && s.rpm == 800.0f, "0 km/h", ok);
	s = map(word_of(20000u, ok), 0.0, 10.0);
	expect(&failures, s.speed_kmh == 200.0f, "200 km/h", ok);
	s = map(word_of(25000u, ok), 0.0, 10.0);
	expect(&failures, s.speed_valid && s.speed_kmh == 200.0f && s.rpm <= RPM_MAX, "250: clamped", ok);
	s = map((1ULL << 32) | (25001ULL << 16) | ok, 0.0, 10.0);
	expect(&failures, !s.speed_valid, "25001: not valid", ok);
	s = map((1ULL << 32) | (0xffffULL << 16) | ok, 0.0, 10.0);
	expect(&failures, !s.speed_valid && s.speed_kmh == 0.0f, "0xFFFF: not valid", ok);

	/* Lost: no word, seq 0, age at the limit; not lost just below it */
	vehicle_map(&none, &s);
	expect(&failures, s.signals_lost && s.telltales == TT_BRAKE, "no word", 0u);
	s = map(word_of(0u, ok) & 0xffffffffULL, 0.0, 10.0);
	expect(&failures, s.signals_lost == 1u, "seq 0", ok);
	s = map(word_of(0u, ok), 499.9, 10.0);
	expect(&failures, !s.signals_lost && s.telltales == 0u, "age 499.9 ms", ok);
	s = map(word_of(0u, ok), 500.0, 10.0);
	expect(&failures, s.signals_lost == 1u, "age 500 ms", ok);
	/* Bulb check ends at 2 s, and runs while signals are lost too */
	s = map(word_of(0u, ok), 0.0, 2.0);
	expect(&failures, s.telltales == 0u, "bulb check over at 2 s", ok);
	none.t_s = 0.0;
	vehicle_map(&none, &s);
	expect(&failures, s.telltales == TT_ALL && s.signals_lost, "bulb check while lost", 0u);

	printf("%s (%d failures)\n", failures ? "T16 FAIL" : "T16 PASS", failures);
	return failures ? 1 : 0;
}
#endif
