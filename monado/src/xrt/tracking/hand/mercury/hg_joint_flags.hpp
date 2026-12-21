// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: which joints the stereo agreement may invalidate, and when (A3/4b;
 *         no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include "hg_joint_map.hpp"
#include "hg_joint_trust.hpp"

namespace xrt::tracking::hand::mercury {

/*
 * The stereo-array index of keypoint (f, c): the enumeration hand_joint_set_to_eigen_21 walks and
 * apply_joint_trust_flags reads — keypoint 0 is the wrist, then per finger f and mapping column c
 * (1-4): 1 + f*4 + (c-1). The single source both share, so the hook and the fit can never drift on
 * which joint's miss clears which flags.
 */
inline int
stereo_keypoint(int f, int c)
{
	return 1 + f * 4 + (c - 1);
}

/*
 * The joints stereo observes and may invalidate: the 21-keypoint mapping's finger joints (each row's
 * columns 1-4 of joints_5x5_to_26) — 20 of them. Never thresholded: the palm (0), the wrist (1: the
 * skeleton drops the whole hand when it is invalid — ovrn_hand_joints.hpp's convert) and the four
 * metacarpals (6, 11, 16, 21: no stereo measurement of their own — the design's decision 5).
 */
inline bool
thresholdable(enum xrt_hand_joint j)
{
	for (int f = 0; f < 5; f++) {
		for (int c = 1; c < 5; c++) {
			if (joints_5x5_to_26[f][c] == j) {
				return true;
			}
		}
	}
	return false;
}

/*
 * Clear a joint's validity flags when its two cameras' meeting is valid and their agreement is below
 * @p min_agreement (JointTrust's scale: 1.0 full, 0.3 the floor — the floor never clears, the < is
 * strict). No meeting this frame: kept (no evidence, decision 5).
 */
inline bool
clears_flags(bool meeting_valid, float miss, float min_agreement)
{
	return meeting_valid && JointTrust::agreement(miss) < min_agreement;
}

} // namespace xrt::tracking::hand::mercury
