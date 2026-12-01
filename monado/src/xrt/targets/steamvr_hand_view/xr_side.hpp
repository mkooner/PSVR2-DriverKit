// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-xr-models: what's shown on one side, the controller or the hand, and where a controller's model stands.
 */
#pragma once

#include "hv_math.hpp"

#include <algorithm>
#include <cstdint>

namespace hv {

//! A connected controller has its side, also while it isn't seen: no hand then.
class Side
{
public:
	enum class Show
	{
		Nothing,
		Hand,
		Controller,
	};
	static constexpr float kFadeMs = 150;

	//! @p connected: the side's a controller's. @p located: and it is somewhere. @p model: there's one to draw.
	Show
	update(int64_t now, bool connected, bool located, bool model, bool hand_shown)
	{
		const float dt = m_last == 0 ? 0 : std::clamp((now - m_last) * 1e-6f, 0.0f, 100.0f);
		m_last = now;
		const bool on = connected && located && model;
		// Lost, it goes at once: there is no place to show it at. It comes softly.
		opacity = on ? std::min(1.0f, opacity + std::max(dt, 1.0f) / kFadeMs) : 0;
		return on ? Show::Controller : !connected && hand_shown ? Show::Hand : Show::Nothing;
	}

	float opacity = 0; //!< the controller's
private:
	int64_t m_last = 0;
};

//! From a quaternion.
inline M3
turned(float x, float y, float z, float w)
{
	return {{1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)},
	        {2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)},
	        {2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)}};
}

//! The model's root from the OpenXR grip pose: pssense_T_steamvrroot_xrgrip (and Sony's openxr_grip) taken back.
inline void
rootOfGrip(bool left, const M3 &grip, V grip_pos, M3 &root, V &root_pos)
{
	root = grip * turn({1, 0, 0}, -20.6f * 3.14159265f / 180);
	root_pos = grip_pos - root * V{left ? 0.007f : -0.007f, -0.00182941f, 0.1019482f};
}

} // namespace hv
