// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A bare hand's gesture by a small trained network, while UmeTrack follows the hand. Plain logic, tested on its own.
 *
 * It takes no picture: only the measurements the rules go by too (MediaPipe's distances and joint features, UmeTrack's 3D
 * hand's), with how the thumb's distances changed over the last 150 ms, and says none, index, middle, ring or little pinch,
 * fist or point. A second, smaller one goes by UmeTrack's 3D hand alone, for the moments MediaPipe can't read the hand
 * (t_hand_gestures::bridged).
 *
 * With the rules' pinch (ovrn_contact_pinch.hpp), not in place of it: alone it had fewer false presses, and missed more
 * pinches of people it wasn't trained on. Together, on recordings kept out of its training (2026-12-22): the author's hands
 * 85 of 96 pinches of all fingers and 21 false presses in 75 s (the rules alone: 81 and 36), six other people's 443 of 534 and
 * 32 (452 and 43).
 *  - Where the network sees a pinch, it's one.
 *  - Where only the rules do, it's one kWaitNs later, unless the network sees a fist, a pointing finger or nothing close.
 *  - It ends when both say so, or the network is sure.
 *  - From one finger straight to the next is two pinches: it lets go in between. Not when the network never clearly saw the first:
 *    that was the same pinch by a wrong name.
 *
 * The networks: ovrn_pinch_net_weights.hpp.
 *
 * @ingroup st_ovrn
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ovrn::gest {

//! Two layers of 32 between the measurements and the seven gestures.
template <int I> struct NetWeights
{
	static constexpr int kIn = I, kHidden = 32, kOut = 7;
	float mean[I], deviation[I];
	float w1[kHidden * I], b1[kHidden];
	float w2[kHidden * kHidden], b2[kHidden];
	float w3[kOut * kHidden], b3[kOut];

	//! Adds the gestures' probabilities to @p p.
	void
	add(const float x[I], float p[kOut]) const
	{
		float h1[kHidden], h2[kHidden], o[kOut], most = -1e9f, sum = 0;
		float z[I];
		for (int i = 0; i < I; i++) {
			z[i] = (x[i] - mean[i]) / deviation[i];
		}
		for (int j = 0; j < kHidden; j++) {
			float t = b1[j];
			for (int i = 0; i < I; i++) {
				t += w1[j * I + i] * z[i];
			}
			h1[j] = std::fmax(t, 0.0f);
		}
		for (int j = 0; j < kHidden; j++) {
			float t = b2[j];
			for (int i = 0; i < kHidden; i++) {
				t += w2[j * kHidden + i] * h1[i];
			}
			h2[j] = std::fmax(t, 0.0f);
		}
		for (int j = 0; j < kOut; j++) {
			o[j] = b3[j];
			for (int i = 0; i < kHidden; i++) {
				o[j] += w3[j * kHidden + i] * h2[i];
			}
			most = std::fmax(most, o[j]);
		}
		for (float &v : o) {
			v = std::exp(v - most);
			sum += v;
		}
		for (int j = 0; j < kOut; j++) {
			p[j] += o[j] / sum;
		}
	}
};

class PinchNet
{
public:
	static constexpr int kTips = 4;                //!< index, middle, ring, little
	static constexpr int kFull = 83, kBridge = 38; //!< measurements each network takes
	static constexpr int kNets = 3;                //!< of each, trained apart; their mean counts
	using Full = NetWeights<kFull>;
	using Bridge = NetWeights<kBridge>;
	enum Gesture : int
	{
		None,
		Index,
		Middle,
		Ring,
		Little,
		Fist,
		Point,
	};

	struct Input
	{
		int64_t timestamp_ns = 0; //!< of the camera picture; the same again changes nothing
		bool bridged = false;     //!< only the 3D hand's are from this moment
		const float *fit = nullptr;          //!< [4] the 3D hand's thumb to fingertip distances
		const float *camera = nullptr;       //!< [4] MediaPipe's
		const float *reach = nullptr;        //!< [4] how far each finger reaches, MediaPipe's
		const float *features = nullptr;     //!< [22] MediaPipe's joint features
		const float *fit_features = nullptr; //!< [22] the 3D hand's
		int rules_finger = -1;               //!< the finger the rules have a pinch with, -1: none
	};

	PinchNet() = default;
	PinchNet(const Full *full, const Bridge *bridge) : m_full(full), m_bridge(bridge) {}

	//! One look at the hand; whether it pinches.
	bool
	update(const Input &in)
	{
		if (in.timestamp_ns == m_last) {
			return m_finger >= 0;
		}
		if (m_last != 0 && (in.timestamp_ns < m_last || in.timestamp_ns - m_last > kGapNs)) {
			reset();
		}
		look(in);
		m_last = in.timestamp_ns;
		const int was = m_net;
		decide();
		const bool pressed = m_net >= 0 && m_net != was;
		m_fist = m_p[Fist] > (m_fist ? kOff : kOn);
		if (m_off > 0) {
			m_off--;
			m_finger = m_off == 0 ? m_net : -1;
			m_ends = 0;
		}
		if (m_off > 0 || changed(in.timestamp_ns)) {
			return false;
		}

		const int rules = in.rules_finger;
		const float any = m_p[Index] + m_p[Middle] + m_p[Ring] + m_p[Little];
		if (m_finger >= 0) {
			const float p = m_p[Index + m_finger];
			/*
			 * Two neighbours can share it, each of them under its limit with the thumb still there, and which of them it is can
			 * change on the way: 64 of 110 breaks in the labelled pinches (2026-12-23). It's over when the thumb is at none.
			 */
			const bool shared = any > kShared;
			m_ends = ((p < kOff && rules != m_finger) || p < kSure) && !shared ? m_ends + 1 : 0;
			if (m_ends >= kFrames || (pressed && m_net != m_finger)) {
				m_finger = -1;
			}
		}
		if (m_finger < 0) {
			m_ends = 0;
			if (pressed) {
				m_finger = m_net;
			} else if (rules >= 0 && m_p[Index + rules] >= kLikely && m_p[Fist] < kOff && m_p[Point] < kOff) {
				m_rules_ns = m_rules_ns != 0 ? m_rules_ns : in.timestamp_ns;
				m_finger = in.timestamp_ns - m_rules_ns >= kWaitNs ? rules : -1;
			} else {
				m_rules_ns = 0;
			}
		}
		return m_finger >= 0;
	}

	//! The finger that pinches (0 index .. 3 little), or -1.
	int
	finger() const
	{
		return m_finger;
	}

	bool
	fist() const
	{
		return m_fist;
	}

	//! The last look's probabilities, by Gesture.
	const float *
	probabilities() const
	{
		return m_p;
	}

	//! The hand isn't tracked.
	void
	reset()
	{
		*this = PinchNet(m_full, m_bridge);
	}

private:
	//! A thumb distance's last moments.
	struct Past
	{
		static constexpr int kSize = 16; //!< over 150 ms at 60 pictures a second
		float d[kSize][kTips] = {};
		int64_t ns[kSize] = {};
		int n = 0;

		void
		push(int64_t t, const float x[kTips])
		{
			std::copy(x, x + kTips, d[n % kSize]);
			ns[n % kSize] = t;
			n++;
		}
		//! How it was @p lag_ns ago less how it is; 0 when that's not known.
		void
		change(int64_t lag_ns, float out[kTips]) const
		{
			const int now = n - 1, first = std::max(0, n - kSize);
			const int64_t t = ns[now % kSize];
			int k = now;
			while (k > first && ns[k % kSize] > t - lag_ns + 4'000'000) {
				k--;
			}
			k = t - ns[k % kSize] > lag_ns + 60'000'000 ? now : k;
			for (int f = 0; f < kTips; f++) {
				out[f] = d[k % kSize][f] - d[now % kSize][f];
			}
		}
	};

	static float
	known(float v)
	{
		return std::isfinite(v) ? v : 3.0f;
	}

	void
	look(const Input &in)
	{
		static constexpr int64_t kLag[4] = {33'000'000, 67'000'000, 100'000'000, 150'000'000};
		// The 3D hand's angles, reaches and the thumb's place; its distances are in already, the last mirrors between the hands.
		static constexpr int kFit[17] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 16, 17, 18, 19, 20};
		float fit[kTips], camera[kTips], x[kFull];
		int n = 0;
		for (int f = 0; f < kTips; f++) {
			fit[f] = std::clamp(known(in.fit[f]), 0.0f, 3.0f);
			x[n++] = fit[f];
		}
		m_fits.push(in.timestamp_ns, fit);
		if (!in.bridged) {
			for (int f = 0; f < kTips; f++) {
				camera[f] = std::clamp(known(in.camera[f]), 0.0f, 3.0f);
				x[n++] = camera[f];
			}
			m_cameras.push(in.timestamp_ns, camera);
			for (int f = 0; f < kTips; f++) {
				x[n++] = known(in.reach[f]);
			}
			for (int i = 0; i < 21; i++) {
				x[n++] = known(in.features[i]);
			}
		}
		float s[kTips];
		std::copy(fit, fit + kTips, s);
		std::sort(s, s + kTips);
		x[n++] = s[1] - s[0];
		for (const int i : kFit) {
			x[n++] = known(in.fit_features[i]);
		}
		for (const int64_t lag : kLag) {
			m_fits.change(lag, &x[n]);
			n += kTips;
			if (!in.bridged) {
				m_cameras.change(lag, &x[n]);
				n += kTips;
			}
		}
		std::fill(m_p, m_p + 7, 0.0f);
		for (int i = 0; i < kNets; i++) {
			in.bridged ? m_bridge[i].add(x, m_p) : m_full[i].add(x, m_p);
		}
		for (float &p : m_p) {
			p /= kNets;
		}
	}

	//! The network's own pinch (m_net).
	void
	decide()
	{
		int best = 0;
		for (int f = 1; f < kTips; f++) {
			best = m_p[Index + f] > m_p[Index + best] ? f : best;
		}
		const bool on = m_p[Index + best] > kOn;
		m_near = !on ? 0 : best == m_best ? m_near + 1 : 1;
		m_best = on ? best : -1;
		if (m_net >= 0) {
			m_open = m_p[Index + m_net] < kOff ? m_open + 1 : 0;
			if (m_open >= kFrames || (m_near >= kFrames && best != m_net)) {
				m_net = -1;
				m_open = 0;
			}
		}
		if (m_net < 0 && m_near == kFrames) {
			m_net = best;
			m_open = 0;
		}
	}

	/*!
	 * The thumb went from the finger that pinched to another without the hand opening, as when all four are tapped one after another:
	 * that's the next pinch, and buttons that any finger presses have to let go for it. Not in a pinch that's held for longer: there
	 * the network took it for another finger's on the way, and what is held would drop. In two recordings of the author's hands
	 * (2026-12-23) 172 of 209 pinches came out right instead of 168, and of the 115 of at least 0.6 s 3 more broke in two.
	 *
	 * While a hand closes the rules can begin with the neighbour of the finger that comes to the thumb. That was let go too, and pressed
	 * again two pictures later: one pinch, two clicks. When the network never clearly saw the first finger it only gets its right name.
	 * On six other people's recordings pinches that came twice went from 116 to 100, in eight replays of the author's none got worse.
	 */
	bool
	changed(int64_t now)
	{
		if (m_finger < 0) {
			m_first = -1;
			return false;
		}
		if (m_first < 0) {
			m_first = m_finger;
			m_first_ns = now;
			m_first_seen = false;
			m_turned = 0;
		}
		m_first_seen = m_first_seen || m_p[Index + m_first] >= kClear;
		int next = -1;
		for (int f = 0; f < kTips; f++) {
			next = f != m_first && m_p[Index + f] >= kClear ? f : next;
		}
		const bool turned = next >= 0 && m_p[Index + m_first] < kSure;
		m_turned = !turned ? 0 : next == m_next ? m_turned + 1 : 1;
		m_next = next;
		if (m_turned < kFrames || now - m_first_ns > kHeldNs) {
			return false;
		}
		if (!m_first_seen) {
			m_net = m_finger = m_first = next;
			m_first_seen = true;
			m_turned = 0;
			return false;
		}
		m_net = next;
		m_finger = m_first = -1;
		m_off = kFrames;
		return true;
	}

	static constexpr float kOn = 0.6f, kOff = 0.4f;
	static constexpr float kClear = 0.7f; //!< over it, it's this finger and no other
	/*!
	 * Under it this finger isn't at the thumb, whatever the rules say: with the hand low or seen from behind the 3D hand's thumb and
	 * index finger are too close, and the rules alone clicked. Higher takes more false clicks away, and pinches of people the network
	 * wasn't trained on.
	 */
	static constexpr float kLikely = 0.2f;
	static constexpr float kSure = 0.1f;  //!< under it the pinch is over, whatever the rules say
	static constexpr float kShared = 0.6f; //!< over it, all fingers together, the thumb is at one of them
	static constexpr int kFrames = 2;
	static constexpr int64_t kWaitNs = 33'000'000, kGapNs = 250'000'000, kHeldNs = 800'000'000;

	const Full *m_full = nullptr;
	const Bridge *m_bridge = nullptr;
	Past m_fits, m_cameras;
	float m_p[7] = {};
	int64_t m_last = 0, m_rules_ns = 0;
	int m_net = -1, m_best = -1, m_near = 0, m_open = 0;
	int m_finger = -1, m_ends = 0;
	int m_first = -1, m_next = -1, m_turned = 0, m_off = 0; //!< changed()
	int64_t m_first_ns = 0;
	bool m_first_seen = false; //!< the network was sure of that finger once
	bool m_fist = false;
};

} // namespace ovrn::gest
