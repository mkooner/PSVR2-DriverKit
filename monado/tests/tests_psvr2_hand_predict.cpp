// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for UmeTrack's hand carried on to the moment it's shown (psvr2_hand_predict.h). Made-up movements, not tracking data.
 */
#include "psvr2_hand_predict.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <cmath>

namespace {

constexpr int64_t kMs = 1000 * 1000;
constexpr int64_t kT0 = 1000000 * kMs;
constexpr int64_t kAge = 36 * kMs; // picture to result, as measured live

struct Points
{
	float p[PSVR2_HT_PREDICT_POINTS][3];
};

Points
at(float x, float spread = 10)
{
	Points h;
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		h.p[i][0] = x + spread * i, h.p[i][1] = 1000, h.p[i][2] = -400;
	}
	return h;
}

//! Results of @p f(seconds) from @p cameras(seconds) every @p gap, asked for every ms until @p end_s; @p each(seconds, shown).
template <class F, class E, class C>
psvr2_ht_predict
play(F f, int64_t gap, float end_s, E each, C cameras)
{
	psvr2_ht_predict p = {};
	int64_t next = kT0;
	for (int64_t now = kT0; now < kT0 + (int64_t)(end_s * 1e9f); now += kMs) {
		if (now >= next + kAge) {
			const Points h = f((float)(next - kT0) / 1e9f);
			psvr2_ht_predict_push(&p, h.p, cameras((float)(next - kT0) / 1e9f), next, now);
			next += gap;
		}
		Points out;
		if (psvr2_ht_predict_get(&p, now, out.p)) {
			each((float)(now - kT0) / 1e9f, out);
		}
	}
	return p;
}

template <class F, class E>
psvr2_ht_predict
play(F f, int64_t gap, float end_s, E each)
{
	return play(f, gap, end_s, each, [](float) { return 3u; });
}

} // namespace

TEST_CASE("Hand prediction: no result yet")
{
	const psvr2_ht_predict p = {};
	Points out;
	CHECK_FALSE(psvr2_ht_predict_get(&p, kT0, out.p));
}

TEST_CASE("Hand prediction: a moving hand is shown near where it is now, at 60 and at 30 results a second")
{
	for (const int64_t gap : {17 * kMs, 33 * kMs}) {
		const float v = 800; // mm/s: a result is 29 mm behind when it comes
		float worst = 0;
		play([&](float t) { return at(v * t); }, gap, 1, [&](float t, const Points &h) {
			worst = t > 0.5f ? std::max(worst, std::abs(h.p[0][0] - v * t)) : worst;
		});
		CHECK(worst < v * (float)(kAge + gap) / 1e9f / 4); // the newest result is up to this old: a quarter of the way is left
	}
}

TEST_CASE("Hand prediction: a still hand with noise shakes less than its results and isn't carried anywhere")
{
	int k = 0;
	float lo = 1e9f, hi = -1e9f;
	play([&](float) { return at((k++ % 2) != 0 ? 0.5f : -0.5f); }, 17 * kMs, 1, [&](float t, const Points &h) {
		if (t > 0.5f) {
			lo = std::min(lo, h.p[0][0]), hi = std::max(hi, h.p[0][0]);
		}
	});
	CHECK(hi - lo < 0.7f);
	CHECK(std::abs(hi + lo) < 0.3f);
}

TEST_CASE("Hand prediction: a hand that turns back doesn't jump")
{
	float last = NAN, step = 0;
	play([](float t) { return at(150 * std::sin(6 * t)); }, 17 * kMs, 2, [&](float, const Points &h) { // 0.9 m/s at most
		step = std::isnan(last) ? 0 : std::max(step, std::abs(h.p[0][0] - last));
		last = h.p[0][0];
	});
	CHECK(step < 3); // in 1 ms
}

TEST_CASE("Hand prediction: another camera's distance isn't a movement")
{
	/*
	 * 2026-12-25, a headset run: hands jumped when a second camera had them or no longer did. Each camera makes the same hand out a
	 * few cm nearer or further: taken for a movement of 2 m/s, that threw the hand past its new place.
	 */
	const float v = GENERATE(0.0f, 400.0f); // mm/s
	const float jump = GENERATE(40.0f, -40.0f);
	CAPTURE(v, jump);
	float last = NAN, step = 0, past = 0, end = 0;
	play([&](float t) { return at(v * t + (t > 0.5f ? jump : 0)); }, 17 * kMs, 1.2f,
	     [&](float t, const Points &h) {
		     const float off = (h.p[0][0] - v * t) * (jump > 0 ? 1 : -1); // from where the first camera has it, towards the second's
		     if (t > 0.4f) {
			     step = std::isnan(last) ? 0 : std::max(step, std::abs(off - last));
			     past = std::max(past, off - std::abs(jump));
			     last = off;
		     }
		     end = off;
	     },
	     [](float t) { return t > 0.5f ? 1u : 3u; });
	INFO("at most " << step << " mm in 1 ms, " << past << " mm past it, " << end << " mm at the end");
	CHECK(step < 0.6f);
	CHECK(past < 6.0f); // a moving hand is shown up to 4 mm ahead anyway
	CHECK(std::abs(end - std::abs(jump)) < 6.0f);
}

TEST_CASE("Hand prediction: cameras that change with every result don't keep a stopping hand going, or a starting one behind")
{
	const float v = 1000; // mm/s
	const auto where = [&](float t) { return v * std::clamp(t - 0.3f, 0.0f, 0.4f); };
	float over[2] = {0, 0}, behind[2] = {0, 0};
	for (int k = 0; k < 2; k++) {
		const auto odd = [](float t) { return (int)std::lround(t / 0.017f) % 2 != 0; };
		play([&](float t) { return at(where(t) + (k == 1 && odd(t) ? 20.0f : 0.0f)); }, 17 * kMs, 1.2f,
		     [&](float t, const Points &h) {
			     over[k] = std::max(over[k], h.p[0][0] - 0.4f * v);
			     behind[k] = t > 0.5f && t < 0.7f ? std::max(behind[k], where(t) - h.p[0][0]) : behind[k];
		     },
		     [&](float t) { return k == 1 && odd(t) ? 1u : 3u; });
	}
	INFO("past the end by " << over[0] << " mm, with changing cameras " << over[1] << "; behind by " << behind[0] << " and " << behind[1]);
	CHECK(over[1] < over[0] + 20.0f + 10.0f); // the other cameras' place is 20 mm further
	CHECK(behind[1] < behind[0] + 10.0f);
}

TEST_CASE("Hand prediction: a hand that is held, and one that no longer is, comes over without a jump and doesn't run on")
{
	const float back = GENERATE(-60.0f, -250.0f); // mm, the last sure place from where it is
	const bool other_shape = GENERATE(false, true);
	CAPTURE(back, other_shape);
	Points last = {};
	float step = 0, held_off = 0, end_off = 0;
	bool any = false;
	const float v = 600;
	const auto is_held = [](float t) { return t > 0.5f && t < 1.0f; };
	const float stop = v * 0.5f + back;
	play([&](float t) { return is_held(t) ? at(stop, other_shape ? 12.0f : 10.0f) : at(v * std::min(t, 0.5f)); }, 17 * kMs, 1.8f,
	     [&](float t, const Points &h) {
		     for (int i = 0; i < PSVR2_HT_PREDICT_POINTS && any; i++) {
			     step = std::max(step, std::abs(h.p[i][0] - last.p[i][0]));
		     }
		     last = h;
		     any = true;
		     if (t > 0.95f && t < 1.0f) {
			     held_off = std::max(held_off, std::abs(h.p[20][0] - at(stop, other_shape ? 12.0f : 10.0f).p[20][0]));
		     }
		     end_off = std::abs(h.p[0][0] - v * 0.5f);
	     },
	     [&](float t) { return is_held(t) ? 0u : 1u; });
	INFO("at most " << step << " mm in 1 ms; " << held_off << " mm from the held place, then " << end_off);
	CHECK(step < 0.7f + (std::abs(back) + 50.0f) / 100.0f);
	CHECK(held_off < 10.0f);
	CHECK(end_off < 5.0f);
}

TEST_CASE("Hand prediction: with nothing new the hand stops")
{
	const float v = 1000;
	const psvr2_ht_predict p = play([&](float t) { return at(v * t); }, 17 * kMs, 0.5f, [](float, const Points &) {});
	Points a, b;
	REQUIRE(psvr2_ht_predict_get(&p, p.ns + 300 * kMs, a.p));
	REQUIRE(psvr2_ht_predict_get(&p, p.ns + 900 * kMs, b.p));
	CHECK(std::abs(a.p[0][0] - b.p[0][0]) < 0.01f);
	CHECK(a.p[0][0] - p.place[0][0] < v * PSVR2_HT_PREDICT_MAX_S);
}

TEST_CASE("Hand prediction: found again after a gap or elsewhere, it starts there")
{
	for (const bool far : {false, true}) {
		psvr2_ht_predict p = play([](float t) { return at(500 * t); }, 17 * kMs, 0.5f, [](float, const Points &) {});
		const float x = p.place[0][0] + (far ? 200 : 60);
		const int64_t ts = p.ns + (far ? 17 : 200) * kMs;
		const Points h = at(x);
		psvr2_ht_predict_push(&p, h.p, 3, ts, ts + kAge);
		Points out;
		REQUIRE(psvr2_ht_predict_get(&p, ts + kAge, out.p));
		CHECK(out.p[0][0] == x);
	}
}

TEST_CASE("Hand prediction: the same or an older result changes nothing")
{
	psvr2_ht_predict p = play([](float t) { return at(500 * t); }, 17 * kMs, 0.5f, [](float, const Points &) {});
	const psvr2_ht_predict was = p;
	const Points h = at(0);
	psvr2_ht_predict_push(&p, h.p, 3, p.ns, p.ns + 50 * kMs);
	psvr2_ht_predict_push(&p, h.p, 3, p.ns - 5 * kMs, p.ns + 50 * kMs);
	CHECK(memcmp(&p, &was, sizeof(p)) == 0);
}

TEST_CASE("Hand prediction: goes with the room when that is corrected")
{
	psvr2_ht_predict p = play([](float t) { return at(500 * t); }, 17 * kMs, 0.5f, [](float, const Points &) {});
	const int64_t now = p.ns + kAge;
	Points before, after;
	REQUIRE(psvr2_ht_predict_get(&p, now, before.p));
	const float s = std::sqrt(0.5f);
	const xrt_pose move = {{0, s, 0, s}, {0.1f, 0, 0}}; // a quarter turn about y: x to -z, z to x
	psvr2_ht_predict_move(&p, &move);
	REQUIRE(psvr2_ht_predict_get(&p, now, after.p));
	for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
		CHECK(std::abs(after.p[i][0] - (before.p[i][2] + 100)) < 0.05f);
		CHECK(std::abs(after.p[i][1] - before.p[i][1]) < 0.05f);
		CHECK(std::abs(after.p[i][2] + before.p[i][0]) < 0.05f);
	}
}

TEST_CASE("Hand prediction: a room correction while other cameras' place or a held one comes in")
{
	const unsigned to = GENERATE(1u, 0u);
	CAPTURE(to);
	const float s = std::sqrt(0.5f);
	const xrt_pose move = {{0, s, 0, s}, {0.1f, 0, 0}};
	psvr2_ht_predict p = play([](float t) { return at(500 * t); }, 17 * kMs, 0.5f, [](float, const Points &) {});
	int64_t ts = p.ns + 17 * kMs;
	Points h = at(p.place[0][0] + 50, 11);
	psvr2_ht_predict_push(&p, h.p, to, ts, ts + kAge);
	psvr2_ht_predict q = p;
	psvr2_ht_predict_move(&q, &move);
	// Goes on in the corrected room as it would have in the old one, also back with the cameras of before.
	for (int k = 0; k < 6; k++) {
		Points a, b;
		REQUIRE(psvr2_ht_predict_get(&p, ts + kAge + 5 * kMs, a.p));
		REQUIRE(psvr2_ht_predict_get(&q, ts + kAge + 5 * kMs, b.p));
		for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
			CHECK(std::abs(b.p[i][0] - (a.p[i][2] + 100)) < 0.1f);
			CHECK(std::abs(b.p[i][2] + a.p[i][0]) < 0.1f);
		}
		ts += 17 * kMs;
		h = at(h.p[0][0] + 8, 10);
		Points turned;
		for (int i = 0; i < PSVR2_HT_PREDICT_POINTS; i++) {
			turned.p[i][0] = h.p[i][2] + 100, turned.p[i][1] = h.p[i][1], turned.p[i][2] = -h.p[i][0];
		}
		const unsigned from = k % 2 == 0 ? 3u : to;
		psvr2_ht_predict_push(&p, h.p, from, ts, ts + kAge);
		psvr2_ht_predict_push(&q, turned.p, from, ts, ts + kAge);
	}
}
