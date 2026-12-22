// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: what the headset says about its own head tracking (SLAM), and whether its positions still come in.
 *
 * Only watches, for the log: nothing here changes a pose, except that a position that stands still is reported (stuck), which
 * the driver then doesn't take for a position. The state's bytes in the 512 byte record are read as Sony's driver reads them;
 * what the values mean on a headset is still to be confirmed (2026-12-22), so they're logged and not acted on.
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
	w->not_tracking += s.state[0] != 3 ? 1 : 0;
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
