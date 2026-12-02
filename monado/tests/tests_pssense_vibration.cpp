// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for how long and how strong a Sense controller vibration runs (pssense_vibration.h).
 */
#include "pssense/pssense_vibration.h"

#include "xrt/xrt_defines.h"

#include "catch_amalgamated.hpp"

#include <cmath>
#include <cstdint>
#include <limits>

TEST_CASE("Sense vibration: a request without a duration of its own is one short pulse, not one that never ends")
{
	const uint64_t now = 5000000000ull;
	// XRT_MIN_HAPTIC_DURATION (-1): SteamVR's ticks (duration 0) and XR_MIN_HAPTIC_DURATION. Added as unsigned it was
	// the largest number there is: the vibration never ended.
	CHECK(pssense_vibration_end_ns(now, XRT_MIN_HAPTIC_DURATION) == now + PSSENSE_VIBRATION_PULSE_NS);
	CHECK(pssense_vibration_end_ns(now, 0) == now + PSSENSE_VIBRATION_PULSE_NS);
	CHECK(PSSENSE_VIBRATION_PULSE_NS == 10000000);
}

TEST_CASE("Sense vibration: a duration runs that long, the longest there is doesn't overflow")
{
	const uint64_t now = 5000000000ull;
	CHECK(pssense_vibration_end_ns(now, 250000000) == now + 250000000);
	CHECK(pssense_vibration_end_ns(now, std::numeric_limits<int64_t>::max()) ==
	      now + (uint64_t)std::numeric_limits<int64_t>::max());
	CHECK(pssense_vibration_end_ns(UINT64_MAX - 5, 100) == UINT64_MAX);
}

TEST_CASE("Sense vibration: strength 0 to 1 as 0 to 255; more is full, less or not a number is none")
{
	CHECK(pssense_vibration_amplitude(0.0f) == 0);
	CHECK(pssense_vibration_amplitude(0.1f) == 26);
	CHECK(pssense_vibration_amplitude(0.5f) == 128);
	CHECK(pssense_vibration_amplitude(1.0f) == 255);
	CHECK(pssense_vibration_amplitude(1.8f) == 255); // SteamVR sent 1.80: (uint8_t)459 is undefined
	CHECK(pssense_vibration_amplitude(-0.5f) == 0);
	CHECK(pssense_vibration_amplitude(std::nanf("")) == 0);
}
