// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2, macOS only: checks of what the headset sends, before the driver uses it.
 *
 * Self contained and without side effects. psvr2.c calls them in its XRT_OS_OSX blocks.
 * @ingroup drv_psvr2
 */

#pragma once

#include "util/u_time.h"

#include "psvr2_protocol.h"
#include "psvr2_slam_watch.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*
 *
 * SLAM records.
 *
 */

/*!
 * Whether a record's pose can be used at all. The limits are far beyond what a headset sends: a rotation's length is 1, and
 * a tracked position is one in a room. A position that isn't tracked is a guess that slides away without end (it isn't used,
 * but its rotation is), so it only has to be a number that can be squared.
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
	// Written so that not-a-number fails.
	bool ok = length2 > 0.25f && length2 < 4.0f;
	for (int i = 0; i < 3; i++) {
		ok = ok && fabsf(__lef32_to_cpu(slam->pos[i])) < furthest;
	}
	return ok;
}

/*
 *
 * The motion samples' clock (32 bits of microseconds, wraps every 71.6 minutes).
 *
 */

//! Steps up to this are the stream going on, and the headset's and the Mac's clock may differ by this over a pause.
#define PSVR2_IMU_CLOCK_SLACK_US (20 * 1000)
//! This many samples in a row (50 ms) that agree with each other, but not with the clock so far, are the new clock.
#define PSVR2_IMU_CLOCK_NEW_COUNT 100

enum psvr2_imu_clock_result
{
	PSVR2_IMU_CLOCK_OK,
	PSVR2_IMU_CLOCK_WRONG, //!< leave the sample out
	PSVR2_IMU_CLOCK_NEW,   //!< use it: the clock really is another one now
};

struct psvr2_imu_clock_point
{
	uint32_t vts_us;
	timepoint_ns host_ns;
};

struct psvr2_imu_clock_check
{
	bool have;
	struct psvr2_imu_clock_point last; //!< the last sample used
	uint32_t others;                   //!< how many in a row agree on another clock
	struct psvr2_imu_clock_point other;
};

//! Whether @p b follows @p a: a small step on, or as much later as it came later (a pause). Right across the wrap.
static inline bool
psvr2_imu_clock_follows(const struct psvr2_imu_clock_point *a, const struct psvr2_imu_clock_point *b)
{
	const uint32_t step = b->vts_us - a->vts_us;
	if (step <= PSVR2_IMU_CLOCK_SLACK_US) {
		return true;
	}
	if (step >= 0u - (uint32_t)PSVR2_IMU_CLOCK_SLACK_US) {
		return false; // back in time
	}
	const int32_t off = (int32_t)(step - (uint32_t)((b->host_ns - a->host_ns) / U_TIME_1US_IN_NS));
	return off >= -PSVR2_IMU_CLOCK_SLACK_US && off <= PSVR2_IMU_CLOCK_SLACK_US;
}

//! One sample, with the headset's time and about when it was made on the Mac's clock.
static inline enum psvr2_imu_clock_result
psvr2_imu_clock_push(struct psvr2_imu_clock_check *c, uint32_t vts_us, timepoint_ns host_ns)
{
	const struct psvr2_imu_clock_point now = {vts_us, host_ns};
	if (!c->have || psvr2_imu_clock_follows(&c->last, &now)) {
		c->have = true;
		c->last = now;
		c->others = 0;
		return PSVR2_IMU_CLOCK_OK;
	}
	if (vts_us - c->last.vts_us >= 0u - (uint32_t)PSVR2_IMU_CLOCK_SLACK_US) {
		return PSVR2_IMU_CLOCK_WRONG; // a little back: the one before was too far ahead, soon caught up with
	}
	c->others = c->others > 0 && psvr2_imu_clock_follows(&c->other, &now) ? c->others + 1 : 1;
	c->other = now;
	if (c->others < PSVR2_IMU_CLOCK_NEW_COUNT) {
		return PSVR2_IMU_CLOCK_WRONG;
	}
	c->last = now;
	c->others = 0;
	return PSVR2_IMU_CLOCK_NEW;
}

/*!
 * A SLAM record's time on the motion samples' clock @p imu_ns, whose last time stamp was @p imu_us. Both streams carry the
 * same 32-bit clock, but each is counted on by itself, so a wrong time stamp in one put them 71.6 minutes apart for good.
 */
static inline timepoint_ns
psvr2_slam_time_on_imu_clock(uint32_t slam_us, uint32_t imu_us, timepoint_ns imu_ns)
{
	return imu_ns + (timepoint_ns)(int32_t)(slam_us - imu_us) * U_TIME_1US_IN_NS;
}

//! A SLAM record's time this far ahead of the motion samples' is wrong: it comes about 8 ms behind them.
#define PSVR2_SLAM_AHEAD_US (1000 * 1000)
//! Unless this many in a row (a sixth of a second) go on from each other: then the motion samples have stopped.
#define PSVR2_SLAM_AHEAD_COUNT 10

struct psvr2_slam_time_check
{
	uint32_t ahead; //!< how many in a row were ahead
	uint32_t last_us;
};

/*!
 * Whether a SLAM record's time stamp can be used. One far ahead would put the pose filter there, which then leaves out every
 * motion sample until their clock has caught up.
 */
static inline bool
psvr2_slam_time_usable(struct psvr2_slam_time_check *c, uint32_t slam_us, uint32_t imu_us)
{
	if ((int32_t)(slam_us - imu_us) <= PSVR2_SLAM_AHEAD_US) {
		c->ahead = 0;
		return true;
	}
	c->ahead = c->ahead > 0 && slam_us - c->last_us < PSVR2_SLAM_AHEAD_US ? c->ahead + 1 : 1;
	c->last_us = slam_us;
	return c->ahead >= PSVR2_SLAM_AHEAD_COUNT;
}

/*
 *
 * The start-up data stream (VD).
 *
 */

//! Whether a block of @p len bytes with @p entries entries can be read from @p left bytes, and gets the reader further.
static inline bool
psvr2_vd_block_fits(uint32_t len, uint32_t entries, uint32_t left)
{
	return len >= 0x20 && len <= left && entries <= (left - 0x20) / 12u;
}

//! Whether an entry's data lies within the @p left bytes that begin with its block.
static inline bool
psvr2_vd_entry_fits(uint32_t offset, uint32_t size, uint32_t left)
{
	return offset <= left && size <= left - offset;
}

//! What the driver keeps for these checks. All zero at the start.
struct psvr2_checks_macos
{
	struct psvr2_imu_clock_check imu_clock;
	struct psvr2_slam_time_check slam_time;
	uint32_t wrong_samples, wrong_poses; //!< left out so far
	bool status_stopped;                 //!< the status stream has ended and nothing came since (atomic)
};
