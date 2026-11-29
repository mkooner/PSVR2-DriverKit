// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: where the two cameras' rays to a joint meet, and how well (no models, no OpenCV:
 *         testable).
 * @ingroup tracking
 */
#pragma once

#include <cmath>

namespace xrt::tracking::hand::mercury {

struct Ray
{
	float o[3]; //!< where it starts
	float d[3]; //!< its direction, any length
};

struct Meeting
{
	bool valid = false; //!< in front of both cameras, and the rays aren't (nearly) parallel
	float p[3] = {0, 0, 0};
	float miss = 0; //!< how far the rays pass each other by (m)
};

//! The middle of the shortest line between two rays.
inline Meeting
meet(const Ray &a, const Ray &b)
{
	Meeting m;
	double u[3], v[3], w[3], lu = 0, lv = 0;
	for (int i = 0; i < 3; i++) {
		u[i] = a.d[i], v[i] = b.d[i], w[i] = (double)a.o[i] - b.o[i];
		lu += u[i] * u[i], lv += v[i] * v[i];
	}
	if (!(lu > 1e-12) || !(lv > 1e-12)) {
		return m;
	}
	lu = std::sqrt(lu), lv = std::sqrt(lv);
	double uv = 0, uw = 0, vw = 0;
	for (int i = 0; i < 3; i++) {
		u[i] /= lu, v[i] /= lv;
		uv += u[i] * v[i], uw += u[i] * w[i], vw += v[i] * w[i];
	}
	const double den = 1.0 - uv * uv;
	if (!(den > 1e-5)) {
		return m;
	}
	const double s = (uv * vw - uw) / den, t = (vw - uv * uw) / den;
	if (!(s > 0.03) || !(t > 0.03)) {
		return m;
	}
	double miss = 0;
	for (int i = 0; i < 3; i++) {
		const double pa = a.o[i] + u[i] * s, pb = b.o[i] + v[i] * t;
		m.p[i] = (float)((pa + pb) / 2);
		miss += (pa - pb) * (pa - pb);
	}
	m.miss = (float)std::sqrt(miss);
	m.valid = true;
	return m;
}

} // namespace xrt::tracking::hand::mercury
