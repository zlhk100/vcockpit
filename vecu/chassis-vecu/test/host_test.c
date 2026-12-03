/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
/* Host test of the scenario and of the frame functions. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/frames.h"
#include "../src/scenario.h"

static bool same(struct vehicle_signals a, struct vehicle_signals b)
{
	return a.speed == b.speed && a.turn_left == b.turn_left && a.turn_right == b.turn_right &&
	       a.parking_brake == b.parking_brake && a.fluid_low == b.fluid_low;
}

static unsigned int check(bool ok, const char *what, unsigned long n)
{
	if (!ok) {
		(void)printf("FAIL %s (%lu)\n", what, n);
		return 1U;
	}
	return 0U;
}

struct scenario_case {
	uint32_t t;
	struct vehicle_signals want;
};

/* Values worked out by hand from the scenario table. */
static const struct scenario_case scenario_cases[] = {
	{     0U, {     0U, false, false, true,  false } },
	{  2500U, {     0U, false, false, true,  false } },
	{  4999U, {     0U, false, false, true,  false } },
	{  5000U, {     0U, false, false, false, false } },
	{  5001U, {     1U, false, false, false, false } },
	{ 10000U, {  5000U, false, false, false, false } },
	{ 14999U, {  9999U, false, false, false, false } },
	{ 15000U, { 10000U, false, false, false, false } },
	{ 20000U, { 10000U, false, false, false, false } },
	{ 24999U, { 10000U, false, false, false, false } },
	{ 25000U, { 10000U, true,  false, false, false } },
	{ 25333U, {  9809U, true,  false, false, false } },
	{ 25334U, {  9809U, false, false, false, false } },
	{ 25666U, {  9619U, false, false, false, false } },
	{ 25667U, {  9618U, true,  false, false, false } },
	{ 28500U, {  8000U, true,  false, false, false } },
	{ 31999U, {  6000U, true,  false, false, false } },
	{ 32000U, {  6000U, false, false, false, false } },
	{ 35000U, {  4000U, false, false, false, false } },
	{ 37999U, {  2000U, false, false, false, false } },
	{ 38000U, {  2000U, false, true,  false, false } },
	{ 38333U, {  2095U, false, true,  false, false } },
	{ 38334U, {  2095U, false, false, false, false } },
	{ 41500U, {  3000U, false, true,  false, false } },
	{ 44999U, {  3999U, false, true,  false, false } },
	{ 45000U, {  4000U, false, false, false, false } },
	{ 48500U, {  6000U, false, false, false, false } },
	{ 51999U, {  7999U, false, false, false, false } },
	{ 52000U, {  8000U, false, false, false, true  } },
	{ 54500U, {  8000U, false, false, false, true  } },
	{ 56999U, {  8000U, false, false, false, true  } },
	{ 57000U, {  8000U, false, false, false, false } },
	{ 58500U, {  4000U, false, false, false, false } },
	{ 59999U, {     2U, false, false, false, false } },
	{ 60000U, {     0U, false, false, true,  false } },
	{ 70000U, {  5000U, false, false, false, false } },
};

static unsigned int test_scenario(void)
{
	unsigned int failed = 0U;

	for (size_t i = 0; i < sizeof(scenario_cases) / sizeof(scenario_cases[0]); i++) {
		failed += check(same(scenario_eval(scenario_cases[i].t), scenario_cases[i].want),
				"scenario at t ms", scenario_cases[i].t);
	}
	for (uint32_t t = 0; t < 2U * SCENARIO_PERIOD_MS; t++) {
		const struct vehicle_signals first = scenario_eval(t);

		failed += check(same(first, scenario_eval(t)), "two evaluations agree", t);
		failed += check(same(first, scenario_eval((uint64_t)t + 10U * SCENARIO_PERIOD_MS)),
				"scenario repeats", t);
		failed += check(first.speed <= 10000U, "speed bound", t);
	}
	return failed;
}

static unsigned int test_vehicle_frames(void)
{
	const uint16_t speeds[] = { 0U, 1U, 255U, 256U, 10000U, FRAMES_SPEED_MAX, 65535U };
	uint8_t data[FRAMES_DLC];
	unsigned int failed = 0U;

	for (size_t i = 0; i < sizeof(speeds) / sizeof(speeds[0]); i++) {
		const struct vehicle_signals in = { .speed = speeds[i] };
		struct vehicle_signals out = { 0 };
		uint8_t want[FRAMES_DLC] = { 0 };

		want[0] = (uint8_t)(speeds[i] % 256U);
		want[1] = (uint8_t)(speeds[i] / 256U);
		(void)memset(data, 0xFF, sizeof(data));
		frames_pack_speed(&in, data);
		frames_unpack_speed(data, &out);
		failed += check(memcmp(data, want, sizeof(data)) == 0, "speed bytes", speeds[i]);
		failed += check(same(in, out), "speed round trip", speeds[i]);
	}
	for (unsigned int bits = 0U; bits < 4U; bits++) {
		const bool b0 = (bits & 1U) != 0U;
		const bool b1 = (bits & 2U) != 0U;
		const struct vehicle_signals lamps = { .turn_left = b0, .turn_right = b1 };
		const struct vehicle_signals brake = { .parking_brake = b0, .fluid_low = b1 };
		const uint8_t want[FRAMES_DLC] = { (uint8_t)bits };
		struct vehicle_signals out = { 0 };

		(void)memset(data, 0xFF, sizeof(data));
		frames_pack_lamps(&lamps, data);
		frames_unpack_lamps(data, &out);
		failed += check(memcmp(data, want, sizeof(data)) == 0, "lamps bytes", bits);
		failed += check(same(lamps, out), "lamps round trip", bits);
		out = (struct vehicle_signals){ 0 };
		(void)memset(data, 0xFF, sizeof(data));
		frames_pack_brake(&brake, data);
		frames_unpack_brake(data, &out);
		failed += check(memcmp(data, want, sizeof(data)) == 0, "brake bytes", bits);
		failed += check(same(brake, out), "brake round trip", bits);
	}
	return failed;
}

static unsigned int test_command_frames(void)
{
	const struct frames_step step = { 1U, 5U, 0xABCDU, 0x7FU };
	const struct frames_fault fault = { 0x4020U, 0xBEEFU, 0xFEU };
	const uint8_t step_want[FRAMES_DLC] = { 1U, 5U, 0xCDU, 0xABU, 0x7FU };
	const uint8_t fault_want[FRAMES_DLC] = { 0x20U, 0x40U, 0xEFU, 0xBEU, 0xFEU };
	struct frames_step step_out = { 0 };
	struct frames_fault fault_out = { 0 };
	uint8_t data[FRAMES_DLC];
	unsigned int failed = 0U;

	(void)memset(data, 0xFF, sizeof(data));
	frames_pack_step(&step, data);
	frames_unpack_step(data, &step_out);
	failed += check(memcmp(data, step_want, sizeof(data)) == 0, "step bytes", 0U);
	failed += check(step_out.cmd == 1U && step_out.signal == 5U && step_out.value == 0xABCDU &&
			step_out.seq == 0x7FU, "step round trip", 0U);
	(void)memset(data, 0xFF, sizeof(data));
	frames_pack_fault(&fault, data);
	frames_unpack_fault(data, &fault_out);
	failed += check(memcmp(data, fault_want, sizeof(data)) == 0, "fault bytes", 0U);
	failed += check(fault_out.mask == 0x4020U && fault_out.monitor_seq == 0xBEEFU &&
			fault_out.relay_seq == 0xFEU, "fault round trip", 0U);
	return failed;
}

struct step_case {
	uint8_t dlc;
	uint8_t data[FRAMES_DLC];
	enum frames_step_result want;
};

static const struct step_case step_cases[] = {
	/* accepted: lowest and highest value of every signal, and resume */
	{ 8U, { 1U, 1U, 0U, 0U, 1U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 1U, 0xA8U, 0x61U, 2U }, FRAMES_STEP_OK },	/* 25000 */
	{ 8U, { 1U, 2U, 0U, 0U, 3U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 2U, 1U, 0U, 4U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 3U, 0U, 0U, 5U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 3U, 1U, 0U, 6U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 4U, 0U, 0U, 7U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 4U, 1U, 0U, 8U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 5U, 0U, 0U, 9U }, FRAMES_STEP_OK },
	{ 8U, { 1U, 5U, 1U, 0U, 255U }, FRAMES_STEP_OK },
	{ 8U, { 2U, 0U, 0U, 0U, 0U }, FRAMES_STEP_OK },
	/* dropped */
	{ 0U, { 1U, 1U }, FRAMES_STEP_BAD_DLC },
	{ 7U, { 1U, 1U }, FRAMES_STEP_BAD_DLC },
	{ 9U, { 1U, 1U }, FRAMES_STEP_BAD_DLC },
	{ 8U, { 0U, 1U }, FRAMES_STEP_BAD_CMD },
	{ 8U, { 3U, 1U }, FRAMES_STEP_BAD_CMD },
	{ 8U, { 255U, 1U }, FRAMES_STEP_BAD_CMD },
	{ 8U, { 1U, 0U }, FRAMES_STEP_BAD_SIGNAL },
	{ 8U, { 1U, 6U }, FRAMES_STEP_BAD_SIGNAL },
	{ 8U, { 1U, 255U }, FRAMES_STEP_BAD_SIGNAL },
	{ 8U, { 1U, 1U, 0xA9U, 0x61U }, FRAMES_STEP_BAD_VALUE },	/* 25001 */
	{ 8U, { 1U, 2U, 2U, 0U }, FRAMES_STEP_BAD_VALUE },
	{ 8U, { 1U, 3U, 0U, 1U }, FRAMES_STEP_BAD_VALUE },
	{ 8U, { 1U, 4U, 2U, 0U }, FRAMES_STEP_BAD_VALUE },
	{ 8U, { 1U, 5U, 0xFFU, 0xFFU }, FRAMES_STEP_BAD_VALUE },
	{ 8U, { 1U, 1U, 0U, 0U, 1U, 1U }, FRAMES_STEP_BAD_UNUSED },
	{ 8U, { 1U, 1U, 0U, 0U, 1U, 0U, 0x80U }, FRAMES_STEP_BAD_UNUSED },
	{ 8U, { 2U, 1U, 0U, 0U, 1U }, FRAMES_STEP_BAD_UNUSED },
	{ 8U, { 2U, 255U, 0U, 0U, 1U }, FRAMES_STEP_BAD_UNUSED },
	{ 8U, { 2U, 0U, 1U, 0U, 1U }, FRAMES_STEP_BAD_UNUSED },
	{ 8U, { 2U, 0U, 0U, 1U, 1U }, FRAMES_STEP_BAD_UNUSED },
	{ 8U, { 2U, 0U, 0U, 0U, 1U, 0U, 0U, 1U }, FRAMES_STEP_BAD_UNUSED },
};

static unsigned int test_step_rules(void)
{
	unsigned int failed = 0U;

	for (size_t i = 0; i < sizeof(step_cases) / sizeof(step_cases[0]); i++) {
		const struct step_case *c = &step_cases[i];
		struct frames_step out = { 0xAAU, 0xAAU, 0xAAAAU, 0xAAU };
		const enum frames_step_result got = frames_parse_step(c->data, c->dlc, &out);

		failed += check(got == c->want, "step result, case", i);
		if (got == FRAMES_STEP_OK) {
			failed += check(out.cmd == c->data[0] && out.signal == c->data[1] &&
					out.value == (uint16_t)(c->data[2] + 256U * c->data[3]) &&
					out.seq == c->data[4], "step contents, case", i);
		} else {
			failed += check(out.cmd == 0xAAU && out.value == 0xAAAAU,
					"dropped step leaves output alone, case", i);
		}
	}
	for (uint8_t signal = 1U; signal <= 5U; signal++) {
		const struct frames_step step = { 1U, signal, 1U, 1U };
		struct vehicle_signals got = { 0 };
		const struct vehicle_signals want = {
			.speed = signal == 1U ? 1U : 0U,
			.turn_left = signal == 2U,
			.turn_right = signal == 3U,
			.parking_brake = signal == 4U,
			.fluid_low = signal == 5U,
		};

		frames_apply_step(&step, &got);
		failed += check(same(got, want), "apply sets one signal", signal);
	}
	return failed;
}

int main(void)
{
	const unsigned int failed = test_scenario() + test_vehicle_frames() +
				    test_command_frames() + test_step_rules();

	(void)printf("chassis-vecu host test: %s (%u failed)\n", failed == 0U ? "PASS" : "FAIL",
		     failed);
	return failed == 0U ? 0 : 1;
}
