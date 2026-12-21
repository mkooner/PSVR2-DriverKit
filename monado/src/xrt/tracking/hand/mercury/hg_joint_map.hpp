// Copyright 2023, Moshi Turner <moshiturner@protonmail.com>
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: the 21-keypoint to 26-joint mapping, moved out of hg_sync.hpp
 *         (values and order verbatim; added there in e9f79c45b) so the per-joint flag decision
 *         (hg_joint_flags.hpp) can be tested without the heavy header (no models, no OpenCV:
 *         testable). Row = finger, column 0 = the wrist (thumb row) or the metacarpal, columns 1-4
 *         = the finger's four mapped keypoints' joints.
 * @ingroup tracking
 */
#pragma once

#include "xrt/xrt_defines.h"

namespace xrt::tracking::hand::mercury {

constexpr enum xrt_hand_joint joints_5x5_to_26[5][5] = {
	{
		XRT_HAND_JOINT_WRIST,
		XRT_HAND_JOINT_THUMB_METACARPAL,
		XRT_HAND_JOINT_THUMB_PROXIMAL,
		XRT_HAND_JOINT_THUMB_DISTAL,
		XRT_HAND_JOINT_THUMB_TIP,
	},
	{
		XRT_HAND_JOINT_INDEX_METACARPAL,
		XRT_HAND_JOINT_INDEX_PROXIMAL,
		XRT_HAND_JOINT_INDEX_INTERMEDIATE,
		XRT_HAND_JOINT_INDEX_DISTAL,
		XRT_HAND_JOINT_INDEX_TIP,
	},
	{
		XRT_HAND_JOINT_MIDDLE_METACARPAL,
		XRT_HAND_JOINT_MIDDLE_PROXIMAL,
		XRT_HAND_JOINT_MIDDLE_INTERMEDIATE,
		XRT_HAND_JOINT_MIDDLE_DISTAL,
		XRT_HAND_JOINT_MIDDLE_TIP,
	},
	{
		XRT_HAND_JOINT_RING_METACARPAL,
		XRT_HAND_JOINT_RING_PROXIMAL,
		XRT_HAND_JOINT_RING_INTERMEDIATE,
		XRT_HAND_JOINT_RING_DISTAL,
		XRT_HAND_JOINT_RING_TIP,
	},
	{
		XRT_HAND_JOINT_LITTLE_METACARPAL,
		XRT_HAND_JOINT_LITTLE_PROXIMAL,
		XRT_HAND_JOINT_LITTLE_INTERMEDIATE,
		XRT_HAND_JOINT_LITTLE_DISTAL,
		XRT_HAND_JOINT_LITTLE_TIP,
	},
};

} // namespace xrt::tracking::hand::mercury
