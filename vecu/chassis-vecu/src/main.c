/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
/*
 * Virtual chassis ECU. Plays the scenario, or holds values stepped from the
 * host, and sends them as CAN frames. Logs fault notices from the cockpit.
 *
 * One thread, one 10 ms tick: read at most RX_PER_TICK received frames, then
 * send the frames that are due. All state is in struct vecu, automatic in
 * main. Two parties besides main touch memory: the CAN driver puts received
 * frames into rx_queue, and the transmit callback adds to one atomic counter.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/can.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>

#include "frames.h"
#include "scenario.h"

#define TICK_MS 10
#define PERIOD_MS 100
#define SEND_TIMEOUT_MS 5
#define RX_PER_TICK 4
#define RX_QUEUE_FRAMES 16
#define ERROR_REPORT_MS 1000
#define STATUS_MS 10000
#define NOTICE_REPEAT_MS 10000

CAN_MSGQ_DEFINE(rx_queue, RX_QUEUE_FRAMES);

enum tx_frame {
	TX_SPEED,
	TX_LAMPS,
	TX_BRAKE,
	TX_COUNT,
};

/* Counts since boot. */
struct counters {
	uint32_t sent[TX_COUNT];
	uint32_t send_failed;	/* refused or timed out by can_send */
	uint32_t overruns;
	uint32_t steps_applied;
	uint32_t steps_dropped[FRAMES_STEP_RESULT_COUNT];
	uint32_t notices;
	uint32_t notices_bad_dlc;
	uint32_t rx_queue_full;
};

struct vecu {
	const struct device *can;
	bool step_mode;
	int64_t scenario_start;
	struct vehicle_signals signals;
	uint8_t last_sent[TX_COUNT][FRAMES_DLC];
	bool ever_sent[TX_COUNT];
	int64_t next_periodic;
	struct frames_fault notice;
	int64_t notice_logged;
	struct counters count;
	atomic_t tx_errors;	/* written by tx_done only, read by main */
	uint32_t errors_reported;
	int64_t next_error_report;
	int64_t next_status;
};

static const char *signal_name(uint8_t signal)
{
	switch (signal) {
	case FRAMES_SIGNAL_SPEED:
		return "speed";
	case FRAMES_SIGNAL_TURN_LEFT:
		return "turn_left";
	case FRAMES_SIGNAL_TURN_RIGHT:
		return "turn_right";
	case FRAMES_SIGNAL_PARKING_BRAKE:
		return "parking_brake";
	case FRAMES_SIGNAL_FLUID_LOW:
		return "fluid_low";
	default:
		return "unknown";
	}
}

/* Runs in the CAN interrupt. Without a callback can_send waits with no limit. */
static void tx_done(const struct device *dev, int error, void *user_data)
{
	atomic_t *tx_errors = user_data;

	ARG_UNUSED(dev);
	if (error != 0) {
		(void)atomic_inc(tx_errors);	/* the old value is not needed */
	}
}

static uint32_t send_failures(const struct vecu *v)
{
	return v->count.send_failed + (uint32_t)atomic_get(&v->tx_errors);
}

static uint32_t drops_total(const struct vecu *v)
{
	uint32_t total = v->count.notices_bad_dlc;

	for (size_t i = 0; i < FRAMES_STEP_RESULT_COUNT; i++) {
		total += v->count.steps_dropped[i];
	}
	return total;
}

static void log_mode(const struct vecu *v)
{
	printk("vecu: mode %s t=%lld\n", v->step_mode ? "step" : "scenario",
	       (long long)k_uptime_get());
}

static void log_notice(struct vecu *v, int64_t now)
{
	v->notice_logged = now;
	printk("vecu: cockpit fault notice mask=0x%04x monitor_seq=%u t=%lld\n",
	       (unsigned int)v->notice.mask, (unsigned int)v->notice.monitor_seq,
	       (long long)k_uptime_get());
}

static void handle_step(struct vecu *v, const struct can_frame *frame, int64_t now)
{
	struct frames_step step;
	const enum frames_step_result result = frames_parse_step(frame->data, frame->dlc, &step);

	if (result != FRAMES_STEP_OK) {
		v->count.steps_dropped[result]++;
		return;
	}
	v->count.steps_applied++;
	if (step.cmd == FRAMES_STEP_RESUME) {
		v->step_mode = false;
		v->scenario_start = now;
		log_mode(v);
		return;
	}
	if (!v->step_mode) {
		v->signals = scenario_eval((uint64_t)(now - v->scenario_start));
		v->step_mode = true;
		log_mode(v);
	}
	frames_apply_step(&step, &v->signals);
	printk("vecu: step seq=%u %s=%u t=%lld\n", (unsigned int)step.seq,
	       signal_name(step.signal), (unsigned int)step.value, (long long)k_uptime_get());
}

static void handle_notice(struct vecu *v, const struct can_frame *frame, int64_t now)
{
	const uint16_t last_mask = v->notice.mask;

	if (frame->dlc != FRAMES_DLC) {
		v->count.notices_bad_dlc++;
		return;
	}
	v->count.notices++;
	frames_unpack_fault(frame->data, &v->notice);
	if (v->notice.mask != last_mask) {
		log_notice(v, now);
	}
}

static void receive(struct vecu *v, int64_t now)
{
	struct can_frame frame;

	if (k_msgq_num_free_get(&rx_queue) == 0U) {
		v->count.rx_queue_full++;
	}
	for (int i = 0; i < RX_PER_TICK; i++) {
		if (k_msgq_get(&rx_queue, &frame, K_NO_WAIT) != 0) {
			break;	/* empty */
		}
		if (frame.id == FRAMES_ID_STEP) {
			handle_step(v, &frame, now);
		} else if (frame.id == FRAMES_ID_FAULT) {
			handle_notice(v, &frame, now);
		}
	}
	if (v->notice.mask != 0U && now - v->notice_logged >= NOTICE_REPEAT_MS) {
		log_notice(v, now);
	}
}

static void send_frame(struct vecu *v, enum tx_frame which, const uint8_t data[FRAMES_DLC])
{
	static const uint32_t ids[TX_COUNT] = {
		[TX_SPEED] = FRAMES_ID_SPEED,
		[TX_LAMPS] = FRAMES_ID_LAMPS,
		[TX_BRAKE] = FRAMES_ID_BRAKE,
	};
	struct can_frame frame = { .id = ids[which], .dlc = FRAMES_DLC };

	(void)memcpy(frame.data, data, FRAMES_DLC);
	if (can_send(v->can, &frame, K_MSEC(SEND_TIMEOUT_MS), tx_done, &v->tx_errors) != 0) {
		v->count.send_failed++;
		return;
	}
	v->count.sent[which]++;
	(void)memcpy(v->last_sent[which], data, FRAMES_DLC);
	v->ever_sent[which] = true;
}

static void send_due(struct vecu *v, int64_t deadline)
{
	const bool periodic = deadline >= v->next_periodic;
	uint8_t data[FRAMES_DLC];

	if (periodic) {
		v->next_periodic += PERIOD_MS * ((deadline - v->next_periodic) / PERIOD_MS + 1);
		frames_pack_speed(&v->signals, data);
		send_frame(v, TX_SPEED, data);
	}
	frames_pack_lamps(&v->signals, data);
	if (periodic || !v->ever_sent[TX_LAMPS] ||
	    memcmp(data, v->last_sent[TX_LAMPS], FRAMES_DLC) != 0) {
		send_frame(v, TX_LAMPS, data);
	}
	frames_pack_brake(&v->signals, data);
	if (periodic || !v->ever_sent[TX_BRAKE] ||
	    memcmp(data, v->last_sent[TX_BRAKE], FRAMES_DLC) != 0) {
		send_frame(v, TX_BRAKE, data);
	}
}

static void report(struct vecu *v, int64_t now)
{
	const struct counters *c = &v->count;
	const uint32_t errors = send_failures(v) + c->overruns + drops_total(v) +
				c->rx_queue_full;

	if (errors != v->errors_reported && now >= v->next_error_report) {
		v->errors_reported = errors;
		v->next_error_report = now + ERROR_REPORT_MS;
		printk("vecu: errors send_failed=%u overruns=%u dropped=%u rx_queue_full=%u "
		       "t=%lld\n", send_failures(v), c->overruns, drops_total(v),
		       c->rx_queue_full, (long long)k_uptime_get());
	}
	if (now >= v->next_status) {
		v->next_status = now + STATUS_MS;
		printk("vecu: status sent 0x100=%u 0x110=%u 0x120=%u send_failed=%u overruns=%u "
		       "steps_applied=%u dropped dlc=%u cmd=%u signal=%u value=%u unused=%u "
		       "notices=%u notices_bad_dlc=%u rx_queue_full=%u t=%lld\n",
		       c->sent[TX_SPEED], c->sent[TX_LAMPS], c->sent[TX_BRAKE],
		       send_failures(v), c->overruns, c->steps_applied,
		       c->steps_dropped[FRAMES_STEP_BAD_DLC],
		       c->steps_dropped[FRAMES_STEP_BAD_CMD],
		       c->steps_dropped[FRAMES_STEP_BAD_SIGNAL],
		       c->steps_dropped[FRAMES_STEP_BAD_VALUE],
		       c->steps_dropped[FRAMES_STEP_BAD_UNUSED],
		       c->notices, c->notices_bad_dlc, c->rx_queue_full,
		       (long long)k_uptime_get());
	}
}

/* Adds the two receive filters and starts the controller; 0, or a negative error. */
static int can_setup(const struct device *can)
{
	const struct can_filter step = { .id = FRAMES_ID_STEP, .mask = CAN_STD_ID_MASK };
	const struct can_filter fault = { .id = FRAMES_ID_FAULT, .mask = CAN_STD_ID_MASK };
	int step_filter;
	int fault_filter;
	int err;

	if (!device_is_ready(can)) {
		printk("vecu: device_is_ready failed\n");
		return -ENODEV;
	}
	step_filter = can_add_rx_filter_msgq(can, &rx_queue, &step);
	if (step_filter < 0) {
		printk("vecu: can_add_rx_filter_msgq(0x300) failed: %d\n", step_filter);
		return step_filter;
	}
	fault_filter = can_add_rx_filter_msgq(can, &rx_queue, &fault);
	if (fault_filter < 0) {
		printk("vecu: can_add_rx_filter_msgq(0x140) failed: %d\n", fault_filter);
		can_remove_rx_filter(can, step_filter);
		return fault_filter;
	}
	err = can_start(can);
	if (err != 0) {
		printk("vecu: can_start failed: %d\n", err);
		can_remove_rx_filter(can, fault_filter);
		can_remove_rx_filter(can, step_filter);
	}
	return err;
}

int main(void)
{
	struct vecu v = { .can = DEVICE_DT_GET(DT_CHOSEN(zephyr_canbus)) };
	int64_t deadline;

	if (can_setup(v.can) != 0) {
		return 1;
	}
	printk("vecu: start thread priority=%d tick_ms=%d\n",
	       k_thread_priority_get(k_current_get()), TICK_MS);

	deadline = k_uptime_get();
	v.scenario_start = deadline;
	v.next_periodic = deadline;
	v.next_status = deadline + STATUS_MS;
	log_mode(&v);

	for (;;) {
		int64_t late;

		receive(&v, deadline);
		if (!v.step_mode) {
			v.signals = scenario_eval((uint64_t)(deadline - v.scenario_start));
		}
		send_due(&v, deadline);
		report(&v, deadline);

		deadline += TICK_MS;
		/* Absolute deadline: returns at once if it has passed. */
		(void)k_sleep(K_TIMEOUT_ABS_MS(deadline));
		late = k_uptime_get() - deadline;
		if (late > TICK_MS) {
			/* Count it, and skip the missed ticks instead of sending a burst. */
			v.count.overruns++;
			deadline += (late / TICK_MS) * TICK_MS;
		}
	}
}
