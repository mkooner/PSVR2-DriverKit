// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  How much a hand trembles: how far a point is from the straight line between where it was before and after. As the
 *         driver stored it (by its times: the tracking), and as it's drawn (by the drawing's: the tracking and how evenly
 *         it is shown). Only measures.
 */
#pragma once

#include "hv_math.hpp"

#include <cstdint>

namespace hv {

class Shake
{
public:
	struct Sum
	{
		double sq = 0;
		uint32_t n = 0;
		float
		mm() const
		{
			return n > 0 ? (float)std::sqrt(sq / n) * 1000.0f : -1.0f;
		}
	};
	Sum still, moving; //!< under 5 cm/s, over 15 cm/s

	//! A point at @p t; the same time again is the same sample.
	void
	add(int64_t t, V p)
	{
		if (m_n > 0 && t == m_t[1]) {
			return;
		}
		if (m_n > 0 && (t < m_t[1] || t - m_t[1] > 100000000)) {
			m_n = 0; // lost in between
		}
		if (m_n >= 2) {
			const float whole = (float)(t - m_t[0]);
			const V line = mix(m_p[0], p, (float)(m_t[1] - m_t[0]) / whole);
			const float off = len(m_p[1] - line), speed = len(p - m_p[0]) / (whole * 1e-9f);
			Sum *s = speed < 0.05f ? &still : speed > 0.15f ? &moving : nullptr;
			if (s != nullptr) {
				s->sq += (double)off * off;
				s->n++;
			}
		}
		m_p[0] = m_p[1];
		m_t[0] = m_t[1];
		m_p[1] = p;
		m_t[1] = t;
		m_n = m_n < 2 ? m_n + 1 : 2;
	}
	void
	lost()
	{
		m_n = 0;
	}
	void
	clear()
	{
		still = moving = Sum();
	}

private:
	int m_n = 0;
	V m_p[2];
	int64_t m_t[2] = {};
};

} // namespace hv
