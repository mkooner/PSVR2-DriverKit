// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the display gate: how many frames a hand must be tracked before it is shown
 *         (hg_display_gate.hpp). The gate values 4/6/8/10 are the Tier-2 harness's sweep range.
 */
#include "catch_amalgamated.hpp"

#include "hg_display_gate.hpp"

using namespace xrt::tracking::hand::mercury;

TEST_CASE("gate: displays at exactly min_frames tracked, not before")
{
	for (const size_t n : {4, 6, 8, 10}) {
		DisplayGate g;
		for (size_t k = 0; k <= n + 1; k++) {
			g.tracked(0);
			CHECK(g.displayable(0, n) == (k + 1 >= n));
		}
	}
}

TEST_CASE("gate: loss resets the count")
{
	DisplayGate g;
	for (int i = 0; i < 10; i++) {
		g.tracked(0);
	}
	CHECK(g.displayable(0, 10));
	g.lost(0);
	CHECK(!g.displayable(0, 10));
	for (int i = 0; i < 9; i++) {
		g.tracked(0);
	}
	CHECK(!g.displayable(0, 10));
	g.tracked(0);
	CHECK(g.displayable(0, 10));
}

TEST_CASE("gate: hands are independent")
{
	DisplayGate g;
	for (int i = 0; i < 12; i++) {
		g.tracked(0);
	}
	CHECK(g.displayable(0, 10));
	CHECK(!g.displayable(1, 10));
	g.tracked(1);
	CHECK(!g.displayable(1, 10));
}
