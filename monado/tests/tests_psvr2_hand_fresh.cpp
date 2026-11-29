// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the age limit on hand tracking results (psvr2_hand_fresh.h).
 */
#include "psvr2_hand_fresh.h"

#include "catch_amalgamated.hpp"

static constexpr int64_t kMs = 1000 * 1000;
static constexpr int64_t kT = 1000000 * kMs;

TEST_CASE("Hand result age: normal and slow tracking, and prediction, count as fresh")
{
	for (int64_t age : {0, 17, 33, 66, 100, 250}) {
		CHECK(psvr2_ht_result_fresh(kT + age * kMs, kT));
	}
	CHECK(psvr2_ht_result_fresh(kT - 20 * kMs, kT)); // asked for a moment before the newest result
}

TEST_CASE("Hand result age: a tracker that stopped doesn't leave a hand valid")
{
	CHECK_FALSE(psvr2_ht_result_fresh(kT + 251 * kMs, kT));
	CHECK_FALSE(psvr2_ht_result_fresh(kT + 60000 * kMs, kT));
}

TEST_CASE("Hand result age: no result yet isn't a result")
{
	CHECK_FALSE(psvr2_ht_result_fresh(kT, 0));
}
