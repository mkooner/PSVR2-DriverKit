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
 * The speed is that of the last step, if it fits the steps before it. Now and then the headset corrects its position by some
 * mm within one step, also with the head lying still: taken for a speed, that put the controllers up to 16 mm further off
 * than the newest pose as it is. A head that really gets faster or slower is known from the accelerometer: it carries the
 * speeds of the steps before on to the last one's time, and what then still doesn't fit was a correction. All that at the
 * accelerometer's own place, 10 cm in front of the head's middle: when the head turns, the two move differently.
 *
 * Judged by the headset's own later answer, on recordings of 2026-12-24 the rule wasn't chosen on, pictures more than 2 mm
 * off / of these further off than the newest pose by that much: 16:08 153 / 25 with the last step's speed always, 140 / 21
 * now; 16:06, lying still, 67 / 21 and 55 / 9. With brisk moves (up to 20 cm in 0.4 s) added to the first: 521 / 23 and
 * 515 / 20; comparing without the accelerometer made that 591 / 89. What is left: corrections spread over several steps.
 * That the comparison is made at the accelerometer's place was decided after one look at these recordings, for the sake of a
 * turning head; at the head's middle they gave 130 / 23, 55 / 9 and 504 / 20.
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
//! The last step is compared with the middle one of this many.
#define PSVR2_HEAD_AT_STEPS 5
//! It may differ by this much (m/s) and this part of the speed.
#define PSVR2_HEAD_AT_AGREE 0.05f
#define PSVR2_HEAD_AT_AGREE_PART 0.1f
//! Accelerometer samples (0.5 ms apart) with a longer gap than this say nothing about a step.
#define PSVR2_HEAD_AT_MAX_GAP_NS (5 * (int64_t)U_TIME_1MS_IN_NS)

//! The headset's newest pose (head frame), on the headset's clock, and the speeds of the steps up to it.
struct psvr2_head_at
{
	struct xrt_pose pose;
	int64_t ts;
	bool have;
	struct xrt_vec3 sensor; //!< where the accelerometer was then
	struct xrt_vec3 last;   //!< speed of the newest step, of the pose itself
	/*!
	 * The accelerometer's speeds, 0: the newest step's; none from before a jump or a gap. The older ones as its own
	 * measurements have carried them on to the newest.
	 */
	struct xrt_vec3 speed[PSVR2_HEAD_AT_STEPS];
	uint32_t speeds;
	struct xrt_vec3 gain; //!< of speed since the middle of the newest step, up to its end
	bool have_gain;
};

/*!
 * What the accelerometer says its speed gained (m/s, the room's axes) in the first and in the second half of the step from
 * the newest pose to @p pose. @p accel: m/s^2, head axes, same clock. False: it wasn't there for all of the step.
 */
static inline bool
psvr2_head_at_gain(const struct psvr2_head_at *h,
                   int64_t ts,
                   const struct xrt_pose *pose,
                   struct m_ff_vec3_f32 *accel,
                   struct xrt_vec3 out_half[2])
{
	const int64_t middle = h->ts + (ts - h->ts) / 2;
	const struct xrt_vec3 zero = XRT_VEC3_ZERO;
	out_half[0] = out_half[1] = zero;

	// Newest first. Each sample covers the time since the one before it.
	struct xrt_vec3 a, before;
	uint64_t a_ts, before_ts;
	int64_t end = ts;
	bool have = m_ff_vec3_f32_get(accel, 0, &a, &a_ts) && (int64_t)a_ts >= ts;
	for (size_t i = 1; have && end > h->ts; i++, a = before, a_ts = before_ts) {
		have = m_ff_vec3_f32_get(accel, i, &before, &before_ts);
		if (!have || (int64_t)before_ts >= end) {
			continue; // after the step, or two samples with one time
		}
		if ((int64_t)(a_ts - before_ts) > PSVR2_HEAD_AT_MAX_GAP_NS) {
			return false;
		}
		const int64_t begin = (int64_t)before_ts > h->ts ? (int64_t)before_ts : h->ts;
		struct xrt_quat q;
		struct xrt_vec3 room;
		math_quat_slerp(&h->pose.orientation, &pose->orientation,
		                (float)((double)((begin - h->ts) + (end - h->ts)) * 0.5 / (double)(ts - h->ts)), &q);
		math_quat_rotate_vec3(&q, &a, &room);
		room.y -= (float)MATH_GRAVITY_M_S2;
		const int64_t cut = begin > middle ? begin : end < middle ? end : middle;
		out_half[0] = m_vec3_add(out_half[0], m_vec3_mul_scalar(room, (float)time_ns_to_s(cut - begin)));
		out_half[1] = m_vec3_add(out_half[1], m_vec3_mul_scalar(room, (float)time_ns_to_s(end - cut)));
		end = begin;
	}
	return have && end <= h->ts;
}

/*!
 * A new pose of the headset. @p accel as in psvr2_head_at_gain, up to @p ts at least. @p sensor: the accelerometer's place in
 * the pose's axes.
 */
static inline void
psvr2_head_at_push(struct psvr2_head_at *h,
                   int64_t ts,
                   const struct xrt_pose *pose,
                   const struct xrt_vec3 *sensor,
                   struct m_ff_vec3_f32 *accel)
{
	const int64_t step = ts - h->ts;
	struct xrt_vec3 at;
	math_quat_rotate_vec3(&pose->orientation, sensor, &at);
	at = m_vec3_add(pose->position, at);
	struct xrt_vec3 last = XRT_VEC3_ZERO, half[2] = {XRT_VEC3_ZERO, XRT_VEC3_ZERO};
	bool moved = h->have && step > 0 && step <= PSVR2_HEAD_AT_MAX_STEP_NS;
	if (moved) {
		last = m_vec3_mul_scalar(m_vec3_sub(pose->position, h->pose.position), 1.0f / (float)time_ns_to_s(step));
		moved = m_vec3_len(last) <= PSVR2_HEAD_AT_MAX_SPEED;
	}
	if (moved) {
		const bool have_gain = psvr2_head_at_gain(h, ts, pose, accel, half);
		if (!have_gain || !h->have_gain) {
			h->speeds = 0; // nothing says what became of the older speeds: the last step's alone
		}
		h->have_gain = have_gain;
		if (h->speeds == PSVR2_HEAD_AT_STEPS) {
			h->speeds--;
		}
		// From the middle of the step before to the middle of this one.
		const struct xrt_vec3 gain = m_vec3_add(h->gain, half[0]);
		for (uint32_t i = h->speeds; i > 0; i--) {
			h->speed[i] = m_vec3_add(h->speed[i - 1], gain);
		}
		h->speed[0] = m_vec3_mul_scalar(m_vec3_sub(at, h->sensor), 1.0f / (float)time_ns_to_s(step));
		h->last = last;
		h->speeds++;
		h->gain = half[1];
	} else {
		h->speeds = 0;
		h->have_gain = false;
	}
	h->pose = *pose;
	h->sensor = at;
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

//! The head's speed: the last step's, without what doesn't fit the middle one of the last few (carried on to it).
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
	const struct xrt_vec3 off = m_vec3_sub(h->speed[0], middle);
	return m_vec3_len(off) <= agree ? h->last : m_vec3_sub(h->last, off);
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
