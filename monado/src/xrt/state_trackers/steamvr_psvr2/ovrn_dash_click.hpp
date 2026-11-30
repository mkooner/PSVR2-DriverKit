// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A bare hand's click in SteamVR's dashboard (/input/dashboard_click): the pinch, a little later. Plain logic,
 *         tested on its own.
 *
 * Only the hand SteamVR's laser is on clicks; a pinch of the other one moves the laser there (SwitchLaserHand) and was
 * lost as a click. The dashboard binding has the laser move on the trigger and the click come from this input, so by
 * then the laser is on the pinching hand, whichever had it. Nothing needs to know which. Apps get the trigger as ever.
 *
 * @ingroup st_ovrn
 */
#pragma once

#include <cstdint>

namespace ovrn::dash {

class Click
{
public:
	static constexpr int64_t kDelayNs = 60'000'000;

	//! Once a frame: whether the click is down, @p pinched kDelayNs ago.
	bool
	update(int64_t now, bool pinched)
	{
		if (pinched != m_in) {
			m_in = pinched;
			// More changes than fit within the delay don't happen (a pinch lasts 33 ms or more); then the oldest goes.
			if (m_count == kMax) {
				pop();
			}
			m_at[(m_first + m_count) % kMax] = now + kDelayNs;
			m_on[(m_first + m_count) % kMax] = pinched;
			m_count++;
		}
		// One change a frame, so a click shorter than the gap between two frames is still seen.
		if (m_count > 0 && now >= m_at[m_first]) {
			pop();
		}
		return m_out;
	}

	//! The hand was lost: let go at once, and nothing that was still to come.
	void
	reset()
	{
		m_in = m_out = false;
		m_first = m_count = 0;
	}

private:
	static constexpr int kMax = 8;

	void
	pop()
	{
		m_out = m_on[m_first];
		m_first = (m_first + 1) % kMax;
		m_count--;
	}

	bool m_in = false, m_out = false;
	int64_t m_at[kMax] = {};
	bool m_on[kMax] = {};
	int m_first = 0, m_count = 0;
};

} // namespace ovrn::dash
