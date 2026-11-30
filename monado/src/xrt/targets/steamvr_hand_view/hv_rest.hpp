// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Whether Steam's side menu is open, as far as its own rules tell (nothing says so), and how steadily the laser was
 *         on it.
 *
 * Steam's menu (steamui, 2026-11): collapsed to a strip of icons; opens 0.5 s after the laser comes on it, collapses
 * 0.8 s after it goes; a press stops either, the release starts 1.5 s to opening. Opening takes 0.3 s to be seen.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>

namespace hv {

class Rest
{
public:
	static constexpr int64_t kEnterNs = 500000000, kLeaveNs = 800000000, kReleaseNs = 1500000000, kShowNs = 300000000;

	//! Once a pass: whether the laser is on the menu (and where, 0 to 1), whether its press is down.
	void
	update(int64_t now, bool on, float u, float v, bool down)
	{
		// What came due since the last pass.
		if (m_due != 0 && now >= m_due) {
			if (m_opens && !m_open) {
				m_openedNs = m_due;
			}
			m_open = m_opens;
			m_due = 0;
		}
		if (on != m_on) {
			m_on = on;
			if (on) {
				m_since = now;
				due(now + kEnterNs, true);
			} else {
				m_slips.push_back(now);
				due(now + kLeaveNs, false);
				m_where.clear();
			}
		}
		if (down != m_down) {
			m_down = down;
			if (down && on) {
				m_due = 0;
			} else if (!down && on) {
				due(now + kReleaseNs, true);
			}
		}
		if (on) {
			m_where.push_back({now, u, v});
		}
		while (!m_where.empty() && now - m_where.front().t > 1000000000) {
			m_where.pop_front();
		}
		while (!m_slips.empty() && now - m_slips.front() > 2000000000) {
			m_slips.pop_front();
		}
	}

	bool
	on() const
	{
		return m_on;
	}
	//! Open and shown.
	bool
	open(int64_t now) const
	{
		return m_open && now - m_openedNs >= kShowNs;
	}
	//! How long the laser has rested on it.
	int64_t
	restedNs(int64_t now) const
	{
		return m_on ? now - m_since : 0;
	}
	//! How often it went off it in the last 2 s.
	int
	slips() const
	{
		return (int)m_slips.size();
	}
	//! How far it wandered in the last second, in the panel's width or height.
	float
	wander() const
	{
		if (m_where.empty()) {
			return 0;
		}
		float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
		for (const Where &w : m_where) {
			lo[0] = std::min(lo[0], w.u), hi[0] = std::max(hi[0], w.u);
			lo[1] = std::min(lo[1], w.v), hi[1] = std::max(hi[1], w.v);
		}
		return std::max(hi[0] - lo[0], hi[1] - lo[1]);
	}

private:
	struct Where
	{
		int64_t t;
		float u, v;
	};
	void
	due(int64_t at, bool opens)
	{
		m_due = at;
		m_opens = opens;
	}

	bool m_on = false, m_down = false, m_open = false, m_opens = false;
	int64_t m_since = 0, m_due = 0, m_openedNs = 0;
	std::deque<int64_t> m_slips;
	std::deque<Where> m_where;
};

//! What the fingertips say.
enum class Glow
{
	None,
	Pinch,   //!< a pinch is registered
	Waiting, //!< on the side menu, not open yet
	Ready,   //!< on the side menu, open
};

inline Glow
glow(bool pinch, bool on_menu, bool open)
{
	return pinch ? Glow::Pinch : !on_menu ? Glow::None : open ? Glow::Ready : Glow::Waiting;
}

//! Its color and strength.
inline void
glowColor(Glow g, float out[4])
{
	static const float colors[4][4] = {{0, 0, 0, 0}, {1, 1, 1, 1}, {1, 0.62f, 0.10f, 0.9f}, {0.25f, 1, 0.40f, 0.9f}};
	std::copy(colors[(int)g], colors[(int)g] + 4, out);
}

} // namespace hv
