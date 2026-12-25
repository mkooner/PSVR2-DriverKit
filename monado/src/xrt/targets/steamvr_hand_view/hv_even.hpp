// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The hand at even times: the driver stores it about 111 times a second, it's drawn 90 times, so the newest one is
 *         now 1 and now 9 ms old and a moving hand went in uneven steps (2026-11-29: 0.3-1 mm more off its path as drawn
 *         than as stored). Shown a little before the moment asked for, between two the driver gave.
 */
#pragma once

#include "hv_model.hpp"

#include <cstdint>

namespace hv {

class Even
{
public:
	/*!
	 * So far back the next one has normally been stored: one interval (9 ms), some slack, and what the moment asked for
	 * (1.5 refreshes from now) is past the one the driver gives them for (a refresh and a millisecond).
	 */
	static constexpr int64_t kBackNs = 14000000;

	//! What the driver has now (the same again is nothing new).
	void
	add(int64_t t, uint32_t valid, const V p[kJoints])
	{
		if (m_n > 0 && t == at(0).t) {
			return;
		}
		if (m_n > 0 && (t < at(0).t || t - at(0).t > 60000000)) {
			m_n = 0; // lost in between: not joined
		}
		m_next = (m_next + 1) % kKept;
		Sample &s = m_s[m_next];
		s.t = t;
		s.valid = valid;
		std::copy(p, p + kJoints, s.p);
		m_n = m_n < kKept ? m_n + 1 : kKept;
	}

	void
	lost()
	{
		m_n = 0;
	}

	//! The joints kBackNs before @p at; the oldest or newest where there's nothing around it. Its time comes back.
	int64_t
	get(int64_t at_ns, uint32_t &valid, V out[kJoints]) const
	{
		const int64_t t = at_ns - kBackNs;
		int i = 0;
		while (i + 1 < m_n && at(i).t > t) {
			i++;
		}
		if (m_n == 0) {
			valid = 0;
			return 0;
		}
		const Sample &a = at(i);
		if (i == 0 || a.t >= t) {
			valid = a.valid;
			std::copy(a.p, a.p + kJoints, out);
			return a.t;
		}
		const Sample &b = at(i - 1);
		const float f = (float)((double)(t - a.t) / (double)(b.t - a.t));
		valid = a.valid & b.valid;
		for (int j = 0; j < kJoints; j++) {
			out[j] = mix(a.p[j], b.p[j], f);
		}
		return t;
	}

private:
	static constexpr int kKept = 6;
	struct Sample
	{
		int64_t t = 0;
		uint32_t valid = 0;
		V p[kJoints];
	};
	//! @p back 0: the newest.
	const Sample &
	at(int back) const
	{
		return m_s[(m_next + kKept - back) % kKept];
	}

	Sample m_s[kKept];
	int m_n = 0, m_next = 0;
};

} // namespace hv
