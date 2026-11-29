// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for which detections start a hand (Mercury's hg_detection_select.hpp). Hand-made boxes, not tracking
 *         data.
 */
#include "hg_detection_select.hpp"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <random>
#include <utility>

using namespace xrt::tracking::hand::mercury;

namespace {

struct Roi
{
	float x = 0, y = 0, size = 0;
	bool found = false;
	float hand_detection_confidence = 0;
};

Roi
box(float x, float conf, float size = 100)
{
	return {x, 100, size, conf > 0.3f, conf > 0.3f ? conf : 0.0f};
}

float
iou(const Roi &a, const Roi &b)
{
	if (!a.found || !b.found) {
		return -1;
	}
	const auto len = [](float p, float s, float q, float t) {
		return std::max(0.0f, std::min(p + s / 2, q + t / 2) - std::max(p - s / 2, q - t / 2));
	};
	const float i = len(a.x, a.size, b.x, b.size) * len(a.y, a.size, b.y, b.size);
	return i / (a.size * a.size + b.size * b.size - i);
}

constexpr DetectionRules kBoth{true, 0.55f, 0.4f, 0.2f, 2, true};

struct Scene
{
	Roi det[2][2], tracked[2][2];
	bool wants[2] = {true, true};
	DetectionRules rules = kBoth;

	DetectionOutcome
	run()
	{
		return select_detections(det, tracked, wants, rules, iou);
	}

	//! The same scene with the hands' names exchanged.
	Scene
	swapped() const
	{
		Scene s = *this;
		for (int v = 0; v < 2; v++) {
			std::swap(s.det[v][0], s.det[v][1]);
			std::swap(s.tracked[v][0], s.tracked[v][1]);
		}
		std::swap(s.wants[0], s.wants[1]);
		return s;
	}
};

//! The code before 2026-11-28 (hg_sync.cpp), kept to show what changed.
DetectionOutcome
before(Scene s)
{
	DetectionOutcome out;
	for (int h = 0; h < 2; h++) {
		if (std::max(s.det[0][h].hand_detection_confidence, s.det[1][h].hand_detection_confidence) <
		    s.rules.acquire) {
			continue;
		}
		for (auto &v : s.det) {
			if (v[h].hand_detection_confidence < s.rules.acquire) {
				v[h].found = false;
			}
		}
		out.detected[h] = true;
		if (s.wants[h]) {
			for (int v = 0; v < 2; v++) {
				out.refused[h] |= s.rules.no_hands_tracked ? iou(s.det[v][h], s.det[v][!h]) > s.rules.max_iou_double
				                                           : iou(s.det[v][h], s.tracked[v][!h]) > s.rules.max_iou_single;
			}
			out.assign[h] = !out.refused[h];
		}
	}
	return out;
}

Scene
random_scene(std::mt19937 &rng)
{
	std::uniform_real_distribution<float> u(0, 1);
	Scene s;
	for (int v = 0; v < 2; v++) {
		for (int h = 0; h < 2; h++) {
			s.det[v][h] = box(60 * u(rng), u(rng), 80 + 40 * u(rng));
			s.tracked[v][h] = box(60 * u(rng), 0);
		}
	}
	const int one_view = (int)(3 * u(rng));
	if (one_view < 2) { // the normal case: the detector ran in one camera
		s.det[one_view][0] = s.det[one_view][1] = Roi{};
		s.rules.num_views = 1;
	}
	const int tracked = (int)(3 * u(rng));
	if (tracked < 2) {
		s.rules.no_hands_tracked = false;
		s.wants[tracked] = false;
		s.tracked[0][tracked] = box(60 * u(rng), 1);
		s.tracked[1][tracked] = box(60 * u(rng), 1);
	}
	return s;
}

} // namespace

TEST_CASE("Hand detection selection: the left hand isn't refused for a box the right hand wouldn't be")
{
	// The left hand confident in both cameras; the right confident in camera 1, elsewhere, with a weak box (below the
	// acquire confidence) on the left hand in camera 0.
	Scene s;
	s.det[0][0] = box(100, 0.9f);
	s.det[1][0] = box(100, 0.9f);
	s.det[0][1] = box(100, 0.4f);
	s.det[1][1] = box(500, 0.9f);
	Scene m = s.swapped();
	const DetectionOutcome left = s.run();
	CHECK(left.assign[0]);
	CHECK(left.assign[1]);

	const DetectionOutcome right = m.run();
	CHECK(right.assign[0]);
	CHECK(right.assign[1]);
}

TEST_CASE("Hand detection selection: exchanging the hands exchanges the outcome")
{
	std::mt19937 rng(1);
	int differ = 0;
	for (int i = 0; i < 200000; i++) {
		Scene s = random_scene(rng);
		Scene w = s.swapped();
		const DetectionOutcome a = s.run(), b = w.run();
		for (int h = 0; h < 2; h++) {
			differ += a.detected[h] != b.detected[!h] || a.assign[h] != b.assign[!h] || a.refused[h] != b.refused[!h];
		}
	}
	CHECK(differ == 0);
}

TEST_CASE("Hand detection selection: neither hand loses a start it had before")
{
	std::mt19937 rng(2);
	int lost[2] = {0, 0}, gained[2] = {0, 0}, detected_changed = 0;
	for (int i = 0; i < 200000; i++) {
		Scene s = random_scene(rng);
		const DetectionOutcome old = before(s), now = s.run();
		for (int h = 0; h < 2; h++) {
			lost[h] += old.assign[h] && !now.assign[h];
			gained[h] += !old.assign[h] && now.assign[h];
			detected_changed += old.detected[h] != now.detected[h];
		}
	}
	CHECK(lost[0] == 0);
	CHECK(lost[1] == 0);
	CHECK(gained[0] > 0);
	CHECK(gained[1] > 0);
	CHECK(detected_changed == 0);
}

TEST_CASE("Hand detection selection: hands overlapping in one camera but apart in the other are two hands")
{
	for (int lost = 0; lost < 2; lost++) {
		Scene s;
		s.rules.no_hands_tracked = false;
		s.wants[!lost] = false;
		s.tracked[0][!lost] = s.tracked[1][!lost] = box(100, 1);
		s.det[0][lost] = box(110, 0.9f); // in front of each other for camera 0
		s.det[1][lost] = box(300, 0.9f);
		CHECK(s.run().assign[lost]);
		s.det[1][lost] = box(110, 0.9f); // and in both: one hand
		CHECK(s.run().refused[lost]);
	}
}

TEST_CASE("Hand detection selection: two confident hands in one place stay refused, both")
{
	Scene s;
	s.det[0][0] = box(100, 0.9f);
	s.det[0][1] = box(105, 0.9f);
	const DetectionOutcome o = s.run();
	CHECK(o.refused[0]);
	CHECK(o.refused[1]);
	CHECK_FALSE(o.assign[0]);
	CHECK_FALSE(o.assign[1]);
}

TEST_CASE("Hand detection selection: a lost hand comes back as itself and never on the tracked one")
{
	for (int lost = 0; lost < 2; lost++) {
		Scene s;
		s.rules.no_hands_tracked = false;
		s.wants[!lost] = false;
		s.tracked[0][!lost] = box(100, 1);
		s.det[0][lost] = box(400, 0.9f);
		DetectionOutcome o = s.run();
		CHECK(o.assign[lost]);
		CHECK_FALSE(o.assign[!lost]);

		s.det[0][lost] = box(105, 0.9f);
		o = s.run();
		CHECK(o.refused[lost]);
		CHECK_FALSE(o.assign[lost]);
	}
}

TEST_CASE("Hand detection selection: a weak detection starts no hand")
{
	Scene s;
	s.det[0][0] = box(100, 0.54f);
	s.det[0][1] = box(300, 0.54f);
	const DetectionOutcome o = s.run();
	CHECK_FALSE(o.detected[0]);
	CHECK_FALSE(o.detected[1]);
	CHECK_FALSE(o.refused[0]);
	CHECK_FALSE(o.refused[1]);
}
