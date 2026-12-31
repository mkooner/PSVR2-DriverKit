// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: what the headset says about its own head tracking (SLAM), and whether its positions still come in.
 *
 * The state's bytes in the 512 byte record are read as Sony's driver reads them. A position is only one while the headset
 * tracks (psvr2_slam_tracked): without enough to see it guesses on from its motion sensors, and that guess slides away.
 *
 * Self contained, for the tests.
 * @ingroup drv_psvr2
 */
#pragma once

#include "util/u_time.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

//! The same position this many times in a row isn't one: 15372 worn poses in four recordings never had it twice (60 a second).
#define PSVR2_SLAM_STUCK_COUNT 6

struct psvr2_slam_state
{
	uint16_t version;     //!< of the record, 0x0141 on firmware 06000102
	uint8_t state[3];     //!< bytes 0x0C-0x0E; the first is 3 while tracking
	uint8_t restarts;     //!< 0x1E0: counts the tracking's restarts
	uint8_t six_dof;      //!< 0x1E1: 0 = no position tracking
	uint32_t map;         //!< 0x1E4: the map in use, 0xFFFFFFFF = none
};

struct psvr2_slam_watch
{
	bool have;
	struct psvr2_slam_state now;
	uint32_t raw_position[3];
	uint32_t same;          //!< how often the position came again unchanged
	timepoint_ns last_ts;
	// Since the last report:
	timepoint_ns since;
	uint32_t poses, not_tracking, stuck_poses;
	time_duration_ns longest_gap;
	float low[3], high[3];
};

static inline void
psvr2_slam_state_read(const uint8_t record[512], struct psvr2_slam_state *out)
{
	out->version = (uint16_t)(record[0x02] | record[0x03] << 8);
	memcpy(out->state, record + 0x0C, sizeof(out->state));
	out->restarts = record[0x1E0];
	out->six_dof = record[0x1E1];
	out->map = (uint32_t)record[0x1E4] | (uint32_t)record[0x1E5] << 8 | (uint32_t)record[0x1E6] << 16 |
	           (uint32_t)record[0x1E7] << 24;
}

/*!
 * Whether the headset tracked this position, as Sony's driver decides it (2026-12-25, its reader of the record): it takes no
 * other for a position and goes on from the motion sensors.
 */
static inline bool
psvr2_slam_tracked(const struct psvr2_slam_state *s)
{
	return s->state[0] == 3 || s->state[2] == 1 || s->state[1] == 5;
}

/*!
 * One record at @p ts (headset clock). Returns whether the headset's state changed (or came for the first time), with the one
 * before in @p out_before.
 */
static inline bool
psvr2_slam_watch_push(struct psvr2_slam_watch *w, timepoint_ns ts, const uint8_t record[512], struct psvr2_slam_state *out_before)
{
	struct psvr2_slam_state s;
	psvr2_slam_state_read(record, &s);
	*out_before = w->now;
	const bool changed = !w->have || memcmp(s.state, w->now.state, sizeof(s.state)) != 0 ||
	                     s.restarts != w->now.restarts || s.six_dof != w->now.six_dof || s.map != w->now.map;

	uint32_t raw[3];
	float p[3];
	memcpy(raw, record + 0x10, sizeof(raw));
	memcpy(p, record + 0x10, sizeof(p));
	w->same = w->have && memcmp(raw, w->raw_position, sizeof(raw)) == 0 ? w->same + 1 : 0;
	memcpy(w->raw_position, raw, sizeof(raw));

	if (w->poses == 0) {
		w->since = ts;
		memcpy(w->low, p, sizeof(p));
		memcpy(w->high, p, sizeof(p));
	}
	if (w->have && ts - w->last_ts > w->longest_gap) {
		w->longest_gap = ts - w->last_ts;
	}
	for (int i = 0; i < 3; i++) {
		w->low[i] = fminf(w->low[i], p[i]);
		w->high[i] = fmaxf(w->high[i], p[i]);
	}
	w->poses++;
	w->not_tracking += !psvr2_slam_tracked(&s) ? 1 : 0;
	w->stuck_poses += w->same >= PSVR2_SLAM_STUCK_COUNT ? 1 : 0;
	w->last_ts = ts;
	w->now = s;
	w->have = true;
	return changed;
}

//! The position stands still while records go on coming: it isn't being tracked.
static inline bool
psvr2_slam_watch_stuck(const struct psvr2_slam_watch *w)
{
	return w->same >= PSVR2_SLAM_STUCK_COUNT;
}

//! Tracking away for longer than this: where the headset has the position then is no longer where it had it before.
#define PSVR2_SLAM_AWAY_NS (500 * U_TIME_1MS_IN_NS)

/*!
 * Two tracked records at most this far apart (up to 3 records missed between them, with jitter) are tracking. Worn, the
 * headset often tracks only every second record for most of a second, and misses are 1 to 3 records long (4 record gaps:
 * 4 x 16.7 ms, at most 4 x 18 ms in the logs). On a table it tracks about 1 in 16 and slides between them (2026-12-25,
 * 15:00, 15:01 and 17:53).
 */
#define PSVR2_SLAM_TOGETHER_NS (80 * U_TIME_1MS_IN_NS)

/*!
 * A session that began on a position the headset didn't track (one left from the session before) starts anew once it does
 * and its world stands still: for PSVR2_SLAM_SETTLED_NS no tracked position further from the last one than a head goes.
 * 2026-12-30 21:17: a first position 1.17 m up, tracking 35 ms later, and its world still moved 0.4, 0.85 and 0.25 m in
 * the next three tenths of a second, all marked as tracked. The floor stayed 1.1 m wrong for the session.
 */
#define PSVR2_SLAM_SETTLED_NS (500 * U_TIME_1MS_IN_NS)
#define PSVR2_SLAM_HEAD_M_S 2.0f

/*!
 * Takes the headset's positions only while it tracks. When the tracking was away or restarted, or the session began before
 * it tracked, the headset's world may be somewhere else: the position goes on from where the head is, and the difference
 * stays.
 */
struct psvr2_slam_latch
{
	bool have;            //!< a first position: where the session begins
	timepoint_ns seen_ts; //!< of the last tracked record, taken or not
	uint8_t restarts;     //!< at the last position taken
	timepoint_ns last_ts; //!< of the last position taken
	float offset[3];      //!< headset's world to ours
	uint32_t latches;     //!< how often it changed

	bool settling;            //!< began on a position that wasn't tracked: none is taken until the headset's world stands still
	timepoint_ns still_since; //!< settling: since when it does, 0 = not yet
	float still_at[3];        //!< settling: the last tracked position, as the headset has it
};

//! While settling, one tracked record: whether the headset's world has stood still for long enough.
static inline bool
psvr2_slam_latch_settled(struct psvr2_slam_latch *l, timepoint_ns ts, time_duration_ns since_last, bool together, const float position[3])
{
	const float d[3] = {position[0] - l->still_at[0], position[1] - l->still_at[1], position[2] - l->still_at[2]};
	const float moved = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	const bool still = together && moved <= PSVR2_SLAM_HEAD_M_S * (float)time_ns_to_s(since_last);
	memcpy(l->still_at, position, sizeof(l->still_at));
	if (!still || l->still_since == 0) {
		l->still_since = ts;
		return false;
	}
	return ts - l->still_since >= PSVR2_SLAM_SETTLED_NS;
}

/*!
 * One record: @p position as the headset has it, in our space, @p ours where the head is without it. Changes @p position to
 * the one to use and returns true, or returns false: not one. A tracked record alone among others isn't tracking.
 */
static inline bool
psvr2_slam_latch_push(struct psvr2_slam_latch *l,
                      timepoint_ns ts,
                      const struct psvr2_slam_state *s,
                      bool stuck,
                      const float ours[3],
                      float position[3])
{
	const bool tracked = !stuck && psvr2_slam_tracked(s);
	const time_duration_ns since_last = ts - l->seen_ts;
	const bool together = l->seen_ts != 0 && since_last <= PSVR2_SLAM_TOGETHER_NS;
	if (tracked) {
		l->seen_ts = ts;
	}
	if (!l->have) {
		l->settling = !tracked;
	} else if (l->settling && !(tracked && psvr2_slam_latch_settled(l, ts, since_last, together, position))) {
		return false;
	} else if (!(tracked && together)) {
		return false;
	}
	if (l->have && (l->settling || s->restarts != l->restarts || ts - l->last_ts > PSVR2_SLAM_AWAY_NS)) {
		for (int i = 0; i < 3; i++) {
			l->offset[i] = ours[i] - position[i];
		}
		l->latches++;
		l->settling = false;
	}
	l->have = true;
	l->restarts = s->restarts;
	l->last_ts = ts;
	for (int i = 0; i < 3; i++) {
		position[i] += l->offset[i];
	}
	return true;
}

//! After a report: counts from here.
static inline void
psvr2_slam_watch_restart_report(struct psvr2_slam_watch *w)
{
	w->poses = w->not_tracking = w->stuck_poses = 0;
	w->longest_gap = 0;
}

#ifdef __cplusplus
}
#endif
