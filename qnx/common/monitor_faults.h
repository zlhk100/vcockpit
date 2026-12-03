/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 Lei Zhou
 *
 * Monitor fault word: the faults telltale-monitor has latched, in one
 * 64-bit word, for other programs to read.
 *
 * POSIX shared memory object MONITOR_FAULTS_SHM_NAME,
 * MONITOR_FAULTS_SHM_SIZE bytes, created by the monitor and mapped
 * read-only by its readers. It holds one _Atomic uint64_t word at offset 0,
 * stored on every latch and once per second:
 *
 *   bits 63..32  seq       +1 per publish, never 0 once published
 *   bits 31..16  reserved  0
 *   bits 15..0   mask      bits 0..5   the TT_* bit of each faulted telltale:
 *                                      0 turn left, 1 turn right, 2 seat belt,
 *                                      3 high beam, 4 check engine, 5 brake
 *                          bit 13      commanded state invalid
 *                          bit 14      gauge not updating
 *                          other bits  0
 *
 * Everything here is a macro or a static inline function.
 */
#ifndef VCOCKPIT_MONITOR_FAULTS_H
#define VCOCKPIT_MONITOR_FAULTS_H

#include <stdint.h>

#include "telltale_layout.h"

#define MONITOR_FAULTS_SHM_NAME "/vcockpit-monitor-faults"
#define MONITOR_FAULTS_SHM_SIZE 4096u

#define MONITOR_FAULT_COMMANDED_INVALID (1u << 13)
#define MONITOR_FAULT_NOT_UPDATING      (1u << 14)
#define MONITOR_FAULTS_ALL              (TT_ALL | MONITOR_FAULT_COMMANDED_INVALID | \
					 MONITOR_FAULT_NOT_UPDATING)

/* The word packed from seq and mask (only MONITOR_FAULTS_ALL bits are
 * kept). Cannot fail. */
static inline uint64_t monitor_faults_pack(uint32_t seq, unsigned mask)
{
	return ((uint64_t)seq << 32) | (uint64_t)(mask & MONITOR_FAULTS_ALL);
}

/* The seq field of word w. Cannot fail. */
static inline uint32_t monitor_faults_seq(uint64_t w)
{
	return (uint32_t)(w >> 32);
}

/* The mask field of word w, all 16 bits. Cannot fail. */
static inline unsigned monitor_faults_mask(uint64_t w)
{
	return (unsigned)(w & 0xffffu);
}

#endif
