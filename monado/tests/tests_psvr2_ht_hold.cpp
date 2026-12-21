// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the hold rules (psvr2_ht_hold.h): when a lost hand stands in within its hold
 *         window, and when the filter must start afresh. Values pinned from the shipped smooth_hand
 *         and locate code; 300 ms is the shipped profile default.
 */
#include "catch_amalgamated.hpp"

#include "psvr2_ht_hold.h"

namespace {
constexpr int64_t kMs = 1000000LL;
constexpr int64_t kHoldNs = 300 * kMs; // the shipped profile default (hold_ms = 300)
constexpr int64_t kGrace = 100 * kMs;  // the filter restart's 100 ms grace
}

TEST_CASE("hold: a query within the hold window stands the hand in, the boundary included")
{
	const int64_t last = 1000 * kMs;
	CHECK(psvr2_ht_hold(kHoldNs, last, last));                 // the same instant
	CHECK(psvr2_ht_hold(kHoldNs, last, last + kHoldNs));       // exactly at the boundary: held
	CHECK(!psvr2_ht_hold(kHoldNs, last, last + kHoldNs + 1));  // one ns past: not held
	CHECK(!psvr2_ht_hold(kHoldNs, last, last - 1));            // a query for an older time: not held
	CHECK(!psvr2_ht_hold(kHoldNs, 0, last + 1));               // never found: not held
	CHECK(!psvr2_ht_hold(0, last, last + 1));                  // hold disabled: not held
}

TEST_CASE("filter restart: only past the hold window plus its 100 ms grace")
{
	const int64_t last = 5000 * kMs;
	CHECK(!psvr2_ht_filter_restart(last, last, kHoldNs));                       // the same instant
	CHECK(!psvr2_ht_filter_restart(last, last + kHoldNs + kGrace, kHoldNs));    // exactly at: no restart
	CHECK(psvr2_ht_filter_restart(last, last + kHoldNs + kGrace + 1, kHoldNs)); // one ns past: restart
	CHECK(!psvr2_ht_filter_restart(last, last + kHoldNs, kHoldNs));             // inside the window: no restart
	CHECK(!psvr2_ht_filter_restart(0, last, kHoldNs));                          // the filter's first step: no restart
}
