// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The full fist (fullFist, the gesture rules' fist check) and its hold logic. Was the bare hands' dashboard
 *         gesture until 2026-12-04, when the hand gesture for the dashboard was removed (the headset button opens it).
 *
 * Asked for by the user (2026-11-29): a palm pinch opened the dashboard at once at any height, and an open palm did from
 * 20 cm below the eyes. A full fist has all four fingertips curled in (reach: tip to wrist / knuckle to wrist; straight
 * 1.7-2.0; in the 2026-11-28 recordings fists read under 1.2).
 *
 * The first version wanted 0.9 s in one go, from one camera's reading: in the 2026-11-29 17:53 session three fists held
 * 0.55, 0.29 and 0.30 s in the readings never opened it. Now both cameras' readings, looser once it has begun, and short
 * breaks are bridged (also the hand being lost: the cameras look 28 degrees down, eye level is at their edge).
 *
 * @ingroup st_ovrn
 */
#pragma once

#include <cmath>
#include <cstdint>

namespace ovrn::dash {

struct FistConfig
{
	float reach_begin = 1.25f; //!< every finger at most, for a fist to begin
	float reach_keep = 1.45f;  //!< and to go on
	double below_eyes_m = 0.25; //!< no lower than this below the eyes
	double above_eyes_m = 0.25; //!< nor higher than this above
	double ahead_deg = 40.0;    //!< within this of where the head points
	int64_t hold_ns = 500'000'000;
	int64_t bridge_ns = 250'000'000; //!< breaks in the readings no longer than this don't end a hold (or a press)
	float share = 0.6f;              //!< of the hold's frames that must read the fist
};

//! The dashboard, as SteamVR has said.
enum class Dashboard
{
	Unknown, //!< nothing yet: it's open at SteamVR's start
	Open,
	Closed,
};

/*!
 * Whether a fist here counts. Opening: at eye level. Closing: the palm toward the head as well. In the 2026-11-29 20:32
 * session all three presses that closed it unasked had the palm elsewhere (17-20 cm below the eyes, the hand at rest or
 * busy with the dashboard).
 */
inline bool
inPlace(bool eye_level, bool palm_toward_head, Dashboard d)
{
	return eye_level && (palm_toward_head || d == Dashboard::Closed);
}

struct Point
{
	double x = 0, y = 0, z = 0;
};

//! All four fingers (index, middle, ring, little reach) curled in; @p keep: looser, for one that is going on.
inline bool
fullFist(const float reach[4], bool keep = false, const FistConfig &c = {})
{
	for (int f = 0; f < 4; f++) {
		if (!std::isfinite(reach[f]) || !(reach[f] <= (keep ? c.reach_keep : c.reach_begin))) {
			return false;
		}
	}
	return true;
}

//! Whether the palm is at eye level and in front: @p ahead is where the head points (unit length), room frame, y up.
inline bool
atEyeLevel(const Point &palm, const Point &eyes, const Point &ahead, const FistConfig &c = {})
{
	const double up = palm.y - eyes.y;
	if (!(up >= -c.below_eyes_m) || !(up <= c.above_eyes_m)) {
		return false;
	}
	const double dx = palm.x - eyes.x, dz = palm.z - eyes.z;
	const double l = std::sqrt(dx * dx + up * up + dz * dz);
	if (!(l > 1e-3)) {
		return false;
	}
	const double cosine = (dx * ahead.x + up * ahead.y + dz * ahead.z) / l;
	return cosine >= std::cos(c.ahead_deg * 3.14159265358979 / 180.0);
}

class Fist
{
public:
	explicit Fist(const FistConfig &c = {}) : m_c(c) {}

	const FistConfig &
	config() const
	{
		return m_c;
	}

	bool
	down() const
	{
		return m_down;
	}

	//! A fist at the right place is going on (its breaks bridged).
	bool
	holding() const
	{
		return m_start != 0;
	}

	//! How long it has been held.
	int64_t
	heldNs(int64_t now) const
	{
		return m_start != 0 ? now - m_start : 0;
	}

	//! The longest hold since the last call, for the log.
	int64_t
	takeLongestNs()
	{
		const int64_t l = m_longest;
		m_longest = 0;
		return l;
	}

	//! One frame (a lost hand: neither); whether the system button is down.
	bool
	update(int64_t now, bool fist, bool in_place)
	{
		const bool on = fist && in_place;
		if (m_start != 0 && (now < m_last || now - m_last > m_c.bridge_ns)) {
			reset();
		}
		if (on) {
			if (m_start == 0) {
				m_start = now;
				m_frames = m_on = 0;
			}
			m_last = now;
		}
		if (m_start == 0) {
			return m_down;
		}
		m_frames++;
		m_on += on ? 1 : 0;
		const int64_t held = m_last - m_start;
		m_longest = held > m_longest ? held : m_longest;
		if (!m_down && on && held >= m_c.hold_ns && (float)m_on >= m_c.share * (float)m_frames) {
			m_down = true;
		}
		return m_down;
	}

	void
	reset()
	{
		m_down = false;
		m_start = m_last = 0;
		m_frames = m_on = 0;
	}

private:
	FistConfig m_c;
	bool m_down = false;
	int64_t m_start = 0, m_last = 0, m_longest = 0;
	int m_frames = 0, m_on = 0;
};

} // namespace ovrn::dash
