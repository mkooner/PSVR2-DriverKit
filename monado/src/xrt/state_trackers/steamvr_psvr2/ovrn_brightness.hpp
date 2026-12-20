// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  SteamVR's brightness slider as the headset's brightness. Plain logic, tested on its own.
 *
 * The driver tells SteamVR the display has a brightness control (Prop_DisplaySupportsAnalogGain_Bool, with the range
 * below), so SteamVR shows its slider and keeps the choice as steamvr/analogGain. Putting it on the headset is the
 * driver's job (Valve's Index driver does the same: "Set index backlight gain"); SteamVR's own default is 1.3, above
 * the range, so values are clamped into it.
 * @ingroup st_ovrn
 */
#pragma once

#include <algorithm>
#include <cmath>

namespace ovrn {

//! The range told to SteamVR (Prop_DisplayMinAnalogGain_Float / Prop_DisplayMaxAnalogGain_Float).
constexpr float kAnalogGainMin = 0.0f;
constexpr float kAnalogGainMax = 1.0f;

//! The PS VR2's brightness steps above 0 (psvr2.c set_brightness: brightness x 31, 0 to 31).
constexpr int kHeadsetBrightnessSteps = 31;

//! SteamVR's steamvr/analogGain as the headset's brightness (0 to 1); full brightness for a value that isn't a number.
inline float
brightness_from_analog_gain(float gain)
{
	if (!std::isfinite(gain)) {
		return kAnalogGainMax;
	}
	return std::clamp(gain, kAnalogGainMin, kAnalogGainMax);
}

//! The headset's step for a brightness, as psvr2.c's set_brightness sends it (for the log).
inline int
headset_brightness_step(float brightness)
{
	return (int)std::clamp(brightness * (float)kHeadsetBrightnessSteps, 0.0f, (float)kHeadsetBrightnessSteps);
}

} // namespace ovrn
