// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The headset's straightened pictures and measuring which way the top ones look (psvr2_top_turn.h).
 */
#include "catch_amalgamated.hpp"

#include "psvr2/psvr2_small_pair.h"
#include "psvr2/psvr2_top_turn.h"

#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace {

constexpr int N = PSVR2_SMALL_SIDE;
constexpr float kPos[4][3] = {{0, 0, 0}, {0.079f, 0, 0}, {-0.028f, -0.066f, 0.013f}, {0.105f, -0.068f, 0.013f}};

float
noise(int x, int y, int seed)
{
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)seed * 2246822519u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return (float)((h ^ (h >> 16)) & 255);
}

//! A room of 3 x 3 x 3 m around the head, its walls covered in blotches.
float
room(const float from[3], const float d[3], int seed)
{
	float t = 1e9f;
	int wall = 0;
	for (int i = 0; i < 3; i++) {
		const float k = ((d[i] > 0 ? 1.5f : -1.5f) - from[i]) / d[i];
		if (std::fabs(d[i]) > 1e-6f && k < t) {
			t = k;
			wall = i * 2 + (d[i] > 0);
		}
	}
	const float a = (from[(wall / 2 + 1) % 3] + t * d[(wall / 2 + 1) % 3]) * 14 + 100;
	const float b = (from[(wall / 2 + 2) % 3] + t * d[(wall / 2 + 2) % 3]) * 14 + 100;
	const int x = (int)a, y = (int)b;
	const float fx = a - x, fy = b - y;
	const int s = seed * 16 + wall;
	return (noise(x, y, s) * (1 - fx) + noise(x + 1, y, s) * fx) * (1 - fy) +
	       (noise(x, y + 1, s) * (1 - fx) + noise(x + 1, y + 1, s) * fx) * fy;
}

void
draw(std::vector<uint8_t> &pair, int half, const float pos[3], const float turn[9], int seed)
{
	for (int y = 0; y < N; y++) {
		for (int x = 0; x < N; x++) {
			const float c[3] = {(x - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, (y - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, 1};
			float d[3];
			for (int i = 0; i < 3; i++) {
				d[i] = turn[i * 3] * c[0] + turn[i * 3 + 1] * c[1] + turn[i * 3 + 2] * c[2];
			}
			pair[(size_t)y * 2 * N + half * N + x] = (uint8_t)room(pos, d, seed);
		}
	}
}

//! The guess turned by some degrees about the picture's up and right axes.
void
turned(const float guess[9], float yaw, float pitch, float out[9])
{
	const float a = yaw * 0.0174533f, b = pitch * 0.0174533f;
	const float t[9] = {std::cos(a), std::sin(a) * std::sin(b),  std::sin(a) * std::cos(b), 0,
	                    std::cos(b), -std::sin(b),               -std::sin(a),              std::cos(a) * std::sin(b),
	                    std::cos(a) * std::cos(b)};
	for (int i = 0; i < 9; i++) {
		out[i] = 0;
		for (int k = 0; k < 3; k++) {
			out[i] += guess[i / 3 * 3 + k] * t[k * 3 + i % 3];
		}
	}
}

float
apart(const float a[9], const float b[9])
{
	float tr = 0;
	for (int i = 0; i < 9; i++) {
		tr += a[i] * b[i];
	}
	return std::acos(std::fmin(1.0f, (tr - 1) / 2)) * 57.29578f;
}

constexpr float kStraight[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

} // namespace

TEST_CASE("a straightened picture is a plain pinhole one, 85 degrees wide")
{
	float u, v;
	const float ahead[3] = {0, 0, 2}, edge[3] = {std::tan(42.4f * 0.0174533f), 0, 1}, behind[3] = {0, 0, -1};
	REQUIRE(psvr2_small_project(ahead, &u, &v));
	CHECK(u == Catch::Approx(319.5f));
	CHECK(v == Catch::Approx(319.5f));
	REQUIRE(psvr2_small_project(edge, &u, &v));
	CHECK(u == Catch::Approx(638.4f).margin(1.0f));
	CHECK_FALSE(psvr2_small_project(behind, &u, &v));
}

TEST_CASE("which way a top picture looks is measured from the pictures")
{
	const int side = GENERATE(0, 1);
	float really[9];
	turned(psvr2_top_turn_guess[side], side ? -3.0f : 3.5f, 2.0f, really);
	auto t = std::make_unique<psvr2_top_turn>();
	std::memcpy(t->guess, psvr2_top_turn_guess[side], sizeof(t->guess));
	std::vector<uint8_t> bottom((size_t)N * 2 * N), top((size_t)N * 2 * N);
	for (int k = 0; k < 6 && !t->done; k++) {
		draw(bottom, 0, kPos[0], kStraight, k);
		draw(bottom, 1, kPos[1], kStraight, k);
		draw(top, 0, kPos[2 + side], really, k);
		psvr2_top_turn_add(t.get(), side, bottom.data(), top.data(), kPos, nullptr);
	}
	CAPTURE(side, t->moments, t->tried, t->deep, t->n, t->inliers, t->halves_deg);
	REQUIRE(t->done);
	CHECK(apart(t->turn, really) < 0.5f);
}

TEST_CASE("top pictures of something else are never taken for measured")
{
	auto t = std::make_unique<psvr2_top_turn>();
	std::memcpy(t->guess, psvr2_top_turn_guess[0], sizeof(t->guess));
	std::vector<uint8_t> bottom((size_t)N * 2 * N), top((size_t)N * 2 * N);
	float far_off[9];
	turned(psvr2_top_turn_guess[0], 14.0f, 0.0f, far_off); // more than the search reaches
	for (int k = 0; k < 6; k++) {
		draw(bottom, 0, kPos[0], kStraight, k);
		draw(bottom, 1, kPos[1], kStraight, k);
		draw(top, 0, kPos[2], k & 1 ? far_off : psvr2_top_turn_guess[0], k & 1 ? k : k + 50);
		CHECK_FALSE(psvr2_top_turn_add(t.get(), 0, bottom.data(), top.data(), kPos, nullptr));
	}
}

TEST_CASE("the top turn is right with the bottom right picture turned, once that is known")
{
	// As on a real headset: about 0.7 degrees off, 5 pixels.
	float look[2][9], really[9];
	std::memcpy(look[0], kStraight, sizeof(kStraight));
	turned(kStraight, 0.5f, -0.6f, look[1]);
	turned(psvr2_top_turn_guess[0], 3.0f, 1.0f, really);
	auto t = std::make_unique<psvr2_top_turn>();
	std::memcpy(t->guess, psvr2_top_turn_guess[0], sizeof(t->guess));
	std::vector<uint8_t> bottom((size_t)N * 2 * N), top((size_t)N * 2 * N);
	for (int k = 0; k < 6 && !t->done; k++) {
		draw(bottom, 0, kPos[0], look[0], k);
		draw(bottom, 1, kPos[1], look[1], k);
		draw(top, 0, kPos[2], really, k);
		psvr2_top_turn_add(t.get(), 0, bottom.data(), top.data(), kPos, look);
	}
	REQUIRE(t->done);
	CHECK(apart(t->turn, really) < 0.3f);
}

namespace {

constexpr int kFull = 1016;

//! A full-size picture's lens: here a plain wide one, turned from straight like a real camera.
struct Lens
{
	float turn[9]; // lens axes -> straight axes
};

bool
lens_where(const void *ctx, const float d[3], float *u, float *v)
{
	const float *m = static_cast<const Lens *>(ctx)->turn;
	float c[3];
	for (int i = 0; i < 3; i++) {
		c[i] = m[i] * d[0] + m[3 + i] * d[1] + m[6 + i] * d[2];
	}
	if (c[2] < 0.05f) {
		return false;
	}
	*u = 380.0f * c[0] / c[2] + 507.5f;
	*v = 380.0f * c[1] / c[2] + 507.5f;
	return *u >= 0 && *v >= 0 && *u < kFull - 1 && *v < kFull - 1;
}

std::vector<uint8_t>
draw_full(const Lens &lens, int seed)
{
	std::vector<uint8_t> out((size_t)kFull * kFull);
	for (int y = 0; y < kFull; y++) {
		for (int x = 0; x < kFull; x++) {
			const float c[3] = {(x - 507.5f) / 380.0f, (y - 507.5f) / 380.0f, 1};
			float d[3];
			for (int i = 0; i < 3; i++) {
				d[i] = lens.turn[i * 3] * c[0] + lens.turn[i * 3 + 1] * c[1] + lens.turn[i * 3 + 2] * c[2];
			}
			out[(size_t)y * kFull + x] = (uint8_t)room(kPos[1], d, seed);
		}
	}
	return out;
}

} // namespace

TEST_CASE("a bottom picture's small turn is measured against the full-size one")
{
	const float yaw = GENERATE(0.0f, 0.5f, -1.0f);
	Lens lens;
	turned(kStraight, -15.0f, 10.0f, lens.turn);
	float really[9];
	turned(kStraight, yaw, -yaw, really);
	std::vector<uint8_t> small((size_t)N * 2 * N);
	draw(small, 1, kPos[1], really, 3);
	const auto full = draw_full(lens, 3);
	auto t = std::make_unique<psvr2_top_turn>();
	REQUIRE(psvr2_bottom_turn_add(t.get(), small.data() + N, 2 * N, full.data(), kFull, kFull, lens_where, &lens));
	CAPTURE(yaw, t->n, t->inliers, t->halves_deg);
	CHECK(apart(t->turn, really) < 0.1f);
}

TEST_CASE("a bottom picture of nothing, or of something else, isn't taken for measured")
{
	Lens lens;
	turned(kStraight, -15.0f, 10.0f, lens.turn);
	std::vector<uint8_t> small((size_t)N * 2 * N, 90);
	auto t = std::make_unique<psvr2_top_turn>();
	const std::vector<uint8_t> blank((size_t)kFull * kFull, 90);
	CHECK_FALSE(psvr2_bottom_turn_add(t.get(), small.data(), 2 * N, blank.data(), kFull, kFull, lens_where, &lens));
	for (int k = 0; k < 4; k++) {
		draw(small, 0, kPos[0], kStraight, k + 20);
		CHECK_FALSE(psvr2_bottom_turn_add(t.get(), small.data(), 2 * N, draw_full(lens, k).data(), kFull, kFull, lens_where, &lens));
	}
}
