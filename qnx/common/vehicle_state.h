/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * Vehicle-state word: the vehicle signals as the vehicle receiver publishes
 * them, in one 64-bit word, to cluster-gauge and to vcockpit-state.
 *
 * POSIX shared memory object VEHICLE_STATE_SHM_NAME, VEHICLE_STATE_SHM_SIZE
 * bytes, created by the receiver and mapped read-only by its readers. It
 * holds one _Atomic uint64_t word at offset 0, stored and loaded in one
 * atomic operation:
 *
 *   bits 63..32  seq       +1 per publish, never 0 once published
 *   bits 31..16  speed     0.01 km/h, 0..25000; 0xFFFF when not valid
 *   bits 15..10  reserved  0
 *   bits  9..5   valid     VS_VALID_*
 *   bits  4..0   values    VS_* (bit 4 reserved, 0)
 *
 * Everything here is a macro or a static inline function.
 */
#ifndef VCOCKPIT_VEHICLE_STATE_H
#define VCOCKPIT_VEHICLE_STATE_H

#include <stdint.h>

#define VEHICLE_STATE_SHM_NAME "/vcockpit-vehicle-state"
#define VEHICLE_STATE_SHM_SIZE 4096u

#define VS_TURN_LEFT      (1u << 0)
#define VS_TURN_RIGHT     (1u << 1)
#define VS_PARKING_BRAKE  (1u << 2)
#define VS_FLUID_LOW      (1u << 3)
#define VS_VALUES_ALL     (VS_TURN_LEFT | VS_TURN_RIGHT | VS_PARKING_BRAKE | VS_FLUID_LOW)

#define VS_VALID_SPEED          (1u << 5)
#define VS_VALID_TURN_LEFT      (1u << 6)
#define VS_VALID_TURN_RIGHT     (1u << 7)
#define VS_VALID_PARKING_BRAKE  (1u << 8)
#define VS_VALID_FLUID_LOW      (1u << 9)
#define VS_VALID_ALL            (VS_VALID_SPEED | VS_VALID_TURN_LEFT | VS_VALID_TURN_RIGHT | \
				 VS_VALID_PARKING_BRAKE | VS_VALID_FLUID_LOW)

#define VS_SPEED_MAX      25000u	/* 250 km/h */
#define VS_SPEED_INVALID  0xffffu

struct vehicle_state_fields {
	uint32_t seq;
	uint32_t speed;		/* 0.01 km/h */
	unsigned flags;		/* VS_VALID_* and VS_* bits */
};

/* The word packed from f. Reserved bits are 0. Without VS_VALID_SPEED, or
 * with a speed above VS_SPEED_MAX, the speed is VS_SPEED_INVALID and
 * VS_VALID_SPEED is clear. Cannot fail. */
static inline uint64_t vehicle_state_pack(struct vehicle_state_fields f)
{
	unsigned flags = f.flags & (VS_VALID_ALL | VS_VALUES_ALL);
	uint32_t speed = f.speed;

	if ((flags & VS_VALID_SPEED) == 0u || speed > VS_SPEED_MAX) {
		flags &= ~VS_VALID_SPEED;
		speed = VS_SPEED_INVALID;
	}
	return ((uint64_t)f.seq << 32) | ((uint64_t)speed << 16) | (uint64_t)flags;
}

/* The seq field of word w. Cannot fail. */
static inline uint32_t vehicle_state_seq(uint64_t w)
{
	return (uint32_t)(w >> 32);
}

/* The speed field of word w, 0.01 km/h or VS_SPEED_INVALID. Cannot fail. */
static inline uint32_t vehicle_state_speed(uint64_t w)
{
	return (uint32_t)((w >> 16) & 0xffffu);
}

/* The low 16 bits of word w: VS_VALID_*, VS_* and the reserved bits.
 * Cannot fail. */
static inline unsigned vehicle_state_flags(uint64_t w)
{
	return (unsigned)(w & 0xffffu);
}

#endif
