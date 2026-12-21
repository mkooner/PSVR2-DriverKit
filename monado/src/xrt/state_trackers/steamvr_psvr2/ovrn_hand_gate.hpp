// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Which hand features stay up: aim, the dashboard laser, poke and the palm-pinch menu gate on
 *         the palm and the wrist only (A3/4a), not on the per-finger joint flags the skeleton
 *         degrades on.
 * @ingroup st_ovrn
 */
#pragma once

#include "ovrn_backend.hpp"
#include "ovrn_hand_joints.hpp"

namespace ovrn {

/*
 * The features keep working while the palm (0) and the wrist (1) are valid, whatever the finger
 * joints say: 4b (MERCURY_JOINT_FLAGS) may clear a doubted fingertip's flags and the laser, poke
 * and menu must stay up (the design's decision 2). Dormant today — Mercury sets all four relation
 * flags uniformly (zldtt), so every gate already implied palm and wrist valid whenever the hand
 * was active. Callers have established the hand is active (updateInputs' joint_valid[0] gate);
 * this is the per-feature validity, not the hand's.
 */
inline bool
features_up(const HandJoints &j)
{
	return j.joint_valid[0] && j.joint_valid[1];
}

inline bool
features_up(const skel::Joints &in)
{
	return in.valid[0] && in.valid[1];
}

} // namespace ovrn
