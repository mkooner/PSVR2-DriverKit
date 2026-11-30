// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Where a hand's overlay is, and what each eye sees through it.
 *
 * A hand is shown on a square standing at the hand, turned to the head. Each half of its texture holds what one eye sees
 * of the hand through the square (an off-axis projection from that eye), so the hand has its real depth; the square
 * itself is never seen. All in SteamVR's raw tracking universe.
 */
#pragma once

#include "hv_math.hpp"

#include <algorithm>

namespace hv {

struct Square
{
	V centre;
	M3 frame;       //!< X right, Y up, Z toward the head
	float size = 0; //!< metres a side
};

constexpr float kNearestM = 0.08f;

//! False: the hand is too near the eyes (or around them) to be shown.
inline bool
place(const V *points, int count, const V eye[2], V head_up, float margin_m, Square &out)
{
	V lo = points[0], hi = points[0];
	for (int i = 1; i < count; i++) {
		lo = {std::min(lo.x, points[i].x), std::min(lo.y, points[i].y), std::min(lo.z, points[i].z)};
		hi = {std::max(hi.x, points[i].x), std::max(hi.y, points[i].y), std::max(hi.z, points[i].z)};
	}
	const V head = (eye[0] + eye[1]) * 0.5f;
	out.centre = (lo + hi) * 0.5f;
	const V z = unit(head - out.centre);
	V x = cross(head_up, z);
	if (len(x) < 0.05f) { // the hand straight above or below the head: any level direction, the eyes' own
		x = eye[1] - eye[0];
	}
	x = unit(x - z * dot(x, z), {1, 0, 0});
	out.frame = {x, cross(z, x), z};
	float half = 0;
	for (int e = 0; e < 2; e++) {
		const V o = eye[e] - out.centre;
		const float ex = dot(o, x), ey = dot(o, out.frame.y), ez = dot(o, z);
		for (int i = 0; i < count; i++) {
			const V p = points[i] - out.centre;
			const float away = ez - dot(p, z);
			if (ez < kNearestM || away < kNearestM) {
				return false;
			}
			const float k = ez / away;
			half = std::max(half, std::fabs(ex + (dot(p, x) - ex) * k) + margin_m * k);
			half = std::max(half, std::fabs(ey + (dot(p, out.frame.y) - ey) * k) + margin_m * k);
		}
	}
	out.size = 2 * half;
	return half < 1.5f;
}

//! World to Vulkan clip space (y down, depth 0 to 1) for @p eye looking through the square; column-major.
inline void
throughSquare(const Square &s, V eye, float near_m, float far_m, float out[16])
{
	const V o = eye - s.centre;
	const float ex = dot(o, s.frame.x), ey = dot(o, s.frame.y), ez = dot(o, s.frame.z), h = s.size * 0.5f;
	// In the square's frame with the eye at the origin, w = -z; the square's edges at +-h land on +-1.
	const float sx = ez / h, sy = ez / h, ox = ex / h, oy = ey / h;
	const float a = far_m / (near_m - far_m), b = near_m * far_m / (near_m - far_m);
	const V X = s.frame.x, Y = s.frame.y, Z = s.frame.z;
	const V rx = X * sx - Z * ox, ry = (Y * sy - Z * oy) * -1.0f, rz = Z * a, rw = Z * -1.0f;
	const float m[16] = {rx.x, ry.x, rz.x, rw.x, rx.y, ry.y, rz.y, rw.y, rx.z, ry.z, rz.z, rw.z,
	                     -dot(rx, eye), -dot(ry, eye), b - dot(rz, eye), -dot(rw, eye)};
	std::copy(m, m + 16, out);
}

} // namespace hv
