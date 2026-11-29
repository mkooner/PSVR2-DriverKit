// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Whether the hand tracker's newest result still says something about the hand now.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

//! Older than this, a result is from a tracker that stopped (camera stalled or turned off), not from a slow frame
//! (about 30 ms while a hand is searched for, 60 ms for the slowest seen).
#define PSVR2_HT_MAX_RESULT_AGE_NS (250LL * 1000 * 1000)

static inline bool
psvr2_ht_result_fresh(int64_t at_ns, int64_t result_ns)
{
	return result_ns != 0 && at_ns - result_ns <= PSVR2_HT_MAX_RESULT_AGE_NS;
}
