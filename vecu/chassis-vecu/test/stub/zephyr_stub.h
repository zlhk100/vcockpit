/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 */
/* Just enough of Zephyr to compile main.c on the host and to fail a send. */
#ifndef ZEPHYR_STUB_H
#define ZEPHYR_STUB_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct device;
typedef void (*can_tx_callback_t)(const struct device *dev, int error, void *user_data);

/* What the next can_send does, and what main.c passed to it. */
struct stub_can {
	int send_result;
	int completion_error;
	unsigned int calls;
	long timeout_ms;
	bool had_callback;
};

struct device {
	struct stub_can *stub;
};

struct can_frame {
	uint32_t id;
	uint8_t dlc;
	uint8_t data[8];
};

struct can_filter {
	uint32_t id;
	uint32_t mask;
};

struct k_msgq {
	int unused;
};

typedef long atomic_t;
typedef long k_timeout_t;

#define ARG_UNUSED(x) (void)(x)
#define CAN_STD_ID_MASK 0x7FFU
#define CAN_MSGQ_DEFINE(name, max) static struct k_msgq name
#define K_NO_WAIT 0L
#define K_MSEC(ms) ((k_timeout_t)(ms))
#define K_TIMEOUT_ABS_MS(ms) ((k_timeout_t)(ms))
#define DT_CHOSEN(name) 0
#define DEVICE_DT_GET(node) NULL

static inline long atomic_inc(atomic_t *target)
{
	return (*target)++;
}

static inline long atomic_get(const atomic_t *target)
{
	return *target;
}

static inline int printk(const char *format, ...) __attribute__((format(printf, 1, 2)));
static inline int printk(const char *format, ...)
{
	va_list args;
	int n;

	va_start(args, format);
	n = vprintf(format, args);
	va_end(args);
	return n;
}

static inline int can_send(const struct device *dev, const struct can_frame *frame,
			   k_timeout_t timeout, can_tx_callback_t callback, void *user_data)
{
	(void)frame;
	dev->stub->calls++;
	dev->stub->timeout_ms = timeout;
	dev->stub->had_callback = callback != NULL;
	if (dev->stub->send_result == 0 && callback != NULL) {
		callback(dev, dev->stub->completion_error, user_data);
	}
	return dev->stub->send_result;
}

static inline bool device_is_ready(const struct device *dev) { return dev != NULL; }
static inline int can_start(const struct device *dev) { (void)dev; return 0; }
static inline void can_remove_rx_filter(const struct device *dev, int id) { (void)dev; (void)id; }
static inline int can_add_rx_filter_msgq(const struct device *dev, struct k_msgq *q,
					 const struct can_filter *filter)
{
	(void)dev; (void)q; (void)filter;
	return 0;
}
static inline uint32_t k_msgq_num_free_get(struct k_msgq *q) { (void)q; return 1U; }
static inline int k_msgq_get(struct k_msgq *q, void *data, k_timeout_t timeout)
{
	(void)q; (void)data; (void)timeout;
	return -1;
}
static inline int64_t k_uptime_get(void) { return 0; }
static inline int k_sleep(k_timeout_t timeout) { (void)timeout; return 0; }
static inline void *k_current_get(void) { return NULL; }
static inline int k_thread_priority_get(void *thread) { (void)thread; return 0; }

#endif
