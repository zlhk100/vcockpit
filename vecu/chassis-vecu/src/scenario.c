/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
#include "scenario.h"

#include <stddef.h>

/* Turn lamp blink rate: 3 cycles in 2 s, that is 1.5 Hz. */
#define BLINK_CYCLES 3U
#define BLINK_SPAN_MS 2000U

struct segment {
	uint32_t start_ms;
	uint32_t end_ms;
	uint32_t speed_start;	/* 0.01 km/h */
	uint32_t speed_end;	/* 0.01 km/h */
	bool blink_left;
	bool blink_right;
	bool parking_brake;
	bool fluid_low;
};

/* A segment holds from start_ms up to, not including, end_ms. */
static const struct segment segments[] = {
	{     0U,  5000U,     0U,     0U, false, false, true,  false },
	{  5000U, 15000U,     0U, 10000U, false, false, false, false },
	{ 15000U, 25000U, 10000U, 10000U, false, false, false, false },
	{ 25000U, 32000U, 10000U,  6000U, true,  false, false, false },
	{ 32000U, 38000U,  6000U,  2000U, false, false, false, false },
	{ 38000U, 45000U,  2000U,  4000U, false, true,  false, false },
	{ 45000U, 52000U,  4000U,  8000U, false, false, false, false },
	{ 52000U, 57000U,  8000U,  8000U, false, false, false, true  },
	{ 57000U, 60000U,  8000U,     0U, false, false, false, false },
};

#define SEGMENT_COUNT (sizeof(segments) / sizeof(segments[0]))

struct vehicle_signals scenario_eval(uint64_t t_ms)
{
	const uint32_t t = (uint32_t)(t_ms % SCENARIO_PERIOD_MS);
	struct vehicle_signals out = { 0 };

	for (size_t i = 0; i < SEGMENT_COUNT; i++) {
		const struct segment *s = &segments[i];

		if (t < s->start_ms || t >= s->end_ms) {
			continue;
		}
		const uint32_t dt = t - s->start_ms;
		const uint32_t len = s->end_ms - s->start_ms;
		const bool lit = (dt * BLINK_CYCLES) % BLINK_SPAN_MS < BLINK_SPAN_MS / 2U;

		/* Weighted sum of two unsigned values, so the division rounds down. */
		out.speed = (uint16_t)((s->speed_start * (len - dt) + s->speed_end * dt) / len);
		out.turn_left = s->blink_left && lit;
		out.turn_right = s->blink_right && lit;
		out.parking_brake = s->parking_brake;
		out.fluid_low = s->fluid_low;
		break;
	}
	return out;
}
