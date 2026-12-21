// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PSVR2 hand tracking: the hold window and the filter-restart rule as pure timestamp
 *         predicates (no dependencies: testable).
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * The hold window (the locate path): while a query lands within hold_ns after the last found result,
 * the last found hand stands in for it (no velocity: it stays put, possibly glided). hold_ns is the
 * profile's hold_ms in ns (0: hold off). A query for an older time than the last find is not held.
 */
static inline bool
psvr2_ht_hold(int64_t hold_ns, int64_t last_found_ns, int64_t at_ns)
{
	return hold_ns > 0 && last_found_ns != 0 && at_ns - last_found_ns <= hold_ns && at_ns >= last_found_ns;
}

/*
 * The filter restart (smooth_hand): after a gap longer than the hold window plus its 100 ms grace the
 * hand was lost long enough that carrying on from where the filter was would slide it to its new place
 * over many frames — it starts afresh instead (the rationale is in smooth_hand's comment).
 */
static inline bool
psvr2_ht_filter_restart(int64_t last_ns, int64_t ts, int64_t hold_ns)
{
	return last_ns != 0 && ts - last_ns > hold_ns + 100LL * 1000 * 1000;
}
