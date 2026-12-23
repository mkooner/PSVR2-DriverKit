// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Whether what the detector found in two cameras can be one hand.
 * @ingroup tracking
 */
#pragma once

#include <Eigen/Core>

#include <cmath>

namespace xrt::tracking::hand::mercury {

//! Closer than this to the first camera, or further than an arm reaches, it's no hand of the wearer's (m).
constexpr float kPairNear = 0.05f, kPairFar = 1.7f;
//! How far the two boxes' centres can be from one point: a hand's width (m).
constexpr float kPairApart = 0.10f;

/*!
 * @p a is the direction of the find in the first camera, @p b that in the second, seen from @p b_from (all in the first camera's
 * axes). True when the two lines pass within a hand's width of each other in front of both cameras. With cameras that look
 * 117 degrees apart they hardly ever do: a hand in one and something else in the other were joined to one hand, which
 * fits neither, and thrown away with every picture.
 */
inline bool
can_be_one_hand(Eigen::Vector3f a, Eigen::Vector3f b, const Eigen::Vector3f &b_from)
{
	a.normalize();
	b.normalize();
	const auto apart = [&](float s) {
		const Eigen::Vector3f p = a * s - b_from;
		const float t = std::fmax(p.dot(b), kPairNear); // the nearest place in front of the second camera
		return (p - b * t).norm();
	};
	// In steps of 4% of the distance: the lines are at most that much further apart between two of them.
	for (float s = kPairNear; s <= kPairFar; s *= 1.04f) {
		if (apart(s) <= kPairApart) {
			return true;
		}
	}
	return false;
}

} // namespace xrt::tracking::hand::mercury
