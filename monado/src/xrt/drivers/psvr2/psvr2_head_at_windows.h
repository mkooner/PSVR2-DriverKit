// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows only: where the head was when a camera picture was taken, before the headset has said so.
 *
 * The headset's position (SLAM) arrives about 24 ms after the moment it describes, a picture's LEDs after about 8 ms, so
 * the controllers' tracker always asks for a head pose that isn't there yet. It got the newest one, 26-28 ms old: with the
 * head moving, the controllers were placed up to 3 cm off and went along with it (recording of 2026-12-24 16:08: 1.9 deg
 * and 4.9 mm at p90). Here the newest pose is carried on to the picture's time with the 2 kHz gyro, which is there, and the
 * position with the speed between the last two poses (same recording: 0.06 deg and 1 mm).
 *
 * @ingroup drv_psvr2
 */

#pragma once

#ifndef _WIN32
#error "Windows only"
#endif

#include "math/m_api.h"
#include "math/m_filter_fifo.h"
#include "math/m_vec3.h"
#include "util/u_time.h"

#include <stdbool.h>
#include <stdint.h>

//! Without a new pose for longer than this the newest one stays as it is.
#define PSVR2_HEAD_AT_MAX_NS (100 * (int64_t)U_TIME_1MS_IN_NS)
//! Two poses further apart than this don't give a speed.
#define PSVR2_HEAD_AT_MAX_STEP_NS (50 * (int64_t)U_TIME_1MS_IN_NS)
//! A faster "movement" than this (m/s) is the headset's position jumping, not the head.
#define PSVR2_HEAD_AT_MAX_SPEED 3.0f

//! The headset's last two poses (head frame), on the headset's clock.
struct psvr2_head_at
{
	struct xrt_pose pose[2]; //!< 0: the newest
	int64_t ts[2];
	uint32_t count;
};

static inline void
psvr2_head_at_push(struct psvr2_head_at *h, int64_t ts, const struct xrt_pose *pose)
{
	h->pose[1] = h->pose[0];
	h->ts[1] = h->ts[0];
	h->pose[0] = *pose;
	h->ts[0] = ts;
	if (h->count < 2) {
		h->count++;
	}
}

/*!
 * The head pose at @p ts, newer than the headset's newest one. False if it isn't newer or too much so: the caller's own
 * lookup is right then. @p gyro: the headset's gyro (rad/s, head axes), same clock.
 */
static inline bool
psvr2_head_at_get(const struct psvr2_head_at *h, struct m_ff_vec3_f32 *gyro, int64_t ts, struct xrt_pose *out)
{
	if (h->count == 0 || ts <= h->ts[0] || ts - h->ts[0] > PSVR2_HEAD_AT_MAX_NS) {
		return false;
	}
	struct xrt_pose p = h->pose[0];

	// The oldest gyro sample after the newest pose, then forward. Each sample covers the time up to its own.
	struct xrt_vec3 w = XRT_VEC3_ZERO;
	uint64_t w_ts = 0;
	size_t i = 0;
	while (m_ff_vec3_f32_get(gyro, i, &w, &w_ts) && (int64_t)w_ts > h->ts[0]) {
		i++;
	}
	int64_t at = h->ts[0];
	while (at < ts) {
		if (i > 0) {
			i--;
			m_ff_vec3_f32_get(gyro, i, &w, &w_ts);
		}
		// Past the last sample: its rate goes on. (With no gyro at all, w is zero.)
		const int64_t until = (i > 0 || (int64_t)w_ts > at) && (int64_t)w_ts < ts ? (int64_t)w_ts : ts;
		if (until <= at) {
			continue; // two samples with one time
		}
		const struct xrt_vec3 turn = m_vec3_mul_scalar(w, (float)time_ns_to_s(until - at));
		struct xrt_quat d;
		math_quat_exp_so3(&turn, &d);
		math_quat_rotate(&p.orientation, &d, &p.orientation);
		at = until;
	}
	math_quat_normalize(&p.orientation);

	const int64_t step = h->ts[0] - h->ts[1];
	if (h->count == 2 && step > 0 && step <= PSVR2_HEAD_AT_MAX_STEP_NS) {
		const struct xrt_vec3 speed = m_vec3_mul_scalar(m_vec3_sub(h->pose[0].position, h->pose[1].position),
		                                                1.0f / (float)time_ns_to_s(step));
		if (m_vec3_len(speed) <= PSVR2_HEAD_AT_MAX_SPEED) {
			p.position = m_vec3_add(p.position, m_vec3_mul_scalar(speed, (float)time_ns_to_s(ts - h->ts[0])));
		}
	}
	*out = p;
	return true;
}
