/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
#include "frames.h"

#include <stddef.h>
#include <string.h>

static void put_u16(uint8_t *data, uint16_t value)
{
	data[0] = (uint8_t)(value & 0xFFU);
	data[1] = (uint8_t)(value >> 8);
}

static uint16_t get_u16(const uint8_t *data)
{
	return (uint16_t)((uint32_t)data[0] | ((uint32_t)data[1] << 8));
}

static uint8_t pack_bits(bool bit0, bool bit1)
{
	return (uint8_t)((bit0 ? 1U : 0U) | (bit1 ? 2U : 0U));
}

void frames_pack_speed(const struct vehicle_signals *in, uint8_t data[FRAMES_DLC])
{
	(void)memset(data, 0, FRAMES_DLC);
	put_u16(&data[0], in->speed);
}

void frames_pack_lamps(const struct vehicle_signals *in, uint8_t data[FRAMES_DLC])
{
	(void)memset(data, 0, FRAMES_DLC);
	data[0] = pack_bits(in->turn_left, in->turn_right);
}

void frames_pack_brake(const struct vehicle_signals *in, uint8_t data[FRAMES_DLC])
{
	(void)memset(data, 0, FRAMES_DLC);
	data[0] = pack_bits(in->parking_brake, in->fluid_low);
}

void frames_pack_step(const struct frames_step *in, uint8_t data[FRAMES_DLC])
{
	(void)memset(data, 0, FRAMES_DLC);
	data[0] = in->cmd;
	data[1] = in->signal;
	put_u16(&data[2], in->value);
	data[4] = in->seq;
}

void frames_pack_fault(const struct frames_fault *in, uint8_t data[FRAMES_DLC])
{
	(void)memset(data, 0, FRAMES_DLC);
	put_u16(&data[0], in->mask);
	put_u16(&data[2], in->monitor_seq);
	data[4] = in->relay_seq;
}

void frames_unpack_speed(const uint8_t data[FRAMES_DLC], struct vehicle_signals *out)
{
	out->speed = get_u16(&data[0]);
}

void frames_unpack_lamps(const uint8_t data[FRAMES_DLC], struct vehicle_signals *out)
{
	out->turn_left = (data[0] & 1U) != 0U;
	out->turn_right = (data[0] & 2U) != 0U;
}

void frames_unpack_brake(const uint8_t data[FRAMES_DLC], struct vehicle_signals *out)
{
	out->parking_brake = (data[0] & 1U) != 0U;
	out->fluid_low = (data[0] & 2U) != 0U;
}

void frames_unpack_step(const uint8_t data[FRAMES_DLC], struct frames_step *out)
{
	out->cmd = data[0];
	out->signal = data[1];
	out->value = get_u16(&data[2]);
	out->seq = data[4];
}

void frames_unpack_fault(const uint8_t data[FRAMES_DLC], struct frames_fault *out)
{
	out->mask = get_u16(&data[0]);
	out->monitor_seq = get_u16(&data[2]);
	out->relay_seq = data[4];
}

enum frames_step_result frames_parse_step(const uint8_t data[FRAMES_DLC], uint8_t dlc,
					  struct frames_step *out)
{
	struct frames_step step;

	if (dlc != FRAMES_DLC) {
		return FRAMES_STEP_BAD_DLC;
	}
	frames_unpack_step(data, &step);
	if (step.cmd != FRAMES_STEP_SET && step.cmd != FRAMES_STEP_RESUME) {
		return FRAMES_STEP_BAD_CMD;
	}
	if (step.cmd == FRAMES_STEP_SET) {
		const uint16_t max = step.signal == FRAMES_SIGNAL_SPEED ? FRAMES_SPEED_MAX : 1U;

		if (step.signal < FRAMES_SIGNAL_SPEED || step.signal > FRAMES_SIGNAL_FLUID_LOW) {
			return FRAMES_STEP_BAD_SIGNAL;
		}
		if (step.value > max) {
			return FRAMES_STEP_BAD_VALUE;
		}
	} else if (step.signal != 0U || step.value != 0U) {
		/* A resume command uses neither. */
		return FRAMES_STEP_BAD_UNUSED;
	}
	for (size_t i = 5; i < FRAMES_DLC; i++) {
		if (data[i] != 0U) {
			return FRAMES_STEP_BAD_UNUSED;
		}
	}
	*out = step;
	return FRAMES_STEP_OK;
}

void frames_apply_step(const struct frames_step *step, struct vehicle_signals *signals)
{
	const bool on = step->value != 0U;

	switch (step->signal) {
	case FRAMES_SIGNAL_SPEED:
		signals->speed = step->value;
		break;
	case FRAMES_SIGNAL_TURN_LEFT:
		signals->turn_left = on;
		break;
	case FRAMES_SIGNAL_TURN_RIGHT:
		signals->turn_right = on;
		break;
	case FRAMES_SIGNAL_PARKING_BRAKE:
		signals->parking_brake = on;
		break;
	case FRAMES_SIGNAL_FLUID_LOW:
		signals->fluid_low = on;
		break;
	default:
		/* Not reached: frames_parse_step accepts no other signal. */
		break;
	}
}
