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
 * It's carried on as one hand: with the speed and the turning of its palm, and a part of what the fingers do on top of that.
 * A point's own speed is the difference of two results, each a millimetre or two off, and carried on for 40 ms that made the
 * fingertips shake twice as much as the results themselves.
 *
 * The numbers were searched for (2026-12-23) on the author's recording, half of it, and read on another quarter. Against each point
 * by its own speed, as it was first: fingertips' shake of a slow hand 1.8-2.7 -> 1.1-1.6 mm, of a moving one 4.4-5.8 -> 3.1-4.5 mm;
 * joints within 20 mm as many for slow hands, 1 to 2 of 100 fewer for moving ones, up to 5 fewer for a fast left hand.
 *
 * That first version, against the one before it. All joints within 20 mm of their place at the
 * moment shown, before (One Euro filter, shown between the last two results, a moving hand carried 40 ms ahead) and with this:
 * - six recordings of UmeTrack's test set (30 pictures a second), not used for the search: 57 to 75 % left, 64 to 79 % right;
 * - the author's (60 a second), against the results evened out over time: 94 to 96 % left, 93 to 96 % right.
 */
#define PSVR2_HT_PREDICT_POINTS 21
//! How much of the difference to a result goes into the place and the speed: of a still and a moving point, at 60 results a second.
#define PSVR2_HT_PREDICT_PLACE_STILL 0.438f
#define PSVR2_HT_PREDICT_PLACE_MOVING 0.999f
#define PSVR2_HT_PREDICT_SPEED_STILL 0.115f
#define PSVR2_HT_PREDICT_SPEED_MOVING 0.6f
//! Still under the first, moving over the second (mm/s).
#define PSVR2_HT_PREDICT_STILL 52.0f
#define PSVR2_HT_PREDICT_MOVING 260.0f
/*!
 * What the results are off counts for that as a running mean, each new one with this much: a still hand's are 2 mm off, to and fro, and one
 * alone looked like 60 mm/s. A moving hand's are off the same way each time, and stay.
 */
#define PSVR2_HT_PREDICT_OFF_NEW 0.35f
/*!
 * A movement is off the same way in two results in a row, a wrong result once and then back. Taken for a movement, one 40 mm off threw the
 * hand 58. So as far as a result says something else than the last one, by more than this (mm; all of it at twice that), it doesn't
 * change the speed yet. The place it does change, and if the next result agrees the speed catches up.
 */
#define PSVR2_HT_PREDICT_DISAGREE_MM 8.0f
#define PSVR2_HT_PREDICT_BLEND_S 0.0254f
//! Carried on by this much of its speed, this long after the moment asked for, and slowing down (1/s).
#define PSVR2_HT_PREDICT_LEAD 1.0f
#define PSVR2_HT_PREDICT_EXTRA_S 0.0081f
#define PSVR2_HT_PREDICT_SLOWING 4.0f
//! So much of a point's own speed on top of the palm's counts.
#define PSVR2_HT_PREDICT_OWN 0.2f
//! Never carried on for longer: with no new result the hand stops there.
#define PSVR2_HT_PREDICT_MAX_S 0.1f
//! Results further apart than this in time, or in space (mm), aren't one movement.
#define PSVR2_HT_PREDICT_MAX_GAP_NS (100LL * 1000 * 1000)
#define PSVR2_HT_PREDICT_MAX_JUMP_MM 150.0f
/*!
 * Another camera makes the same hand out a few cm nearer or further (4 cm in the middle, headset run 2026-12-25). Taken for a movement
 * that was 2 m/s, and the hand was thrown almost as far again past its new place. It's no movement: the hand goes on as it did and
 * comes over to the new cameras' place, two thirds of the way in this time. How fast it is, two results of the same cameras say.
 */
#define PSVR2_HT_PREDICT_CAMERAS_S 0.1f
#define PSVR2_HT_PREDICT_SETS 4

struct psvr2_ht_predict
{
	int64_t ns;      //!< when the newest result was measured, 0: none
	int64_t came_ns; //!< when it came
	float place[PSVR2_HT_PREDICT_POINTS][3]; //!< at ns, mm in the room
	float speed[PSVR2_HT_PREDICT_POINTS][3]; //!< mm/s
	float left[PSVR2_HT_PREDICT_POINTS][3];  //!< what was shown at came_ns, from where this result has it: still to blend in
	float off[PSVR2_HT_PREDICT_POINTS][3]; //!< how far the results are from where they were expected, running mean (mm)
	float last[PSVR2_HT_PREDICT_POINTS][3]; //!< how far the newest one was (mm)
	float kept[PSVR2_HT_PREDICT_POINTS]; //!< so much of it didn't go into the speed, 0 to 1
	unsigned cameras; //!< the newest result is from these; 0: the hand is held there
	float step[PSVR2_HT_PREDICT_POINTS][3]; //!< from other cameras' place, or a held one, at step_ns (mm): still to blend in, slower
	int64_t step_ns;
	//! Where the middle of the hand was by each set of cameras lately (mm), and when.
	struct
	{
		unsigned cameras;
		int64_t ns; //!< 0: none
		float mid[3];
	} by[PSVR2_HT_PREDICT_SETS];
};

//! 0 for a still point, 1 for a moving one.
static inline float
psvr2_ht_predict_moving(const float v[3])
{
	const float speed = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	const float s = (speed - PSVR2_HT_PREDICT_STILL) / (PSVR2_HT_PREDICT_MOVING - PSVR2_HT_PREDICT_STILL);
	return s < 0.0f ? 0.0f : s > 1.0f ? 1.0f : s;
}

//! The speed each point is carried on with: the palm's as one stiff piece, and a part of its own on top.
static inline void
psvr2_ht_predict_speeds(const float at[PSVR2_HT_PREDICT_POINTS][3],
                        const float speed[PSVR2_HT_PREDICT_POINTS][3],
                        float out[PSVR2_HT_PREDICT_POINTS][3])
{
	static const int palm[6] = {5, 8, 11, 14, 17, 20}; // UmeTrack's: wrist, the four fingers' knuckles, the palm's middle
	float mid[3] = {0}, all[3] = {0}, turn[3] = {0};
	for (int k = 0; k < 6; k++) {
		for (int a = 0; a < 3; a++) {
			mid[a] += at[palm[k]][a] / 6.0f;
			all[a] += speed[palm[k]][a] / 6.0f;
		}
	}
	// Its turning (rad/s): the least squares over the palm's points, I w = sum of r x v.
	float I[3][3] = {{1e-3f, 0, 0}, {0, 1e-3f, 0}, {0, 0, 1e-3f}}, L[3] = {0};
	for (int k = 0; k < 6; k++) {
		float r[3], v[3];
		for (int a = 0; a < 3; a++) {
			r[a] = at[palm[k]][a] - mid[a];
			v[a] = speed[palm[k]][a] - all[a];
		}
		const float rr = r[0] * r[0] + r[1] * r[1] + r[2] * r[2];
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) {
				I[a][b] += (a == b ? rr : 0.0f) - r[a] * r[b];
			}
			L[a] += r[(a + 1) % 3] * v[(a + 2) % 3] - r[(a + 2) % 3] * v[(a + 1) % 3];
		}
	}
	float co[3][3]; // of a symmetric matrix: its inverse times the determinant
	for (int a = 0; a < 3; a++) {
		for (int b = 0; b < 3; b++) {
			const int a1 = (a + 1) % 3, a2 = (a + 2) % 3, b1 = (b + 1) % 3, b2 = (b + 2) % 3;
			co[a][b] = I[a1][b1] * I[a2][b2] - I[a1][b2] * I[a2][b1];
		}
	}
	const float det = I[0][0] * co[0][0] + I[0][1] * co[0][1] + I[0][2] * co[0][2];
	for (int a = 0; a < 3 && det > 0.0f; a++) {
		turn[a] = (co[a][0] * L[0] + co[a][1] * L[1] + co[a][2] * L[2]) / det;
	}
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		const float r[3] = {at[i][0] - mid[0], at[i][1] - mid[1], at[i][2] - mid[2]};
		for (int a = 0; a < 3; a++) {
			const float with = all[a] + turn[(a + 1) % 3] * r[(a + 2) % 3] - turn[(a + 2) % 3] * r[(a + 1) % 3];
			out[i][a] = with + PSVR2_HT_PREDICT_OWN * (speed[i][a] - with);
		}
	}
}

//! How much is left at @p now of the step to another place.
static inline float
psvr2_ht_predict_step(const struct psvr2_ht_predict *p, int64_t now)
{
	const float since = now > p->step_ns ? (float)(now - p->step_ns) / 1e9f : 0.0f;
	return p->step_ns != 0 ? expf(-since / PSVR2_HT_PREDICT_CAMERAS_S) : 0.0f;
}

static inline void
psvr2_ht_predict_middle(const float lm[PSVR2_HT_PREDICT_POINTS][3], float out[3])
{
	for (int a = 0; a < 3; a++) {
		out[a] = 0.0f;
		for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
			out[a] += lm[i][a] / PSVR2_HT_PREDICT_POINTS;
		}
	}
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
	const float step = psvr2_ht_predict_step(p, now);
	float speed[PSVR2_HT_PREDICT_POINTS][3];
	psvr2_ht_predict_speeds(p->place, p->speed, speed);
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		const float k = ahead * psvr2_ht_predict_moving(speed[i]);
		for (int a = 0; a < 3; a++) {
			out[i][a] = p->place[i][a] + k * speed[i][a] + left * p->left[i][a] + step * p->step[i][a];
		}
	}
	return true;
}

//! The hand's speed as one piece, from two results of the same @p cameras: the last one before that of @p ts, with its middle at @p mid.
static inline void
psvr2_ht_predict_same_cameras(struct psvr2_ht_predict *p, unsigned cameras, const float mid[3], int64_t ts)
{
	for (int s = 0; s < PSVR2_HT_PREDICT_SETS; s++) {
		if (p->by[s].ns == 0 || p->by[s].cameras != cameras || ts - p->by[s].ns > PSVR2_HT_PREDICT_MAX_GAP_NS) {
			continue;
		}
		const float over_s = (float)(ts - p->by[s].ns) / 1e9f, dt = (float)(ts - p->ns) / 1e9f;
		float is[3], was[3];
		psvr2_ht_predict_middle(p->speed, was);
		for (int a = 0; a < 3; a++) {
			is[a] = (mid[a] - p->by[s].mid[a]) / over_s;
		}
		const float m = fmaxf(psvr2_ht_predict_moving(is), psvr2_ht_predict_moving(was));
		const float speed = PSVR2_HT_PREDICT_SPEED_STILL + m * (PSVR2_HT_PREDICT_SPEED_MOVING - PSVR2_HT_PREDICT_SPEED_STILL);
		const float h = 1.0f - powf(1.0f - speed, dt * 60.0f);
		for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
			for (int a = 0; a < 3; a++) {
				p->speed[i][a] += h * (is[a] - was[a]);
			}
		}
		return;
	}
}

//! A new result (mm in the room) from @p cameras (bits; 0: the hand is held there), measured at @p ts, first seen at @p now.
static inline void
psvr2_ht_predict_push(struct psvr2_ht_predict *p, const float lm[PSVR2_HT_PREDICT_POINTS][3], unsigned cameras, int64_t ts, int64_t now)
{
	if (p->ns != 0 && ts <= p->ns) {
		return;
	}
	float mid[3], old[3];
	psvr2_ht_predict_middle(lm, mid);
	psvr2_ht_predict_middle(p->place, old);
	const float far = (mid[0] - old[0]) * (mid[0] - old[0]) + (mid[1] - old[1]) * (mid[1] - old[1]) + (mid[2] - old[2]) * (mid[2] - old[2]);
	// Where a hand is held, or goes on after that, is no jump however far it is.
	const bool held = p->ns != 0 && (cameras == 0 || p->cameras == 0);
	const bool anew = p->ns == 0 || ts - p->ns > PSVR2_HT_PREDICT_MAX_GAP_NS ||
	                  (!held && far > PSVR2_HT_PREDICT_MAX_JUMP_MM * PSVR2_HT_PREDICT_MAX_JUMP_MM);
	float shown[PSVR2_HT_PREDICT_POINTS][3], then[PSVR2_HT_PREDICT_POINTS][3];
	psvr2_ht_predict_get(p, now, shown);
	if (anew || held) {
		memset(p, 0, sizeof(*p));
		memcpy(p->place, lm, sizeof(p->place));
		p->ns = ts;
		p->came_ns = now;
		p->cameras = cameras;
		p->by[0].cameras = cameras;
		p->by[0].ns = cameras != 0 ? ts : 0;
		memcpy(p->by[0].mid, mid, sizeof(mid));
		p->step_ns = anew ? 0 : now;
		for (int i = 0; i < PSVR2_HT_PREDICT_POINTS && !anew; i++) {
			for (int a = 0; a < 3; a++) {
				p->step[i][a] = shown[i][a] - lm[i][a];
			}
		}
		return;
	}
	const float dt = (float)(ts - p->ns) / 1e9f;
	if (cameras != p->cameras) {
		// The whole hand goes over at once, and what's shown doesn't.
		psvr2_ht_predict_same_cameras(p, cameras, mid, ts);
		const float step = psvr2_ht_predict_step(p, now);
		float speed[3];
		psvr2_ht_predict_middle(p->speed, speed);
		p->step_ns = now;
		for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
			for (int a = 0; a < 3; a++) {
				const float off = mid[a] - old[a] - speed[a] * dt;
				p->place[i][a] += off;
				p->step[i][a] = step * p->step[i][a] - off;
			}
		}
		p->cameras = cameras;
	}
	int slot = 0; // its own, or the oldest
	for (int s = 1; s < PSVR2_HT_PREDICT_SETS && p->by[slot].cameras != cameras; s++) {
		slot = p->by[s].cameras == cameras || p->by[s].ns < p->by[slot].ns ? s : slot;
	}
	p->by[slot].cameras = cameras;
	p->by[slot].ns = ts;
	memcpy(p->by[slot].mid, mid, sizeof(mid));
	float offs[PSVR2_HT_PREDICT_POINTS][3], seen[PSVR2_HT_PREDICT_POINTS][3], v[PSVR2_HT_PREDICT_POINTS][3];
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		for (int a = 0; a < 3; a++) {
			p->place[i][a] += p->speed[i][a] * dt;
			offs[i][a] = lm[i][a] - p->place[i][a];
			p->off[i][a] += PSVR2_HT_PREDICT_OFF_NEW * (offs[i][a] - p->off[i][a]);
			seen[i][a] = p->speed[i][a] + 0.5f * p->off[i][a] / dt;
		}
	}
	psvr2_ht_predict_speeds(p->place, seen, v);
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		const float *off = offs[i];
		const float m = psvr2_ht_predict_moving(v[i]);
		const float place = PSVR2_HT_PREDICT_PLACE_STILL + m * (PSVR2_HT_PREDICT_PLACE_MOVING - PSVR2_HT_PREDICT_PLACE_STILL);
		const float speed = PSVR2_HT_PREDICT_SPEED_STILL + m * (PSVR2_HT_PREDICT_SPEED_MOVING - PSVR2_HT_PREDICT_SPEED_STILL);
		// The same over the same time, however many results come in it.
		const float g = 1.0f - powf(1.0f - place, dt * 60.0f), h = 1.0f - powf(1.0f - speed, dt * 60.0f);
		const float *last = p->last[i];
		const float d[3] = {off[0] - last[0], off[1] - last[1], off[2] - last[2]};
		const float all = off[0] * off[0] + off[1] * off[1] + off[2] * off[2];
		const float same = all > 1e-6f ? (off[0] * last[0] + off[1] * last[1] + off[2] * last[2]) / all : 1.0f;
		const float apart = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) / PSVR2_HT_PREDICT_DISAGREE_MM - 1.0f;
		const float kept = fminf(fmaxf(apart, 0.0f), 1.0f) * (1.0f - fminf(fmaxf(same, 0.0f), 1.0f));
		const float up = (1.0f - kept) * (1.0f - (1.0f - h) * (1.0f - h * p->kept[i]));
		p->kept[i] = kept;
		for (int a = 0; a < 3; a++) {
			p->place[i][a] += g * off[a];
			p->speed[i][a] += up * off[a] / dt;
			p->last[i][a] = off[a];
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
		float *both[5] = {p->speed[i], p->left[i], p->step[i], p->off[i], p->last[i]};
		for (int k = 0; k < 5; k++) {
			struct xrt_vec3 v = {both[k][0], both[k][1], both[k][2]};
			math_pose_transform_point(&turn, &v, &v);
			both[k][0] = v.x, both[k][1] = v.y, both[k][2] = v.z;
		}
	}
	for (int s = 0; s < PSVR2_HT_PREDICT_SETS; s++) {
		struct xrt_vec3 at = {p->by[s].mid[0] / 1000.0f, p->by[s].mid[1] / 1000.0f, p->by[s].mid[2] / 1000.0f};
		math_pose_transform_point(move, &at, &at);
		p->by[s].mid[0] = at.x * 1000.0f, p->by[s].mid[1] = at.y * 1000.0f, p->by[s].mid[2] = at.z * 1000.0f;
	}
}
