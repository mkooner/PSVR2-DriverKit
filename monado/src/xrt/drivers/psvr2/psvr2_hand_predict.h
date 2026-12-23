// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  UmeTrack's hand at the moment it's asked for, from results that are older.
 * @ingroup drv_psvr2
 */
#pragma once

#include "xrt/xrt_defines.h"
#include "math/m_api.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/*!
 * A result is some 36 ms old when it comes, and there's one every 17. Every point of the hand has a place and a speed, which
 * each result corrects (a g-h filter, open for a moving point and slow for a still one), and is carried on from there to the
 * moment asked for. What a result changes comes in over PSVR2_HT_PREDICT_BLEND_S, so the hand doesn't jump.
 *
 * The numbers were searched for, with no more shaking than before (2026-12-23). All joints within 20 mm of their place at the
 * moment shown, before (One Euro filter, shown between the last two results, a moving hand carried 40 ms ahead) and with this:
 * - six recordings of UmeTrack's test set (30 pictures a second), not used for the search: 57 to 75 % left, 64 to 79 % right;
 * - the author's (60 a second), against the results evened out over time: 94 to 96 % left, 93 to 96 % right.
 */
#define PSVR2_HT_PREDICT_POINTS 21
//! How much of the difference to a result goes into the place and the speed: of a still and a moving point, at 60 results a second.
#define PSVR2_HT_PREDICT_PLACE_STILL 0.438f
#define PSVR2_HT_PREDICT_PLACE_MOVING 0.999f
#define PSVR2_HT_PREDICT_SPEED_STILL 0.115f
#define PSVR2_HT_PREDICT_SPEED_MOVING 0.928f
//! Still under the first, moving over the second (mm/s).
#define PSVR2_HT_PREDICT_STILL 52.0f
#define PSVR2_HT_PREDICT_MOVING 260.0f
#define PSVR2_HT_PREDICT_BLEND_S 0.0254f
//! Carried on by this much of its speed, this long after the moment asked for, and slowing down (1/s).
#define PSVR2_HT_PREDICT_LEAD 0.852f
#define PSVR2_HT_PREDICT_EXTRA_S 0.0081f
#define PSVR2_HT_PREDICT_SLOWING 4.0f
//! Never carried on for longer: with no new result the hand stops there.
#define PSVR2_HT_PREDICT_MAX_S 0.1f
//! Results further apart than this in time, or in space (mm), aren't one movement.
#define PSVR2_HT_PREDICT_MAX_GAP_NS (100LL * 1000 * 1000)
#define PSVR2_HT_PREDICT_MAX_JUMP_MM 150.0f

struct psvr2_ht_predict
{
	int64_t ns;      //!< when the newest result was measured, 0: none
	int64_t came_ns; //!< when it came
	float place[PSVR2_HT_PREDICT_POINTS][3]; //!< at ns, mm in the room
	float speed[PSVR2_HT_PREDICT_POINTS][3]; //!< mm/s
	float left[PSVR2_HT_PREDICT_POINTS][3];  //!< what was shown at came_ns, from where this result has it: still to blend in
};

//! 0 for a still point, 1 for a moving one.
static inline float
psvr2_ht_predict_moving(const float v[3])
{
	const float speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	const float s = (speed - PSVR2_HT_PREDICT_STILL) / (PSVR2_HT_PREDICT_MOVING - PSVR2_HT_PREDICT_STILL);
	return s < 0.0f ? 0.0f : s > 1.0f ? 1.0f : s;
}

//! The hand at @p now (mm in the room). False: no result yet.
static inline bool
psvr2_ht_predict_get(const struct psvr2_ht_predict *p, int64_t now, float out[PSVR2_HT_PREDICT_POINTS][3])
{
	if (p->ns == 0) {
		return false;
	}
	float ahead = (float)(now - p->ns) / 1e9f + PSVR2_HT_PREDICT_EXTRA_S;
	ahead = ahead < 0.0f ? 0.0f : ahead > PSVR2_HT_PREDICT_MAX_S ? PSVR2_HT_PREDICT_MAX_S : ahead;
	ahead = PSVR2_HT_PREDICT_LEAD * (1.0f - expf(-PSVR2_HT_PREDICT_SLOWING * ahead)) / PSVR2_HT_PREDICT_SLOWING;
	const float since = now > p->came_ns ? (float)(now - p->came_ns) / 1e9f : 0.0f;
	const float left = expf(-since / PSVR2_HT_PREDICT_BLEND_S);
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		const float k = ahead * psvr2_ht_predict_moving(p->speed[i]);
		for (int a = 0; a < 3; a++) {
			out[i][a] = p->place[i][a] + k * p->speed[i][a] + left * p->left[i][a];
		}
	}
	return true;
}

//! A new result (mm in the room) measured at @p ts, first seen at @p now.
static inline void
psvr2_ht_predict_push(struct psvr2_ht_predict *p, const float lm[PSVR2_HT_PREDICT_POINTS][3], int64_t ts, int64_t now)
{
	if (p->ns != 0 && ts <= p->ns) {
		return;
	}
	float far = 0.0f;
	for (int a = 0; a < 3 && p->ns != 0; a++) {
		float d = 0.0f;
		for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
			d += (lm[i][a] - p->place[i][a]) / PSVR2_HT_PREDICT_POINTS;
		}
		far += d * d;
	}
	if (p->ns == 0 || ts - p->ns > PSVR2_HT_PREDICT_MAX_GAP_NS || far > PSVR2_HT_PREDICT_MAX_JUMP_MM * PSVR2_HT_PREDICT_MAX_JUMP_MM) {
		memset(p, 0, sizeof(*p));
		memcpy(p->place, lm, sizeof(p->place));
		p->ns = ts;
		p->came_ns = now;
		return;
	}
	float shown[PSVR2_HT_PREDICT_POINTS][3], then[PSVR2_HT_PREDICT_POINTS][3];
	psvr2_ht_predict_get(p, now, shown);
	const float dt = (float)(ts - p->ns) / 1e9f;
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		float off[3], v[3];
		for (int a = 0; a < 3; a++) {
			p->place[i][a] += p->speed[i][a] * dt;
			off[a] = lm[i][a] - p->place[i][a];
			v[a] = p->speed[i][a] + 0.5f * off[a] / dt;
		}
		const float m = psvr2_ht_predict_moving(v);
		const float place = PSVR2_HT_PREDICT_PLACE_STILL + m * (PSVR2_HT_PREDICT_PLACE_MOVING - PSVR2_HT_PREDICT_PLACE_STILL);
		const float speed = PSVR2_HT_PREDICT_SPEED_STILL + m * (PSVR2_HT_PREDICT_SPEED_MOVING - PSVR2_HT_PREDICT_SPEED_STILL);
		// The same over the same time, however many results come in it.
		const float g = 1.0f - powf(1.0f - place, dt * 60.0f), h = 1.0f - powf(1.0f - speed, dt * 60.0f);
		for (int a = 0; a < 3; a++) {
			p->place[i][a] += g * off[a];
			p->speed[i][a] += h * off[a] / dt;
		}
	}
	p->ns = ts;
	p->came_ns = now;
	memset(p->left, 0, sizeof(p->left));
	psvr2_ht_predict_get(p, now, then);
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		for (int a = 0; a < 3; a++) {
			p->left[i][a] = shown[i][a] - then[i][a];
		}
	}
}

//! The room moved by @p move (m): the hand goes with it.
static inline void
psvr2_ht_predict_move(struct psvr2_ht_predict *p, const struct xrt_pose *move)
{
	const struct xrt_pose turn = {move->orientation, {0, 0, 0}};
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS && p->ns != 0; i++) {
		struct xrt_vec3 at = {p->place[i][0] / 1000.0f, p->place[i][1] / 1000.0f, p->place[i][2] / 1000.0f};
		math_pose_transform_point(move, &at, &at);
		p->place[i][0] = at.x * 1000.0f, p->place[i][1] = at.y * 1000.0f, p->place[i][2] = at.z * 1000.0f;
		float *both[2] = {p->speed[i], p->left[i]};
		for (int k = 0; k < 2; k++) {
			struct xrt_vec3 v = {both[k][0], both[k][1], both[k][2]};
			math_pose_transform_point(&turn, &v, &v);
			both[k][0] = v.x, both[k][1] = v.y, both[k][2] = v.z;
		}
	}
}
