/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * vehicle-receiver: validation of the vehicle-signal datagram, the stale
 * rule, and the fault notice. No platform dependency.
 */
#ifndef VEHICLE_RECEIVER_VEHICLE_RX_H
#define VEHICLE_RECEIVER_VEHICLE_RX_H

#include <stddef.h>
#include <stdint.h>

#include "vehicle_state.h"

#define VRX_LEN        40u		/* bytes in a vehicle-signal datagram */
#define VRX_MAGIC      0x56435631u	/* "VCV1" */
#define VRX_VERSION    1u
#define VRX_SIGNALS    5u		/* speed, turn left, turn right, parking brake, fluid low */
#define VRX_STALE_MS   300

#define VRX_FAULT_LEN     24u		/* bytes in a fault notice */
#define VRX_FAULT_MAGIC   0x56434631u	/* "VCF1" */
#define VRX_FAULT_VERSION 1u
#define VRX_FAULT_RESEND_MS 1000

/* Outcome of one datagram: accepted, or why it was dropped. */
enum vrx_result {
	VRX_OK, VRX_BAD_LENGTH, VRX_BAD_MAGIC, VRX_BAD_VERSION, VRX_BAD_COUNT,
	VRX_BAD_RESERVED, VRX_BAD_FLAGS, VRX_BAD_SPEED, VRX_BAD_SEQ,
	VRX_RESULTS
};

/* One received datagram and the time it was read (monotonic, ms). */
struct vrx_packet {
	const uint8_t *data;
	size_t len;
	int64_t now_ms;
};

/* What is known of the vehicle. Owner: the receive loop. */
struct vrx_state {
	int accepted;		/* 1: a datagram was accepted since the start */
	uint32_t last_seq;	/* of the last accepted datagram */
	int64_t accept_ms;	/* when it was accepted */
	unsigned valid;		/* bit i: signal i is valid */
	unsigned values;	/* VS_* bits of the last accepted datagram */
	uint32_t speed;		/* 0.01 km/h */
};

/* Nothing received yet. Cannot fail. */
void vrx_init(struct vrx_state *s);

/* Check datagram p completely and, if it is accepted, take its values and
 * the validity of each signal from it. Otherwise s is unchanged. */
enum vrx_result vrx_accept(struct vrx_state *s, const struct vrx_packet *p);

/* Make every signal not valid if no datagram was accepted for
 * VRX_STALE_MS. Cannot fail. */
void vrx_tick(struct vrx_state *s, int64_t now_ms);

/* The vehicle-state word of s with sequence number seq. The value bit of a
 * signal that is not valid is 0. Cannot fail. */
uint64_t vrx_word(const struct vrx_state *s, uint32_t seq);

/* The name of result r, for the status line. Cannot fail. */
const char *vrx_result_name(enum vrx_result r);

/* What the fault leg last sent. Owner: the receive loop. */
struct vrx_fault_leg {
	uint32_t seq;		/* of the last notice */
	unsigned mask;		/* mask last sent, 0 at start */
	int64_t sent_ms;	/* when */
};

/* The monitor's fault word as loaded at now_ms. */
struct vrx_fault_reading {
	uint32_t monitor_seq;
	unsigned mask;
	int64_t now_ms;
};

/* Nothing sent yet. Cannot fail. */
void vrx_fault_init(struct vrx_fault_leg *f);

/* If a notice is due for reading r (the mask changed, or it is not 0 and
 * VRX_FAULT_RESEND_MS passed), write it to out, record it as sent and
 * return 1; else return 0. */
int vrx_fault_due(struct vrx_fault_leg *f, const struct vrx_fault_reading *r,
		  uint8_t out[VRX_FAULT_LEN]);

#endif
