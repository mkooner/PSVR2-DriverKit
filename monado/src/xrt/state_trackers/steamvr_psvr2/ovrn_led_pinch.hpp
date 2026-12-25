// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A bare hand's pinch and fist while UmeTrack follows the hand: the distance rules (ovrn_contact_pinch.hpp) and the
 *         trained network (ovrn_pinch_net.hpp) together. For SteamVR (ovrn_hand.hpp) and monado-service
 *         (psvr2_hand_interaction.cpp) alike.
 *
 * @ingroup st_ovrn
 */
#pragma once

#include "ovrn_contact_pinch.hpp"
#include "ovrn_gesture_state.hpp"
#include "ovrn_pinch_net.hpp"

namespace ovrn::gest {

class LedPinch
{
public:
	struct Hand
	{
		const float *reach = nullptr; //!< [4] each finger's reach, smoothed (the rules engine's)
		bool index_only = false;      //!< the dashboard: only the index finger's pinch clicks
		bool grip = false;            //!< the hand holds something (a game's grip is on)
		bool net_fist = false;        //!< the fist goes by the network too
	};

	LedPinch() = default;
	LedPinch(const PinchNet::Full *full, const PinchNet::Bridge *bridge) : m_net(full, bridge), m_trained(full != nullptr) {}

	//! Whether this measurement is one for update().
	bool
	takes(const Sample &s) const
	{
		return s.valid && s.tips_fit_valid && s.tips_fit_led && (s.bridged ? m_trained && s.fit_features_valid : s.tips_valid);
	}

	/*!
	 * A pinch or a fist is on and this moment's reading is only missing or late: nothing is to change yet, reset() and the state machine's
	 * update() neither. One such moment let go of the trigger and pressed it again: 18 of the 25 breaks in VRChat were while the
	 * other hand was looked for (2026-12-23). The hand being lost isn't this: that comes with reset().
	 */
	bool
	waits(const Sample &s, int64_t now_ns) const
	{
		return !s.valid && (m_finger >= 0 || (m_trained && m_net.fist())) && now_ns - m_last_ns < kLateNs;
	}

	//! Sets @p s's rule_pinch and rule_fist (in: the rules engine's).
	void
	update(Sample &s, const Hand &hand)
	{
		m_last_ns = s.timestamp_ns;
		PinchNet::Input in;
		in.timestamp_ns = s.timestamp_ns;
		in.bridged = s.bridged;
		in.fit = s.tip_fit;
		in.camera = s.tip_distance;
		in.reach = s.tip_reach;
		in.features = s.features;
		in.fit_features = s.fit_features;
		if (!s.bridged) {
			if (!s.rule_pinch_decides || !s.features_valid) {
				return;
			}
			ContactPinch::Input c;
			c.timestamp_ns = s.timestamp_ns;
			for (int f = 0; f < ContactPinch::kTips; f++) {
				c.fit[f] = s.tip_fit[f];
				c.reach[f] = hand.reach[f];
			}
			c.rules = s.rule_pinch;
			c.index_only = hand.index_only;
			c.grip = hand.grip;
			c.confidence = s.confidence;
			m_contact.update(c);
			in.rules_finger = m_contact.finger();
		}
		if (m_trained && s.fit_features_valid) {
			m_net.update(in);
			m_finger = m_net.finger();
			if (hand.net_fist) {
				s.rule_fist_decides = true;
				s.rule_fist = m_net.fist();
			}
		} else {
			m_finger = in.rules_finger;
		}
		m_finger = hand.index_only && m_finger > 0 ? -1 : m_finger;
		s.rule_pinch_decides = true;
		s.rule_pinch = m_finger >= 0;
		if (s.rule_pinch) {
			s.rule_fist = false; // a pinch bends the finger the rules' fist goes by
		}
	}

	//! The finger that pinches (0 index .. 3 little), or -1.
	int
	finger() const
	{
		return m_finger;
	}

	const PinchNet &
	net() const
	{
		return m_net;
	}

	//! The hand isn't tracked.
	void
	reset()
	{
		m_contact.reset();
		m_net.reset();
		m_finger = -1;
	}

private:
	static constexpr int64_t kLateNs = 220'000'000; //!< since the last reading's picture, itself 30 to 60 ms old when it comes

	ContactPinch m_contact;
	int64_t m_last_ns = 0;
	PinchNet m_net;
	bool m_trained = false;
	int m_finger = -1;
};

} // namespace ovrn::gest
