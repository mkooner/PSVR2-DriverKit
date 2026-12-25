// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  When hand tracking has all four cameras, and when the bottom pair at full size.
 * @ingroup drv_psvr2
 */
#pragma once

#include "util/u_time.h"

#include <stdbool.h>
#include <stdint.h>

//! One hand, as far as the choice needs it.
struct psvr2_hand_sight
{
	int64_t ns;    //!< Last seen for certain; 0: not at all.
	bool in_full;  //!< The full-size bottom pictures have the whole hand where it is, or went.
	bool in_small; //!< One of the four small pictures does.
	bool up_side;  //!< It's up and to the side, where a top camera has it.
	bool by_top;   //!< A top camera was among those that saw it last.
};

//! A hand not seen for so long has left, and for longer than the second it isn't one that just left.
#define PSVR2_HAND_CAMERAS_GONE_NS (100 * (int64_t)U_TIME_1MS_IN_NS)
#define PSVR2_HAND_CAMERAS_JUST_NS ((int64_t)U_TIME_1S_IN_NS)
//! The top cameras get that second to find it, and stay so long once every hand is back in the full-size pictures' reach.
#define PSVR2_HAND_CAMERAS_BACK_NS (700 * (int64_t)U_TIME_1MS_IN_NS)
//! Four-camera pictures asked for and none came for so long: the room is shown.
#define PSVR2_HAND_CAMERAS_NONE_NS (2 * (int64_t)U_TIME_1S_IN_NS)
//! From the full-size pictures' return to the next change: after a find, and at most.
#define PSVR2_HAND_CAMERAS_WAIT_NS ((int64_t)U_TIME_1S_IN_NS)
#define PSVR2_HAND_CAMERAS_WAIT_MOST_NS (16 * (int64_t)U_TIME_1S_IN_NS)

/*!
 * The headset sends either the bottom pair at full size or all four cameras cropped to 85 degrees, and nothing for 0.25 to 0.5 s
 * at each change (2026-12-24). The cropped ones cut a hand off that is in plain sight: in the 2026-12-25 session at every loss.
 * So it's the full-size pair, and all four only for a hand that has just left it to where a top camera has it.
 *
 * All zero: the full-size pair, nothing known yet.
 */
struct psvr2_hand_cameras
{
	bool all;         //!< All four are asked for.
	int64_t asked_ns; //!< Since then.
	int64_t came_ns;  //!< The first pictures of the kind asked for; 0: none yet.
	int64_t out_ns;   //!< All four: a hand was last seen out of the full-size pictures' reach.
	bool found;       //!< All four: a top camera has seen a hand.
	int64_t wait_ns;  //!< Full size: no change for so long.
};

static inline bool
psvr2_hand_cameras_ask(struct psvr2_hand_cameras *c, bool all, int64_t ts)
{
	c->all = all;
	c->asked_ns = ts;
	c->came_ns = 0;
	c->found = false;
	return all;
}

/*!
 * After each moment's pictures of @p ts, @p full: whether they're the full-size pair. @p hands: left, right. True: all four are wanted.
 */
static inline bool
psvr2_hand_cameras_choose(struct psvr2_hand_cameras *c, const struct psvr2_hand_sight hands[2], bool full, int64_t ts)
{
	if (full == c->all) { // the other kind still, or again
		if (!c->all || ts - c->asked_ns <= PSVR2_HAND_CAMERAS_NONE_NS) {
			return c->all;
		}
		c->wait_ns = c->came_ns != 0 ? PSVR2_HAND_CAMERAS_WAIT_NS : c->wait_ns;
		return psvr2_hand_cameras_ask(c, false, ts);
	}
	if (c->came_ns == 0) {
		c->came_ns = c->out_ns = ts;
	}
	// Not seen now, and seen a moment ago: the time without pictures doesn't count for one that was there when all four were asked for.
	bool gone[2], just[2];
	for (int h = 0; h < 2; h++) {
		const bool there = !full && hands[h].ns < c->came_ns && c->asked_ns - hands[h].ns < PSVR2_HAND_CAMERAS_JUST_NS;
		const int64_t from = there ? c->came_ns : hands[h].ns;
		gone[h] = hands[h].ns == 0 || ts - from >= PSVR2_HAND_CAMERAS_GONE_NS;
		just[h] = hands[h].ns != 0 && ts - from < PSVR2_HAND_CAMERAS_JUST_NS;
	}
	if (full) {
		if (ts - c->came_ns < c->wait_ns) {
			return false;
		}
		for (int h = 0; h < 2; h++) {
			const bool left = gone[h] && just[h] && hands[h].up_side && !hands[h].in_full;
			if (left && (gone[1 - h] || hands[1 - h].in_small)) {
				return psvr2_hand_cameras_ask(c, true, ts);
			}
		}
		return false;
	}
	bool looking = false, lost = false;
	for (int h = 0; h < 2; h++) {
		const bool seen = hands[h].ns >= c->came_ns && !gone[h];
		c->found = c->found || (seen && hands[h].by_top);
		c->out_ns = seen && !hands[h].in_full ? ts : c->out_ns;
		looking = looking || (just[h] && !hands[h].in_full);
		lost = lost || (gone[h] && just[h] && hands[h].in_full && !hands[h].in_small);
	}
	if (!lost && (looking || ts - c->out_ns < PSVR2_HAND_CAMERAS_BACK_NS)) {
		return true;
	}
	const int64_t twice = 2 * (c->wait_ns > PSVR2_HAND_CAMERAS_WAIT_NS ? c->wait_ns : PSVR2_HAND_CAMERAS_WAIT_NS);
	c->wait_ns = c->found                                   ? PSVR2_HAND_CAMERAS_WAIT_NS
	             : twice < PSVR2_HAND_CAMERAS_WAIT_MOST_NS ? twice
	                                                       : PSVR2_HAND_CAMERAS_WAIT_MOST_NS;
	return psvr2_hand_cameras_ask(c, false, ts);
}
