// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A bare hand's pinch, any finger's, while UmeTrack follows the hand: led by its 3D hand, with MediaPipe's pinch as
 *         the second witness. Plain logic, tested on its own.
 *
 * With UmeTrack each hand's gestures are read in one camera, and what that camera shows of the ring and little finger is
 * often their backs. Measured on four of UmeTrack's test recordings with known finger positions (45 touches of the thumb,
 * put through this driver, 2026-12-22): while the ring finger touched, MediaPipe's distance was under the trigger's limit in
 * 14% of the pictures (index 5%, middle 42%, little 46%). The 3D hand read 0.2 to 0.6 palm widths in touches of any finger
 * and over 1.0 with the fingers apart, and had the right finger in 92 to 98%.
 *
 *  - It presses once the nearest finger's 3D distance is at most Params::on for kFrames pictures, if the fingers were apart
 *    since the last press. MediaPipe's own pinch (the rules') presses too, where it begins, unless the 3D hand has the fingers
 *    well apart.
 *  - It lets go once the 3D distance is kRise over its smallest and over the limit by kOver, for kFrames pictures. A pinch the
 *    3D hand never had together ends with the rules' own.
 *  - Not in a fist: the thumb lies on the fingers there. That goes by all four fingers' mean reach, not by the rules' fist,
 *    which on the left hand is the index finger's alone and on in many pinches.
 *
 * Mercury's own 3D hand gets stuck, so without UmeTrack it isn't asked this way (ovrn_touch_pinch.hpp, ovrn_finger_pinch.hpp).
 *
 * @ingroup st_ovrn
 */
#pragma once

#include <cmath>
#include <cstdint>

namespace ovrn::gest {

class ContactPinch
{
public:
	static constexpr int kTips = 4; //!< index, middle, ring, little
	static constexpr float kNone = 9.0f;

	struct Params
	{
		float on = 0.55f;    //!< together (thumb tip to fingertip / palm width, in the 3D hand)
		float agree = 0.95f; //!< MediaPipe's pinch isn't one with the 3D hand's fingers farther apart than this
		float apart = 0.12f; //!< so much over it the fingers are apart
		float rise = 0.15f;  //!< let go: so much over the smallest,
		float over = 0.08f;  //!< and over the limit
		float fist = 1.05f;  //!< the four fingers' mean reach, smoothed: a fist is at most this
		//! A grip that's on gives way to a pinch only with a finger this straight: a held thing has all four around it.
		float straight = 1.35f;
		int frames = 2;
	};

	struct Input
	{
		int64_t timestamp_ns = 0; //!< of the camera picture; the same again changes nothing
		float fit[kTips] = {kNone, kNone, kNone, kNone}; //!< the 3D hand's thumb to fingertip distances
		float reach = kNone;    //!< the four fingers' mean reach, smoothed
		float straightest = kNone; //!< the largest of them
		bool grip = false;      //!< the hand holds something (a game's grip is on)
		bool rules = false;     //!< the rules' pinch (MediaPipe's distances)
		bool index_only = false; //!< the dashboard: only the index finger's pinch clicks
		float confidence = 0.0f;
	};

	ContactPinch() = default;
	explicit ContactPinch(const Params &p) : m_p(p) {}

	//! One look at the hand; whether it pinches.
	bool
	update(const Input &in)
	{
		if (in.timestamp_ns == m_last) {
			return m_down;
		}
		if (m_last != 0 && (in.timestamp_ns < m_last || in.timestamp_ns - m_last > kGapNs)) {
			reset();
		}
		m_last = in.timestamp_ns;

		int near = 0;
		for (int f = 1; f < kTips; f++) {
			near = at(in, f) < at(in, near) ? f : near;
		}
		// With only the index finger asked for, another one at the thumb is no pinch (the index tip is close by then).
		const bool asked = !in.index_only || near == 0;
		const bool fist = in.reach <= m_p.fist;
		const bool begins = in.rules && !m_rules;
		m_rules = in.rules;
		for (int f = 0; f < kTips; f++) {
			m_apart[f] = m_apart[f] || at(in, f) > m_p.on + m_p.apart;
		}
		if (at(in, near) <= m_p.on && asked && !fist) {
			m_near = near == m_nearest ? m_near + 1 : 1;
		} else {
			m_near = 0;
		}
		m_nearest = near;
		if (in.confidence < 0.5f) {
			m_down = false;
			return false;
		}
		if (!m_down) {
			const bool holding = in.grip && in.straightest < m_p.straight;
			// Straight from one finger to the next the thumb hardly leaves either: only the same finger has to have been apart.
			const bool touch = m_near >= m_p.frames && (m_apart[near] || near != m_finger);
			if (!fist && !holding && (touch || (begins && asked && at(in, near) <= m_p.agree))) {
				m_down = true;
				m_finger = near;
				m_apart[near] = false;
				m_min = at(in, near);
				m_open = 0;
			}
			return m_down;
		}
		// This finger's own distance: the thumb may be at the next one already.
		const float d = at(in, m_finger);
		m_min = std::fmin(m_min, d);
		const bool together = m_min <= m_p.on + m_p.over;
		// The index tip stays close to a thumb on another finger.
		const bool moved = in.index_only && near != 0 && at(in, near) + m_p.rise < d;
		const bool open = moved || (together ? d > m_min + m_p.rise && d > m_p.on + m_p.over : !in.rules);
		m_open = open ? m_open + 1 : 0;
		if (m_open >= (together ? m_p.frames : 1) || fist) {
			m_down = false;
			m_near = 0;
		}
		return m_down;
	}

	//! The finger that pinches (0 index .. 3 little), or -1.
	int
	finger() const
	{
		return m_down ? m_finger : -1;
	}

	//! The hand isn't tracked.
	void
	reset()
	{
		*this = ContactPinch(m_p);
	}

private:
	static float
	at(const Input &in, int f)
	{
		return std::isfinite(in.fit[f]) ? in.fit[f] : kNone;
	}

	static constexpr int64_t kGapNs = 100'000'000;
	Params m_p;
	int64_t m_last = 0;
	bool m_rules = false, m_down = false;
	bool m_apart[kTips] = {true, true, true, true}; //!< since the last press with that finger
	float m_min = kNone;
	int m_near = 0, m_open = 0, m_finger = -1, m_nearest = -1;
};

} // namespace ovrn::gest
