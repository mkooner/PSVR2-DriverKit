// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The index pinch led by the hand fitted in 3D, for the dashboard (experiment, OVRN_PINCH_3D=1). Plain logic, tested
 *         on its own.
 *
 * The cameras' thumb to index distance jumps between 0.3 and 0.7 palm widths from frame to frame while the fingers touch
 * (2026-11-29 23:16), so the rules (ovrn_gesture_rules.hpp) average and wait, and short pinches are over before they press:
 * 20 of 38 contacts under 250 ms did in three recordings. The 3D hand's distance is steady. Here:
 *
 *  - it presses once the 3D distance is at most the limit for kFrames frames, if the fingers were apart since the last
 *    press. Not in a real fist (kFist) or just after one, not kPauseNs after a release, not while the cameras read clearly
 *    open (kVeto) or another finger has the thumb. The rules' own pinch presses too, where it begins.
 *  - it lets go once the 3D distance is kRise over its smallest, or the cameras read clearly open for 3 frames. A pinch the
 *    3D hand never had together ends with the rules' own.
 *
 * The rules' fist goes by one finger, the left hand's by the index finger, which every pinch bends: in the 2026-11-29 23:39
 * run it was on for 52% of the time and blocked 28 of 32 left closings that didn't press. The four fingers' mean reach was
 * 0.96 to 1.1 in left pinches, 0.80 to 0.90 in most fists made on purpose (one 1.03). With that a fist, simulated on the
 * five recordings: left contacts pressed 39 of 49 instead of 23, the right hand's unchanged, none lost. While a press is
 * on there's no fist.
 *
 * In the first three recordings it doesn't keep every press of the rules': 1 lost, 2 merged, 4 split, 6 presses in stretches thought
 * to be at rest or fists (the rules: 4). What was meant isn't known there, so only a headset run can judge it.
 *
 * @ingroup st_ovrn
 */
#pragma once

#include <cmath>
#include <cstdint>

namespace ovrn::gest {

class TouchPinch
{
public:
	/*!
	 * The 3D distance that's a pinch, for each hand. A mitigation: the same pinch reads wider on the left hand (the smallest
	 * distance of a closing 0.29 against 0.16 to 0.27 in six recordings of 2026-11-29). The code treats both hands alike
	 * (mirrored pictures gave the left the same), why it reads wider isn't known. Left 0.28 simulated there: 93 closings of
	 * 216 press instead of 69, one more press in a stretch of fists (2, 1 before), two more while the right hand clicks.
	 */
	static constexpr float kOnLeft = 0.28f, kOnRight = 0.20f;
	static constexpr float kRise = 0.15f, kVeto = 1.0f;
	//! How much over the limit the fingers are apart, together at all, and let go.
	static constexpr float kApartOver = 0.15f, kTogetherOver = 0.10f, kGoneOver = 0.05f;
	static constexpr float kFist = 0.95f; //!< the four fingers' mean reach, smoothed: a real fist is at most this
	static constexpr float kNone = 9.0f;
	static constexpr int kFrames = 2, kOpenFrames = 3;
	static constexpr int64_t kPauseNs = 80'000'000, kFistNs = 200'000'000, kGapNs = 100'000'000;

	struct Input
	{
		int64_t timestamp_ns = 0; //!< of the camera frame; the same again changes nothing
		bool rules = false;       //!< the rules' pinch
		bool fist = false;         //!< the rules' fist
		float reach = kNone;       //!< the four fingers' mean reach, smoothed
		bool other_finger = false; //!< another finger has the thumb
		float fit = kNone;         //!< the 3D hand's thumb to index distance (not finite: none)
		float camera = kNone;      //!< the cameras', smoothed
		float confidence = 0.0f;
	};

	explicit TouchPinch(float on = kOnRight) : m_on(on) {}

	//! One look at the hand; whether it pinches. @p led false (the dashboard is closed): the rules' own.
	bool
	update(const Input &in, bool led)
	{
		if (in.timestamp_ns == m_last) {
			return m_out;
		}
		if (m_last != 0 && (in.timestamp_ns < m_last || in.timestamp_ns - m_last > kGapNs)) {
			reset();
		}
		m_last = in.timestamp_ns;
		const float fit = std::isfinite(in.fit) ? in.fit : kNone;
		// The rules' pinch, not begun while another finger has the thumb.
		const bool fist = in.fist && in.reach <= kFist;
		m_rules = !fist && in.rules && (m_rules || !in.other_finger);
		const bool begins = m_rules && !m_rulesWas;
		m_rulesWas = m_rules;
		if (fist) {
			m_fistNs = in.timestamp_ns;
		}
		if (!led) {
			m_down = false;
			m_near = 0;
			return m_out = in.rules;
		}
		m_opened = m_opened || fit >= m_on + kApartOver;
		m_near = fit <= m_on ? m_near + 1 : 0;
		m_open = in.camera > kVeto ? m_open + 1 : 0;
		const bool ok = in.confidence >= 0.5f && !fist;
		if (!m_down) {
			const bool fisty = m_fistNs != 0 && in.timestamp_ns - m_fistNs < kFistNs;
			const bool paused = m_upNs != 0 && in.timestamp_ns - m_upNs < kPauseNs;
			const bool touch = m_near >= kFrames && in.camera <= kVeto && !in.other_finger && !fisty && !paused;
			if (ok && m_opened && (touch || begins)) {
				m_down = true;
				m_opened = false;
				m_min = fit;
				m_together = fit <= m_on + kTogetherOver;
			}
		} else {
			m_min = std::fmin(m_min, fit);
			m_together = m_together || fit <= m_on + kTogetherOver;
			const bool apart = m_together ? fit > m_min + kRise && fit > m_on + kGoneOver : !m_rules;
			if (!ok || apart || m_open >= kOpenFrames) {
				m_down = false;
				m_upNs = in.timestamp_ns;
			}
		}
		return m_out = m_down;
	}

	//! The hand isn't tracked.
	void
	reset()
	{
		*this = TouchPinch(m_on);
	}

private:
	float m_on;
	int64_t m_last = 0, m_fistNs = 0, m_upNs = 0;
	bool m_rules = false, m_rulesWas = false, m_out = false, m_down = false;
	bool m_opened = true;   //!< the fingers were apart since the last press
	bool m_together = false; //!< the 3D hand has had this press's fingers together
	float m_min = kNone;
	int m_near = 0, m_open = 0;
};

} // namespace ovrn::gest
