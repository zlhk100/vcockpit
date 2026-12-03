/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * cluster-gauge: from the vehicle-state word to what the gauge shows. A
 * pure function; no platform dependency.
 */
#ifndef CLUSTER_GAUGE_VEHICLE_MAP_H
#define CLUSTER_GAUGE_VEHICLE_MAP_H

#include <stdint.h>

#include "drive_cycle.h"

#define VEHICLE_LOST_MS 500.0	/* seq unchanged this long: signals lost */

/* The vehicle-state word as read for one frame. */
struct vehicle_reading {
	uint64_t word;
	unsigned present;	/* 0: there is no word */
	double age_ms;		/* time since the word's seq last changed */
	double t_s;		/* time since the gauge started (>= 0) */
};

/* The state to show for reading in. A signal that is not valid shows its
 * safe state: speed 0 with no digits, turn telltales off, brake telltale
 * on. signals_lost is set, and every signal is not valid, if the word is
 * dead (below) or none of its signals is valid. Cannot fail. */
void vehicle_map(const struct vehicle_reading *in, struct gauge_state *s);

/* 1 if nobody publishes the word: it is missing, has seq 0 or has not
 * changed for VEHICLE_LOST_MS. A word that is published with no valid
 * signal is not dead. Cannot fail. */
int vehicle_word_dead(const struct vehicle_reading *in);

#endif
