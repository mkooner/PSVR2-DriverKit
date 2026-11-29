// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: how much each joint of each camera counts in the 3D fit (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <algorithm>

namespace xrt::tracking::hand::mercury {

/*!
 * A joint the two cameras place differently is wrong in at least one of them (a fingertip behind the palm, mostly): the
 * finger jumped in 11-21% of such frames, 2-5% of the others (2026-11-28 recordings). Full trust while the rays pass
 * within kAgreeM, less beyond, never none: what's left over is held by the last frame.
 */
struct JointTrust
{
	static constexpr float kAgreeM = 0.004f;
	static constexpr float kScaleM = 0.008f;
	static constexpr float kLeast = 0.3f;

	//! @p miss how far the two cameras' rays to the joint pass each other by (m); negative: not known.
	static float
	agreement(float miss)
	{
		if (!(miss > kAgreeM)) {
			return 1.0f;
		}
		const float x = (miss - kAgreeM) / kScaleM;
		return std::max(kLeast, 1.0f / (1.0f + x * x));
	}

	//! @p presence how sure MediaPipe is of the hand in that camera; 0.5 is where a camera is dropped.
	static float
	camera(float presence)
	{
		return std::clamp(0.5f + (presence - 0.5f) * 1.25f, 0.5f, 1.0f);
	}
};

} // namespace xrt::tracking::hand::mercury
