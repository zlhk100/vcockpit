/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
#ifndef FRAMES_H
#define FRAMES_H

#include <stdint.h>

#include "scenario.h"

#define FRAMES_DLC 8U

/* Frames the vECU sends */
#define FRAMES_ID_SPEED 0x100U
#define FRAMES_ID_LAMPS 0x110U
#define FRAMES_ID_BRAKE 0x120U
/* Frames the vECU receives */
#define FRAMES_ID_FAULT 0x140U
#define FRAMES_ID_STEP  0x300U

#define FRAMES_SPEED_MAX 25000U	/* 0.01 km/h */

enum frames_step_cmd {
	FRAMES_STEP_SET = 1,
	FRAMES_STEP_RESUME = 2,
};

enum frames_step_signal {
	FRAMES_SIGNAL_SPEED = 1,
	FRAMES_SIGNAL_TURN_LEFT = 2,
	FRAMES_SIGNAL_TURN_RIGHT = 3,
	FRAMES_SIGNAL_PARKING_BRAKE = 4,
	FRAMES_SIGNAL_FLUID_LOW = 5,
};

/* Result of reading a received step frame: valid, or why it is dropped. */
enum frames_step_result {
	FRAMES_STEP_OK = 0,
	FRAMES_STEP_BAD_DLC,
	FRAMES_STEP_BAD_CMD,
	FRAMES_STEP_BAD_SIGNAL,
	FRAMES_STEP_BAD_VALUE,
	FRAMES_STEP_BAD_UNUSED,
	FRAMES_STEP_RESULT_COUNT,
};

struct frames_step {
	uint8_t cmd;
	uint8_t signal;
	uint16_t value;
	uint8_t seq;
};

struct frames_fault {
	uint16_t mask;
	uint16_t monitor_seq;
	uint8_t relay_seq;
};

/*
 * Each pack function writes all FRAMES_DLC bytes of data; unused bits are 0.
 * Pointers must be valid. They cannot fail.
 */
void frames_pack_speed(const struct vehicle_signals *in, uint8_t data[FRAMES_DLC]);
void frames_pack_lamps(const struct vehicle_signals *in, uint8_t data[FRAMES_DLC]);
void frames_pack_brake(const struct vehicle_signals *in, uint8_t data[FRAMES_DLC]);
void frames_pack_step(const struct frames_step *in, uint8_t data[FRAMES_DLC]);
void frames_pack_fault(const struct frames_fault *in, uint8_t data[FRAMES_DLC]);

/*
 * Each unpack function reads FRAMES_DLC bytes and writes only the members
 * its frame carries; it does not check ranges. Pointers must be valid. They
 * cannot fail.
 */
void frames_unpack_speed(const uint8_t data[FRAMES_DLC], struct vehicle_signals *out);
void frames_unpack_lamps(const uint8_t data[FRAMES_DLC], struct vehicle_signals *out);
void frames_unpack_brake(const uint8_t data[FRAMES_DLC], struct vehicle_signals *out);
void frames_unpack_step(const uint8_t data[FRAMES_DLC], struct frames_step *out);
void frames_unpack_fault(const uint8_t data[FRAMES_DLC], struct frames_fault *out);

/*
 * Checks a received step frame of dlc bytes; data holds at least FRAMES_DLC
 * readable bytes whatever dlc says. On FRAMES_STEP_OK fills *out. On any
 * other result *out is unchanged and the frame is to be dropped.
 */
enum frames_step_result frames_parse_step(const uint8_t data[FRAMES_DLC], uint8_t dlc,
					  struct frames_step *out);

/*
 * Sets the signal a valid FRAMES_STEP_SET command names; no other member of
 * *signals changes. step must have passed frames_parse_step.
 */
void frames_apply_step(const struct frames_step *step, struct vehicle_signals *signals);

#endif
