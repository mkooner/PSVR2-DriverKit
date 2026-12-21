// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PSVR2 hand tracking: how much Mercury's fit error for a result should doubt it (no
 *         dependencies: testable).
 * @ingroup drv_psvr2
 */
#pragma once

#include <math.h>

/*
 * How far to follow this result, from how much the cameras disagree with one hand on it (Mercury's fit
 * error). 2026-12-04 14:08 headset session, still hands: before a drawn-wrist kick (> 1.5 mm) the
 * frame's fit error had a median of 0.11-0.12 and was above 0.12 half the time, against 0.024-0.036 and
 * 3-13 % in calm moments (one camera's landmarks jumped, the fit couldn't match both cameras, the hand
 * kicked one or two results later). Full trust to 0.06, then 0.06 / error (0.5 at 0.12), at least 0.3.
 * Faded out with the hand's speed (none from 0.8 m/s): the fit error rises in fast moves too, and
 * without the fade the lag in moves over 30 cm/s grew (worst 10 %: +3-15 mm); with it, on the
 * 2026-12-04 sessions' raw results, the still hand's kicks over 1 mm fell 28-56 % (left 60 -> 43,
 * right 49 -> 26 at 14:08) with that lag unchanged (+0.2 mm, one case +2.9).
 * PSVR2_HT_FIT_TRUST gates the call site (smooth_hand), not this function.
 */
static inline float
psvr2_ht_fit_trust(float fit_error, float speed_pos)
{
	if (!(fit_error > 0.06f)) {
		return 1.0f;
	}
	const float doubt = 1.0f - fmaxf(0.3f, 0.06f / fit_error);
	return 1.0f - doubt * fmaxf(0.0f, 1.0f - speed_pos / 0.8f);
}
