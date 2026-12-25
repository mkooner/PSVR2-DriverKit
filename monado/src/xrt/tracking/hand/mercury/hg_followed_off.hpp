// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: how far MediaPipe's hand is from one followed elsewhere (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <Eigen/Core>

#include <algorithm>
#include <array>
#include <cmath>

namespace xrt::tracking::hand::mercury {

/*!
 * How far (mm, at the hand's distance) MediaPipe's landmarks are from the followed hand's points, both seen from the camera it
 * read them in: @p points in metres, @p dirs directions of any length, @p handedness MediaPipe's "right hand" score.
 *
 * The median over the points one by one. Not when MediaPipe takes the hand for the other one, which it does with a left fist or a
 * curled left hand seen from the thumb's side: it then lays a mirrored hand on it, with the thumb where the little finger is, and
 * its points are 40 to 75 mm from their own on the very hand that's followed (2026-12-25; that hand was held, then dropped). What
 * doesn't depend on which hand it is, is where it is: the middle of the points. Which hand it is, is for the tracker that follows it.
 */
inline float
followed_hand_off_mm(const std::array<Eigen::Vector3f, 21> &points,
                     const std::array<Eigen::Vector3f, 21> &dirs,
                     bool is_right,
                     float handedness)
{
	const auto apart = [](const Eigen::Vector3f &p, const Eigen::Vector3f &d) {
		return 1e3f * p.norm() * std::acos(std::clamp(p.normalized().dot(d.normalized()), -1.0f, 1.0f));
	};
	if ((handedness > 0.5f) != is_right) {
		Eigen::Vector3f p = Eigen::Vector3f::Zero(), d = Eigen::Vector3f::Zero();
		for (int i = 0; i < 21; i++) {
			p += points[i] / 21.0f;
			d += dirs[i].normalized();
		}
		return apart(p, d);
	}
	std::array<float, 21> off;
	for (int i = 0; i < 21; i++) {
		off[i] = apart(points[i], dirs[i]);
	}
	std::nth_element(off.begin(), off.begin() + 10, off.end());
	return off[10];
}

} // namespace xrt::tracking::hand::mercury
