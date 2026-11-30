// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A controller's charge for SteamVR: what to tell it and when. Plain logic, tested on its own.
 *
 * The Sense controllers report it in steps of 10% and may waver between two, so a step is told once it has stayed for
 * kSettleNs; charging or not at once. Nothing is told while nothing is known (SteamVR then shows no battery).
 * @ingroup st_ovrn
 */
#pragma once

#include <cmath>
#include <cstdint>

namespace ovrn {

struct BatteryState
{
	bool known = false, charging = false;
	float charge = 0; //!< 0 to 1

	bool
	operator==(const BatteryState &o) const
	{
		return known == o.known && charging == o.charging && std::fabs(charge - o.charge) < 0.001f;
	}
};

class Battery
{
public:
	static constexpr int64_t kSettleNs = 5000000000;

	//! Whether @ref told changed and SteamVR is to hear it.
	bool
	update(int64_t now, BatteryState s)
	{
		if (s.known && !(s.charge >= 0.0f && s.charge <= 1.0f)) {
			s = BatteryState();
		}
		if (!s.known) {
			m_next = {};
			return false; // what was last told stays: a controller that reports nothing for a while
		}
		if (!told.known || s.charging != told.charging) {
			told = m_next = s;
			return true;
		}
		if (s == told) {
			m_next = s;
			return false;
		}
		if (!(s == m_next)) {
			m_next = s;
			m_since = now;
			return false;
		}
		if (now - m_since < kSettleNs) {
			return false;
		}
		told = s;
		return true;
	}

	BatteryState told;

private:
	BatteryState m_next;
	int64_t m_since = 0;
};

} // namespace ovrn
