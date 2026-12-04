// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the bare hands' dashboard gesture (ovrn_dash_fist.hpp).
 */
#include "ovrn_dash_fist.hpp"
#include "hg_gesture_geometry.hpp"

#include "catch_amalgamated.hpp"

using namespace ovrn::dash;

namespace {

struct Run
{
	Fist f;
	int64_t t = 1000000000;
	int presses = 0;
	bool was = false;

	void
	feed(int ms, bool fist, bool pose, int hz = 90)
	{
		for (int64_t e = t + ms * 1000000LL; t < e; t += 1000000000LL / hz) {
			const bool d = f.update(t, fist, pose);
			presses += d && !was ? 1 : 0;
			was = d;
		}
	}
};

} // namespace

TEST_CASE("dash fist: only a full fist")
{
	const float fist[4] = {1.0f, 0.95f, 0.9f, 1.05f};
	CHECK(fullFist(fist));
	// Any one finger out: a point, a pinch with the others open or curled, a claw.
	for (int f = 0; f < 4; f++) {
		float r[4] = {1.0f, 0.95f, 0.9f, 1.05f};
		for (float out : {1.5f, 1.6f, 1.9f, NAN}) {
			r[f] = out;
			CHECK_FALSE(fullFist(r));
			CHECK_FALSE(fullFist(r, true));
		}
		// Loosened a little: goes on, but doesn't begin.
		r[f] = 1.35f;
		CHECK_FALSE(fullFist(r));
		CHECK(fullFist(r, true));
	}
	const float open[4] = {1.8f, 1.9f, 1.8f, 1.7f}, pinch[4] = {1.3f, 1.5f, 1.5f, 1.5f}, relaxed[4] = {1.4f, 1.4f, 1.3f, 1.4f};
	CHECK_FALSE(fullFist(open));
	CHECK_FALSE(fullFist(pinch, true));
	CHECK_FALSE(fullFist(relaxed));
}

TEST_CASE("dash fist: only high enough, in front")
{
	const Point eyes{0.3, 1.6, -0.2}, ahead{0, 0, -1};
	const auto at = [&](double x, double y, double z) { return atEyeLevel({0.3 + x, 1.6 + y, -0.2 + z}, eyes, ahead); };
	CHECK(at(0, 0, -0.4));
	CHECK(at(-0.2, -0.1, -0.4));
	CHECK(at(0.2, 0.1, -0.4));
	CHECK(at(0, -0.24, -0.4));
	CHECK_FALSE(at(0, -0.26, -0.6)); // just too low
	CHECK_FALSE(at(0, -0.4, -0.4));  // in front of the belly
	CHECK_FALSE(at(0.2, -0.8, 0));   // hanging down
	CHECK_FALSE(at(0, 0.4, -0.4));   // reaching up
	CHECK_FALSE(at(0, 0.27, -0.7));  // too high, though ahead
	CHECK(at(0, 0.24, -0.7));
	CHECK_FALSE(at(0.5, 0, 0)); // beside the head
	CHECK_FALSE(at(0, 0, 0.4)); // behind it
	CHECK_FALSE(at(0, 0, 0));
	CHECK_FALSE(at(NAN, 0, -0.4));
	CHECK_FALSE(at(0, NAN, -0.4));
	// Looking down at a low hand doesn't make it high enough.
	const Point down{0, -0.7071, -0.7071};
	CHECK_FALSE(atEyeLevel({0.3, 1.2, -0.6}, eyes, down));
	// Looking the other way.
	CHECK_FALSE(atEyeLevel({0.3, 1.6, -0.6}, eyes, {1, 0, 0}));
}

TEST_CASE("dash fist: held opens it once, at any frame rate")
{
	for (int hz : {60, 72, 90, 120}) {
		Run r;
		r.feed(500, false, true, hz);
		r.feed(480, true, true, hz);
		CHECK(r.presses == 0);
		r.feed(60, true, true, hz);
		CHECK(r.presses == 1);
		// Held on for long: still one.
		r.feed(5000, true, true, hz);
		CHECK(r.presses == 1);
		CHECK(r.was);
		r.feed(400, false, true, hz);
		CHECK_FALSE(r.was);
		// And again to close it.
		r.feed(600, true, true, hz);
		CHECK(r.presses == 2);
	}
}

TEST_CASE("dash fist: the attempts of 2026-11-29 17:53, as read then")
{
	// 0.55 s, then two of 0.29 and 0.30 s with longer breaks: one press, and not for the short ones.
	Run r;
	r.feed(550, true, true);
	CHECK(r.presses == 1);
	r.feed(730, false, true);
	r.feed(290, true, true);
	r.feed(340, false, true);
	r.feed(300, true, true);
	r.feed(500, false, true);
	CHECK(r.presses == 1);
	// A hold with short breaks (bad frames, the hand lost for a moment) is one hold.
	Run q;
	q.feed(250, true, true);
	q.feed(150, false, false);
	q.feed(200, true, true);
	CHECK(q.presses == 1);
	CHECK(q.f.holding());
}

TEST_CASE("dash fist: short, low, open or pinching hands don't")
{
	Run r;
	for (int i = 0; i < 20; i++) {
		r.feed(400, true, true); // short fists
		r.feed(400, false, true);
	}
	r.feed(10000, true, false); // a fist hanging down
	r.feed(10000, false, true); // an open or pinching hand
	CHECK(r.presses == 0);
	CHECK_FALSE(r.f.holding());
	// A fist made below and raised has to be held up there.
	r.feed(3000, true, false);
	r.feed(450, true, true);
	CHECK(r.presses == 0);
	r.feed(100, true, true);
	CHECK(r.presses == 1);
}

TEST_CASE("dash fist: a fist read now and then isn't one, and doesn't keep the button down")
{
	Run r;
	for (int i = 0; i < 100; i++) { // 1 frame in 10
		r.feed(10, true, true, 100);
		r.feed(90, false, true, 100);
	}
	CHECK(r.presses == 0);
	Run q;
	for (int i = 0; i < 200; i++) { // every other frame: half
		q.feed(10, i % 2 == 0, true, 100);
	}
	CHECK(q.presses == 0);
	Run p; // 3 of 4: a fist
	for (int i = 0; i < 100; i++) {
		p.feed(10, i % 4 != 3, true, 100);
	}
	CHECK(p.presses == 1);
}

TEST_CASE("dash fist: lost for longer, or a gap: starts over, and the button goes up")
{
	Run r;
	r.feed(600, true, true);
	CHECK(r.was);
	r.feed(240, false, false);
	CHECK(r.was);
	r.feed(60, false, false);
	CHECK_FALSE(r.was);
	r.feed(400, true, true);
	r.t += 500000000;
	r.feed(400, true, true);
	CHECK(r.presses == 1);
	r.feed(150, true, true);
	CHECK(r.presses == 2);
	r.f.reset();
	CHECK_FALSE(r.f.down());
	CHECK_FALSE(r.f.holding());
}

TEST_CASE("dash fist: closing wants the palm toward the head, opening doesn't")
{
	for (Dashboard d : {Dashboard::Unknown, Dashboard::Open}) {
		CHECK(inPlace(true, true, d));
		CHECK_FALSE(inPlace(true, false, d));
		CHECK_FALSE(inPlace(false, true, d));
	}
	CHECK(inPlace(true, false, Dashboard::Closed));
	CHECK(inPlace(true, true, Dashboard::Closed));
	CHECK_FALSE(inPlace(false, true, Dashboard::Closed));
	CHECK_FALSE(inPlace(false, false, Dashboard::Closed));
	// The three that closed it on 2026-11-29 (20:32:56, 20:33:15, 20:33:18): held 0.5 s, the palm not toward the head.
	for (int n = 0; n < 3; n++) {
		Fist f;
		bool down = false;
		for (int64_t t = 1000; t < 2500; t += 11) {
			down = f.update(t * 1000000, true, inPlace(true, false, Dashboard::Open)) || down;
		}
		CHECK_FALSE(down);
	}
}

TEST_CASE("dash fist: the longest hold, for the log")
{
	Run r;
	r.feed(300, true, true);
	r.feed(600, false, true);
	r.feed(100, true, true);
	CHECK(r.f.heldNs(r.t) >= 90000000);
	const int64_t l = r.f.takeLongestNs();
	CHECK(l > 270000000);
	CHECK(l < 310000000);
	CHECK(r.f.takeLongestNs() == 0);
}

TEST_CASE("dash fist: the fingers' reach from the landmarks")
{
	namespace geo = xrt::tracking::hand::mercury::gesture;
	geo::Landmarks lm;
	for (int i = 0; i < geo::kLandmarkCount; i++) {
		lm.p[i] = {0.01f * (float)i + 0.02f, 0.003f * (float)(i % 5), 0.0f};
	}
	lm.p[geo::WRIST] = {0, 0, 0};
	for (int f = 0; f < 4; f++) {
		lm.p[geo::INDEX_MCP + 4 * f] = {0.08f, 0, 0};
		lm.p[geo::INDEX_TIP + 4 * f] = {0.08f * (1.0f + 0.25f * (float)f), 0, 0};
	}
	float r[4] = {-1, -1, -1, -1};
	CHECK_FALSE(geo::fingerReaches(lm, r));
	CHECK(r[0] == -1);
	lm.valid = true;
	REQUIRE(geo::fingerReaches(lm, r));
	for (int f = 0; f < 4; f++) {
		CHECK(r[f] == Catch::Approx(1.0f + 0.25f * (float)f));
	}
	lm.p[geo::LITTLE_TIP].y = NAN;
	CHECK_FALSE(geo::fingerReaches(lm, r));
	lm.p[geo::LITTLE_TIP].y = 0;
	lm.p[geo::RING_MCP] = {0, 0, 0};
	CHECK_FALSE(geo::fingerReaches(lm, r));
}

TEST_CASE("dashboard gesture: an open hand counts, a pinch or a fist doesn't")
{
	const float open[4] = {1.85f, 1.9f, 1.8f, 1.75f};
	const float relaxed[4] = {1.55f, 1.6f, 1.52f, 1.5f};
	const float pinch[4] = {1.15f, 1.55f, 1.5f, 1.45f}; // the index curled to the thumb (the logged false opens)
	const float loose_fist[4] = {1.16f, 1.18f, 1.24f, 1.34f};
	CHECK(openHand(open));
	CHECK(openHand(relaxed));
	CHECK_FALSE(openHand(pinch));
	CHECK_FALSE(openHand(pinch, true));
	CHECK_FALSE(openHand(loose_fist, true));
	const float nan4[4] = {1.8f, NAN, 1.8f, 1.8f};
	CHECK_FALSE(openHand(nan4));
	const float going[4] = {1.45f, 1.5f, 1.42f, 1.48f}; // a little closed while held: still on
	CHECK_FALSE(openHand(going));
	CHECK(openHand(going, true));
}

TEST_CASE("dashboard gesture: only the palm raised close to the eyes, at or above eye level, facing them")
{
	const Point eyes{0, 1.6, 0}, ahead{0, 0, -1};
	const double facing = 0.95; // the palm's inner side toward the eyes
	CHECK(inPalmPose({0, 1.68, -0.25}, eyes, ahead, facing));   // 8 cm above, 26 cm away, straight ahead
	CHECK(inPalmPose({0.05, 1.6, -0.28}, eyes, ahead, facing)); // at eye level
	CHECK_FALSE(inPalmPose({0, 1.45, -0.25}, eyes, ahead, facing)); // 15 cm below the eyes (the logged false opens)
	CHECK_FALSE(inPalmPose({0, 1.84, -0.20}, eyes, ahead, facing)); // 24 cm above: too high
	CHECK_FALSE(inPalmPose({0, 1.7, -0.50}, eyes, ahead, facing));  // half a metre away: not close
	CHECK_FALSE(inPalmPose({0.3, 1.65, -0.15}, eyes, ahead, facing)); // off to the side
	CHECK_FALSE(inPalmPose({0, 1.68, -0.25}, eyes, ahead, 0.5));      // palm turned away (60 degrees)
	CHECK_FALSE(inPalmPose({0, 1.68, 0.25}, eyes, ahead, facing));    // behind the head
}

TEST_CASE("dashboard gesture: an open palm held there presses once; a pinch there never does")
{
	Run r;
	r.f = Fist(FistConfig{1.25f, 1.45f, 0.25, 0.25, 40.0, 600'000'000, 250'000'000, 0.6f});
	r.feed(500, true, true); // not long enough
	CHECK(r.presses == 0);
	r.feed(200, true, true); // 0.7 s held
	CHECK(r.presses == 1);
	r.feed(2000, true, true); // held on: no second press
	CHECK(r.presses == 1);
	r.feed(500, false, false); // away
	r.feed(700, true, true); // again: a second press (closes)
	CHECK(r.presses == 2);
	Run p;
	p.f = Fist(FistConfig{1.25f, 1.45f, 0.25, 0.25, 40.0, 600'000'000, 250'000'000, 0.6f});
	const float pinch[4] = {1.15f, 1.55f, 1.5f, 1.45f};
	p.feed(3000, openHand(pinch, p.f.holding()), true); // a pinch in the very place, held 3 s
	CHECK(p.presses == 0);
}
