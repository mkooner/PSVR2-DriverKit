// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-eye-calibration's sums: what a look at a dot was, and the calibration from them.
 */
#pragma once

#include "psvr2/psvr2_eye_calib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace ec {

struct Angles
{
	float yaw, pitch; //!< degrees, + right, + up
};

struct Look
{
	Angles dot;  //!< where the dot was
	Angles gaze; //!< where the headset said the eyes looked
};

inline float
median(std::vector<float> v)
{
	std::nth_element(v.begin(), v.begin() + (std::ptrdiff_t)(v.size() / 2), v.end());
	return v[v.size() / 2];
}

inline float
apart(Angles a, Angles b)
{
	return std::hypot(a.yaw - b.yaw, a.pitch - b.pitch);
}

//! A dot that was looked at: enough valid gaze, held still, and not somewhere else altogether.
inline bool
looked(Angles dot, const std::vector<Angles> &valid, int asked, Angles &out)
{
	if (asked < 20 || (double)valid.size() < 0.6 * asked) {
		return false; // blinked, or the eyes weren't seen
	}
	std::vector<float> y, p, d;
	for (const Angles &a : valid) {
		y.push_back(a.yaw);
		p.push_back(a.pitch);
	}
	out = {median(y), median(p)};
	for (const Angles &a : valid) {
		d.push_back(apart(a, out));
	}
	return median(d) < 1.5f && apart(out, dot) < 12.0f;
}

inline float
meanError(const psvr2_eye_calib &c, const std::vector<Look> &looks)
{
	float sum = 0;
	for (const Look &l : looks) {
		Angles a = l.gaze;
		psvr2_eye_calib_angles(&c, &a.yaw, &a.pitch);
		sum += apart(a, l.dot);
	}
	return looks.empty() ? 0.0f : sum / (float)looks.size();
}

//! Least squares for both axes. False: too few dots, or nothing a person's eyes would need.
inline bool
fit(const std::vector<Look> &looks, psvr2_eye_calib &out)
{
	if (looks.size() < 7) {
		return false;
	}
	double A[3][3] = {}, b[2][3] = {};
	for (const Look &l : looks) {
		const double x[3] = {1.0, l.gaze.yaw, l.gaze.pitch};
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				A[i][j] += x[i] * x[j];
			}
			b[0][i] += x[i] * l.dot.yaw;
			b[1][i] += x[i] * l.dot.pitch;
		}
	}
	const auto det = [](const double m[3][3]) {
		return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
		       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
	};
	const double D = det(A);
	if (!(D > 1e3)) {
		return false; // all the gazes on a line
	}
	float *rows[2] = {out.yaw, out.pitch};
	for (int r = 0; r < 2; r++) {
		for (int k = 0; k < 3; k++) {
			double M[3][3];
			for (int i = 0; i < 3; i++) {
				for (int j = 0; j < 3; j++) {
					M[i][j] = j == k ? b[r][i] : A[i][j];
				}
			}
			rows[r][k] = (float)(det(M) / D);
		}
	}
	return psvr2_eye_calib_ok(&out);
}

/*!
 * Worth keeping: judged on dots it wasn't made from, clearly better than the headset's own gaze and no worse than the
 * calibration there was.
 */
inline bool
better(float own, float before, float now)
{
	return now < own - 0.2f && now < 0.9f * own && now <= before;
}

} // namespace ec
