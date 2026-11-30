// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the controllers' charge as SteamVR is told it (ovrn_battery.hpp).
 */
#include "ovrn_battery.hpp"

#include "catch_amalgamated.hpp"

using namespace ovrn;

namespace {
constexpr int64_t s = 1000000000;
}

TEST_CASE("battery: told as soon as it's known, then only when it changes")
{
	Battery b;
	CHECK_FALSE(b.update(1 * s, {}));
	CHECK(b.update(2 * s, {true, false, 0.85f}));
	CHECK(b.told.charge == 0.85f);
	for (int i = 3; i < 100; i++) {
		CHECK_FALSE(b.update(i * s, {true, false, 0.85f}));
	}
	CHECK_FALSE(b.update(100 * s, {true, false, 0.75f}));
	CHECK_FALSE(b.update(104 * s, {true, false, 0.75f}));
	CHECK(b.update(106 * s, {true, false, 0.75f}));
	CHECK(b.told.charge == 0.75f);
	CHECK_FALSE(b.update(107 * s, {true, false, 0.75f}));
}

TEST_CASE("battery: wavering between two steps says nothing, charging is told at once")
{
	Battery b;
	b.update(1 * s, {true, false, 0.55f});
	for (int i = 2; i < 200; i++) {
		CHECK_FALSE(b.update(i * s, {true, false, i % 2 ? 0.55f : 0.45f}));
	}
	CHECK(b.update(200 * s, {true, true, 0.45f}));
	CHECK(b.told.charging);
	CHECK(b.told.charge == 0.45f);
	CHECK(b.update(201 * s, {true, false, 0.45f}));
}

TEST_CASE("battery: nothing known or nonsense keeps what was told")
{
	Battery b;
	for (float f : {-0.1f, 1.2f, NAN}) {
		CHECK_FALSE(b.update(1 * s, {true, false, f}));
	}
	CHECK_FALSE(b.told.known);
	b.update(2 * s, {true, false, 1.0f});
	CHECK_FALSE(b.update(60 * s, {}));
	CHECK(b.told.known);
	CHECK(b.told.charge == 1.0f);
	// A change that began before a gap starts over after it.
	CHECK_FALSE(b.update(61 * s, {true, false, 0.95f}));
	CHECK_FALSE(b.update(62 * s, {}));
	CHECK_FALSE(b.update(70 * s, {true, false, 0.95f}));
	CHECK(b.update(76 * s, {true, false, 0.95f}));
}
