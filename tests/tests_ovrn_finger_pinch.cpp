// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the middle, ring and little finger pinches (ovrn_finger_pinch.hpp) and their distances
 *         (hg_gesture_geometry.hpp). Made-up measurements, not tracking data.
 */
#include "ovrn_finger_pinch.hpp"
#include "hg_gesture_geometry.hpp"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <vector>

using namespace ovrn::gest::fingers;
namespace geo = xrt::tracking::hand::mercury::gesture;

namespace {

constexpr int64_t kFrame = 1000000000LL / 60;

Input
openHand()
{
	Input in;
	in.valid = in.fit_valid = true;
	in.confidence = 0.95f;
	in.fit_palm_m = 0.065f;
	const float d[kTips] = {1.1f, 1.4f, 1.6f, 1.8f};
	for (int t = 0; t < kTips; t++) {
		in.distance[t] = in.fit[t] = d[t];
	}
	return in;
}

//! Thumb on finger @p f (0 middle .. 2 little), the neighbours half closed with it.
Input
pinchOf(int f, float d = 0.3f)
{
	Input in = openHand();
	for (int t = 0; t < kTips; t++) {
		in.distance[t] = in.fit[t] = d + 0.35f * (float)std::abs(t - (f + 1));
	}
	return in;
}

struct Run
{
	Detector d;
	int64_t t = 1000000000;
	int changes = 0;

	void
	feed(Input in, int frames)
	{
		for (int i = 0; i < frames; i++) {
			t += kFrame;
			in.timestamp_ns = t;
			changes += d.update(in, t) ? 1 : 0;
		}
	}

	bool
	only(int f) const
	{
		for (int k = 0; k < kFingers; k++) {
			if (d.state(k).on != (k == f)) {
				return false;
			}
		}
		return d.pinching() == f;
	}
};

} // namespace

TEST_CASE("finger pinch: each finger presses and releases on its own")
{
	for (int f = 0; f < kFingers; f++) {
		Run r;
		r.feed(openHand(), 20);
		CHECK(r.only(-1));
		r.feed(pinchOf(f), 10);
		CHECK(r.only(f));
		CHECK(r.d.state(f).value == 1.0f);
		for (int k = 0; k < kFingers; k++) {
			CHECK((k == f || r.d.state(k).value <= kOpenValue));
		}
		r.feed(openHand(), 10);
		CHECK(r.only(-1));
		CHECK(r.changes == 2);
		CHECK(r.d.state(f).presses == 1);
	}
}

TEST_CASE("finger pinch: two hands don't share anything")
{
	Run left, right;
	left.feed(pinchOf(0), 10);
	right.feed(pinchOf(2), 10);
	CHECK(left.only(0));
	CHECK(right.only(2));
	left.feed(openHand(), 10);
	CHECK(left.only(-1));
	CHECK(right.only(2));
}

TEST_CASE("finger pinch: from one finger straight to the next")
{
	Run r;
	for (int f : {0, 1, 2, 1, 0}) {
		r.feed(pinchOf(f), 12);
		CHECK(r.only(f));
	}
}

TEST_CASE("finger pinch: an index pinch is none of these, and these keep the index from beginning")
{
	Run r;
	Input in = openHand();
	const float d[kTips] = {0.2f, 0.5f, 0.6f, 0.65f};
	for (int t = 0; t < kTips; t++) {
		in.distance[t] = in.fit[t] = d[t];
	}
	r.feed(in, 30);
	CHECK(r.only(-1));
	CHECK_FALSE(r.d.claimsThumb());
	// Claimed from the first frame that holds, before the press.
	Run q;
	q.feed(openHand(), 10);
	CHECK_FALSE(q.d.claimsThumb());
	bool claimed_before = false;
	for (int i = 0; i < 10 && !q.d.state(1).on; i++) {
		q.feed(pinchOf(1), 1);
		claimed_before = claimed_before || (q.d.claimsThumb() && !q.d.state(1).on);
	}
	CHECK(claimed_before);
	CHECK(q.d.claimsThumb());
	// With the index already pinching, no other begins, however clearly the thumb is on it, and the index keeps its pinch.
	for (float d : {0.05f, 0.2f, 0.4f}) {
		Run p;
		in = pinchOf(0, d);
		in.cameras = 2;
		in.index_pinch = true;
		p.feed(in, 30);
		CHECK(p.only(-1));
		CHECK_FALSE(p.d.claimsThumb());
		CHECK(p.d.state(0).why == IndexPinch);
		in.index_pinch = false;
		p.feed(in, 10);
		CHECK(p.only(0));
	}
}

TEST_CASE("finger pinch: an open hand edge-on, as read on 2026-11-28, isn't a pinch")
{
	// 233422 right at 12.53 s: one camera read ring 0.34 and little 0.43; the hand fitted in 3D was open.
	Run r;
	Input in = openHand();
	const float d[kTips] = {0.64f, 0.50f, 0.34f, 0.43f}, fit[kTips] = {1.35f, 1.62f, 1.64f, 1.61f};
	for (int t = 0; t < kTips; t++) {
		in.distance[t] = d[t];
		in.fit[t] = fit[t];
	}
	r.feed(in, 60);
	CHECK(r.only(-1));
	CHECK(r.d.state(1).why == FitDisagrees);
	for (int f = 0; f < kFingers; f++) {
		CHECK(r.d.state(f).value < 0.35f);
	}
	CHECK(r.d.state(1).near_whys[FitDisagrees] > 50);
}

TEST_CASE("finger pinch: both cameras together on it, the 3D hand stuck, as read on 2026-11-29")
{
	// 17:34:24 right little finger, held for 5 s: 0.12 in both cameras, the hand fitted in 3D 1.45.
	Input in = openHand();
	const float d[kTips] = {1.1f, 0.8f, 0.45f, 0.12f}, fit[kTips] = {1.2f, 1.3f, 1.4f, 1.45f};
	for (int t = 0; t < kTips; t++) {
		in.distance[t] = d[t];
		in.spread[t] = 0.03f;
		in.fit[t] = fit[t];
	}
	in.cameras = 2;
	Run r;
	r.feed(in, 10);
	CHECK(r.only(2));
	Run no_fit;
	in.fit_valid = false;
	no_fit.feed(in, 10);
	CHECK(no_fit.only(2));
	in.fit_valid = true;
	// Not with one camera, when they differ, when not that close, or with the thumb nearer another finger.
	Input one = in, differ = in, far = in, other = in, index = in;
	one.cameras = 1;
	differ.spread[3] = 0.12f;
	far.distance[3] = 0.22f;
	other.distance[2] = 0.14f;
	for (const Input &no : {one, differ, far, other}) {
		Run q;
		q.feed(no, 20);
		CHECK(q.only(-1));
	}
	// Not over an index pinch.
	index.index_pinch = true;
	Run p;
	p.feed(index, 10);
	CHECK(p.only(-1));
	const Params set = Params::fromMap({{"finger_sure", 0.3f}, {"finger_sure_agree", 0.2f}});
	CHECK(set.sure == 0.3f);
	CHECK(set.sure_agree == 0.2f);
}

TEST_CASE("finger pinch: every guard alone holds it back, and says so")
{
	struct Case
	{
		Why why;
		Input in;
	};
	std::vector<Case> cases;
	Input in = pinchOf(1);
	in.fist = true;
	cases.push_back({Fist, in});
	in = pinchOf(1);
	in.fit_valid = false;
	cases.push_back({FitDisagrees, in});
	in = pinchOf(1);
	in.fit[2] = 1.0f;
	cases.push_back({FitDisagrees, in});
	in = pinchOf(1);
	in.distance[1] = 0.33f;
	cases.push_back({OtherFinger, in});
	in = pinchOf(1);
	in.distance[0] = 0.1f;
	cases.push_back({OtherFinger, in});
	in = pinchOf(1);
	in.fit[0] = 0.15f; // the 3D hand has the index finger nearer
	cases.push_back({OtherFinger, in});
	in = pinchOf(1);
	in.spread[2] = 0.6f;
	cases.push_back({CamerasDisagree, in});
	in = pinchOf(1, 0.62f);
	cases.push_back({TooFar, in});
	in = pinchOf(1);
	in.confidence = 0.3f;
	cases.push_back({LowConfidence, in});
	in = pinchOf(1);
	in.valid = false;
	cases.push_back({NoHand, in});
	for (const Case &c : cases) {
		Run r;
		r.feed(openHand(), 5);
		r.feed(c.in, 4);
		CAPTURE(whyName(c.why));
		CHECK(r.only(-1));
		CHECK(r.d.state(1).why == c.why);
	}
}

TEST_CASE("finger pinch: hovering around the limit doesn't flicker")
{
	for (int f = 0; f < kFingers; f++) {
		Run r;
		r.feed(pinchOf(f), 10);
		const int before = r.changes;
		for (int i = 0; i < 200; i++) {
			// Around "on" and up to just under "off".
			r.feed(pinchOf(f, Params{}.on[f] - 0.05f + 0.2f * (float)(i % 2)), 1);
		}
		CHECK(r.changes == before);
		CHECK(r.only(f));
	}
}

TEST_CASE("finger pinch: a single frame neither presses nor releases")
{
	Run r;
	r.feed(openHand(), 10);
	r.feed(pinchOf(0), 1);
	r.feed(openHand(), 10);
	CHECK(r.changes == 0);
	r.feed(pinchOf(0), 10);
	CHECK(r.only(0));
	Input out = openHand();
	r.feed(out, 1);
	r.feed(pinchOf(0), 10);
	CHECK(r.changes == 1);
}

TEST_CASE("finger pinch: one wild reading doesn't drop a held pinch")
{
	for (float spike : {1.4f, 2.5f, 6.0f}) {
		for (int f = 0; f < kFingers; f++) {
			Run r;
			r.feed(pinchOf(f), 10);
			for (int i = 0; i < 20; i++) {
				Input in = pinchOf(f);
				in.distance[f + 1] = spike;
				r.feed(in, 1);
				CHECK(r.only(f));
				r.feed(pinchOf(f), 4);
				CHECK(r.only(f));
			}
			CHECK(r.changes == 1);
			// Two of three frames wild for one camera frame only: the release needs a second one.
			Input in = pinchOf(f);
			in.distance[f + 1] = spike;
			r.feed(in, 1);
			r.feed(pinchOf(f), 1);
			r.feed(in, 1);
			CHECK(r.only(f));
			r.feed(pinchOf(f), 6);
			CHECK(r.only(f));
		}
	}
}

TEST_CASE("finger pinch: presses through readings that are wild every other frame")
{
	Run r;
	r.feed(openHand(), 10);
	for (int i = 0; i < 8; i++) {
		r.feed(pinchOf(1), 1);
		Input in = pinchOf(1);
		in.distance[2] = 2.5f;
		r.feed(in, 1);
		r.feed(pinchOf(1), 1);
	}
	CHECK(r.only(1));
	Run q;
	q.feed(openHand(), 10);
	for (int i = 0; i < 20; i++) {
		// Never close in most of three frames: no press.
		q.feed(pinchOf(1), 1);
		q.feed(openHand(), 2);
	}
	CHECK(q.changes == 0);
	// Two wild readings apart by one frame while pinching.
	r.feed(pinchOf(1), 4);
	const int before = r.changes;
	Input in = pinchOf(1);
	in.distance[2] = 2.5f;
	for (int i = 0; i < 10; i++) {
		r.feed(in, 1);
		r.feed(pinchOf(1), 2);
	}
	CHECK(r.changes == before);
	// A single good frame between two wild ones: the first frame that holds is the second good one, not a restart.
	Run p;
	p.feed(openHand(), 10);
	p.feed(pinchOf(1), 1);
	p.feed(in, 1);
	p.feed(pinchOf(1), 2);
	CHECK(p.only(1));
	Run raw;
	raw.feed(openHand(), 10);
	raw.feed(pinchOf(1), 2);
	CHECK(raw.d.state(1).frames == 1); // the middle of three: one frame later than the raw reading
}

TEST_CASE("finger pinch: quick to press and to release")
{
	for (int f = 0; f < kFingers; f++) {
		Run r;
		r.feed(openHand(), 10);
		int n = 0;
		while (!r.d.state(f).on && n < 30) {
			r.feed(pinchOf(f, 0.2f), 1);
			n++;
		}
		CHECK(n <= 4); // 67 ms
		CHECK(r.d.state(f).latency_ms <= 51.0f);
		n = 0;
		while (r.d.state(f).on && n < 30) {
			r.feed(openHand(), 1);
			n++;
		}
		CHECK(n <= 4);
		CHECK(r.d.state(f).latency_ms <= 51.0f);
	}
}

TEST_CASE("finger pinch: slow closing presses once")
{
	for (int f = 0; f < kFingers; f++) {
		Run r;
		for (int i = 0; i <= 120; i++) {
			r.feed(pinchOf(f, 1.2f - 0.9f * (float)i / 120.0f), 1);
		}
		CHECK(r.changes == 1);
		for (int i = 0; i <= 120; i++) {
			r.feed(pinchOf(f, 0.3f + 0.9f * (float)i / 120.0f), 1);
		}
		CHECK(r.changes == 2);
		CHECK(r.only(-1));
	}
}

TEST_CASE("finger pinch: a short loss is bridged, a longer one lets go, never stuck")
{
	Run r;
	r.feed(pinchOf(2), 10);
	Input none;
	for (int i = 0; i < 4; i++) { // 67 ms
		r.t += kFrame;
		r.d.update(none, r.t);
	}
	CHECK(r.only(2));
	r.feed(pinchOf(2), 5);
	CHECK(r.only(2));
	for (int i = 0; i < 8; i++) {
		r.t += kFrame;
		r.d.update(none, r.t);
	}
	CHECK(r.only(-1));
	CHECK(r.d.state(2).value == 0.0f);
	// The same old measurement repeated for ever doesn't hold it either.
	r.feed(pinchOf(2), 10);
	Input stale = pinchOf(2);
	stale.timestamp_ns = r.t;
	for (int i = 0; i < 12; i++) {
		r.t += kFrame;
		r.d.update(stale, r.t);
	}
	CHECK(r.only(-1));
	// And the hand going away at once.
	r.feed(pinchOf(1), 10);
	CHECK(r.only(1));
	CHECK(r.d.reset());
	CHECK(r.only(-1));
	CHECK_FALSE(r.d.reset());
}

TEST_CASE("finger pinch: low confidence is as no hand")
{
	Run r;
	r.feed(pinchOf(0), 10);
	Input in = pinchOf(0);
	in.confidence = 0.2f;
	r.feed(in, 12);
	CHECK(r.only(-1));
}

TEST_CASE("finger pinch: closing into a fist ends it")
{
	Run r;
	r.feed(pinchOf(0), 10);
	Input in = pinchOf(0);
	in.fist = true;
	r.feed(in, 1);
	CHECK(r.only(-1));
	r.feed(in, 30);
	CHECK(r.only(-1));
}

TEST_CASE("finger pinch: the same frame again changes nothing")
{
	Run r;
	r.feed(openHand(), 10);
	Input in = pinchOf(0);
	in.timestamp_ns = r.t + kFrame;
	for (int i = 0; i < 20; i++) {
		CHECK_FALSE(r.d.update(in, in.timestamp_ns + i * 1000000));
	}
	CHECK(r.only(-1));
}

TEST_CASE("finger pinch: bad numbers are no measurement")
{
	for (float bad : {NAN, INFINITY}) {
		Run r;
		Input in = pinchOf(1);
		in.distance[0] = bad;
		r.feed(in, 20);
		CHECK(r.only(-1));
		in = pinchOf(1);
		in.fit[2] = bad;
		r.feed(in, 20);
		CHECK(r.only(-1));
		CHECK(std::isfinite(r.d.state(1).value));
	}
}

TEST_CASE("finger pinch: values and config")
{
	// Never enough for the dashboard's right click while it isn't a pinch.
	Run r;
	Input in = pinchOf(2, 0.0f);
	in.spread[3] = 2.0f;
	r.feed(in, 30);
	CHECK(r.d.state(2).value <= kOpenValue);
	CHECK(r.d.state(2).value > 0.5f);

	const Params p = Params::fromMap({{"finger_on_ring", 0.4f}, {"finger_fit_little", 0.7f}, {"finger_off_middle", 0.1f},
	                                  {"finger_margin", 0.2f}, {"finger_agree", NAN}});
	CHECK(p.on[1] == 0.4f);
	CHECK(p.fit[2] == 0.7f);
	CHECK(p.off[0] == p.on[0]); // never under "on"
	CHECK(p.margin == 0.2f);
	CHECK(p.agree == Params{}.agree);
	CHECK(Params{}.on[0] < Params{}.on[1]);
	CHECK(Params{}.on[1] < Params{}.on[2]);
}

TEST_CASE("finger pinch: the fingertips' distances")
{
	geo::Landmarks lm;
	for (int i = 0; i < geo::kLandmarkCount; i++) {
		lm.p[i] = {0.01f * (float)i, 0.002f * (float)(i * i), 0.0f};
	}
	float d[4] = {-1, -1, -1, -1};
	CHECK_FALSE(geo::tipDistances(lm, d));
	CHECK(d[0] == -1);
	lm.valid = true;
	lm.p[geo::WRIST] = {0.03f, -0.08f, 0.01f};
	lm.p[geo::INDEX_MCP] = {0, 0, 0};
	lm.p[geo::LITTLE_MCP] = {0.08f, 0, 0};
	lm.p[geo::THUMB_TIP] = {0, 0, 0.1f};
	lm.p[geo::INDEX_TIP] = {0, 0.02f, 0.1f};
	lm.p[geo::MIDDLE_TIP] = {0.04f, 0, 0.1f};
	lm.p[geo::RING_TIP] = {0, 0, 0.18f};
	lm.p[geo::LITTLE_TIP] = {0, 0, 0.1f};
	REQUIRE(geo::tipDistances(lm, d));
	CHECK(d[0] == Catch::Approx(0.25f));
	CHECK(d[1] == Catch::Approx(0.5f));
	CHECK(d[2] == Catch::Approx(1.0f));
	CHECK(d[3] == Catch::Approx(0.0f).margin(1e-5));
	float f[geo::kFeatureCount];
	REQUIRE(geo::jointFeatures(lm, f));
	for (int k = 0; k < 4; k++) {
		CHECK(f[geo::F_THUMB_INDEX + k] == Catch::Approx(d[k]).margin(1e-5));
	}
	lm.p[geo::RING_TIP].x = NAN;
	CHECK_FALSE(geo::tipDistances(lm, d));

	const float views[2][4] = {{0.2f, 0.4f, 0.6f, 0.8f}, {0.4f, 0.4f, 0.2f, 1.0f}};
	float mean[4], spread[4];
	CHECK_FALSE(geo::meanTips(views, 0, mean, spread));
	REQUIRE(geo::meanTips(views, 1, mean, spread));
	CHECK(mean[2] == 0.6f);
	CHECK(spread[2] == 0.0f);
	REQUIRE(geo::meanTips(views, 2, mean, spread));
	CHECK(mean[0] == Catch::Approx(0.3f));
	CHECK(spread[0] == Catch::Approx(0.2f));
	CHECK(spread[1] == Catch::Approx(0.0f));
	CHECK(mean[2] == Catch::Approx(0.4f));
	CHECK(spread[3] == Catch::Approx(0.2f));
}
