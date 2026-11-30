// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the two optional hand smoothings: MediaPipe's marks (hg_mark_filter.hpp) and the hand's distance
 *         (psvr2_hand_depth.h). Made-up marks, not tracking data.
 */
#include "hg_mark_filter.hpp"
#include "psvr2_hand_depth.h"

#include "catch_amalgamated.hpp"

#include <random>

using namespace xrt::tracking::hand::mercury;

namespace {

constexpr int64_t kFrame = 1000000000LL / 60;

Mark
unit(float x, float y, float z)
{
	const float n = std::sqrt(x * x + y * y + z * z);
	return {x / n, y / n, z / n};
}

//! A hand about 0.3 rad wide, its middle at (cx, cy); @p bend moves the last four marks.
Marks
hand(float cx, float cy, float bend = 0, float noise = 0, std::mt19937 *rng = nullptr)
{
	std::normal_distribution<float> n(0, 1);
	Marks m;
	for (int i = 0; i < 21; i++) {
		const float x = 0.15f * std::cos(i * 0.3f), y = 0.15f * std::sin(i * 0.3f) - (i >= 17 ? bend : 0);
		m[i] = unit(cx + x + (rng ? noise * n(*rng) : 0), cy + y + (rng ? noise * n(*rng) : 0), -1);
	}
	return m;
}

Mark
middle(const Marks &m)
{
	Mark c{};
	for (const Mark &p : m) {
		for (int k = 0; k < 3; k++) {
			c[k] += p[k] / 21;
		}
	}
	return c;
}

float
dist(const Mark &a, const Mark &b)
{
	return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

} // namespace

TEST_CASE("Mark filter: a still hand's noise goes down")
{
	std::mt19937 rng(1);
	MarkFilter f;
	const Marks truth = hand(0, 0);
	float raw = 0, smooth = 0;
	for (int i = 0; i < 600; i++) {
		Marks m = hand(0, 0, 0, 0.004f, &rng);
		const Marks before = m;
		f.filter(kFrame * (i + 1), m);
		if (i > 30) {
			for (int k = 0; k < 21; k++) {
				raw += dist(before[k], truth[k]);
				smooth += dist(m[k], truth[k]);
			}
		}
	}
	CHECK(smooth < 0.75f * raw);
}

TEST_CASE("Mark filter: the hand as a whole isn't delayed, not even in a fast turn of the head")
{
	MarkFilter f;
	float worst = 0;
	for (int i = 0; i < 60; i++) {
		const float c = -0.5f + 4.0f * i / 60; // 4 rad/s
		Marks m = hand(c, 0.1f);
		const Mark want = middle(m);
		f.filter(kFrame * (i + 1), m);
		worst = std::max(worst, dist(middle(m), want));
	}
	CHECK(worst < 0.002f);
}

TEST_CASE("Mark filter: a closing finger follows within two frames")
{
	MarkFilter f;
	for (int i = 0; i < 30; i++) {
		Marks m = hand(0, 0);
		f.filter(kFrame * (i + 1), m);
	}
	// 0.15 rad in 5 frames, as a quick pinch.
	Marks m, truth;
	for (int i = 1; i <= 5; i++) {
		m = truth = hand(0, 0, 0.03f * i);
		f.filter(kFrame * (30 + i), m);
	}
	const float behind = dist(m[20], truth[20]);
	CHECK(behind < 0.06f); // two frames of 0.03
	CHECK(behind > 0.0f);
}

TEST_CASE("Mark filter: a finger shaking back and forth doesn't open the filter")
{
	// As a speed without direction 0.02 rad back and forth every frame was 1.2 rad/s and more: let through at 0.5 or more.
	MarkFilter f;
	const Marks still = hand(0, 0);
	float raw = 0, smooth = 0;
	for (int i = 0; i < 90; i++) {
		Marks m = hand(0, 0, i % 2 ? 0.02f : -0.02f);
		const Marks before = m;
		f.filter(kFrame * (i + 1), m);
		if (i >= 30) {
			raw += dist(before[20], still[20]);
			smooth += dist(m[20], still[20]);
		}
	}
	CHECK(smooth < 0.4f * raw);
}

TEST_CASE("Mark filter: a hand found again doesn't start from its old shape")
{
	MarkFilter f;
	for (int i = 0; i < 30; i++) {
		Marks m = hand(0, 0);
		f.filter(kFrame * (i + 1), m);
	}
	Marks m = hand(0, 0, 0.15f);
	const Marks truth = m;
	f.filter(kFrame * 30 + 200 * 1000000LL, m);
	CHECK(dist(m[20], truth[20]) < 1e-5f);

	f.filter(kFrame * 31 + 200 * 1000000LL, m);
	f.reset();
	m = hand(0, 0);
	const Marks fresh = m;
	f.filter(kFrame * 32 + 200 * 1000000LL, m);
	CHECK(dist(m[20], fresh[20]) < 1e-5f);
}

TEST_CASE("Mark filter: one hand's filter doesn't touch another's")
{
	MarkFilter a, b;
	for (int i = 0; i < 30; i++) {
		Marks m = hand(0, 0);
		a.filter(kFrame * (i + 1), m);
	}
	Marks m = hand(1, 1, 0.1f);
	const Marks truth = m;
	b.filter(kFrame * 31, m);
	CHECK(dist(m[20], truth[20]) < 1e-5f);
}

TEST_CASE("Mark filter: directions stay unit length")
{
	std::mt19937 rng(3);
	MarkFilter f;
	for (int i = 0; i < 100; i++) {
		Marks m = hand(0.3f, -0.2f, 0, 0.02f, &rng);
		f.filter(kFrame * (i + 1), m);
		for (const Mark &p : m) {
			CHECK(std::abs(dist(p, {0, 0, 0}) - 1.0f) < 1e-4f);
		}
	}
}

TEST_CASE("Depth smoothing: sideways is as without it, depth is slower")
{
	const xrt_vec3 head = {0, 0, 0}, pos = {0, 0, -0.4f};
	const xrt_vec3 side = psvr2_ht_step_split(pos, {0.1f, 0.05f, -0.4f}, head, 0.5f, 0.2f);
	CHECK(std::abs(side.x - 0.05f) < 1e-5f);
	CHECK(std::abs(side.y - 0.025f) < 1e-5f);
	const xrt_vec3 deep = psvr2_ht_step_split(pos, {0, 0, -0.5f}, head, 0.5f, 0.2f);
	CHECK(std::abs(deep.z + 0.42f) < 1e-5f);
}

TEST_CASE("Depth smoothing: along the line of sight, wherever the hand is")
{
	const xrt_vec3 head = {1, 1.6f, 2}, pos = {1.3f, 1.2f, 1.6f};
	const float l = std::sqrt(0.09f + 0.16f + 0.16f);
	const xrt_vec3 d = {0.3f / l, -0.4f / l, -0.4f / l};
	const xrt_vec3 r = psvr2_ht_step_split(pos, {pos.x + 0.1f * d.x, pos.y + 0.1f * d.y, pos.z + 0.1f * d.z}, head, 0.5f, 0.2f);
	CHECK(std::abs((r.x - pos.x) - 0.02f * d.x) < 1e-5f);
	CHECK(std::abs((r.y - pos.y) - 0.02f * d.y) < 1e-5f);
	CHECK(std::abs((r.z - pos.z) - 0.02f * d.z) < 1e-5f);
}

TEST_CASE("Depth smoothing: a hand at the head's own place is filtered as before")
{
	const xrt_vec3 r = psvr2_ht_step_split({1, 1, 1}, {1.1f, 1, 1}, {1, 1, 1}, 0.5f, 0.2f);
	CHECK(std::abs(r.x - 1.05f) < 1e-5f);
	CHECK(std::isfinite(r.y));
}
