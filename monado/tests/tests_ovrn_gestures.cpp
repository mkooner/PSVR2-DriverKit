// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the gesture geometry (Mercury's hg_gesture_geometry.hpp) and the SteamVR plugin's gesture state
 *         machine (ovrn_gesture_state.hpp). All inputs here are hand-made test values (simple synthetic hands and
 *         measurement sequences), not tracking data; real-data checks are the replay runs on recordings.
 */

#include "hg_gesture_geometry.hpp"
#include "ovrn_touch_pinch.hpp"
#include "ovrn_contact_pinch.hpp"
#include "ovrn_led_pinch.hpp"
#include "ovrn_pinch_net_weights.hpp"
#include "ovrn_gesture_state.hpp"
#include "ovrn_gesture_rules.hpp"
#include "ovrn_gesture_rules_default.hpp"
#include "ovrn_microgestures.hpp"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>

using namespace xrt::tracking::hand::mercury::gesture;
using namespace ovrn::gest;
using Catch::Approx;

namespace {

/*!
 * A synthetic open right hand in a plane (metres, x right, y up): palm 8 cm wide, straight fingers pointing up, the
 * thumb out to the side.
 */
Landmarks
open_hand()
{
	Landmarks lm;
	lm.valid = true;
	lm.p[WRIST] = {0.0f, 0.0f, 0.0f};
	// thumb out to the side
	lm.p[1] = {0.02f, 0.02f, 0};
	lm.p[2] = {0.045f, 0.035f, 0};
	lm.p[3] = {0.07f, 0.05f, 0};
	lm.p[4] = {0.095f, 0.065f, 0};
	// fingers straight up from knuckles 8 cm apart in total (index x=0.03 ... little x=-0.05)
	const float xs[4] = {0.03f, 0.003f, -0.024f, -0.05f};
	for (int f = 0; f < 4; f++) {
		const int mcp = 5 + 4 * f;
		for (int j = 0; j < 4; j++) {
			lm.p[mcp + j] = {xs[f], 0.08f + 0.025f * j, 0};
		}
	}
	return lm;
}

//! The open hand with the index fingertip brought to the thumb tip (a pinch).
Landmarks
pinching_hand()
{
	Landmarks lm = open_hand();
	lm.p[8] = {lm.p[4].x - 0.005f, lm.p[4].y, 0};
	return lm;
}

//! The open hand with fingers 1-4 curled back toward the palm.
Landmarks
fist_hand()
{
	Landmarks lm = open_hand();
	for (int f = 0; f < 4; f++) {
		const int mcp = 5 + 4 * f;
		const Vec3 k = lm.p[mcp];
		lm.p[mcp + 1] = {k.x, k.y + 0.02f, 0.02f};
		lm.p[mcp + 2] = {k.x, k.y, 0.035f};
		lm.p[mcp + 3] = {k.x, k.y - 0.02f, 0.025f};
	}
	return lm;
}

Sample
sample(int64_t ts_ms, float pinch, int category = None, float score = 0.9f, float confidence = 0.95f)
{
	Sample s;
	s.valid = true;
	s.timestamp_ns = ts_ms * 1'000'000LL;
	s.confidence = confidence;
	s.pinch_distance_normalized = pinch;
	s.extended_mask = 0x1f;
	s.category = category;
	s.category_score = score;
	return s;
}

//! Feeds one frame every 16 ms from @p t0_ms; returns the time after the last.
int64_t
feed(Machine &m, int64_t t0_ms, int frames, float pinch, int category = None, int *presses = nullptr,
     int *releases = nullptr)
{
	int64_t t = t0_ms;
	for (int i = 0; i < frames; i++, t += 16) {
		const Events e = m.update(sample(t, pinch, category), t * 1'000'000LL);
		if (presses != nullptr && e.pinch_pressed) {
			(*presses)++;
		}
		if (releases != nullptr && e.pinch_released) {
			(*releases)++;
		}
	}
	return t;
}

} // namespace

TEST_CASE("distance and angle helpers")
{
	CHECK(distance({0, 0, 0}, {3, 4, 0}).value == Approx(5.0f));
	CHECK(distance({0, 0, 0}, {3, 4, 0}).valid);
	CHECK(angleDeg({1, 0, 0}, {0, 0, 0}, {0, 1, 0}).value == Approx(90.0f));
	CHECK(angleDeg({1, 0, 0}, {0, 0, 0}, {-1, 0, 0}).value == Approx(180.0f));
	CHECK(angleDeg({1, 0, 0}, {0, 0, 0}, {1, 0, 0}).value == Approx(0.0f).margin(1e-3));
	// nearly parallel vectors whose cosine rounds past 1: clamped, still finite
	const Value tiny = angleDeg({1, 1e-8f, 0}, {0, 0, 0}, {1, 0, 0});
	CHECK(tiny.valid);
	CHECK(std::isfinite(tiny.value));
}

TEST_CASE("invalid input gives invalid results, never NaN")
{
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();
	CHECK_FALSE(distance({nan, 0, 0}, {0, 0, 0}).valid);
	CHECK_FALSE(distance({0, 0, 0}, {inf, 0, 0}).valid);
	CHECK_FALSE(angleDeg({0, 0, 0}, {0, 0, 0}, {1, 0, 0}).valid); // zero-length side
	CHECK_FALSE(angleDeg({1, 0, 0}, {nan, 0, 0}, {0, 1, 0}).valid);
	Landmarks missing = open_hand();
	missing.valid = false;
	CHECK_FALSE(normalizedDistance(missing, 4, 8).valid);
	CHECK_FALSE(measure(missing).valid);
	Landmarks bad = open_hand();
	bad.p[8].x = nan;
	CHECK_FALSE(measure(bad).valid);
	CHECK_FALSE(normalizedDistance(open_hand(), 4, 21).valid);
	CHECK_FALSE(normalizedDistance(open_hand(), -1, 8).valid);
}

TEST_CASE("zero palm width is invalid")
{
	Landmarks lm = open_hand();
	lm.p[17] = lm.p[5];
	CHECK_FALSE(palmWidth(lm).value > kEpsilon);
	CHECK_FALSE(normalizedDistance(lm, 4, 8).valid);
	CHECK_FALSE(measure(lm).valid);
}

TEST_CASE("normalized pinch distance and finger extension on synthetic hands")
{
	const Landmarks open = open_hand();
	CHECK(palmWidth(open).value == Approx(0.08f));
	const Value open_pinch = normalizedDistance(open, THUMB_TIP, INDEX_TIP);
	REQUIRE(open_pinch.valid);
	CHECK(open_pinch.value > 0.6f);
	const Value pinch = normalizedDistance(pinching_hand(), THUMB_TIP, INDEX_TIP);
	REQUIRE(pinch.valid);
	CHECK(pinch.value < 0.1f);
	// distances scale with the hand: the normalised value doesn't
	Landmarks big = open;
	for (Vec3 &p : big.p) {
		p = {p.x * 1.3f, p.y * 1.3f, p.z * 1.3f};
	}
	CHECK(normalizedDistance(big, THUMB_TIP, INDEX_TIP).value == Approx(open_pinch.value));

	const HandGeometry go = measure(open);
	REQUIRE(go.valid);
	CHECK((go.extended_mask & 0x1e) == 0x1e); // all four fingers extended
	const HandGeometry gf = measure(fist_hand());
	REQUIRE(gf.valid);
	CHECK((gf.extended_mask & 0x1e) == 0); // none of the four fingers
}

TEST_CASE("pinch hysteresis and confirmation (each change held 60 ms)")
{
	Config c;
	c.pinch_on = 0.45f;
	c.pinch_off = 0.60f;
	c.confirm_frames = 2;
	Machine m(c);
	int presses = 0, releases = 0;
	int64_t t = feed(m, 1000, 5, 1.0f, None, &presses, &releases);
	CHECK_FALSE(m.state().pinch);
	// a brief dip below pinch_on (two frames, 16 ms apart) is not enough
	t = feed(m, t, 2, 0.3f, None, &presses, &releases);
	CHECK_FALSE(m.state().pinch);
	t = feed(m, t, 1, 1.0f, None, &presses, &releases);
	// below for 60 ms is (frames at 0, 16 ... 64 ms)
	t = feed(m, t, 5, 0.3f, None, &presses, &releases);
	CHECK(m.state().pinch);
	CHECK(presses == 1);
	// between the thresholds: stays on
	t = feed(m, t, 10, 0.52f, None, &presses, &releases);
	CHECK(m.state().pinch);
	// held: no further presses
	t = feed(m, t, 20, 0.3f, None, &presses, &releases);
	CHECK(presses == 1);
	// above pinch_off for two frames: still on (a jump in the measurement)
	t = feed(m, t, 2, 0.7f, None, &presses, &releases);
	CHECK(m.state().pinch);
	t = feed(m, t, 1, 0.3f, None, &presses, &releases);
	// above pinch_off for 60 ms: off
	t = feed(m, t, 5, 0.7f, None, &presses, &releases);
	CHECK_FALSE(m.state().pinch);
	CHECK(releases == 1);
	// between the thresholds again: stays off
	feed(m, t, 10, 0.52f, None, &presses, &releases);
	CHECK_FALSE(m.state().pinch);
	CHECK(presses == 1);
}

TEST_CASE("the same camera frame again doesn't advance the confirmation")
{
	Machine m;
	const Sample s = sample(1000, 0.1f);
	for (int i = 0; i < 20; i++) {
		m.update(s, s.timestamp_ns);
	}
	CHECK_FALSE(m.state().pinch); // one frame, polled 20 times
	for (int64_t t = 1016; t <= 1064; t += 16) {
		m.update(sample(t, 0.1f), t * 1'000'000LL);
	}
	CHECK(m.state().pinch);
}

TEST_CASE("low confidence, invalid and old measurements let go at once")
{
	Machine m;
	int64_t t = feed(m, 1000, 6, 0.1f);
	REQUIRE(m.state().pinch);

	SECTION("low confidence")
	{
		const Events e = m.update(sample(t, 0.1f, None, 0.9f, 0.2f), t * 1'000'000LL);
		CHECK(e.pinch_released);
		CHECK_FALSE(m.state().pinch);
		CHECK_FALSE(m.state().valid);
		CHECK(m.takeStats().rejected_low_confidence == 1);
	}
	SECTION("invalid (tracking lost)")
	{
		Sample s = sample(t, 0.1f);
		s.valid = false;
		const Events e = m.update(s, t * 1'000'000LL);
		CHECK(e.pinch_released);
		CHECK_FALSE(m.state().pinch);
	}
	SECTION("NaN in the measurement")
	{
		Sample s = sample(t, std::numeric_limits<float>::quiet_NaN());
		CHECK(m.update(s, t * 1'000'000LL).pinch_released);
		CHECK_FALSE(m.state().valid);
	}
	SECTION("too old")
	{
		const Events e = m.update(sample(t - 16, 0.1f), (t + 500) * 1'000'000LL);
		CHECK(e.pinch_released);
		CHECK_FALSE(m.state().pinch);
		CHECK(m.takeStats().rejected_stale == 1);
	}
	SECTION("reset (hand not tracked, shutdown)")
	{
		CHECK(m.reset("hand not tracked").pinch_released);
		CHECK_FALSE(m.state().pinch);
		CHECK(m.pinchValue() == 0.0f);
	}
}

TEST_CASE("a pinch needs confirming again after a loss")
{
	Machine m;
	int64_t t = feed(m, 1000, 6, 0.1f);
	REQUIRE(m.state().pinch);
	Sample lost = sample(t, 0.1f);
	lost.valid = false;
	m.update(lost, t * 1'000'000LL);
	t += 16;
	m.update(sample(t, 0.1f), t * 1'000'000LL);
	CHECK_FALSE(m.state().pinch); // one frame after coming back
	for (int i = 0; i < 4; i++) {
		t += 16;
		m.update(sample(t, 0.1f), t * 1'000'000LL);
	}
	CHECK(m.state().pinch); // 64 ms after coming back
}

TEST_CASE("re-association: time going backwards or a gap starts fresh")
{
	Machine m;
	int64_t t = feed(m, 1000, 6, 0.1f);
	REQUIRE(m.state().pinch);
	SECTION("backwards")
	{
		const Events e = m.update(sample(t - 100, 0.1f), (t - 100) * 1'000'000LL);
		CHECK(e.pinch_released);
		CHECK_FALSE(m.state().pinch);
		CHECK(m.takeStats().reassociated == 1);
	}
	SECTION("a gap longer than max_age")
	{
		const int64_t later = t + 400;
		const Events e = m.update(sample(later, 0.1f), later * 1'000'000LL);
		CHECK(e.pinch_released);
		CHECK_FALSE(m.state().pinch); // this frame counts as the first after the gap
		CHECK(m.takeStats().reassociated == 1);
	}
}

TEST_CASE("left and right hands are independent")
{
	// Mercury keeps each hand in its own slot (0 left, 1 right) and measures each hand on its own crop, so the
	// plugin keeps one machine per hand: one hand's loss or pinch doesn't touch the other.
	Machine left, right;
	feed(left, 1000, 6, 0.1f);
	feed(right, 1000, 6, 1.0f);
	CHECK(left.state().pinch);
	CHECK_FALSE(right.state().pinch);
	left.reset("left hand lost");
	CHECK_FALSE(left.state().pinch);
	CHECK(right.state().valid);
}

TEST_CASE("fist: confirmed from the category, blocks the pinch, one press per hold")
{
	Config c;
	c.confirm_frames = 2;
	c.min_category_score = 0.6f;
	Machine m(c);
	int64_t t = 1000;
	int fist_presses = 0;
	for (int i = 0; i < 2; i++, t += 16) {
		// a fist brings the thumb to the index: pinch distance small
		fist_presses += m.update(sample(t, 0.1f, ClosedFist), t * 1'000'000LL).fist_pressed ? 1 : 0;
	}
	CHECK(m.state().fist);
	CHECK_FALSE(m.state().pinch);
	CHECK(m.pinchValue() == 0.0f);
	for (int i = 0; i < 30; i++, t += 16) {
		fist_presses += m.update(sample(t, 0.1f, ClosedFist), t * 1'000'000LL).fist_pressed ? 1 : 0;
	}
	CHECK(fist_presses == 1);
	CHECK_FALSE(m.state().pinch);
	// a low score doesn't count as a fist
	Machine weak(c);
	feed(weak, 1000, 5, 1.0f, ClosedFist);
	CHECK(weak.state().fist);
	Machine low(c);
	int64_t t2 = 1000;
	for (int i = 0; i < 5; i++, t2 += 16) {
		low.update(sample(t2, 1.0f, ClosedFist, 0.3f), t2 * 1'000'000LL);
	}
	CHECK_FALSE(low.state().fist);
}

TEST_CASE("a pinch doesn't depend on the other fingers")
{
	Machine m;
	int64_t t = 1000;
	for (int i = 0; i < 6; i++, t += 16) {
		Sample s = sample(t, 0.1f);
		s.extended_mask = 0x00; // all curled but thumb and index close
		m.update(s, t * 1'000'000LL);
	}
	CHECK(m.state().pinch);
}

TEST_CASE("open palm")
{
	Machine m;
	feed(m, 1000, 3, 1.0f, OpenPalm);
	CHECK(m.state().openPalm);
	CHECK_FALSE(m.state().fist);
	Machine v;
	feed(v, 1000, 3, 1.0f, Victory);
	CHECK_FALSE(v.state().openPalm);
}

TEST_CASE("pinch value")
{
	Config c;
	c.pinch_on = 0.45f;
	c.pinch_off = 0.60f;
	Machine m(c);
	CHECK(m.pinchValue() == 0.0f); // nothing yet
	feed(m, 1000, 1, 0.3f);
	CHECK(m.pinchValue() == Approx(1.0f));
	feed(m, 2000, 1, 1.5f);
	CHECK(m.pinchValue() == Approx(0.0f));
}

TEST_CASE("dashboard gesture: open palm toward the face, raised, held about 1 s (judged over a window)")
{
	constexpr int64_t ms = 1'000'000;
	// frames every 11 ms; open_every: Open_Palm on 1 of that many readings (MediaPipe's flicker), the rest "none"
	const auto run = [](SystemGesture &g, int64_t from, int64_t to, bool pose, int open_every, bool bad = false) {
		bool down = false;
		int k = 0;
		for (int64_t t = from; t < to; t += 11, k++) {
			down = g.update(t * ms, pose, true, open_every > 0 && k % open_every == 0, bad);
		}
		return down;
	};
	SECTION("a steady open palm held 1 s presses; down while held, up when the pose ends")
	{
		SystemGesture g;
		CHECK_FALSE(run(g, 0, 900, true, 1));
		CHECK(run(g, 900, 1100, true, 1));
		CHECK(run(g, 1100, 2000, true, 1));
		CHECK_FALSE(run(g, 2000, 2700, false, 0));
	}
	SECTION("MediaPipe's flicker (open on half the readings) still presses")
	{
		SystemGesture g;
		CHECK(run(g, 0, 1200, true, 2));
	}
	SECTION("too little open palm (1 in 4 readings) doesn't press")
	{
		SystemGesture g;
		CHECK_FALSE(run(g, 0, 2000, true, 4));
	}
	SECTION("a fist or pinch in the window doesn't press")
	{
		SystemGesture g;
		CHECK_FALSE(run(g, 0, 2000, true, 1, true));
	}
	SECTION("the pose must hold: open palm not toward the face (or too low) doesn't press")
	{
		SystemGesture g;
		CHECK_FALSE(run(g, 0, 2000, false, 1));
	}
	SECTION("one hold is one press; a second hold after letting go is another")
	{
		SystemGesture g;
		CHECK(run(g, 0, 1200, true, 1));
		CHECK(run(g, 1200, 3000, true, 1)); // still the same press
		CHECK_FALSE(run(g, 3000, 3700, false, 0));
		CHECK_FALSE(run(g, 3700, 4500, true, 1)); // the window still holds the let-go frames
		CHECK(run(g, 4500, 5000, true, 1));
	}
	SECTION("reset (hand lost) lets go and forgets the window")
	{
		SystemGesture g;
		CHECK(run(g, 0, 1200, true, 1));
		g.reset();
		CHECK_FALSE(g.down());
		CHECK_FALSE(run(g, 1200, 1700, true, 1));
	}
}

TEST_CASE("custom mapping: decides pinch and fist when valid, held 60 ms; point and claw do nothing")
{
	Config c;
	c.confirm_frames = 2;
	const auto custom = [](int64_t ts_ms, int g, float pinch_distance = 1.2f) {
		Sample s = sample(ts_ms, pinch_distance);
		s.custom_valid = true;
		s.custom = g;
		s.custom_scores[g] = 0.9f;
		return s;
	};
	// pinch: the mapping's pinch, not the distance (an open-looking distance), on after 60 ms, off after 60 ms
	Machine m(c);
	int64_t t = 1000;
	int presses = 0, releases = 0;
	for (int i = 0; i < 3; i++, t += 16) {
		presses += m.update(custom(t, CustomPinch), t * 1'000'000LL).pinch_pressed ? 1 : 0;
	}
	CHECK(presses == 0); // 32 ms asked for
	for (int i = 0; i < 10; i++, t += 16) {
		presses += m.update(custom(t, CustomPinch), t * 1'000'000LL).pinch_pressed ? 1 : 0;
	}
	CHECK(presses == 1);
	CHECK(m.state().pinch);
	CHECK(m.pinchValue() == 1.0f);
	for (int i = 0; i < 10; i++, t += 16) {
		releases += m.update(custom(t, CustomOpen, 0.1f), t * 1'000'000LL).pinch_released ? 1 : 0;
	}
	CHECK(releases == 1); // a small distance doesn't hold it on: the mapping said open
	CHECK_FALSE(m.state().pinch);

	// point and claw: neither pinch nor fist, whatever the distance
	for (int g : {CustomPoint, CustomClaw}) {
		Machine n(c);
		int64_t u = 1000;
		for (int i = 0; i < 20; i++, u += 16) {
			n.update(custom(u, g, 0.1f), u * 1'000'000LL);
		}
		CHECK_FALSE(n.state().pinch);
		CHECK_FALSE(n.state().fist);
	}

	// fist: from the mapping (not the category), blocks the pinch, value 0
	Machine f(c);
	int64_t v = 1000;
	int fist_presses = 0;
	for (int i = 0; i < 20; i++, v += 16) {
		fist_presses += f.update(custom(v, CustomFist, 0.1f), v * 1'000'000LL).fist_pressed ? 1 : 0;
	}
	CHECK(fist_presses == 1);
	CHECK(f.state().fist);
	CHECK_FALSE(f.state().pinch);
	CHECK(f.pinchValue() == 0.0f);

	// without the mapping the old rules still apply (category fist)
	Machine old(c);
	feed(old, 1000, 5, 1.0f, ClosedFist);
	CHECK(old.state().fist);
}

// ------------------------------------------------------------------------------------------- joint features and rules

namespace {

namespace rl = ovrn::gest::rules;

//! The same features psvr2-test hands/gesture_fit.py computes for these synthetic hands (copied from its output).
const float kOpenFeatures[kFeatureCount] = {180.0f, 180.0f, 180.0f, 180.0f, 180.0f, 180.0f, 180.0f, 180.0f, 1.8478f,
                                            1.9365f, 1.8779f, 1.7264f, 1.3877f, 1.6088f, 1.8650f, 2.1333f, 180.0f,
                                            0.8339f, 0.9540f, -0.1875f, 0.8125f, 0.0f};
const float kFistFeatures[kFeatureCount] = {81.8699f, 116.5651f, 81.8699f, 116.5651f, 81.8699f, 116.5651f, 81.8699f,
                                            116.5651f, 0.8379f,  0.8128f,   0.8296f,  0.8693f,   0.8728f,  1.1933f,
                                            1.5213f,  1.8403f,   180.0f,   0.8339f,  0.9349f,  0.1171f,
                                            0.8125f,  -0.1464f};

const char *const kTestConfig = R"json({
 "smooth_frames": 1, "grace_ms": 100,
 "hands": {
  "left": {
   "fist": {"enabled": true, "output": "grip", "priority": 3, "min_confidence": 0.5, "activate_ms": 50,
            "release_ms": 50, "terms": [{"feature": "index_reach", "op": "<=", "on": 1.0, "off": 1.2}]},
   "point": {"enabled": true, "output": "block_pinch", "priority": 2, "activate_ms": 30, "release_ms": 30,
             "terms": [{"feature": "middle_reach", "op": "<=", "on": 1.0, "off": 1.1},
                       {"feature": "index_reach", "op": ">=", "on": 1.5, "off": 1.4}]},
   "thumbs_up": {"enabled": false, "terms": [], "status": "no recorded examples"}
  },
  "right": {}
 }
})json";

//! Feeds @p f every 16 ms for @p frames frames from @p t_ms; returns the time after.
int64_t
feedRules(rl::Engine &e, const float *f, int64_t t_ms, int frames, float conf = 0.9f, bool valid = true)
{
	rl::Change ch[8];
	for (int i = 0; i < frames; i++, t_ms += 16) {
		e.update(f, valid, conf, t_ms * 1'000'000LL, ch, 8);
	}
	return t_ms;
}

} // namespace

TEST_CASE("joint features match the fit tool's on synthetic hands; names round-trip; bad input is invalid")
{
	float f[kFeatureCount];
	REQUIRE(jointFeatures(open_hand(), f));
	for (int i = 0; i < kFeatureCount; i++) {
		CHECK(f[i] == Approx(kOpenFeatures[i]).margin(1e-3));
	}
	REQUIRE(jointFeatures(fist_hand(), f));
	for (int i = 0; i < kFeatureCount; i++) {
		CHECK(f[i] == Approx(kFistFeatures[i]).margin(1e-3));
	}
	for (int i = 0; i < kFeatureCount; i++) {
		CHECK(featureIndex(featureName(i)) == i);
	}
	CHECK(featureIndex("nope") == -1);
	Landmarks bad = open_hand();
	bad.p[8].x = std::numeric_limits<float>::quiet_NaN();
	CHECK_FALSE(jointFeatures(bad, f));
	Landmarks zero = open_hand();
	zero.p[17] = zero.p[5]; // palm width 0
	CHECK_FALSE(jointFeatures(zero, f));
}

TEST_CASE("gesture rules config: parse, defaults, errors; the built-in config parses")
{
	std::string err;
	const rl::Config c = rl::parse(kTestConfig, &err);
	REQUIRE(c.valid);
	REQUIRE(c.hands[0].gestures.size() == 3);
	CHECK(c.hands[1].gestures.empty());
	const rl::Gesture &fist = c.hands[0].gestures[0];
	CHECK(fist.id == "fist");
	CHECK(fist.output == rl::Output::Grip);
	CHECK(fist.activate_ns == 50'000'000);
	REQUIRE(fist.terms.size() == 1);
	CHECK(fist.terms[0].feature == F_INDEX_REACH);
	CHECK(fist.terms[0].below);
	CHECK(fist.terms[0].off == Approx(1.2f));
	CHECK_FALSE(rl::parse("{", &err).valid);
	CHECK_FALSE(rl::parse(R"({"hands": {"left": {"x": {"terms": [{"feature": "nope", "op": "<=", "on": 1}]}}}})", &err).valid);
	CHECK_FALSE(rl::parse(R"({"hands": {"left": {"x": {"terms": [{"feature": "index_pip", "op": "<="}]}}}})", &err).valid);
	const rl::Config builtin = rl::parse(rl::kDefaultConfig, &err);
	CHECK(builtin.valid);
}

TEST_CASE("gesture rules: activation after its hold time, hysteresis, release, one press")
{
	std::string err;
	const rl::Config c = rl::parse(kTestConfig, &err);
	rl::Engine e(c.hands[0], 1, 100'000'000);
	int64_t t = feedRules(e, kOpenFeatures, 1000, 5);
	CHECK(e.activeIndex() == -1);
	t = feedRules(e, kFistFeatures, t, 3); // 32 ms of fist: still a candidate
	CHECK(e.activeIndex() == -1);
	CHECK(e.phase(0) == rl::Phase::Candidate);
	t = feedRules(e, kFistFeatures, t, 3);
	CHECK(e.activeIndex() == 0);
	CHECK(e.activeOutput(rl::Output::Grip));
	CHECK(e.decides(rl::Output::Grip));
	// hysteresis: index reach 1.1 is above "on" (1.0) but inside "off" (1.2): stays active
	float f[kFeatureCount];
	std::copy(kFistFeatures, kFistFeatures + kFeatureCount, f);
	f[F_INDEX_REACH] = 1.1f;
	t = feedRules(e, f, t, 20);
	CHECK(e.activeIndex() == 0);
	// a one-frame dip past "off" doesn't release (release_ms 50)
	t = feedRules(e, kOpenFeatures, t, 1);
	CHECK(e.phase(0) == rl::Phase::Releasing);
	t = feedRules(e, kFistFeatures, t, 1);
	CHECK(e.phase(0) == rl::Phase::Active);
	// open for long enough: released
	t = feedRules(e, kOpenFeatures, t, 6);
	CHECK(e.activeIndex() == -1);
	// the same camera frame again doesn't advance anything
	rl::Change ch[8];
	CHECK(e.update(kFistFeatures, true, 0.9f, (t - 16) * 1'000'000LL, ch, 8) == 0);
}

TEST_CASE("gesture rules: tracking loss holds for the grace time, then lets go; found again starts fresh")
{
	std::string err;
	const rl::Config c = rl::parse(kTestConfig, &err);
	rl::Engine e(c.hands[0], 1, 100'000'000);
	int64_t t = feedRules(e, kFistFeatures, 1000, 10);
	REQUIRE(e.activeIndex() == 0);
	t = feedRules(e, kFistFeatures, t, 4, 0.9f, false); // 64 ms without a measurement: held
	CHECK(e.activeIndex() == 0);
	t = feedRules(e, kFistFeatures, t, 5, 0.9f, false); // past 100 ms: let go
	CHECK(e.activeIndex() == -1);
	// low confidence counts as lost too
	t = feedRules(e, kFistFeatures, t, 10);
	REQUIRE(e.activeIndex() == 0);
	t = feedRules(e, kFistFeatures, t, 10, 0.2f);
	CHECK(e.activeIndex() == -1);
	// found again after a gap: from idle, the hold time again
	t = feedRules(e, kFistFeatures, t + 500, 1);
	CHECK(e.activeIndex() == -1);
	t = feedRules(e, kFistFeatures, t, 5);
	CHECK(e.activeIndex() == 0);
	// reset lets go at once
	rl::Change ch[8];
	CHECK(e.reset(t * 1'000'000LL, "test", ch, 8) == 1);
	CHECK(e.activeIndex() == -1);
}

TEST_CASE("gesture rules: one gesture at a time, higher priority takes over; disabled and empty rules never fire")
{
	std::string err;
	const rl::Config c = rl::parse(kTestConfig, &err);
	rl::Engine e(c.hands[0], 1, 100'000'000);
	// a pose that is both a point (middle curled, index straight) and, with index curled, a fist: point first
	float point[kFeatureCount];
	std::copy(kFistFeatures, kFistFeatures + kFeatureCount, point);
	point[F_INDEX_REACH] = 1.8f;
	int64_t t = feedRules(e, point, 1000, 5);
	CHECK(e.activeIndex() == 1);
	CHECK(e.activeOutput(rl::Output::BlockPinch));
	// now a fist (priority 3 > 2): takes over after its hold time; never two active
	t = feedRules(e, kFistFeatures, t, 6);
	CHECK(e.activeIndex() == 0);
	CHECK(e.phase(1) == rl::Phase::Idle);
	// thumbs_up is disabled with no terms: never leaves idle
	CHECK(e.phase(2) == rl::Phase::Idle);
	// no gestures at all (the right hand here): nothing, no crash
	rl::Engine none(c.hands[1], 3, 100'000'000);
	feedRules(none, kFistFeatures, 1000, 10);
	CHECK(none.activeIndex() == -1);
	CHECK_FALSE(none.decides(rl::Output::Grip));
}

TEST_CASE("gesture rules: a fist that isn't a full one neither blocks nor ends a pinch, where that's asked for")
{
	// One finger's fist and the pinch, as in the built-in config: the fist has priority.
	const char *config = R"({"version":1,"smooth_frames":1,"grace_ms":100,"hands":{"left":{
	  "fist":{"enabled":true,"output":"grip","priority":3,"min_confidence":0.5,"activate_ms":66,"release_ms":100,
	    "terms":[{"feature":"index_reach","op":"<=","on":1.075,"off":1.217}]},
	  "index_pinch":{"enabled":true,"output":"pinch","priority":1,"min_confidence":0.5,"activate_ms":33,"release_ms":33,
	    "terms":[{"feature":"thumb_index","op":"<=","on":0.5,"off":0.6}]}}}})";
	std::string err;
	const rl::Config c = rl::parse(config, &err);
	REQUIRE(c.valid);
	float open[rl::kFeatures] = {}, bent[rl::kFeatures] = {}, pinch[rl::kFeatures] = {}, bent_pinch[rl::kFeatures] = {};
	const int reach = rl::geo::featureIndex("index_reach"), thumb = rl::geo::featureIndex("thumb_index");
	open[reach] = pinch[reach] = 1.8f;
	bent[reach] = bent_pinch[reach] = 1.0f;
	open[thumb] = bent[thumb] = 1.0f;
	pinch[thumb] = bent_pinch[thumb] = 0.3f;

	rl::Engine e(c.hands[0], 1, 100'000'000);
	int64_t t = 1000;
	const auto run = [&](const float *f, bool needed, bool full, int frames = 15) {
		rl::Change ch[8];
		for (int i = 0; i < frames; i++, t += 16) {
			e.setFist(needed, full);
			e.update(f, true, 0.9f, t * 1'000'000LL, ch, 8);
		}
	};
	const auto grip = [&] { return e.activeOutput(rl::Output::Grip); };
	const auto pinching = [&] { return e.activeOutput(rl::Output::Pinch); };

	SECTION("in a game: the fist comes first, as ever")
	{
		run(bent, false, false);
		CHECK(grip());
		run(bent_pinch, false, false);
		CHECK(grip());
	}
	SECTION("dashboard: a bent finger doesn't block a pinch, and is the grip again after it")
	{
		run(bent, true, false);
		CHECK(grip());
		run(bent_pinch, true, false);
		CHECK(pinching());
		run(bent, true, false);
		CHECK(grip());
	}
	SECTION("dashboard: nor end one")
	{
		run(pinch, true, false);
		CHECK(pinching());
		run(bent_pinch, true, false);
		CHECK(pinching());
	}
	SECTION("dashboard: a full fist does both")
	{
		run(pinch, true, false);
		run(bent_pinch, true, true);
		CHECK(grip());
	}
	SECTION("in a game, with setPinchKeeps: a pinch that's on isn't ended by a loose fist, only by a full one")
	{
		e.setPinchKeeps(true);
		run(pinch, false, false);
		CHECK(pinching());
		run(bent_pinch, false, false); // index-and-middle pinch: the fist's finger curls, the thumb stays on the index
		CHECK(pinching());
		run(bent_pinch, false, true); // a full fist
		CHECK(grip());
	}
	SECTION("in a game, with setPinchKeeps: a loose grip that's on still isn't taken by a pinch (a held thing stays)")
	{
		e.setPinchKeeps(true);
		run(bent, false, false);
		CHECK(grip());
		run(bent_pinch, false, false);
		CHECK(grip());
	}
	SECTION("in a game, without setPinchKeeps: the fist ends a pinch, as before")
	{
		run(pinch, false, false);
		run(bent_pinch, false, false);
		CHECK(grip());
	}
	SECTION("dashboard: opening from a full fist isn't a pinch until the fist has ended")
	{
		run(bent, true, true);
		run(bent_pinch, true, false);
		CHECK(grip());
		run(open, true, false);
		CHECK(!grip());
		run(bent, true, false);
		run(bent_pinch, true, false);
		CHECK(pinching());
	}
}

TEST_CASE("gesture rules: the 3D hand may begin a pinch the cameras just miss, where that's allowed")
{
	const char *config = R"({"version":1,"smooth_frames":3,"grace_ms":100,"hands":{"left":{
	  "index_pinch":{"enabled":true,"output":"pinch","priority":1,"min_confidence":0.5,"activate_ms":33,"release_ms":33,
	    "terms":[{"feature":"thumb_index","op":"<=","on":0.558,"off":0.64}]}}}})";
	std::string err;
	const rl::Config c = rl::parse(config, &err);
	REQUIRE(c.valid);
	rl::Engine e(c.hands[0], 3, 100'000'000);
	int64_t t = 1000;
	int presses = 0;
	const auto run = [&](float thumb, float fit, float reach = 1.3f, bool allowed = true, int frames = 12) {
		float f[rl::kFeatures] = {};
		for (int k = 0; k < 4; k++) {
			f[rl::geo::F_INDEX_REACH + k] = reach;
		}
		f[rl::geo::F_THUMB_INDEX] = thumb;
		rl::Change ch[8];
		for (int i = 0; i < frames; i++, t += 16) {
			const bool was = e.activeOutput(rl::Output::Pinch);
			e.setTouch(allowed, fit);
			e.update(f, true, 0.9f, t * 1'000'000LL, ch, 8);
			presses += !was && e.activeOutput(rl::Output::Pinch) ? 1 : 0;
		}
		return e.activeOutput(rl::Output::Pinch);
	};
	CHECK(!run(1.2f, 1.0f));

	SECTION("touching in 3D, the cameras just over the limit") { CHECK(run(0.65f, 0.08f)); }
	SECTION("not in a game") { CHECK(!run(0.65f, 0.08f, 1.3f, false)); }
	SECTION("the dashboard closing ends it") { CHECK(run(0.65f, 0.08f)); CHECK(!run(0.65f, 0.08f, 1.3f, false)); }
	SECTION("not while the 3D hand has them apart") { CHECK(!run(0.65f, 0.25f)); }
	SECTION("not while the cameras read clearly open") { CHECK(!run(0.90f, 0.05f)); }
	SECTION("also with the other fingers curled") { CHECK(run(0.65f, 0.08f, 1.0f)); }
	SECTION("not when the 3D hand isn't measured") { CHECK(!run(0.65f, NAN)); }
	SECTION("held, it's one press, and it ends with the fingers apart")
	{
		CHECK(run(0.65f, 0.08f, 1.3f, true, 120));
		CHECK(presses == 1);
		CHECK(!run(0.65f, 0.60f));
	}
	SECTION("a stuck 3D hand can't hold one the cameras see open")
	{
		CHECK(run(0.65f, 0.08f));
		CHECK(!run(1.1f, 0.08f));
	}
	SECTION("touching in 3D, a pinch the cameras began goes on when their reading bounces over the limit")
	{
		CHECK(run(0.45f, 0.08f));
		CHECK(run(0.70f, 0.08f, 1.3f, true, 60));
		CHECK(presses == 1);
	}
	SECTION("in a game the cameras' limit ends it")
	{
		CHECK(run(0.45f, 0.08f, 1.3f, false));
		CHECK(!run(0.70f, 0.08f, 1.3f, false));
	}
	SECTION("once the cameras have seen the pinch, their limit ends it when the 3D hand has them apart, and it isn't begun again")
	{
		CHECK(run(0.65f, 0.08f));
		CHECK(run(0.45f, 0.08f));
		CHECK(!run(0.68f, 0.20f, 1.3f, true, 60));
		CHECK(!run(0.68f, 0.08f, 1.3f, true, 60));
		CHECK(presses == 1);
		CHECK(!run(1.2f, 1.0f));
		CHECK(run(0.65f, 0.08f));
		CHECK(presses == 2);
	}
	SECTION("the cameras' own pinch needs no 3D hand") { CHECK(run(0.45f, NAN)); }
}

TEST_CASE("3D-led pinch: the left hand's limit is wider, and it still opens and lets go")
{
	using TP = ovrn::gest::TouchPinch;
	for (const bool left : {true, false}) {
		TP p(left ? TP::kOnLeft : TP::kOnRight);
		int64_t t = 1'000'000'000;
		const auto run = [&](float fit, int frames) {
			bool on = false;
			for (int i = 0; i < frames; i++, t += 16'666'667) {
				TP::Input in;
				in.timestamp_ns = t;
				in.confidence = 0.9f;
				in.fit = fit;
				in.camera = 0.7f;
				on = p.update(in, true);
			}
			return on;
		};
		run(0.9f, 5);
		CHECK(run(0.26f, 6) == left);
		CHECK(!run(0.50f, 9));
		CHECK(run(0.15f, 6));
		CHECK(!run(0.60f, 9));
		p.reset();
		run(0.9f, 5);
		CHECK(run(0.26f, 6) == left);
	}
}

TEST_CASE("3D-led pinch: presses and lets go with the 3D hand")
{
	using TP = ovrn::gest::TouchPinch;
	TP p;
	int64_t t = 1'000'000'000;
	int presses = 0;
	bool on = false;
	TP::Input in;
	in.confidence = 0.9f;
	const auto run = [&](float fit, float camera, int frames, bool led = true) {
		in.fit = fit;
		in.camera = camera;
		for (int i = 0; i < frames; i++, t += 16'666'667) {
			in.timestamp_ns = t;
			const bool was = on;
			on = p.update(in, led);
			presses += on && !was ? 1 : 0;
		}
		return on;
	};
	CHECK(!run(0.9f, 1.2f, 5));

	SECTION("two frames together press, though the cameras don't see it yet")
	{
		CHECK(!run(0.15f, 0.8f, 1));
		CHECK(run(0.15f, 0.8f, 1));
		CHECK(!run(0.45f, 0.8f, 1));
		CHECK(presses == 1);
	}
	SECTION("taps, 100 ms down and 150 ms up, are a press each")
	{
		for (int k = 0; k < 5; k++) {
			run(0.12f, 0.7f, 6);
			run(0.60f, 0.8f, 9);
		}
		CHECK(presses == 5);
	}
	SECTION("a noisy camera reading doesn't split a held pinch")
	{
		for (int k = 0; k < 40; k++) {
			CHECK((run(0.15f, k % 2 ? 0.35f : 0.75f, 1) || k == 0));
		}
		CHECK(presses == 1);
	}
	SECTION("the rules' pinch lasting longer isn't a second press")
	{
		in.rules = true;
		run(0.12f, 0.5f, 10);
		CHECK(!run(0.50f, 0.58f, 10));
		CHECK(presses == 1);
	}
	SECTION("the rules' own pinch without the 3D hand")
	{
		in.rules = true;
		CHECK(run(0.60f, 0.45f, 10));
		in.rules = false;
		CHECK(!run(0.60f, 0.70f, 1));
	}
	SECTION("not again without the fingers opening") { run(0.15f, 0.6f, 6); run(0.34f, 0.6f, 3); CHECK(!run(0.15f, 0.6f, 20)); }
	SECTION("not while the cameras read open; a stuck 3D hand can't hold it")
	{
		CHECK(!run(0.10f, 1.2f, 10));
		run(0.9f, 1.2f, 5);
		CHECK(run(0.10f, 0.6f, 5));
		CHECK(!run(0.10f, 1.2f, 4));
	}
	SECTION("not in a real fist, nor just after one")
	{
		in.fist = true;
		in.reach = 0.85f;
		CHECK(!run(0.10f, 0.5f, 10));
		in.reach = 1.3f;
		in.fist = false;
		CHECK(!run(0.10f, 0.5f, 8));
		CHECK(run(0.10f, 0.5f, 8));
	}
	SECTION("the rules' one-finger fist in a pinching hand is no fist") { in.fist = true; in.reach = 1.02f; CHECK(run(0.10f, 0.5f, 10)); }
	SECTION("nor does it end a press; a real one does")
	{
		run(0.1f, 0.5f, 4);
		in.fist = true;
		in.reach = 1.02f;
		CHECK(run(0.1f, 0.5f, 5));
		in.reach = 0.85f;
		CHECK(!run(0.1f, 0.5f, 1));
	}
	SECTION("fingers curled deeply without the rules' fist: no fist") { in.reach = 0.85f; CHECK(run(0.1f, 0.5f, 5)); }
	SECTION("not while another finger has the thumb") { in.other_finger = true; CHECK(!run(0.1f, 0.5f, 10)); }
	SECTION("the dashboard closed: the rules' own") { CHECK(!run(0.1f, 0.5f, 10, false)); in.rules = true; CHECK(run(0.1f, 0.5f, 1, false)); }
	SECTION("not measured in 3D") { CHECK(!run(NAN, 0.6f, 10)); }
	SECTION("the same frame again changes nothing")
	{
		CHECK(!run(0.1f, 0.5f, 1));
		CHECK(!p.update(in, true));
		CHECK(!p.update(in, true));
	}
	SECTION("a gap lets go") { run(0.1f, 0.5f, 5); t += 300'000'000; CHECK(!run(0.1f, 0.5f, 1)); }
}

TEST_CASE("gesture rules smoothing: the mean of the last frames")
{
	std::string err;
	const rl::Config c = rl::parse(kTestConfig, &err);
	rl::Engine e(c.hands[0], 3, 100'000'000);
	float a[kFeatureCount], b[kFeatureCount];
	std::copy(kOpenFeatures, kOpenFeatures + kFeatureCount, a);
	std::copy(kOpenFeatures, kOpenFeatures + kFeatureCount, b);
	a[F_INDEX_REACH] = 0.9f;
	b[F_INDEX_REACH] = 1.5f;
	int64_t t = feedRules(e, a, 1000, 1);
	t = feedRules(e, b, t, 1);
	t = feedRules(e, a, t, 1);
	CHECK(e.smoothed()[F_INDEX_REACH] == Approx((0.9f + 1.5f + 0.9f) / 3.0f));
	t = feedRules(e, b, t, 1);
	CHECK(e.smoothed()[F_INDEX_REACH] == Approx((1.5f + 0.9f + 1.5f) / 3.0f));
}

TEST_CASE("the calibrated rules drive the state machine's fist and rule out the pinch")
{
	Config cfg;
	cfg.confirm_frames = 3;
	Machine m(cfg);
	int64_t t = 1000;
	// the rule says fist: on at once (its own hold time already passed), whatever the category / custom mapping says
	Sample s = sample(t, 1.2f);
	s.custom_valid = true;
	s.custom = CustomOpen;
	s.rule_fist_decides = true;
	s.rule_fist = true;
	CHECK(m.update(s, t * 1'000'000LL).fist_pressed);
	CHECK(m.state().fist);
	// the rule says no fist: off even if the custom mapping says fist
	t += 16;
	s = sample(t, 1.2f);
	s.custom_valid = true;
	s.custom = CustomFist;
	s.rule_fist_decides = true;
	s.rule_fist = false;
	CHECK(m.update(s, t * 1'000'000LL).fist_released);
	// an active point rules out the custom mapping's pinch
	Machine p(cfg);
	int64_t u = 1000;
	for (int i = 0; i < 20; i++, u += 16) {
		Sample q = sample(u, 1.2f);
		q.custom_valid = true;
		q.custom = CustomPinch;
		q.custom_scores[CustomPinch] = 0.9f;
		q.rule_block_pinch = true;
		p.update(q, u * 1'000'000LL);
	}
	CHECK_FALSE(p.state().pinch);
}

TEST_CASE("image pinch detector: averaged probability, on 0.6 / off 0.4 (hysteresis), held 30 ms, reset clears it")
{
	Config cfg;
	Machine m(cfg);
	const auto img = [](int64_t ts_ms, float p) {
		Sample s = sample(ts_ms, 1.5f); // an open-looking landmark distance: the image decides
		s.pinch_image_valid = true;
		s.pinch_image = p;
		return s;
	};
	int64_t t = 1000;
	int presses = 0, releases = 0;
	for (int i = 0; i < 10; i++, t += 16) {
		presses += m.update(img(t, 0.2f), t * 1'000'000LL).pinch_pressed ? 1 : 0;
	}
	CHECK(presses == 0);
	// probability 0.9: the 3-frame mean crosses 0.6 on the 2nd frame, then 30 ms held
	for (int i = 0; i < 6; i++, t += 16) {
		presses += m.update(img(t, 0.9f), t * 1'000'000LL).pinch_pressed ? 1 : 0;
	}
	CHECK(presses == 1);
	CHECK(m.state().pinch);
	CHECK(m.pinchValue() == 1.0f);
	// 0.5 is below "on" but above "off": stays on
	for (int i = 0; i < 10; i++, t += 16) {
		releases += m.update(img(t, 0.5f), t * 1'000'000LL).pinch_released ? 1 : 0;
	}
	CHECK(releases == 0);
	// 0.1: released after the hold
	for (int i = 0; i < 8; i++, t += 16) {
		releases += m.update(img(t, 0.1f), t * 1'000'000LL).pinch_released ? 1 : 0;
	}
	CHECK(releases == 1);
	CHECK_FALSE(m.state().pinch);
	// a single high frame doesn't click (the mean of 3 stays under 0.6)
	presses = 0;
	presses += m.update(img(t, 0.95f), t * 1'000'000LL).pinch_pressed ? 1 : 0;
	t += 16;
	for (int i = 0; i < 6; i++, t += 16) {
		presses += m.update(img(t, 0.1f), t * 1'000'000LL).pinch_pressed ? 1 : 0;
	}
	CHECK(presses == 0);
	// a fist still wins over the image pinch
	Machine f(cfg);
	int64_t u = 1000;
	for (int i = 0; i < 10; i++, u += 16) {
		Sample s = img(u, 0.95f);
		s.rule_fist_decides = true;
		s.rule_fist = true;
		f.update(s, u * 1'000'000LL);
	}
	CHECK(f.state().fist);
	CHECK_FALSE(f.state().pinch);
	// reset clears the history: the next high frame needs the mean again
	m.reset("test");
	t += 16;
	CHECK_FALSE(m.update(img(t, 0.9f), t * 1'000'000LL).pinch_pressed);
}

TEST_CASE("formula pinch rule decides the pinch when it can measure; the gesture mapping covers the rest")
{
	Config cfg;
	// the built-in config has the formula pinch on for both hands
	std::string err;
	const rl::Config builtin = rl::parse(rl::kDefaultConfig, &err);
	REQUIRE(builtin.valid);
	for (int h = 0; h < 2; h++) {
		rl::Engine e(builtin.hands[h], builtin.smooth_frames, builtin.grace_ns);
		CHECK(e.decides(rl::Output::Pinch));
		CHECK(e.decides(rl::Output::Grip));
	}
	// the rule decides: its pinch, not the mapping's
	Machine m(cfg);
	int64_t t = 1000;
	for (int i = 0; i < 5; i++, t += 16) {
		Sample s = sample(t, 1.2f);
		s.custom_valid = true;
		s.custom = CustomOpen; // the mapping says no pinch
		s.rule_pinch_decides = true;
		s.rule_pinch = true;
		m.update(s, t * 1'000'000LL);
	}
	CHECK(m.state().pinch);
	// no measurement: the mapping's pinch covers the frames
	Machine f(cfg);
	int64_t u = 1000;
	for (int i = 0; i < 10; i++, u += 16) {
		Sample s = sample(u, 1.2f);
		s.custom_valid = true;
		s.custom = CustomPinch;
		s.custom_scores[CustomPinch] = 0.9f;
		s.rule_pinch_decides = false;
		f.update(s, u * 1'000'000LL);
	}
	CHECK(f.state().pinch);
}

TEST_CASE("Hand Landmarker's own gestures: confirmed from its categories, low scores ignored, reset releases them")
{
	Config c;
	c.confirm_frames = 2;
	c.min_category_score = 0.6f;
	for (int cat : {PointingUp, ThumbUp, ThumbDown, Victory, ILoveYou, OpenPalm}) {
		Machine m(c);
		int64_t t = 1000;
		m.update(sample(t, 1.2f, cat, 0.9f), t * 1'000'000LL);
		CHECK_FALSE(m.state().category[cat]); // one frame: not yet confirmed
		t += 16;
		m.update(sample(t, 1.2f, cat, 0.9f), t * 1'000'000LL);
		CHECK(m.state().category[cat]);
		for (int other : {PointingUp, ThumbUp, ThumbDown, Victory, ILoveYou, OpenPalm}) {
			if (other != cat) {
				CHECK_FALSE(m.state().category[other]);
			}
		}
		m.reset("test");
		CHECK_FALSE(m.state().category[cat]);
		// a low score never counts
		Machine low(c);
		int64_t u = 1000;
		for (int i = 0; i < 5; i++, u += 16) {
			low.update(sample(u, 1.2f, cat, 0.4f), u * 1'000'000LL);
		}
		CHECK_FALSE(low.state().category[cat]);
	}
}

// ------------------------------------------------------------------------------------- formula gestures (micro)

namespace {
namespace mg = ovrn::gest::micro;

//! Features with the thumb at (side, x, y) relative to the index finger (everything else neutral).
void
thumbAt(float *f, float side, float x, float y)
{
	for (int i = 0; i < kFeatureCount; i++) {
		f[i] = 1.0f;
	}
	f[F_THUMB_INDEX_SIDE] = side;
	f[F_THUMB_LOCAL_X] = x;
	f[F_THUMB_LOCAL_Y] = y;
}

//! Feeds (side, x, y) for @p frames frames every 11 ms; returns the events seen.
uint32_t
feedMicro(mg::Micro &m, int64_t &t_ms, int frames, float side, float x, float y, bool blocked = false,
          int *count = nullptr)
{
	uint32_t all = 0;
	float f[kFeatureCount];
	thumbAt(f, side, x, y);
	for (int i = 0; i < frames; i++, t_ms += 11) {
		const uint32_t e = m.update(t_ms * 1'000'000LL, f, true, blocked);
		all |= e;
		if (count != nullptr && e != 0) {
			(*count)++;
		}
	}
	return all;
}
} // namespace

TEST_CASE("geometry: point to segment, palm normal and angle, pinch strength, fingertip direction")
{
	CHECK(pointSegmentDistance({0, 1, 0}, {-1, 0, 0}, {1, 0, 0}).value == Approx(1.0f));
	CHECK(pointSegmentDistance({3, 0, 0}, {-1, 0, 0}, {1, 0, 0}).value == Approx(2.0f)); // clamped to the end
	CHECK_FALSE(pointSegmentDistance({std::numeric_limits<float>::quiet_NaN(), 0, 0}, {0, 0, 0}, {1, 0, 0}).valid);

	// a right hand palm down (palm normal -y), a mirrored left hand: both oriented by the palm side
	Vec3 n;
	REQUIRE(mg::palmNormal({0, 0, 0}, {0.03f, 0, -0.08f}, {-0.05f, 0, -0.08f}, {0, -1, 0}, &n));
	CHECK(n.y == Approx(-1.0f));
	REQUIRE(mg::palmNormal({0, 0, 0}, {-0.03f, 0, -0.08f}, {0.05f, 0, -0.08f}, {0, -1, 0}, &n));
	CHECK(n.y == Approx(-1.0f));
	CHECK_FALSE(mg::palmNormal({0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, -1, 0}, &n));
	float a = 0;
	REQUIRE(mg::palmAngleDeg({0, 1, 0}, {0, 0, 0}, {0, 2, 0}, &a)); // palm straight at the headset
	CHECK(a == Approx(0.0f).margin(1e-3));
	REQUIRE(mg::palmAngleDeg({0, -1, 0}, {0, 0, 0}, {0, 2, 0}, &a)); // palm away
	CHECK(a == Approx(180.0f).margin(1e-3));
	REQUIRE(mg::palmAngleDeg({0, 1, 0}, {0, 0, 0}, {1, 1, 0}, &a));
	CHECK(a == Approx(45.0f).margin(1e-3));

	// pinch strength: 0 open, 0.5 halfway, 1 closed, clamped, rising as the fingers close
	CHECK(mg::pinchStrength(1.2f, 1.2f, 0.4f) == Approx(0.0f));
	CHECK(mg::pinchStrength(0.8f, 1.2f, 0.4f) == Approx(0.5f));
	CHECK(mg::pinchStrength(0.4f, 1.2f, 0.4f) == Approx(1.0f));
	CHECK(mg::pinchStrength(5.0f, 1.2f, 0.4f) == 0.0f);
	CHECK(mg::pinchStrength(0.0f, 1.2f, 0.4f) == 1.0f);
	float prev = -1;
	for (float d = 1.5f; d >= 0.2f; d -= 0.1f) {
		const float s = mg::pinchStrength(d, 1.2f, 0.4f);
		CHECK(s >= prev);
		CHECK(s >= 0.0f);
		CHECK(s <= 1.0f);
		prev = s;
	}
	CHECK(mg::pinchStrength(std::numeric_limits<float>::quiet_NaN(), 1.2f, 0.4f) == 0.0f);

	// fingertip direction: a straight finger along -z; a bent tip pulls it toward the distal segment
	Vec3 d;
	REQUIRE(mg::fingertipDirection({0, 0, 0}, {0, 0, -0.02f}, {0, 0, -0.04f}, 0.3f, 0.7f, &d));
	CHECK(d.z == Approx(-1.0f));
	REQUIRE(mg::fingertipDirection({0, 0, 0}, {0, 0, -0.02f}, {0, -0.02f, -0.02f}, 0.3f, 0.7f, &d));
	CHECK(d.y < -0.8f);
	CHECK(d.z < -0.3f);
}

TEST_CASE("thumb tap: one event per quick dip, none when held, jittering or blocked; double tap")
{
	mg::Params p;
	p.alpha = 1.0f; // no smoothing: exact timing in the test
	mg::Micro m(p);
	int64_t t = 1000;
	int n = 0;
	feedMicro(m, t, 20, 0.8f, 0, 0, false, &n); // clear of the finger: armed
	uint32_t e = feedMicro(m, t, 10, 0.1f, 0, 0, false, &n); // 110 ms of contact
	CHECK(e == 0);
	e = feedMicro(m, t, 1, 0.8f, 0, 0, false, &n); // released: the tap
	CHECK((e & mg::E_TAP) != 0);
	CHECK(n == 1);
	// held contact (> 300 ms): no tap
	mg::Micro h(p);
	int nh = 0;
	feedMicro(h, t, 20, 0.8f, 0, 0, false, &nh);
	feedMicro(h, t, 40, 0.1f, 0, 0, false, &nh);
	feedMicro(h, t, 5, 0.8f, 0, 0, false, &nh);
	CHECK(nh == 0);
	// one-frame jitter into contact (11 ms < 50 ms): no tap
	mg::Micro j(p);
	int nj = 0;
	for (int k = 0; k < 10; k++) {
		feedMicro(j, t, 20, 0.8f, 0, 0, false, &nj);
		feedMicro(j, t, 1, 0.1f, 0, 0, false, &nj);
	}
	CHECK(nj == 0);
	// hovering between contact and release never arms or fires
	mg::Micro hov(p);
	int nv = 0;
	feedMicro(hov, t, 100, 0.35f, 0, 0, false, &nv);
	CHECK(nv == 0);
	// blocked (pinch / fist on): nothing
	mg::Micro b(p);
	int nb = 0;
	feedMicro(b, t, 20, 0.8f, 0, 0, true, &nb);
	feedMicro(b, t, 10, 0.1f, 0, 0, true, &nb);
	feedMicro(b, t, 2, 0.8f, 0, 0, true, &nb);
	CHECK(nb == 0);
	// double tap: two taps within 400 ms (cooldown 250 ms, arm 150 ms in between)
	mg::Micro d(p);
	int64_t u = 1000;
	feedMicro(d, u, 20, 0.8f, 0, 0);
	feedMicro(d, u, 8, 0.1f, 0, 0);
	CHECK((feedMicro(d, u, 1, 0.8f, 0, 0) & mg::E_TAP) != 0);
	feedMicro(d, u, 23, 0.8f, 0, 0); // ~250 ms: cooled down and re-armed
	feedMicro(d, u, 8, 0.1f, 0, 0);
	const uint32_t second = feedMicro(d, u, 1, 0.8f, 0, 0);
	CHECK((second & mg::E_TAP) != 0);
	CHECK((second & mg::E_DOUBLE_TAP) != 0);
}

TEST_CASE("thumb swipe: four directions, left/right per hand, small or diagonal moves ignored, one event per contact")
{
	mg::Params right = mg::Params::fromMap(1, {});
	mg::Params left = mg::Params::fromMap(0, {});
	right.alpha = left.alpha = 1.0f;
	const auto swipe = [](const mg::Params &p, float dx, float dy) {
		mg::Micro m(p);
		int64_t t = 1000;
		uint32_t all = 0;
		for (int i = 0; i <= 20; i++, t += 11) { // ~220 ms, in contact with the finger's side
			float f[kFeatureCount];
			thumbAt(f, 0.3f, dx * i / 20.0f, dy * i / 20.0f);
			all |= m.update(t * 1'000'000LL, f, true, false);
		}
		return all;
	};
	CHECK(swipe(right, 0.5f, 0) == mg::E_SWIPE_FORWARD);
	CHECK(swipe(right, -0.5f, 0) == mg::E_SWIPE_BACK);
	CHECK(swipe(right, 0, 0.5f) == mg::E_SWIPE_LEFT); // toward the thumb side: left on the right hand
	CHECK(swipe(right, 0, -0.5f) == mg::E_SWIPE_RIGHT);
	CHECK(swipe(left, 0, 0.5f) == mg::E_SWIPE_RIGHT); // toward the thumb side: right on the left hand
	CHECK(swipe(left, 0, -0.5f) == mg::E_SWIPE_LEFT);
	CHECK(swipe(right, 0.15f, 0) == 0);      // too small
	CHECK(swipe(right, 0.4f, 0.4f) == 0);    // diagonal
	// one event per contact: a long continued move doesn't fire again
	mg::Micro m(right);
	int64_t t = 1000;
	int n = 0;
	for (int i = 0; i <= 60; i++, t += 11) {
		float f[kFeatureCount];
		thumbAt(f, 0.3f, 1.5f * i / 60.0f, 0);
		n += m.update(t * 1'000'000LL, f, true, false) != 0 ? 1 : 0;
	}
	CHECK(n == 1);
	// outside the finger's region: no swipe
	CHECK([&] {
		mg::Micro o(right);
		int64_t u = 1000;
		uint32_t all = 0;
		for (int i = 0; i <= 20; i++, u += 11) {
			float f[kFeatureCount];
			thumbAt(f, 0.9f, 0.5f * i / 20.0f, 0);
			all |= o.update(u * 1'000'000LL, f, true, false);
		}
		return all;
	}() == 0);
}

TEST_CASE("formula gesture params: per hand from the config, defaults otherwise")
{
	std::string err;
	const rl::Config c = rl::parse(rl::kDefaultConfig, &err);
	REQUIRE(c.valid);
	const mg::Params l = mg::Params::fromMap(0, c.params[0]);
	const mg::Params r = mg::Params::fromMap(1, c.params[1]);
	CHECK(l.palm_angle_deg == Approx(40.0f));
	CHECK(l.pinch_open[0] == Approx(1.20f));
	CHECK(r.pinch_open[0] == Approx(1.00f));
	CHECK(l.swipe_thumbward_is_left == 0.0f);
	CHECK(r.swipe_thumbward_is_left == 1.0f);
	CHECK(l.tap_release > l.tap_contact); // hysteresis
	const rl::Config o = rl::parse(R"({"params": {"left": {"palm_angle_deg": 30, "tap_contact": 0.2}}, "hands": {}})", &err);
	REQUIRE(o.valid);
	const mg::Params ol = mg::Params::fromMap(0, o.params[0]);
	CHECK(ol.palm_angle_deg == Approx(30.0f));
	CHECK(ol.tap_contact == Approx(0.2f));
	CHECK(ol.tap_release == Approx(0.45f)); // default kept
}

TEST_CASE("Gesture rules: the wider pinch gap changes only where a pinch ends")
{
	std::string err;
	const rules::Config was = rules::parse(rules::kDefaultConfig, &err);
	rules::Config now = was;
	rules::widenPinch(&now);
	for (int h = 0; h < 2; h++) {
		REQUIRE(rules::pinchTerm(&now, h) != nullptr);
		CHECK(rules::pinchTerm(&now, h)->off == (h == 0 ? 0.64f : 0.60f));
		CHECK(rules::pinchOn(now, h) == rules::pinchOn(was, h));
		int changed = 0;
		for (size_t g = 0; g < was.hands[h].gestures.size(); g++) {
			for (size_t t = 0; t < was.hands[h].gestures[g].terms.size(); t++) {
				const rules::Term &a = was.hands[h].gestures[g].terms[t], &b = now.hands[h].gestures[g].terms[t];
				changed += a.on != b.on || a.off != b.off;
			}
		}
		CHECK(changed == 1);
	}
	rules::Config wide = now; // a config that's wider already keeps its own
	rules::pinchTerm(&wide, 1)->off = 0.8f;
	rules::widenPinch(&wide);
	CHECK(rules::pinchTerm(&wide, 1)->off == 0.8f);
}

TEST_CASE("finger pinches: middle, ring and little pinches are the trigger; passing between fingers never lets go")
{
	std::string err;
	const rl::Config c = rl::parse(rl::kDefaultConfig, &err);
	REQUIRE(c.valid);
	for (int hand = 0; hand < 2; hand++) {
		rl::Engine e(c.hands[hand], c.smooth_frames, 100'000'000);
		float open[kFeatureCount];
		REQUIRE(jointFeatures(open_hand(), open));
		open[F_THUMB_INDEX] = 1.0f, open[F_THUMB_MIDDLE] = 1.1f, open[F_THUMB_RING] = 1.2f, open[F_THUMB_LITTLE] = 1.3f;
		int64_t t = feedRules(e, open, 1000, 10);
		CHECK_FALSE(e.activeOutput(rl::Output::Pinch));
		// each finger alone presses the trigger
		for (int f : {F_THUMB_MIDDLE, F_THUMB_RING, F_THUMB_LITTLE}) {
			float p[kFeatureCount];
			std::copy(open, open + kFeatureCount, p);
			p[f] = 0.25f;
			t = feedRules(e, p, t, 8);
			CHECK(e.activeOutput(rl::Output::Pinch));
			t = feedRules(e, open, t, 10);
			CHECK_FALSE(e.activeOutput(rl::Output::Pinch));
		}
		// a little pinch rolling over to the middle finger (both close for a moment): the trigger stays down
		float little[kFeatureCount], both[kFeatureCount], middle[kFeatureCount];
		std::copy(open, open + kFeatureCount, little);
		little[F_THUMB_LITTLE] = 0.25f;
		std::copy(little, little + kFeatureCount, both);
		both[F_THUMB_MIDDLE] = 0.3f;
		std::copy(open, open + kFeatureCount, middle);
		middle[F_THUMB_MIDDLE] = 0.3f;
		rl::Change ch[8];
		bool dropped = false;
		for (int i = 0; i < 40; i++, t += 16) {
			const float *f = i < 10 ? little : i < 20 ? both : middle;
			e.update(f, true, 0.9f, t * 1'000'000LL, ch, 8);
			dropped = dropped || (i >= 8 && !e.activeOutput(rl::Output::Pinch));
		}
		CHECK_FALSE(dropped);
		// fists stay clear: ring and little far, the middle above its limit
		float fist[kFeatureCount];
		std::copy(open, open + kFeatureCount, fist);
		fist[F_THUMB_MIDDLE] = 0.57f, fist[F_THUMB_RING] = 0.82f, fist[F_THUMB_LITTLE] = 0.97f;
		t = feedRules(e, open, t, 10);
		t = feedRules(e, fist, t, 20);
		CHECK_FALSE(e.activeOutput(rl::Output::Pinch));
	}
}

TEST_CASE("activeFingerPinch: true for the middle, ring and little pinch rules, false for the index pinch and others")
{
	std::string err;
	const rl::Config c = rl::parse(rl::kDefaultConfig, &err);
	REQUIRE(c.valid);
	rl::Engine e(c.hands[1], c.smooth_frames, 100'000'000);
	float open[kFeatureCount];
	REQUIRE(jointFeatures(open_hand(), open));
	open[F_THUMB_INDEX] = 1.0f, open[F_THUMB_MIDDLE] = 1.1f, open[F_THUMB_RING] = 1.2f, open[F_THUMB_LITTLE] = 1.3f;
	int64_t t = feedRules(e, open, 1000, 10);
	CHECK_FALSE(e.activeFingerPinch());
	float p[kFeatureCount];
	std::copy(open, open + kFeatureCount, p);
	p[F_THUMB_INDEX] = 0.2f;
	t = feedRules(e, p, t, 8);
	CHECK(e.activeOutput(rl::Output::Pinch));
	CHECK_FALSE(e.activeFingerPinch());
	t = feedRules(e, open, t, 10);
	for (int f : {F_THUMB_MIDDLE, F_THUMB_RING, F_THUMB_LITTLE}) {
		std::copy(open, open + kFeatureCount, p);
		p[f] = 0.2f;
		t = feedRules(e, p, t, 8);
		CHECK(e.activeFingerPinch());
		t = feedRules(e, open, t, 10);
		CHECK_FALSE(e.activeFingerPinch());
	}
}

namespace {

//! A hand whose thumb is on finger @p f (-1: none), as UmeTrack's 3D hand reads it; the others straight.
struct ContactRun
{
	ContactPinch c;
	int64_t t = 1'000'000'000;
	ContactPinch::Input in;
	int presses = 0;

	ContactRun()
	{
		in.confidence = 0.95f;
		hand(1.5f, 1.9f);
	}
	//! The fingers' mean reach, and the little finger's, the straightest.
	void
	hand(float mean, float straightest)
	{
		in.reach[3] = straightest;
		in.reach[0] = in.reach[1] = in.reach[2] = (4.0f * mean - straightest) / 3.0f;
	}
	void
	on(int f, float d = 0.35f)
	{
		const float open[4] = {1.3f, 1.4f, 1.5f, 1.7f};
		for (int k = 0; k < 4; k++) {
			in.fit[k] = k == f ? d : open[k];
		}
	}
	bool
	feed(int frames)
	{
		bool out = false;
		for (int i = 0; i < frames; i++) {
			const bool was = c.finger() >= 0;
			in.timestamp_ns = t += 16'666'667;
			out = c.update(in);
			presses += out && !was ? 1 : 0;
		}
		return out;
	}
};

} // namespace

TEST_CASE("UmeTrack's pinch: every finger's, without the cameras' reading, and each by its own name")
{
	for (int f = 0; f < 4; f++) {
		ContactRun r;
		r.on(-1);
		CHECK_FALSE(r.feed(10));
		r.on(f);
		CHECK_FALSE(r.feed(1)); // one picture isn't enough
		CHECK(r.feed(1));
		CHECK(r.c.finger() == f);
		// a held pinch that wobbles stays one press
		for (int i = 0; i < 20; i++) {
			r.on(f, i % 2 ? 0.45f : 0.33f);
			CHECK(r.feed(1));
		}
		r.on(-1);
		CHECK_FALSE(r.feed(2));
		CHECK(r.c.finger() == -1);
		CHECK(r.presses == 1);
	}
}

TEST_CASE("UmeTrack's pinch: from finger to finger each is its own press; the same finger has to open first")
{
	ContactRun r;
	r.on(-1);
	r.feed(5);
	for (int f = 0; f < 4; f++) {
		r.on(f);
		CHECK(r.feed(8));
		CHECK(r.c.finger() == f);
		CHECK(r.presses == f + 1);
	}
	r.on(-1);
	r.feed(5);
	// hovering just over the limit isn't open: no second press
	r.on(2);
	r.feed(5);
	CHECK(r.presses == 5);
	r.on(2, 0.65f);
	r.feed(5);
	r.on(2);
	CHECK_FALSE(r.feed(5));
	CHECK(r.presses == 5);
}

TEST_CASE("UmeTrack's pinch: none in a fist, and a held thing isn't dropped")
{
	ContactRun r;
	r.on(-1);
	r.feed(5);
	// a fist: the thumb lies on the fingers, not at a tip
	r.on(0, 0.8f);
	r.hand(0.95f, 1.05f);
	r.in.rules = true;
	CHECK_FALSE(r.feed(20));
	r.in.rules = false;
	// a loose grip around a thing: all four fingers around it, the thumb at one of them
	r.hand(1.15f, 1.25f);
	r.in.grip = true;
	CHECK_FALSE(r.feed(20));
	r.on(1);
	CHECK_FALSE(r.feed(20));
	r.in.rules = true;
	CHECK_FALSE(r.feed(5));
	// the left hand's fist goes by the index finger alone: with the others straight that's a pinch
	r.in.rules = false;
	r.hand(1.5f, 1.8f);
	CHECK(r.feed(3));
	// closing the hand to a fist ends it
	r.on(0, 0.8f);
	r.hand(0.95f, 1.0f);
	CHECK_FALSE(r.feed(1));
}

TEST_CASE("UmeTrack's pinch: with the other fingers curled in as in a fist, any finger's, also where a grip has only just begun")
{
	for (int f = 0; f < 4; f++) {
		ContactRun r;
		r.on(-1);
		r.feed(5);
		r.hand(0.93f, 1.2f);
		r.on(f, 0.2f);
		CHECK(r.feed(2));
		CHECK(r.feed(30));
		CHECK(r.presses == 1);

		// not so close, but the finger reaches out to the thumb over the bent ones; bent as they are, it's a fist with the
		// thumb beside it
		for (bool out : {true, false}) {
			ContactRun b;
			b.on(-1);
			b.feed(5);
			b.hand(0.95f, 0.95f);
			b.in.reach[f] = out ? 1.15f : 0.95f;
			b.on(f, 0.45f);
			CHECK(b.feed(10) == out);
		}

		// the closing hand reads as a grip for a moment, then the fingertips meet
		ContactRun g;
		g.on(-1);
		g.feed(5);
		g.in.grip = true;
		g.hand(1.12f, 1.2f);
		g.feed(6);
		g.on(f, 0.3f);
		CHECK(g.feed(2));
	}
}

TEST_CASE("UmeTrack's pinch in the dashboard: the index finger's only")
{
	ContactRun r;
	r.in.index_only = true;
	r.on(-1);
	r.feed(5);
	for (int f = 1; f < 4; f++) {
		r.on(f);
		r.in.fit[0] = 0.7f; // the index tip is close by
		r.in.rules = true;
		CHECK_FALSE(r.feed(10));
		r.in.rules = false;
		r.feed(1);
	}
	// the middle finger comes along with the index, and is the nearer one now and then: one click, held
	r.on(-1);
	r.feed(5);
	r.presses = 0;
	r.on(1, 0.1f);
	r.in.fit[0] = 0.4f;
	CHECK(r.feed(2));
	for (int i = 0; i < 20; i++) {
		r.in.fit[0] = i % 4 < 2 ? 0.3f : 0.58f;
		CHECK(r.feed(1));
	}
	CHECK(r.presses == 1);
	r.on(-1);
	r.feed(5);
	r.on(0);
	CHECK(r.feed(3));
	// slid on to the ring finger, the index tip still near
	r.in.fit[2] = 0.15f;
	r.in.fit[0] = 0.7f;
	CHECK_FALSE(r.feed(2));
}

TEST_CASE("UmeTrack's pinch: MediaPipe's presses too, and ends with it when the 3D hand never closes; a loss lets go")
{
	ContactRun r;
	// not with the 3D hand's fingers well apart: an open hand seen from its edge
	r.on(-1);
	r.feed(5);
	r.in.rules = true;
	CHECK_FALSE(r.feed(10));
	r.in.rules = false;
	r.feed(1);
	r.on(0, 0.9f);
	r.feed(5);
	r.in.rules = true;
	CHECK(r.feed(1));
	CHECK(r.feed(10));
	r.in.rules = false;
	CHECK_FALSE(r.feed(1));
	r.on(2);
	CHECK(r.feed(3));
	r.t += 300'000'000;
	CHECK_FALSE(r.feed(1));
	r.on(2, NAN);
	CHECK_FALSE(r.feed(5));
}

TEST_CASE("gesture rules: a full fist that takes over from one pinch isn't beaten by the next in the same picture")
{
	std::string err;
	const rl::Config c = rl::parse(rl::kDefaultConfig, &err);
	REQUIRE(c.valid);
	rl::Engine e(c.hands[0], c.smooth_frames, 100'000'000);
	float f[kFeatureCount];
	REQUIRE(jointFeatures(open_hand(), f));
	int64_t t = feedRules(e, f, 1000, 10);
	f[F_THUMB_INDEX] = f[F_THUMB_MIDDLE] = 0.3f; // both rules hold, with the hand closed
	for (int k = 0; k < 4; k++) {
		f[F_INDEX_REACH + k] = 0.95f;
	}
	rl::Change ch[16];
	int fists = 0, pinches = 0;
	for (int i = 0; i < 60; i++, t += 16) {
		e.setFist(true, true);
		const int n = e.update(f, true, 0.9f, t * 1'000'000LL, ch, 16);
		for (int k = 0; k < n; k++) {
			if (ch[k].to == rl::Phase::Active) {
				(c.hands[0].gestures[ch[k].gesture].output == rl::Output::Grip ? fists : pinches)++;
			}
		}
	}
	CHECK(fists == 1);
	CHECK(pinches <= 1);
	CHECK(e.activeOutput(rl::Output::Grip));
}

/*
 *
 * The trained network with the rules (ovrn_pinch_net.hpp, ovrn_led_pinch.hpp).
 *
 */

namespace {

//! A network that goes by the 3D distances alone: a finger under about 0.5 pinches.
template <int I>
constexpr NetWeights<I>
by_distance()
{
	NetWeights<I> n = {};
	for (float &d : n.deviation) {
		d = 1.0f;
	}
	for (int f = 0; f < 4; f++) {
		n.w1[f * I + f] = -1.0f; // how far under 1
		n.b1[f] = 1.0f;
		n.w2[f * 32 + f] = 1.0f;
		n.w3[(1 + f) * 32 + f] = 40.0f;
		n.b3[1 + f] = -20.0f;
	}
	n.b3[PinchNet::Fist] = n.b3[PinchNet::Point] = -20.0f; // never
	return n;
}

const PinchNet::Full kFull[3] = {by_distance<83>(), by_distance<83>(), by_distance<83>()};
const PinchNet::Bridge kBridge[3] = {by_distance<38>(), by_distance<38>(), by_distance<38>()};

//! A hand at 60 pictures a second through LedPinch.
struct Led
{
	LedPinch p{kFull, kBridge};
	Sample s;
	LedPinch::Hand hand;
	float reach[4] = {1.8f, 1.8f, 1.8f, 1.8f};
	bool rules = false; //!< the rules engine's pinch

	Led()
	{
		s.valid = s.features_valid = s.tips_valid = s.tips_fit_valid = s.tips_fit_led = s.fit_features_valid = true;
		s.confidence = 0.9f;
		s.timestamp_ns = 1'000'000'000;
		std::fill_n(s.tip_fit, 4, 1.4f);
		std::fill_n(s.tip_distance, 4, 1.4f);
		std::fill_n(s.tip_reach, 4, 1.8f);
		hand.reach = reach;
	}
	//! @p n pictures; the pinching finger after them.
	int
	look(int n = 1)
	{
		for (int i = 0; i < n; i++) {
			s.timestamp_ns += 16'666'667;
			s.rule_pinch_decides = !s.bridged;
			s.rule_pinch = rules && !s.bridged;
			REQUIRE(p.takes(s));
			p.update(s, hand);
			CHECK(s.rule_pinch_decides);
			CHECK(s.rule_pinch == (p.finger() >= 0));
		}
		return p.finger();
	}
	void
	bridge(bool on)
	{
		s.bridged = on;
		s.tips_valid = s.features_valid = !on;
	}
};

} // namespace

TEST_CASE("the trained pinch: every finger's by its own name, two pictures after it closes and opens")
{
	for (int f = 0; f < 4; f++) {
		CAPTURE(f);
		Led h;
		CHECK(h.look(5) == -1);
		h.s.tip_fit[f] = 0.2f;
		CHECK(h.look() == -1);
		CHECK(h.look() == f);
		CHECK(h.look(30) == f);
		h.s.tip_fit[f] = 1.4f;
		h.look(2);
		CHECK(h.look() == -1);
	}
}

TEST_CASE("the trained pinch: the network sees one where the rules don't, and the rules' own waits for what the network says")
{
	// The rules alone, and the network sees a finger halfway (about 0.27): a pinch, 33 ms after theirs.
	Led h;
	h.look(5);
	h.rules = true;
	h.s.tip_fit[0] = 0.525f;
	CHECK(h.look(2) == -1);
	CHECK(h.look(2) == 0);
	// The rules alone, and the network finds it unlikely (about 0.17): none.
	Led unlikely;
	unlikely.look(5);
	unlikely.rules = true;
	unlikely.s.tip_fit[0] = 0.54f;
	CHECK(unlikely.look(40) == -1);
	// The rules alone with nothing near the thumb: none.
	Led far;
	far.look(5);
	far.rules = true;
	far.s.tip_fit[0] = 0.8f; // MediaPipe's pinch, and the 3D hand has them apart
	CHECK(far.look(40) == -1);
}

TEST_CASE("the trained pinch: goes on through a gap of MediaPipe's on the 3D hand, begins and ends there too")
{
	Led h;
	h.look(5);
	h.s.tip_fit[2] = 0.2f;
	CHECK(h.look(4) == 2);
	h.bridge(true);
	CHECK(h.look(12) == 2);
	h.bridge(false);
	CHECK(h.look(4) == 2);
	h.bridge(true);
	h.s.tip_fit[2] = 1.4f;
	CHECK(h.look(3) == -1);
	h.s.tip_fit[0] = 0.2f;
	CHECK(h.look(3) == 0);
	// Without the trained network a bridged moment is nothing to go by.
	CHECK_FALSE(LedPinch().takes(h.s));
	// A longer gap lets go.
	h.s.timestamp_ns += 300'000'000;
	CHECK(h.look() == -1);
}

TEST_CASE("the trained pinch: one pinch while neighbours share it, over when the thumb leaves them")
{
	Led h;
	h.look(5);
	h.s.tip_fit[1] = 0.2f;
	REQUIRE(h.look(4) == 1);
	h.s.tip_fit[2] = h.s.tip_fit[3] = 0.2f; // a third each: none of them is sure by itself
	for (int i = 0; i < 20; i++) {
		CHECK(h.look() >= 0);
	}
	h.look(25);
	h.s.tip_fit[1] = h.s.tip_fit[3] = 1.4f; // the ring finger's from here on, held for long: still the same pinch
	for (int i = 0; i < 10; i++) {
		CHECK(h.look() >= 0);
	}
	CHECK(h.look() == 2);
	h.s.tip_fit[2] = 1.4f;
	h.look(2);
	CHECK(h.look() == -1);
}

TEST_CASE("the trained pinch: one finger straight after another is a pinch each")
{
	Led h;
	h.look(5);
	for (int f = 3; f >= 0; f--) {
		CAPTURE(f);
		h.s.tip_fit[f] = 0.2f;
		int off = 0, wrong = 0;
		for (int i = 0; i < 20; i++) { // a third of a second each
			const int is = h.look();
			off += is < 0 ? 1 : 0;
			wrong += i > 5 && is != f ? 1 : 0;
		}
		CHECK(off >= 1);
		CHECK(off <= 4);
		CHECK(wrong == 0);
		h.s.tip_fit[f] = 1.4f; // and at once the next
	}
	h.look(2);
	CHECK(h.look() == -1);
}

TEST_CASE("the trained pinch: one that begins under a wrong name gets its right one and stays pressed")
{
	// The hand closes: the rules have the index finger, the network only half sees it (as above), and then the thumb is at another.
	for (int f = 1; f < 4; f++) {
		CAPTURE(f);
		Led h;
		h.look(5);
		h.rules = true;
		h.s.tip_fit[0] = 0.525f;
		REQUIRE(h.look(4) == 0);
		h.s.tip_fit[0] = 1.4f;
		h.s.tip_fit[f] = 0.2f;
		for (int i = 0; i < 12; i++) {
			CHECK(h.look() >= 0);
		}
		CHECK(h.look() == f);
		// From here on it's a finger like any other: the next one is a pinch of its own.
		h.s.tip_fit[f] = 1.4f;
		h.s.tip_fit[0] = 0.2f;
		int open = 0;
		for (int i = 0; i < 8; i++) {
			open += h.look() < 0;
		}
		CHECK(open > 0);
		CHECK(h.look() == 0);
	}
}

TEST_CASE("the trained pinch: a late reading isn't a pinch let go, a missing hand is")
{
	Led h;
	h.look(5);
	Sample none = h.s;
	none.valid = false;
	CHECK_FALSE(h.p.waits(none, h.s.timestamp_ns + 40'000'000)); // no pinch: nothing to keep
	h.s.tip_fit[0] = 0.2f;
	REQUIRE(h.look(4) == 0);
	CHECK_FALSE(h.p.waits(h.s, h.s.timestamp_ns + 40'000'000)); // a reading: that's what counts
	CHECK(h.p.waits(none, h.s.timestamp_ns + 40'000'000));
	CHECK(h.p.waits(none, h.s.timestamp_ns + 200'000'000));
	CHECK_FALSE(h.p.waits(none, h.s.timestamp_ns + 230'000'000));
	// The next one comes 0.18 s after the last: still that pinch, or let go in the meantime.
	Led open = h;
	h.s.timestamp_ns += 160'000'000;
	CHECK(h.look() == 0);
	open.hand.reach = open.reach;
	open.s.timestamp_ns += 160'000'000;
	open.s.tip_fit[0] = 1.4f;
	open.look(2);
	CHECK(open.look() == -1);
	h.p.reset();
	CHECK_FALSE(h.p.waits(none, h.s.timestamp_ns + 40'000'000));
}

TEST_CASE("the trained pinch in the dashboard: only the index finger clicks")
{
	Led h;
	h.hand.index_only = true;
	h.look(5);
	h.s.tip_fit[1] = 0.2f;
	CHECK(h.look(10) == -1);
	h.s.tip_fit[1] = 1.4f;
	h.look(4);
	h.s.tip_fit[0] = 0.2f;
	CHECK(h.look(3) == 0);
}

TEST_CASE("the trained networks: sane on an open hand and with nothing known")
{
	Led h;
	h.p = LedPinch(kPinchNetFull, kPinchNetBridge);
	for (const bool bridged : {false, true}) {
		h.bridge(bridged);
		h.look(5);
		float sum = 0;
		for (int g = 0; g < 7; g++) {
			sum += h.p.net().probabilities()[g];
		}
		CHECK(sum == Catch::Approx(1.0f).margin(0.001));
		std::fill_n(h.s.tip_fit, 4, NAN);
		std::fill_n(h.s.fit_features, 22, NAN);
		h.look(2);
		CHECK(std::isfinite(h.p.net().probabilities()[0]));
		std::fill_n(h.s.tip_fit, 4, 1.4f);
		std::fill_n(h.s.fit_features, 22, 0.0f);
	}
}
