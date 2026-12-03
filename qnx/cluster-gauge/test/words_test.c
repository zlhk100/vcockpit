/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * Host test of the shared words: every field at its limits, reserved bits.
 */
#include <stdio.h>

#include "monitor_faults.h"
#include "telltale_layout.h"
#include "vehicle_state.h"

static void expect(int *failures, int cond, const char *what)
{
	if (!cond) {
		printf("FAIL: %s\n", what);
		(*failures)++;
	}
}

static void vehicle(int *failures)
{
	struct vehicle_state_fields f = { 0xffffffffu, VS_SPEED_MAX, VS_VALID_ALL | VS_VALUES_ALL };
	uint64_t w = vehicle_state_pack(f);
	unsigned i;

	expect(failures, w == 0xffffffff61a803efULL, "vehicle: all fields at their maximum");
	expect(failures, vehicle_state_seq(w) == 0xffffffffu, "vehicle: seq");
	expect(failures, vehicle_state_speed(w) == 25000u, "vehicle: speed 25000");
	expect(failures, vehicle_state_flags(w) == 0x3efu, "vehicle: flags");
	f = (struct vehicle_state_fields){ 1u, 0u, VS_VALID_SPEED };
	expect(failures, vehicle_state_pack(f) == 0x0000000100000020ULL, "vehicle: speed 0 valid");
	f.speed = 25001u;
	expect(failures, vehicle_state_pack(f) == 0x00000001ffff0000ULL, "vehicle: speed above limit");
	f = (struct vehicle_state_fields){ 1u, 5000u, 0u };
	expect(failures, vehicle_state_pack(f) == 0x00000001ffff0000ULL, "vehicle: not valid is 0xFFFF");
	f = (struct vehicle_state_fields){ 1u, 0u, 0xffffffffu };
	expect(failures, (vehicle_state_pack(f) & 0xfc10u) == 0u, "vehicle: reserved bits 0");
	f = (struct vehicle_state_fields){ 0u, 0u, 0u };
	expect(failures, vehicle_state_seq(vehicle_state_pack(f)) == 0u, "vehicle: seq 0");
	for (i = 0; i < 10u; i++) {
		unsigned bit = 1u << i;

		if (bit == (1u << 4))
			continue;
		f = (struct vehicle_state_fields){ 2u, 100u, bit };
		expect(failures, vehicle_state_flags(vehicle_state_pack(f)) == bit, "vehicle: each bit");
	}
}

static void faults(int *failures)
{
	uint64_t w = monitor_faults_pack(0xffffffffu, 0xffffffffu);
	unsigned i;

	expect(failures, w == 0xffffffff0000603fULL, "faults: all fields at their maximum");
	expect(failures, monitor_faults_seq(w) == 0xffffffffu, "faults: seq");
	expect(failures, monitor_faults_mask(w) == 0x603fu, "faults: mask");
	expect(failures, monitor_faults_mask(monitor_faults_pack(1u, MONITOR_FAULT_COMMANDED_INVALID)) ==
	       0x2000u, "faults: commanded state invalid");
	expect(failures, monitor_faults_pack(1u, 0u) == 0x0000000100000000ULL, "faults: none");
	expect(failures, monitor_faults_pack(0u, 0u) == 0u, "faults: zero");
	for (i = 0; i < 32u; i++) {
		unsigned want = (1u << i) & 0x603fu;

		expect(failures, monitor_faults_pack(0u, 1u << i) == want, "faults: each bit");
	}
}

static void commanded(int *failures)
{
	uint64_t w = telltale_state_pack(0xffffffffu, 0xffffffffu, 0xffffffffu);

	expect(failures, w == 0xffffffffffff803fULL, "commanded: all fields at their maximum");
	expect(failures, (TT_ALL & TT_STATUS_SIGNALS_LOST) == 0u, "commanded: status not in TT_ALL");
	expect(failures, telltale_state_bits(telltale_state_pack(1u, 0u, TT_STATUS_SIGNALS_LOST)) ==
	       0x8000u, "commanded: status bit kept");
}

int main(void)
{
	int failures = 0;

	vehicle(&failures);
	faults(&failures);
	commanded(&failures);
	printf("%s (%d failures)\n", failures ? "words test FAIL" : "words test PASS", failures);
	return failures ? 1 : 0;
}
