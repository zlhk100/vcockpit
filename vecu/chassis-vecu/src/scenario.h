/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
#ifndef SCENARIO_H
#define SCENARIO_H

#include <stdbool.h>
#include <stdint.h>

/* Length of the scenario; it then starts again. */
#define SCENARIO_PERIOD_MS 60000U

/* The five vehicle signals. */
struct vehicle_signals {
	uint16_t speed;		/* 0.01 km/h */
	bool turn_left;		/* lamp lit */
	bool turn_right;	/* lamp lit */
	bool parking_brake;	/* engaged */
	bool fluid_low;
};

/*
 * The signal values t_ms milliseconds after the scenario started. Depends on
 * t_ms only. Any t_ms is valid; the scenario repeats every
 * SCENARIO_PERIOD_MS. Cannot fail.
 */
struct vehicle_signals scenario_eval(uint64_t t_ms);

#endif
