// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for SteamVR's brightness slider as the headset's brightness (ovrn_brightness.hpp).
 */
#include "ovrn_brightness.hpp"

#include "catch_amalgamated.hpp"

#include <limits>

using namespace ovrn;

TEST_CASE("brightness: SteamVR's slider within the range told to SteamVR")
{
	CHECK(brightness_from_analog_gain(0.5f) == 0.5f);
	CHECK(brightness_from_analog_gain(kAnalogGainMin) == kAnalogGainMin);
	CHECK(brightness_from_analog_gain(kAnalogGainMax) == kAnalogGainMax);
	// SteamVR's own default (default.vrsettings) is 1.3: full brightness, as the headset starts.
	CHECK(brightness_from_analog_gain(1.3f) == kAnalogGainMax);
	CHECK(brightness_from_analog_gain(-0.2f) == kAnalogGainMin);
	CHECK(brightness_from_analog_gain(std::numeric_limits<float>::quiet_NaN()) == kAnalogGainMax);
	CHECK(brightness_from_analog_gain(std::numeric_limits<float>::infinity()) == kAnalogGainMax);
}

TEST_CASE("brightness: the headset's step, as psvr2.c's set_brightness sends it")
{
	CHECK(headset_brightness_step(1.0f) == 31);
	CHECK(headset_brightness_step(0.0f) == 0);
	CHECK(headset_brightness_step(0.5f) == 15); // 15.5, cut down as the uint8_t conversion there does
	CHECK(headset_brightness_step(0.6f) == 18);
	CHECK(headset_brightness_step(2.0f) == 31);
	CHECK(headset_brightness_step(-1.0f) == 0);
}
