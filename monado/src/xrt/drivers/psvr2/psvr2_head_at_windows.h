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
 * position with the head's speed (same recording: 0.06 deg and 1 mm).
 *
 * The speed is that of the last step, if the last few steps bear it out. Now and then the headset corrects its position by
 * some mm within one step, also with the head lying still: taken for a speed, that put the controllers up to 16 mm further
 * off than the newest pose as it is (recording of 2026-12-24 16:28: 17 pictures more than 2 mm further off, 8 more than 5 mm;
 * now 8 and 1. A headset lying still, 16:50: 216 and 76, now 18 and 0). What is left: corrections spread over several steps.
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
#include <string.h>

//! Without a new pose for longer than this the newest one stays as it is.
#define PSVR2_HEAD_AT_MAX_NS (100 * (int64_t)U_TIME_1MS_IN_NS)
//! Two poses further apart than this don't give a speed.
#define PSVR2_HEAD_AT_MAX_STEP_NS (50 * (int64_t)U_TIME_1MS_IN_NS)
//! A faster "movement" than this (m/s) is the headset's position jumping, not the head.
#define PSVR2_HEAD_AT_MAX_SPEED 3.0f
//! The last step is compared with the middle one of this many.
#define PSVR2_HEAD_AT_STEPS 5
/*!
 * It may differ by this much (m/s) and this part of the speed. The middle step is two steps old: 0.08 m/s is what a head
 * gains since then at 2.4 m/s^2.
 */
#define PSVR2_HEAD_AT_AGREE 0.08f
#define PSVR2_HEAD_AT_AGREE_PART 0.2f

//! The headset's newest pose (head frame), on the headset's clock, and the speeds of the steps up to it.
struct psvr2_head_at
{
	struct xrt_pose pose;
	int64_t ts;
	bool have;
	struct xrt_vec3 speed[PSVR2_HEAD_AT_STEPS]; //!< 0: the newest; none from before a jump or a gap
	uint32_t speeds;
};

static inline void
psvr2_head_at_push(struct psvr2_head_at *h, int64_t ts, const struct xrt_pose *pose)
{
	const int64_t step = ts - h->ts;
	struct xrt_vec3 speed = XRT_VEC3_ZERO;
	bool moved = h->have && step > 0 && step <= PSVR2_HEAD_AT_MAX_STEP_NS;
	if (moved) {
		speed = m_vec3_mul_scalar(m_vec3_sub(pose->position, h->pose.position), 1.0f / (float)time_ns_to_s(step));
		moved = m_vec3_len(speed) <= PSVR2_HEAD_AT_MAX_SPEED;
	}
	if (moved) {
		memmove(&h->speed[1], &h->speed[0], sizeof(h->speed[0]) * (PSVR2_HEAD_AT_STEPS - 1));
		h->speed[0] = speed;
		if (h->speeds < PSVR2_HEAD_AT_STEPS) {
			h->speeds++;
		}
	} else {
		h->speeds = 0;
	}
	h->pose = *pose;
	h->ts = ts;
	h->have = true;
}

//! The middle one of @p n numbers (the mean of the middle two if there are two), which are sorted.
static inline float
psvr2_head_at_middle(float *v, uint32_t n)
{
	for (uint32_t i = 1; i < n; i++) {
		for (uint32_t k = i; k > 0 && v[k] < v[k - 1]; k--) {
			const float t = v[k];
			v[k] = v[k - 1];
			v[k - 1] = t;
		}
	}
	return (v[(n - 1) / 2] + v[n / 2]) * 0.5f;
}

//! The head's speed: the last step's, or the middle one of the last few if the last one doesn't fit them.
static inline struct xrt_vec3
psvr2_head_at_speed(const struct psvr2_head_at *h)
{
	struct xrt_vec3 middle = XRT_VEC3_ZERO;
	if (h->speeds == 0) {
		return middle;
	}
	float x[PSVR2_HEAD_AT_STEPS], y[PSVR2_HEAD_AT_STEPS], z[PSVR2_HEAD_AT_STEPS];
	for (uint32_t i = 0; i < h->speeds; i++) {
		x[i] = h->speed[i].x;
		y[i] = h->speed[i].y;
		z[i] = h->speed[i].z;
	}
	middle.x = psvr2_head_at_middle(x, h->speeds);
	middle.y = psvr2_head_at_middle(y, h->speeds);
	middle.z = psvr2_head_at_middle(z, h->speeds);
	const float agree = PSVR2_HEAD_AT_AGREE + PSVR2_HEAD_AT_AGREE_PART * m_vec3_len(middle);
	return m_vec3_len(m_vec3_sub(h->speed[0], middle)) <= agree ? h->speed[0] : middle;
}

/*!
 * The head pose at @p ts, newer than the headset's newest one. False if it isn't newer or too much so: the caller's own
 * lookup is right then. @p gyro: the headset's gyro (rad/s, head axes), same clock.
 */
static inline bool
psvr2_head_at_get(const struct psvr2_head_at *h, struct m_ff_vec3_f32 *gyro, int64_t ts, struct xrt_pose *out)
{
	if (!h->have || ts <= h->ts || ts - h->ts > PSVR2_HEAD_AT_MAX_NS) {
		return false;
	}
	struct xrt_pose p = h->pose;

	// The oldest gyro sample after the newest pose, then forward. Each sample covers the time up to its own.
	struct xrt_vec3 w = XRT_VEC3_ZERO;
	uint64_t w_ts = 0;
	size_t i = 0;
	while (m_ff_vec3_f32_get(gyro, i, &w, &w_ts) && (int64_t)w_ts > h->ts) {
		i++;
	}
	int64_t at = h->ts;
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

	p.position = m_vec3_add(p.position, m_vec3_mul_scalar(psvr2_head_at_speed(h), (float)time_ns_to_s(ts - h->ts)));
	*out = p;
	return true;
}
