// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The thumb to middle, ring and little finger pinches of a bare hand (header only, unit tested). The index
 *         finger's is the trigger and keeps its own rule (ovrn_gesture_rules.hpp).
 *
 * The distance MediaPipe reads from one camera isn't enough for these fingers: in two recordings of 2026-11-28 (1.2 hand
 * minutes; checked against the pictures at the readings looked at: open hands edge-on, curled hands with the thumb away)
 * it was under 0.50 palm widths 37 times. A pinch begins when, kActivateFrames camera frames in a row,
 *  - the distance, averaged over the cameras that see the hand (the middle of the last 3 frames), is under the finger's "on",
 *  - the hand fitted in 3D has the two tips within "fit" too (not asked when both cameras read them together, under
 *    "sure", and agree: it gets stuck now and then),
 *  - the thumb is nearer this finger than any other by "margin" (after FrameHands' middle pinch, MIT), in the 3D hand give
 *    or take kFitSlack,
 *  - the cameras don't contradict each other by more than "agree",
 *  - the hand is no fist, and the index finger isn't pinching.
 * Readings left of those 37: 26 with the cameras averaged, 16 with the nearest finger, 0 with the 3D hand. It ends once
 * the distance is over "off" or the thumb clearly nearer another finger (kMoveOn) for kReleaseFrames frames, the hand
 * makes a fist, or nothing was measured for grace_ms.
 *
 * The recordings have no middle, ring or little pinch that could be told in the pictures, so how many real ones are
 * caught is NOT known; the limits are as loose as they can be without false pinches there. They are the same for both
 * hands and can be changed in the gesture config ("params": finger_on_middle, finger_fit_ring, ...).
 *
 * @ingroup st_ovrn
 */
#pragma once

#include <cmath>
#include <cstdint>
#include <map>
#include <string>

namespace ovrn::gest::fingers {

constexpr int kFingers = 3; //!< middle, ring, little
constexpr int kTips = 4;    //!< index, middle, ring, little
constexpr int kSmooth = 3; //!< the middle value of these (middle())
constexpr int kActivateFrames = 2;
constexpr int kReleaseFrames = 2;
//! The 3D hand may have another finger nearer the thumb by this much (palm widths).
constexpr float kFitSlack = 0.10f;
//! A pinch ends once the thumb is this much nearer another finger (palm widths).
constexpr float kMoveOn = 0.15f;
//! What a finger that isn't pinching can't go over: the dashboard's right click lets go at 0.65 and presses at 0.85.
constexpr float kOpenValue = 0.6f;

inline const char *
fingerName(int f)
{
	static const char *const names[kFingers] = {"middle", "ring", "little"};
	return f >= 0 && f < kFingers ? names[f] : "none";
}

//! Distances are thumb tip to fingertip / palm width.
struct Params
{
	float on[kFingers] = {0.55f, 0.60f, 0.65f};
	float off[kFingers] = {0.72f, 0.77f, 0.82f};
	float fit[kFingers] = {0.95f, 0.95f, 0.95f};
	float open[kFingers] = {1.10f, 1.25f, 1.45f}; //!< value 0 from here on
	float margin = 0.05f;
	float agree = 0.50f;
	float sure = 0.20f;       //!< so close, with two cameras apart by at most sure_agree: the 3D hand isn't asked
	float sure_agree = 0.10f;
	float min_confidence = 0.5f;
	float grace_ms = 100.0f;

	static Params
	fromMap(const std::map<std::string, float> &values)
	{
		Params p;
		const auto set = [&](const std::string &k, float *v) {
			auto it = values.find(k);
			if (it != values.end() && std::isfinite(it->second)) {
				*v = it->second;
			}
		};
		for (int f = 0; f < kFingers; f++) {
			set(std::string("finger_on_") + fingerName(f), &p.on[f]);
			set(std::string("finger_off_") + fingerName(f), &p.off[f]);
			set(std::string("finger_fit_") + fingerName(f), &p.fit[f]);
			set(std::string("pinch_open_") + fingerName(f), &p.open[f]);
			p.off[f] = std::fmax(p.off[f], p.on[f]);
		}
		set("finger_margin", &p.margin);
		set("finger_agree", &p.agree);
		set("finger_sure", &p.sure);
		set("finger_sure_agree", &p.sure_agree);
		return p;
	}
};

//! One camera frame's measurements.
struct Input
{
	bool valid = false;
	int64_t timestamp_ns = 0;
	float confidence = 0;
	float distance[kTips] = {}; //!< mean over the cameras
	int cameras = 0;            //!< that are sure of the hand
	float spread[kTips] = {};   //!< how far the cameras' readings are apart (0: one camera)
	bool fit_valid = false;
	float fit[kTips] = {}; //!< in the hand fitted in 3D
	float fit_palm_m = 0;
	bool fist = false;
	bool index_pinch = false;
};

//! Why a finger isn't pinching (the first that applies).
enum Why : int
{
	Pinching = 0,
	Confirming, //!< all holds, waiting for the next frame
	TooFar,
	NoHand,
	LowConfidence,
	OtherFinger,
	FitDisagrees,
	CamerasDisagree,
	Fist,
	IndexPinch,
	OtherPinch, //!< another finger of these is pinching
	kWhyCount,
};

inline const char *
whyName(int w)
{
	static const char *const names[kWhyCount] = {
	    "pinching",          "confirming",        "too far",           "no hand",
	    "low confidence",    "thumb nearer another finger", "3D hand disagrees", "cameras disagree",
	    "fist",              "index pinch",       "another finger's pinch",
	};
	return w >= 0 && w < kWhyCount ? names[w] : "?";
}

//! What a finger's pinch looks like now, for the logs.
struct State
{
	bool on = false;
	Why why = NoHand;
	int frames = 0;         //!< frames in a row that all conditions held
	float distance = NAN;   //!< smoothed
	float value = 0;        //!< 0 open .. kOpenValue, 1 while pinching
	int64_t close_ns = 0;   //!< the first frame of this approach under "on" (raw distance)
	int64_t open_ns = 0;    //!< the first frame of this release over "off" (raw distance)
	float latency_ms = 0;   //!< of the last press or release
	uint32_t presses = 0;
	uint32_t near_whys[kWhyCount] = {}; //!< frames under "on" that weren't pinching, by why (takeCounts())
};

class Detector
{
public:
	explicit Detector(const Params &p = {}) : m_p(p) {}

	const Params &
	params() const
	{
		return m_p;
	}

	const State &
	state(int f) const
	{
		return m_s[f];
	}

	//! The finger pinching, or -1.
	int
	pinching() const
	{
		return m_on;
	}

	//! A finger pinches or is about to: the index finger's pinch doesn't begin (its tip is often close by then).
	bool
	claimsThumb() const
	{
		for (const State &s : m_s) {
			if (s.on || s.frames > 0) {
				return true;
			}
		}
		return false;
	}

	//! Everything let go (the hand isn't tracked).
	bool
	reset()
	{
		const bool was = m_on >= 0;
		for (State &s : m_s) {
			s.on = false;
			s.why = NoHand;
			s.frames = 0;
			s.value = 0;
			s.distance = NAN;
			s.close_ns = s.open_ns = 0;
		}
		m_on = -1;
		m_count = m_next = 0;
		m_last = 0;
		m_open = 0;
		return was;
	}

	//! A camera frame at @p now; the same frame again changes nothing. True when a pinch began or ended.
	bool
	update(const Input &in, int64_t now)
	{
		const int64_t grace = (int64_t)(m_p.grace_ms * 1e6f);
		bool usable = in.valid && in.confidence >= m_p.min_confidence;
		for (int t = 0; t < kTips && usable; t++) {
			usable = std::isfinite(in.distance[t]) && std::isfinite(in.spread[t]);
		}
		// Old measurements count as none: they would hold a pinch for as long as they are repeated.
		if (usable && now - in.timestamp_ns > grace) {
			usable = false;
		}
		if (!usable) {
			if (m_last != 0 && now - m_last > grace) {
				return reset();
			}
			for (State &s : m_s) {
				s.frames = 0;
				if (!s.on) {
					s.why = in.valid ? LowConfidence : NoHand;
				}
			}
			return false;
		}
		if (in.timestamp_ns == m_last) {
			return false;
		}
		bool changed = false;
		if (m_last != 0 && (in.timestamp_ns < m_last || in.timestamp_ns - m_last > grace)) {
			changed = reset();
		}
		m_last = in.timestamp_ns;

		for (int t = 0; t < kTips; t++) {
			m_hist[m_next][t] = in.distance[t];
		}
		m_next = (m_next + 1) % kSmooth;
		m_count = m_count < kSmooth ? m_count + 1 : kSmooth;
		float d[kTips];
		for (int t = 0; t < kTips; t++) {
			// The middle of the last three: one wild reading (steps of 0.5 palm widths and more happen) changes nothing.
			d[t] = m_count < kSmooth ? in.distance[t] : middle(m_hist[0][t], m_hist[1][t], m_hist[2][t]);
		}

		for (int f = 0; f < kFingers; f++) {
			State &s = m_s[f];
			const int t = f + 1;
			s.distance = d[t];
			s.close_ns = in.distance[t] < m_p.on[f] ? (s.close_ns != 0 ? s.close_ns : in.timestamp_ns) : 0;
			s.open_ns = in.distance[t] > m_p.off[f] || nearerOther(in.distance, t) ? (s.open_ns != 0 ? s.open_ns : in.timestamp_ns) : 0;
		}
		// The pinch that's on: until it opens or the hand closes into a fist.
		if (m_on >= 0) {
			State &s = m_s[m_on];
			const bool away = s.distance > m_p.off[m_on] || nearerOther(d, m_on + 1);
			m_open = away ? m_open + 1 : 0;
			if (m_open >= kReleaseFrames || in.fist) {
				s.on = false;
				s.latency_ms = s.open_ns != 0 ? (float)(in.timestamp_ns - s.open_ns) * 1e-6f : 0.0f;
				m_on = -1;
				m_open = 0;
				changed = true;
			}
		}
		const bool was_on = m_on >= 0;
		for (int f = 0; f < kFingers; f++) {
			State &s = m_s[f];
			s.why = s.on ? Pinching : why(in, d, f, was_on);
			s.frames = s.why == Confirming && !changed ? s.frames + 1 : 0;
			if (s.why > TooFar && d[f + 1] < m_p.on[f]) {
				s.near_whys[s.why]++;
			}
			if (s.frames >= kActivateFrames && m_on < 0) {
				m_on = f;
				m_open = 0;
				s.on = true;
				s.why = Pinching;
				s.presses++;
				s.latency_ms = s.close_ns != 0 ? (float)(in.timestamp_ns - s.close_ns) * 1e-6f : 0.0f;
				changed = true;
			}
		}
		for (int f = 0; f < kFingers; f++) {
			State &s = m_s[f];
			if (m_on >= 0 && !s.on) {
				s.frames = 0;
			}
			s.value = s.on ? 1.0f : openValue(in, d, f);
		}
		return changed;
	}

	//! Zeroes the counts (after logging them).
	void
	takeCounts()
	{
		for (State &s : m_s) {
			s.presses = 0;
			for (uint32_t &n : s.near_whys) {
				n = 0;
			}
		}
	}

private:
	static float
	middle(float a, float b, float c)
	{
		return std::fmax(std::fmin(a, b), std::fmin(std::fmax(a, b), c));
	}

	//! Whether the thumb is clearly nearer another finger than @p t.
	static bool
	nearerOther(const float d[kTips], int t)
	{
		for (int k = 0; k < kTips; k++) {
			if (d[k] + kMoveOn < d[t]) {
				return true;
			}
		}
		return false;
	}

	Why
	why(const Input &in, const float d[kTips], int f, bool other_on) const
	{
		const int t = f + 1;
		if (!(d[t] < m_p.on[f])) {
			return TooFar;
		}
		if (in.fist) {
			return Fist;
		}
		// A started index pinch stays one: taking it over cut real ones short (2 of about 10, 2026-11-29 17:53).
		if (in.index_pinch) {
			return IndexPinch;
		}
		if (other_on) {
			return OtherPinch;
		}
		// Both cameras read the tips together and agree: the 3D hand can be stuck (a little finger pinch held for 5 s in the
		// 2026-11-29 17:34 session read 0.12 in both while the 3D hand said 1.45).
		const bool sure = in.cameras >= 2 && d[t] < m_p.sure && in.spread[t] <= m_p.sure_agree;
		if (!sure && (!in.fit_valid || !(in.fit[t] < m_p.fit[f]))) {
			return FitDisagrees;
		}
		for (int k = 0; k < kTips; k++) {
			if (k != t && !(d[t] + m_p.margin < d[k] && (sure || in.fit[t] < in.fit[k] + kFitSlack))) {
				return OtherFinger;
			}
		}
		return in.spread[t] > m_p.agree ? CamerasDisagree : Confirming;
	}

	//! The analog value of a finger that isn't pinching: the smaller of what the cameras and the 3D hand say.
	float
	openValue(const Input &in, const float d[kTips], int f) const
	{
		const int t = f + 1;
		const float range = m_p.open[f] - m_p.on[f];
		if (!in.fit_valid || in.fist || !(range > 0.0f)) {
			return 0.0f;
		}
		const float worst = std::fmax(d[t], in.fit[t] - (m_p.fit[f] - m_p.on[f]));
		const float v = std::fmax(0.0f, std::fmin(1.0f, (m_p.open[f] - worst) / range));
		return std::isfinite(v) ? v * kOpenValue : 0.0f;
	}

	Params m_p;
	State m_s[kFingers];
	int m_on = -1, m_open = 0;
	float m_hist[kSmooth][kTips] = {};
	int m_count = 0, m_next = 0;
	int64_t m_last = 0;
};

} // namespace ovrn::gest::fingers
