// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the per-joint flag decision (hg_joint_flags.hpp): which joints the stereo
 *         agreement may invalidate (A3/4b) and when. The protected set is the design's decision 5:
 *         the palm, the wrist (convert() drops the whole hand when it is invalid) and the four
 *         metacarpals (no stereo measurement of their own).
 */
#include "catch_amalgamated.hpp"

#include "hg_joint_flags.hpp"

#include <cmath>

using namespace xrt::tracking::hand::mercury;

TEST_CASE("thresholdable: the palm, the wrist and the metacarpals are never thresholded")
{
	static const enum xrt_hand_joint kProtected[] = {
		XRT_HAND_JOINT_PALM,
		XRT_HAND_JOINT_WRIST,
		XRT_HAND_JOINT_INDEX_METACARPAL,
		XRT_HAND_JOINT_MIDDLE_METACARPAL,
		XRT_HAND_JOINT_RING_METACARPAL,
		XRT_HAND_JOINT_LITTLE_METACARPAL,
	};
	for (enum xrt_hand_joint j : kProtected) {
		CHECK(!thresholdable(j));
	}
}

TEST_CASE("thresholdable: exactly the 20 mapped finger joints, each once through the table")
{
	bool seen[26] = {};
	int count = 0;
	for (int f = 0; f < 5; f++) {
		for (int c = 1; c < 5; c++) {
			const int j = joints_5x5_to_26[f][c];
			CHECK(!seen[j]); // every mapped joint appears exactly once
			seen[j] = true;
			count++;
		}
	}
	CHECK(count == 20);
	int thresholded = 0;
	for (int i = 0; i < 26; i++) {
		const bool t = thresholdable((enum xrt_hand_joint)i);
		CHECK(t == seen[i]); // the predicate and the table agree on all 26
		thresholded += t ? 1 : 0;
	}
	CHECK(thresholded == 20);
}

TEST_CASE("stereo_keypoint: the shared enumeration covers 1..20 exactly once, each on a thresholdable joint")
{
	bool seen[21] = {};
	for (int f = 0; f < 5; f++) {
		for (int c = 1; c < 5; c++) {
			const int k = stereo_keypoint(f, c);
			CHECK(k >= 1);
			CHECK(k <= 20);
			CHECK(!seen[k]);
			seen[k] = true;
			CHECK(thresholdable(joints_5x5_to_26[f][c]));
		}
	}
	for (int k = 1; k <= 20; k++) {
		CHECK(seen[k]);
	}
}

TEST_CASE("clears_flags: no meeting never clears, the 0.3 floor never clears, 0.5 clears past 12 mm")
{
	CHECK(!clears_flags(false, 0.5f, 0.5f)); // no meeting this frame: kept (decision 5)
	CHECK(!clears_flags(true, -1.0f, 0.5f)); // the no-evidence miss sentinel
	CHECK(!clears_flags(true, NAN, 0.5f));   // agreement(NAN) = 1.0
	CHECK(!clears_flags(true, 0.0f, 0.5f));  // agreement 1.0
	CHECK(!clears_flags(true, 0.012f, 0.5f)); // agreement == 0.5 exactly: the < is strict
	CHECK(clears_flags(true, 0.013f, 0.5f)); // past 12 mm
	CHECK(clears_flags(true, 0.5f, 0.5f));   // the floor 0.3 is below 0.5
	CHECK(!clears_flags(true, 0.5f, 0.3f));  // the floor never clears at the floor
	CHECK(clears_flags(true, 0.005f, 1.0f)); // agreement ~0.985 is below 1.0
}
