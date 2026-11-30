// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: smooths MediaPipe's marks before the 3D fit (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace xrt::tracking::hand::mercury {

using Mark = std::array<float, 3>;
using Marks = std::array<Mark, 21>;

/*!
 * One Euro filter (Casiez et al. 2012) on one hand's 21 marks in one camera, as camera directions. Only the hand's shape
 * is smoothed: each mark relative to the marks' middle, which passes as it is. Smoothed in the camera's frame, the
 * whole hand would lag behind every turn of the head.
 *
 * The speed has a direction: a mark shaking back and forth isn't a fast one (its size alone opened the filter then).
 */
class MarkFilter
{
public:
	static constexpr float kMinCutoffHz = 3.0f; //!< a still hand
	static constexpr float kBeta = 8.0f;        //!< Hz per rad/s: how fast it opens up as a mark moves
	static constexpr float kSpeedCutoffHz = 4.0f;
	//! A longer gap: the hand was lost, its old shape says nothing.
	static constexpr int64_t kMaxGapNs = 100 * 1000 * 1000LL;

	void
	reset()
	{
		m_last_ns = 0;
	}

	//! One frame's marks (unit directions), smoothed in place.
	void
	filter(int64_t frame_ns, Marks &marks)
	{
		const Mark c = middle(marks);
		const int64_t gap = frame_ns - m_last_ns;
		const bool fresh = m_last_ns == 0 || gap <= 0 || gap > kMaxGapNs;
		m_last_ns = frame_ns;
		const float dt = (float)gap / 1e9f;
		for (int i = 0; i < 21; i++) {
			if (fresh) {
				for (int k = 0; k < 3; k++) {
					m_shape[i][k] = marks[i][k] - c[k];
				}
				m_velocity[i] = {};
				continue;
			}
			Mark step;
			float speed2 = 0;
			for (int k = 0; k < 3; k++) {
				step[k] = marks[i][k] - c[k] - m_shape[i][k];
				m_velocity[i][k] += alpha(kSpeedCutoffHz, dt) * (step[k] / dt - m_velocity[i][k]);
				speed2 += m_velocity[i][k] * m_velocity[i][k];
			}
			const float a = alpha(kMinCutoffHz + kBeta * std::sqrt(speed2), dt);
			for (int k = 0; k < 3; k++) {
				m_shape[i][k] += a * step[k];
			}
		}
		if (fresh) {
			return;
		}
		// The marks are filtered by different amounts: the middle stays where it was all the same.
		const Mark moved = middle(m_shape);
		for (int i = 0; i < 21; i++) {
			float len = 0;
			for (int k = 0; k < 3; k++) {
				marks[i][k] = c[k] + m_shape[i][k] - moved[k];
				len += marks[i][k] * marks[i][k];
			}
			for (int k = 0; k < 3; k++) {
				marks[i][k] /= std::sqrt(len);
			}
		}
	}

private:
	static float
	alpha(float cutoff_hz, float dt)
	{
		const float r = 2.0f * 3.14159265f * cutoff_hz * dt;
		return r / (r + 1.0f);
	}

	static Mark
	middle(const Marks &m)
	{
		Mark c{};
		for (const Mark &p : m) {
			for (int k = 0; k < 3; k++) {
				c[k] += p[k] / 21.0f;
			}
		}
		return c;
	}

	Marks m_shape{}; //!< each mark, smoothed, from the marks' middle
	Marks m_velocity{}; //!< smoothed, per second
	int64_t m_last_ns = 0;
};

} // namespace xrt::tracking::hand::mercury
