// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Sense controller: how long and how strong a vibration request runs.
 *
 * SteamVR sends short ticks with a duration of 0 (pointing at overlays and the dashboard: hundreds a session at strength
 * 0.1-0.2), and OpenXR apps can ask for XR_MIN_HAPTIC_DURATION; both arrive as XRT_MIN_HAPTIC_DURATION (-1). Added to
 * the time as an unsigned number that was the largest there is, so the vibration never ended, and as SteamVR sends no
 * strength 0 after a tick, the controller kept vibrating lightly until the next request with another strength
 * (2026-12-02, a user: "light vibration on the controller at all times"). Now such a request is one short pulse.
 *
 * @ingroup drv_pssense
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! A request without a duration of its own (0, or XRT_MIN_HAPTIC_DURATION): one pulse this long.
#define PSSENSE_VIBRATION_PULSE_NS (10 * (int64_t)1000000)

//! When a request made at @p now_ns ends. Durations up to INT64_MAX (hello_xr asks for that) don't overflow.
static inline uint64_t
pssense_vibration_end_ns(uint64_t now_ns, int64_t duration_ns)
{
	const uint64_t d = duration_ns > 0 ? (uint64_t)duration_ns : (uint64_t)PSSENSE_VIBRATION_PULSE_NS;
	return UINT64_MAX - now_ns < d ? UINT64_MAX : now_ns + d;
}

//! The controller's strength (0-255) for an amplitude, which is 0 to 1 (more is full, less or not a number is none).
static inline uint8_t
pssense_vibration_amplitude(float amplitude)
{
	if (!(amplitude > 0.0f)) {
		return 0;
	}
	if (amplitude >= 1.0f) {
		return 255;
	}
	return (uint8_t)(amplitude * 255.0f + 0.5f);
}

#ifdef __cplusplus
}
#endif
