// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: whether a track is still on a hand (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <cstdint>

namespace xrt::tracking::hand::mercury {

//! What MediaPipe's landmark model says about one track this frame.
enum class TrackSeen
{
	Unknown, //!< it didn't run on this track
	NoHand,  //!< it ran and saw no hand where the track is, in any view
	Hand,    //!< it saw a hand where the track is
};

/*!
 * A track MediaPipe sees no hand at for kMaxUnseenNs is dropped, so the detector looks for that hand again. Mercury's
 * own keypoint model can stay on something else: 2026-11-28 (camera-20261128-233422) the right track stayed on a
 * monitor for 6 s with MediaPipe's presence at 0.00-0.25 (0.95-0.99 on hands); as it counted as tracked, the right hand
 * wasn't looked for and the left track went over to it. One object per hand. MediaPipe's left / right score isn't used:
 * in that recording it called both hands wrong for a second with each track on its own hand.
 */
class TrackCheck
{
public:
	//! Presence below kNoHand counts in full (0.1 s drops the track); up to the presence a hand needs, a quarter (0.4 s):
	//! MediaPipe doubted a real fist for a second at 0.1-0.5 (camera-20261128-235359).
	static constexpr int64_t kMaxUnseenNs = 100 * 1000 * 1000LL;
	static constexpr float kNoHand = 0.1f, kDoubtWeight = 0.25f;
	//! A longer gap between frames is a stall and counts for nothing.
	static constexpr int64_t kMaxStepNs = 100 * 1000 * 1000LL;

	//! One frame; true: drop the track.
	bool
	update(int64_t frame_ns, bool tracked, TrackSeen seen, float presence)
	{
		int64_t step = m_last_ns != 0 ? frame_ns - m_last_ns : 0;
		step = step < 0 || step > kMaxStepNs ? 0 : step;
		m_last_ns = frame_ns;
		if (!tracked || seen == TrackSeen::Hand) {
			m_unseen_ns = 0;
		} else if (seen == TrackSeen::NoHand) {
			m_unseen_ns += (int64_t)(step * (presence < kNoHand ? 1.0f : kDoubtWeight));
		}
		if (m_unseen_ns < kMaxUnseenNs) {
			return false;
		}
		m_unseen_ns = 0;
		return true;
	}

private:
	int64_t m_last_ns = 0, m_unseen_ns = 0;
};

} // namespace xrt::tracking::hand::mercury
