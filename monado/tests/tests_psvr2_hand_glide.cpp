// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for moving a hand evenly between results (psvr2_hand_glide.h). Made-up movements, not tracking data.
 */
#include "psvr2_hand_glide.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <vector>

namespace {

constexpr int64_t kMs = 1000 * 1000;
constexpr int64_t kT0 = 1000000 * kMs;
constexpr int64_t kAge = 40 * kMs; // exposure to result, as measured live

xrt_hand_joint_set
at(float x)
{
	xrt_hand_joint_set s = {};
	s.is_active = true;
	s.hand_pose.pose.orientation.w = 1;
	s.hand_pose.pose.position = {x, 1, -0.4f};
	for (auto &j : s.values.hand_joint_set_default) {
		j.relation.pose.orientation.w = 1;
	}
	return s;
}

struct Played
{
	std::vector<float> x;
	float worst_past_newest = 0; // how far ahead of anything measured
	int64_t delay = 0;
};

//! A hand with x = f(t), results every @p gaps ms (repeating), asked for every @p ask_ns.
template <class F>
Played
play(F f, std::vector<int> gaps, int64_t lead = 0, int64_t total = 1500 * kMs, int64_t ask_ns = 11 * kMs)
{
	psvr2_ht_glide g = {};
	Played p;
	int64_t next = kT0;
	size_t k = 0;
	float newest = f(0);
	for (int64_t now = kT0; now < kT0 + total; now += ask_ns) {
		while (next + kAge <= now) {
			const xrt_hand_joint_set s = at(f((double)(next - kT0) / 1e9));
			psvr2_ht_glide_push(&g, &s, next, now);
			newest = s.hand_pose.pose.position.x;
			next += gaps[k++ % gaps.size()] * kMs;
		}
		xrt_hand_joint_set out;
		if (psvr2_ht_glide_get(&g, now, lead, &out) && now > kT0 + 600 * kMs) {
			p.x.push_back(out.hand_pose.pose.position.x);
			p.worst_past_newest = std::max(p.worst_past_newest, out.hand_pose.pose.position.x - newest);
		}
	}
	p.delay = g.delay_ns;
	return p;
}

//! The mean deviation of each step from the even step, as a share of it.
float
unevenness(const std::vector<float> &x)
{
	const float even = (x.back() - x.front()) / (x.size() - 1);
	float sum = 0;
	for (size_t i = 1; i < x.size(); i++) {
		sum += std::abs(x[i] - x[i - 1] - even);
	}
	return sum / (x.size() - 1) / even;
}

} // namespace

TEST_CASE("Hand glide: a steady movement is shown steadily at 55 and at 30 results a second")
{
	const auto steady = [](double t) { return (float)(0.5 * t); };
	CHECK(unevenness(play(steady, {18}).x) < 0.1f);
	CHECK(unevenness(play(steady, {33}).x) < 0.1f);
	CHECK(unevenness(play(steady, {17, 17, 33, 17, 33}).x) < 0.2f); // every now and then a camera frame is skipped
}

TEST_CASE("Hand glide: the delay is the results' spacing, not more")
{
	const auto steady = [](double t) { return (float)(0.5 * t); };
	const int64_t fast = play(steady, {17}).delay, slow = play(steady, {33}).delay;
	CHECK(fast >= kAge + 15 * kMs);
	CHECK(fast <= kAge + 35 * kMs);
	CHECK(slow >= kAge + 30 * kMs);
	CHECK(slow <= kAge + 50 * kMs);
}

TEST_CASE("Hand glide: nothing beyond what was measured without a lead")
{
	const auto stop = [](double t) { return (float)(t < 0.8 ? t : 0.8); };
	CHECK(play(stop, {17, 33}).worst_past_newest < 1e-4f);
}

TEST_CASE("Hand glide: a lead carries on, for as long as the lead at most")
{
	const auto stop = [](double t) { return (float)(t < 0.8 ? t : 0.8); };
	const Played p = play(stop, {17}, 60 * kMs);
	CHECK(p.worst_past_newest > 0.001f);
	CHECK(p.worst_past_newest <= 0.061f); // 1 m/s for 60 ms
	CHECK(std::abs(p.x.back() - 0.8f) < 1e-3f); // and comes back
}

TEST_CASE("Hand glide: a stopped tracker leaves the hand at its last result")
{
	psvr2_ht_glide g = {};
	for (int i = 0; i < 10; i++) {
		const xrt_hand_joint_set s = at(0.01f * i);
		psvr2_ht_glide_push(&g, &s, kT0 + i * 17 * kMs, kT0 + i * 17 * kMs + kAge);
	}
	xrt_hand_joint_set out;
	REQUIRE(psvr2_ht_glide_get(&g, kT0 + 1000 * kMs, 0, &out));
	CHECK(std::abs(out.hand_pose.pose.position.x - 0.09f) < 1e-5f);
	REQUIRE(psvr2_ht_glide_get(&g, kT0 + 1000 * kMs, 20 * kMs, &out));
	CHECK(out.hand_pose.pose.position.x < 0.09f + 0.013f);
}

TEST_CASE("Hand glide: no gliding to a hand found again, or to another place")
{
	for (const bool lost : {true, false}) {
		psvr2_ht_glide g = {};
		for (int i = 0; i < 10; i++) {
			const xrt_hand_joint_set s = at(0.001f * i);
			psvr2_ht_glide_push(&g, &s, kT0 + i * 17 * kMs, kT0 + i * 17 * kMs + kAge);
		}
		const int64_t ts = kT0 + 9 * 17 * kMs + (lost ? 200 : 17) * kMs;
		const xrt_hand_joint_set s = at(lost ? 0.1f : 0.5f);
		psvr2_ht_glide_push(&g, &s, ts, ts + kAge);
		for (int64_t now = ts + kAge; now < ts + kAge + 60 * kMs; now += 5 * kMs) {
			xrt_hand_joint_set out;
			REQUIRE(psvr2_ht_glide_get(&g, now, 0, &out));
			CHECK(std::abs(out.hand_pose.pose.position.x - s.hand_pose.pose.position.x) < 1e-5f);
		}
	}
}

TEST_CASE("Hand glide: joints turn and move with the hand")
{
	psvr2_ht_glide g = {};
	xrt_hand_joint_set a = at(0), b = at(0);
	auto &jb = b.values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_TIP].relation.pose;
	jb.position = {0, 0.02f, 0};
	jb.orientation = {0, std::sin(0.2f), 0, std::cos(0.2f)};
	psvr2_ht_glide_push(&g, &a, kT0, kT0 + kAge);
	psvr2_ht_glide_push(&g, &b, kT0 + 20 * kMs, kT0 + 20 * kMs + kAge);
	g.delay_ns = kAge + 20 * kMs;
	xrt_hand_joint_set out;
	REQUIRE(psvr2_ht_glide_get(&g, kT0 + 10 * kMs + g.delay_ns, 0, &out));
	const auto &j = out.values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_TIP].relation.pose;
	CHECK(std::abs(j.position.y - 0.01f) < 1e-4f);
	CHECK(std::abs(j.orientation.y - std::sin(0.1f)) < 1e-3f);
	CHECK(out.is_active);
}

TEST_CASE("Hand glide: no result yet")
{
	const psvr2_ht_glide g = {};
	xrt_hand_joint_set out;
	CHECK_FALSE(psvr2_ht_glide_get(&g, kT0, 0, &out));
}

TEST_CASE("Hand glide: carried ahead when moving, left alone at rest")
{
	// Results every 16 ms, as UmeTrack's; the hand and a fingertip in it at speed @p v, by turns still.
	const auto shown = [](float v, bool ahead) {
		psvr2_ht_glide g = {};
		xrt_hand_joint_set out = {};
		int64_t now = 0;
		for (int i = 0; i < 40; i++) {
			const int64_t ts = kT0 + i * 16 * kMs;
			xrt_hand_joint_set s = at(v * i * 0.016f);
			auto &tip = s.values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_TIP].relation.pose;
			tip.position.y = v * i * 0.016f;
			tip.orientation = {std::sin(10 * v * i * 0.016f), 0, 0, std::cos(10 * v * i * 0.016f)}; // 20 v rad/s
			now = ts + kAge;
			psvr2_ht_glide_push(&g, &s, ts, now);
		}
		REQUIRE(psvr2_ht_glide_get(&g, now, 0, &out));
		if (ahead) {
			psvr2_ht_glide_ahead(&g, now, &out);
		}
		return out;
	};
	const float ms = PSVR2_HT_AHEAD_S;
	const auto tip = [](const xrt_hand_joint_set &s) { return s.values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_TIP].relation.pose; };
	const auto a = shown(0.4f, false), b = shown(0.4f, true);
	CHECK(std::abs(b.hand_pose.pose.position.x - a.hand_pose.pose.position.x - 0.4f * ms) < 1e-4f);
	CHECK(std::abs(tip(b).position.y - tip(a).position.y - 0.4f * ms) < 1e-4f);
	const float turned = 2 * (std::atan2(tip(b).orientation.x, tip(b).orientation.w) - std::atan2(tip(a).orientation.x, tip(a).orientation.w));
	CHECK(std::abs(turned - 8.0f * ms) < 1e-3f);
	const auto c = shown(0.04f, false), d = shown(0.04f, true); // slower than anything is carried at
	CHECK(c.hand_pose.pose.position.x == d.hand_pose.pose.position.x);
	CHECK(tip(c).position.y == tip(d).position.y);
	CHECK(tip(c).orientation.x == tip(d).orientation.x);

	// Nothing new for long: not carried away.
	psvr2_ht_glide g = {};
	for (int i = 0; i < 4; i++) {
		const xrt_hand_joint_set s = at(0.01f * i);
		psvr2_ht_glide_push(&g, &s, kT0 + i * 16 * kMs, kT0 + i * 16 * kMs + kAge);
	}
	xrt_hand_joint_set out, was;
	const int64_t late = kT0 + 48 * kMs + kAge + 101 * kMs;
	REQUIRE(psvr2_ht_glide_get(&g, late, 0, &out));
	was = out;
	psvr2_ht_glide_ahead(&g, late, &out);
	CHECK(out.hand_pose.pose.position.x == was.hand_pose.pose.position.x);
}
