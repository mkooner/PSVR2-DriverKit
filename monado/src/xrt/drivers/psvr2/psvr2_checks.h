// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: checks of what the headset sends, before the driver uses it (no USB, no device: testable).
 *
 * The motion samples, the head positions and the gaze carry one 32-bit clock in microseconds, which starts again every 71.6
 * minutes. Counted on from sample to sample, one wrong time stamp put it 71.6 minutes ahead for good. So: the motion samples'
 * clock is the only one that's counted, the others are placed on it, and a sample that can't be right is left out.
 *
 * All on the USB thread.
 * @ingroup drv_psvr2
 */

#pragma once

#include "xrt/xrt_byte_order.h"
#include "util/u_time.h"

#include "psvr2_protocol.h"
#include "psvr2_slam_watch.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

/*
 *
 * The motion samples' clock.
 *
 */

//! How far ahead of the PC's clock a sample may seem: nothing comes before it was made, but when that was is an estimate.
#define PSVR2_CLOCK_AHEAD_NS (100 * (int64_t)U_TIME_1MS_IN_NS)
//! This many samples in a row (50 ms) that go on from each other, but not from the ones before: the headset's clock is another one now.
#define PSVR2_CLOCK_NEW_COUNT 100

struct psvr2_clock_point
{
	uint32_t us;     //!< the headset's time stamp
	int64_t host_ns; //!< about when it was made, on the PC's clock
	int64_t late_ns; //!< how much later it came than the promptest ones
};

struct psvr2_imu_clock
{
	bool have;
	struct psvr2_clock_point last;  //!< the last one used
	struct psvr2_clock_point other; //!< the last one left out
	uint32_t others;                //!< that many in a row go on from each other
	uint32_t left_out, new_clocks;  //!< so far
};

/*!
 * Whether a sample can come after @p a. It has to be later, but not later than the PC's clock allows. Coming late is always
 * fine, and so is what's missing in between: when the PC was busy for a moment, or the stream paused.
 */
static inline bool
psvr2_clock_follows(const struct psvr2_clock_point *a, uint32_t us, int64_t host_ns, struct psvr2_clock_point *out)
{
	const int64_t step_ns = (int64_t)(int32_t)(us - a->us) * U_TIME_1US_IN_NS; // two samples share a millisecond: 0 is fine
	const int64_t host_step_ns = host_ns > a->host_ns ? host_ns - a->host_ns : 0;
	const int64_t apart_ns = host_step_ns / 1000; // the two clocks don't run equally fast (0.12 ms a second), with room to spare
	const int64_t late_ns = a->late_ns + (host_ns - a->host_ns) - step_ns;
	if (step_ns < 0 || late_ns < -PSVR2_CLOCK_AHEAD_NS - apart_ns) {
		return false;
	}
	out->us = us;
	out->host_ns = host_ns;
	out->late_ns = late_ns > apart_ns ? late_ns - apart_ns : 0;
	return true;
}

/*!
 * One motion sample. False: leave it out. Else @p out_step_ns is how much later it is than the last one used. When the headset's
 * clock has become another one that's what went by on the PC's, so the driver's own clock goes on without a jump.
 */
static inline bool
psvr2_imu_clock_push(struct psvr2_imu_clock *c, uint32_t us, int64_t host_ns, int64_t *out_step_ns)
{
	struct psvr2_clock_point now = {us, host_ns, 0};
	if (!c->have) {
		c->have = true;
		c->last = now;
		*out_step_ns = (int64_t)us * U_TIME_1US_IN_NS;
		return true;
	}
	if (psvr2_clock_follows(&c->last, us, host_ns, &now)) {
		*out_step_ns = (int64_t)(us - c->last.us) * U_TIME_1US_IN_NS;
		c->last = now;
		c->others = 0;
		return true;
	}
	c->others = c->others > 0 && psvr2_clock_follows(&c->other, us, host_ns, &now) ? c->others + 1 : 1;
	c->other = now;
	if (c->others < PSVR2_CLOCK_NEW_COUNT) {
		c->left_out++;
		return false;
	}
	*out_step_ns = host_ns > c->last.host_ns ? host_ns - c->last.host_ns : 0;
	c->last = now;
	c->others = 0;
	c->new_clocks++;
	return true;
}

/*
 *
 * The other streams on that clock.
 *
 */

//! A record this much older than now is a leftover (2026-12-26: at a start the headset sent six from 17 minutes before).
#define PSVR2_STREAM_OLD_NS ((int64_t)U_TIME_1S_IN_NS)
//! A stream that's off for this long isn't a wrong record: it's used as it is rather than lost.
#define PSVR2_STREAM_OFF_NS (500 * (int64_t)U_TIME_1MS_IN_NS)

struct psvr2_stream_check
{
	uint32_t off; //!< that many in a row, going on from each other
	uint32_t last_us;
	int64_t last_ns, since_ns; //!< the PC's clock
	uint32_t left_out;         //!< so far
};

/*!
 * Whether a record with the time stamp @p us that's here at @p host_ns can be from now, as the motion samples have it. That
 * goes on without them too, if they stop. @p out_step_ns: how much later it is than the last motion sample (before it: below 0).
 */
static inline bool
psvr2_stream_time_usable(struct psvr2_stream_check *c,
                         const struct psvr2_imu_clock *imu,
                         uint32_t us,
                         int64_t host_ns,
                         int64_t *out_step_ns)
{
	const int64_t since_imu_ns = host_ns - imu->last.host_ns + imu->last.late_ns;
	const int64_t since_imu_us = since_imu_ns / U_TIME_1US_IN_NS;
	const int32_t old_us = (int32_t)(imu->last.us + (uint32_t)since_imu_us - us); // against now, so that it holds after hours too
	const int64_t old_ns = (int64_t)old_us * U_TIME_1US_IN_NS;
	*out_step_ns = (since_imu_us - old_us) * U_TIME_1US_IN_NS;
	const int64_t apart_ns = since_imu_ns > 0 ? since_imu_ns / 1000 : 0;
	if (old_ns <= PSVR2_STREAM_OLD_NS + apart_ns && old_ns >= -PSVR2_CLOCK_AHEAD_NS - apart_ns) {
		c->off = 0;
		return true;
	}
	const int64_t step_ns = (int64_t)(int32_t)(us - c->last_us) * U_TIME_1US_IN_NS;
	const bool goes_on = c->off > 0 && step_ns >= 0 && step_ns <= host_ns - c->last_ns + PSVR2_CLOCK_AHEAD_NS;
	if (!goes_on) {
		c->off = 0;
		c->since_ns = host_ns;
	}
	c->off++;
	c->last_us = us;
	c->last_ns = host_ns;
	if (host_ns - c->since_ns >= PSVR2_STREAM_OFF_NS) {
		return true;
	}
	c->left_out++;
	return false;
}

//! The time of a stamp @p us in the driver's count, in which the motion samples' last stamp @p imu_us is @p imu_ns.
static inline int64_t
psvr2_time_on_imu_clock(uint32_t us, uint32_t imu_us, int64_t imu_ns)
{
	return imu_ns + (int64_t)(int32_t)(us - imu_us) * U_TIME_1US_IN_NS;
}

/*
 *
 * Head positions.
 *
 */

/*!
 * Whether a record's pose is one: not-a-number once in the pose filter stayed there for good. The limits are far beyond what the
 * headset sends: a rotation has the length 1, a tracked position is in a room. One that isn't tracked slides away without end
 * and isn't used, only its rotation is.
 */
static inline bool
psvr2_slam_pose_usable(const struct slam_usb_record *slam)
{
	struct psvr2_slam_state state;
	psvr2_slam_state_read((const uint8_t *)slam, &state);
	const float furthest = psvr2_slam_tracked(&state) ? 1e5f : 1e9f;

	float length2 = 0.0f;
	for (int i = 0; i < 4; i++) {
		const float q = __lef32_to_cpu(slam->orient[i]);
		length2 += q * q;
	}
	bool ok = length2 > 0.25f && length2 < 4.0f; // not-a-number fails all of these
	for (int i = 0; i < 3; i++) {
		ok = ok && fabsf(__lef32_to_cpu(slam->pos[i])) < furthest;
	}
	return ok;
}

/*
 *
 * The blocks with the calibration and the like (VD).
 *
 */

#define PSVR2_VD_HEADER_SIZE 0x20u
#define PSVR2_VD_ENTRY_SIZE 12u

//! Whether a block of @p len bytes with @p entries entries is within the @p left bytes, and gets the reader on: with 0 it read on forever.
static inline bool
psvr2_vd_block_fits(uint32_t len, uint32_t entries, uint32_t left)
{
	return len >= PSVR2_VD_HEADER_SIZE && len <= left && entries <= (left - PSVR2_VD_HEADER_SIZE) / PSVR2_VD_ENTRY_SIZE;
}

//! Whether an entry's data is within the @p left bytes that begin with its block.
static inline bool
psvr2_vd_entry_fits(uint32_t offset, uint32_t size, uint32_t left)
{
	return offset <= left && size <= left - offset;
}

//! What the driver keeps for these. All zero at the start.
struct psvr2_checks
{
	struct psvr2_imu_clock imu;
	struct psvr2_stream_check slam, gaze;
	uint32_t wrong_poses, old_poses; //!< left out so far
	bool status_ended, slam_ended;   //!< that USB stream has ended and nothing came since (atomic)
};
