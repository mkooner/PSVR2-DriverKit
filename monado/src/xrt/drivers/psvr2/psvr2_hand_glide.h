// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Moves a hand evenly between the hand tracker's results.
 * @ingroup drv_psvr2
 */
#pragma once

#include "xrt/xrt_defines.h"
#include "math/m_api.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

/*!
 * The tracker gives 30-60 results a second, the display asks 90 times: handed out as they come, a moving hand stood
 * still in 4 of 10 frames and then jumped. Here it's shown a little in the past, between two results that were
 * measured (nothing is made up), so far back that the next result has normally arrived.
 */
#define PSVR2_HT_GLIDE_COUNT 4
//! Results further apart than this aren't joined: the hand was lost in between.
#define PSVR2_HT_GLIDE_MAX_GAP_NS (100LL * 1000 * 1000)
//! Nor results this far apart in space (m): another hand.
#define PSVR2_HT_GLIDE_MAX_JUMP_M 0.15f
#define PSVR2_HT_GLIDE_MAX_DELAY_NS (150LL * 1000 * 1000)

struct psvr2_ht_glide
{
	struct xrt_hand_joint_set set[PSVR2_HT_GLIDE_COUNT]; //!< oldest first
	int64_t ts[PSVR2_HT_GLIDE_COUNT];
	int count;
	int64_t last_push_ns; //!< when the newest came
	int64_t delay_ns;     //!< how far back of "now" the hand is shown
};

//! A new result measured at @p ts, first seen at @p now.
static inline void
psvr2_ht_glide_push(struct psvr2_ht_glide *g, const struct xrt_hand_joint_set *set, int64_t ts, int64_t now)
{
	if (g->count > 0) {
		const int newest = g->count - 1;
		const struct xrt_vec3 a = g->set[newest].hand_pose.pose.position, b = set->hand_pose.pose.position;
		const float jump = sqrtf((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
		if (ts <= g->ts[newest]) {
			return;
		}
		if (ts - g->ts[newest] > PSVR2_HT_GLIDE_MAX_GAP_NS || jump > PSVR2_HT_GLIDE_MAX_JUMP_M) {
			g->count = 0;
		}
	}
	if (g->count > 0) {
		/*
		 * The result before this one had to last until now: shown that far back, the hand never ran out. Up quickly (a
		 * frozen hand is worse than a late one), down slowly, and never so fast that it would go backwards.
		 */
		const int64_t want = now - g->ts[g->count - 1], step = now - g->last_push_ns;
		const int64_t up = step / 3, down = -step / 50;
		const int64_t d = want - g->delay_ns;
		g->delay_ns = g->delay_ns == 0 ? want : g->delay_ns + (d > up ? up : d < down ? down : d);
		if (g->delay_ns > PSVR2_HT_GLIDE_MAX_DELAY_NS) {
			g->delay_ns = PSVR2_HT_GLIDE_MAX_DELAY_NS;
		}
	}
	if (g->count == PSVR2_HT_GLIDE_COUNT) {
		memmove(&g->set[0], &g->set[1], sizeof(g->set[0]) * (PSVR2_HT_GLIDE_COUNT - 1));
		memmove(&g->ts[0], &g->ts[1], sizeof(g->ts[0]) * (PSVR2_HT_GLIDE_COUNT - 1));
		g->count--;
	}
	g->set[g->count] = *set;
	g->ts[g->count] = ts;
	g->count++;
	g->last_push_ns = now;
}

//! @p a to @p b by @p t (beyond 1: carried on).
static inline struct xrt_pose
psvr2_ht_glide_pose(const struct xrt_pose *a, const struct xrt_pose *b, float t)
{
	struct xrt_pose p;
	p.position.x = a->position.x + t * (b->position.x - a->position.x);
	p.position.y = a->position.y + t * (b->position.y - a->position.y);
	p.position.z = a->position.z + t * (b->position.z - a->position.z);
	math_quat_slerp(&a->orientation, &b->orientation, t < 1.0f ? t : 1.0f, &p.orientation);
	math_quat_normalize(&p.orientation);
	return p;
}

/*!
 * The hand to show at @p now, @p lead_ns further ahead than the delay would have it (past the newest result: carried on
 * from the last two, for as long as @p lead_ns at most). False: no result yet.
 */
static inline bool
psvr2_ht_glide_get(const struct psvr2_ht_glide *g, int64_t now, int64_t lead_ns, struct xrt_hand_joint_set *out)
{
	if (g->count == 0) {
		return false;
	}
	const int newest = g->count - 1;
	*out = g->set[newest];
	if (newest == 0) {
		return true;
	}
	int64_t t = now - g->delay_ns + lead_ns;
	if (t > g->ts[newest] + lead_ns) {
		t = g->ts[newest] + lead_ns;
	}
	if (lead_ns > 0 && now - g->last_push_ns > PSVR2_HT_GLIDE_MAX_GAP_NS) {
		return true; // nothing new for long: no carrying on
	}
	int i = newest - 1;
	while (i > 0 && t < g->ts[i]) {
		i--;
	}
	if (t < g->ts[0]) {
		t = g->ts[0];
	}
	const float u = (float)(t - g->ts[i]) / (float)(g->ts[i + 1] - g->ts[i]);
	const struct xrt_hand_joint_set *a = &g->set[i], *b = &g->set[i + 1];
	out->hand_pose.pose = psvr2_ht_glide_pose(&a->hand_pose.pose, &b->hand_pose.pose, u);
	for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
		out->values.hand_joint_set_default[j].relation.pose =
		    psvr2_ht_glide_pose(&a->values.hand_joint_set_default[j].relation.pose,
		                        &b->values.hand_joint_set_default[j].relation.pose, u < 1.0f ? u : 1.0f);
	}
	return true;
}

/*!
 * How far ahead a moving hand is carried (see below), and the speeds from which it is and from which it is in full: the palm's in the
 * room, a joint's in the palm (m/s and rad/s). Measured on the user's own recording (2026-12-22, 5700 results, UmeTrack), against
 * the results evened out without delay: fingertips on the move 11.8 instead of 16.1 mm off (left; right 13.7 instead of 18.4),
 * just stopped 5.2 instead of 8.9, the palm 11.3 instead of 15.8; at rest the same shake as without. 50 ms gained nothing more.
 */
#define PSVR2_HT_AHEAD_S 0.040f
#define PSVR2_HT_AHEAD_PALM_FROM 0.10f
#define PSVR2_HT_AHEAD_PALM_FULL 0.30f
#define PSVR2_HT_AHEAD_JOINT_FROM 0.05f
#define PSVR2_HT_AHEAD_JOINT_FULL 0.20f
#define PSVR2_HT_AHEAD_TURN 20.0f //!< rad/s for the m/s above: a fingertip is some 5 cm from its joint

static inline float
psvr2_ht_ahead_share(float speed, float from, float full)
{
	const float s = (speed - from) / (full - from);
	return s < 0.0f ? 0.0f : s > 1.0f ? 1.0f : s;
}

//! @p p carried on as it went from @p a to @p b in @p dt seconds.
static inline void
psvr2_ht_ahead_pose(const struct xrt_pose *a, const struct xrt_pose *b, float dt, float from, float full, struct xrt_pose *p)
{
	const struct xrt_vec3 v = {(b->position.x - a->position.x) / dt, (b->position.y - a->position.y) / dt,
	                           (b->position.z - a->position.z) / dt};
	const float k = PSVR2_HT_AHEAD_S * psvr2_ht_ahead_share(sqrtf(v.x * v.x + v.y * v.y + v.z * v.z), from, full);
	p->position.x += v.x * k;
	p->position.y += v.y * k;
	p->position.z += v.z * k;

	struct xrt_quat inv, turn;
	math_quat_invert(&a->orientation, &inv);
	math_quat_rotate(&b->orientation, &inv, &turn);
	if (turn.w < 0.0f) {
		turn.x = -turn.x, turn.y = -turn.y, turn.z = -turn.z, turn.w = -turn.w;
	}
	const float sine = sqrtf(turn.x * turn.x + turn.y * turn.y + turn.z * turn.z);
	if (sine < 1e-5f) {
		return;
	}
	const float speed = 2.0f * atan2f(sine, turn.w) / dt;
	const float half = 0.5f * speed * PSVR2_HT_AHEAD_S *
	                   psvr2_ht_ahead_share(speed, from * PSVR2_HT_AHEAD_TURN, full * PSVR2_HT_AHEAD_TURN);
	const float n = sinf(half) / sine;
	const struct xrt_quat on = {turn.x * n, turn.y * n, turn.z * n, cosf(half)};
	math_quat_rotate(&on, &p->orientation, &p->orientation);
	math_quat_normalize(&p->orientation);
}

/*!
 * Carries the hand from psvr2_ht_glide_get ahead by its own speed over the last three results: it's shown some 55 ms after its
 * picture. Only what moves, so nothing shakes more at rest.
 */
static inline void
psvr2_ht_glide_ahead(const struct psvr2_ht_glide *g, int64_t now, struct xrt_hand_joint_set *out)
{
	if (g->count < 3 || now - g->last_push_ns > PSVR2_HT_GLIDE_MAX_GAP_NS) {
		return;
	}
	const int64_t span = g->ts[g->count - 1] - g->ts[g->count - 3];
	if (span <= 0 || span > PSVR2_HT_GLIDE_MAX_GAP_NS) {
		return;
	}
	const float dt = (float)span / 1e9f;
	const struct xrt_hand_joint_set *a = &g->set[g->count - 3], *b = &g->set[g->count - 1];
	psvr2_ht_ahead_pose(&a->hand_pose.pose, &b->hand_pose.pose, dt, PSVR2_HT_AHEAD_PALM_FROM, PSVR2_HT_AHEAD_PALM_FULL,
	                    &out->hand_pose.pose);
	for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
		psvr2_ht_ahead_pose(&a->values.hand_joint_set_default[j].relation.pose, &b->values.hand_joint_set_default[j].relation.pose, dt,
		                    PSVR2_HT_AHEAD_JOINT_FROM, PSVR2_HT_AHEAD_JOINT_FULL,
		                    &out->values.hand_joint_set_default[j].relation.pose);
	}
}
