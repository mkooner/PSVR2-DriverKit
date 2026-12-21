// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: how many frames a hand must be tracked before it is displayed (no
 *         dependencies: testable).
 * @ingroup tracking
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace xrt::tracking::hand::mercury {

/*!
 * The display gate (A1): a hand stays out of is_active until it has been tracked
 * num_frames_before_display frames (~167 ms at 60 Hz with 10); the count resets on loss. The rationale
 * for 10 is undocumented — the Tier-2 harness sweeps 4/6/8/10 and a default flip needs real footage.
 * The size-learning reader keeps its own hard-coded 10: lowering the display gate must not affect size
 * learning.
 */
struct DisplayGate
{
	uint64_t frames[2] = {0, 0};

	void
	tracked(int hand)
	{
		frames[hand]++;
	}

	void
	lost(int hand)
	{
		frames[hand] = 0;
	}

	bool
	displayable(int hand, size_t min_frames) const
	{
		return frames[hand] >= min_frames;
	}
};

} // namespace xrt::tracking::hand::mercury
