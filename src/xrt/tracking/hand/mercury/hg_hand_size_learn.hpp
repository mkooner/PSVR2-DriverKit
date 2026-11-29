// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: the user's hand size, from many good frames (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace xrt::tracking::hand::mercury {

/*!
 * The hand size (m, wrist to middle knuckle): the middle of what many frames measured, each on its own, in which both
 * cameras saw the hand and agreed. Learned from the first frames alone, whatever they were, it came out 92 mm in one
 * session and 83 in another for the same hand (2026-11-28), and with one camera at the 60 mm limit; the hand's distance
 * is wrong by the same share, with one camera all of it.
 */
class HandSizeLearner
{
public:
	static constexpr int kFirst = 15;      //!< measurements before they are used at all
	static constexpr int kEvery = 200;     //!< up to here every good frame is measured, after it one in kRareEvery
	static constexpr int kRareEvery = 12;
	static constexpr size_t kKeep = 600;   //!< the newest measurements kept
	static constexpr float kMaxStep = 0.0002f; //!< a frame, so the hand doesn't visibly change size

	explicit HandSizeLearner(float start, float least, float most) : m_start(start), m_size(start), m_least(least), m_most(most)
	{}

	//! Whether to measure this hand now (both cameras see it and agree). Counts the frames asked about.
	bool
	wants(bool good)
	{
		return good && (m_seen++ < (unsigned)kEvery || m_seen % kRareEvery == 0);
	}

	void
	add(float size)
	{
		// At a limit, nothing was measured.
		if (!(size > m_least * 1.02f && size < m_most * 0.98f)) {
			return;
		}
		if (m_samples.size() < kKeep) {
			m_samples.push_back(size);
		} else {
			m_samples[m_next] = size;
		}
		m_next = (m_next + 1) % kKeep;
	}

	//! Once a frame.
	void
	step()
	{
		if (m_samples.size() < (size_t)kFirst) {
			return;
		}
		std::vector<float> v = m_samples;
		std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
		m_size += std::clamp(v[v.size() / 2] - m_size, -kMaxStep, kMaxStep);
	}

	float
	size() const
	{
		return m_size;
	}

	size_t
	count() const
	{
		return m_samples.size();
	}

	//! Another user.
	void
	reset()
	{
		m_samples.clear();
		m_next = 0;
		m_seen = 0;
		m_size = m_start;
	}

private:
	float m_start, m_size, m_least, m_most;
	std::vector<float> m_samples;
	size_t m_next = 0;
	unsigned m_seen = 0;
};

} // namespace xrt::tracking::hand::mercury
