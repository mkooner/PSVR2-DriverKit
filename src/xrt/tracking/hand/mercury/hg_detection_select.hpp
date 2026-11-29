// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: which detections start a hand (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <algorithm>

namespace xrt::tracking::hand::mercury {

struct DetectionRules
{
	bool any_view;         //!< a hand starts from its best view alone; views below @ref acquire then get no region
	float acquire;         //!< the confidence that starts a hand
	float max_iou_double;  //!< no hand tracked: two detections overlapping more than this, in every view with both, are both refused
	float max_iou_single;  //!< one hand tracked: a detection overlapping it more than this, in every view with both, is refused
	int num_views;         //!< views the detector ran in this frame
	bool no_hands_tracked; //!< neither hand was tracked last frame
};

struct DetectionOutcome
{
	bool detected[2] = {false, false}; //!< confident enough to start a hand
	bool assign[2] = {false, false};   //!< its regions are to be taken
	bool refused[2] = {false, false};  //!< would have been taken, but overlaps the other hand
};

/*!
 * @p det [view][hand] are this frame's detections (changed: with any_view, views that aren't confident lose their
 * region), @p tracked [view][hand] the current regions of interest, @p wants [hand] whether the hand needs a
 * detection (wasn't tracked). @p iou (a, b): the boxes' overlap, negative when either isn't found.
 */
template <class Roi, class Iou>
DetectionOutcome
select_detections(Roi (&det)[2][2],
                  const Roi (&tracked)[2][2],
                  const bool (&wants)[2],
                  const DetectionRules &rules,
                  Iou &&iou)
{
	DetectionOutcome out;
	/*
	 * Both hands' views are sorted out before either hand is compared with the other: done hand by hand, the left
	 * hand was compared with the right's views that weren't confident (and so refused), the right never with the left's.
	 */
	for (int hand = 0; hand < 2; hand++) {
		const float c0 = det[0][hand].hand_detection_confidence, c1 = det[1][hand].hand_detection_confidence;
		if (rules.any_view) {
			out.detected[hand] = std::max(c0, c1) >= rules.acquire;
			for (int view = 0; view < 2 && out.detected[hand]; view++) {
				if (det[view][hand].hand_detection_confidence < rules.acquire) {
					det[view][hand].found = false;
				}
			}
		} else {
			out.detected[hand] = (c0 + c1) / (float)rules.num_views >= rules.acquire;
		}
	}
	for (int hand = 0; hand < 2; hand++) {
		if (!out.detected[hand] || !wants[hand]) {
			continue;
		}
		int compared = 0, overlapping = 0;
		for (int view = 0; view < 2; view++) {
			const Roi &other = rules.no_hands_tracked ? det[view][!hand] : tracked[view][!hand];
			const float o = iou(det[view][hand], other);
			compared += o >= 0 ? 1 : 0;
			overlapping += o > (rules.no_hands_tracked ? rules.max_iou_double : rules.max_iou_single) ? 1 : 0;
		}
		// Two boxes on one hand overlap in every camera that has both; hands close together only in some.
		const bool ok = overlapping == 0 || overlapping < compared;
		out.assign[hand] = ok;
		out.refused[hand] = !ok;
	}
	return out;
}

} // namespace xrt::tracking::hand::mercury
