// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The floor measured from pictures (ovrn_floor.hpp): a drawn room with a table, seen by someone standing and by
 *         someone sitting, and a floor with nothing on it to recognise.
 */

#include "ovrn_floor.hpp"

#include "catch_amalgamated.hpp"

#include <random>

namespace {

constexpr int kSide = 320;
constexpr int kTex = 512;

std::vector<float>
texture(std::mt19937 &rng, double contrast)
{
	std::uniform_real_distribution<float> u(-1, 1);
	std::vector<float> t(kTex * kTex, 0.0f);
	for (int g : {32, 64, 128, 256}) {
		std::vector<float> c((size_t)g * g);
		for (float &x : c) {
			x = u(rng);
		}
		for (int y = 0; y < kTex; y++) {
			for (int x = 0; x < kTex; x++) {
				const float fx = (float)x * g / kTex, fy = (float)y * g / kTex;
				const int i = (int)fx, j = (int)fy, i1 = (i + 1) % g, j1 = (j + 1) % g;
				const float a = fx - i, b = fy - j;
				t[(size_t)y * kTex + x] += (float)contrast * 0.5f *
				                           ((1 - b) * ((1 - a) * c[j * g + i] + a * c[j * g + i1]) +
				                            b * ((1 - a) * c[j1 * g + i] + a * c[j1 * g + i1]));
			}
		}
	}
	return t;
}

//! A head looking around over a floor at @p floor, a table 0.7 m above it to the front left.
bool
measure(double floor, double eye, double contrast, ovrn::FloorMeasure::Answer &out)
{
	std::mt19937 rng(7);
	std::normal_distribution<double> noise(0, 1);
	const std::vector<float> ground = texture(rng, contrast), table = texture(rng, 45);
	ovrn::FloorMeasure m;
	std::vector<uint8_t> img(kSide * kSide);
	for (int k = 0; k < 260; k++) {
		const double t = k * 0.15, yaw = 0.8 * std::sin(t * 0.37), pitch = -0.75 + 0.25 * std::sin(t * 0.5);
		const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
		ovrn::FloorMeasure::Picture p;
		// Yaw, pitch, then OpenCV's axes (x right, y down, z ahead).
		const double R[9] = {cy, -sy * sp, -sy * cp, 0, -cp, sp, -sy, -cy * sp, -cy * cp};
		std::copy(R, R + 9, p.R);
		p.p[0] = 0.35 * std::sin(t * 0.7);
		p.p[1] = floor + eye + 0.04 * std::sin(t * 1.1);
		p.p[2] = 0.3 * std::cos(t * 0.43);
		p.data = img.data();
		p.width = p.height = p.stride = kSide;
		p.fx = p.fy = 170;
		p.cx = p.cy = kSide / 2;
		for (int v = 0; v < kSide; v++) {
			for (int u = 0; u < kSide; u++) {
				const double a = (u - p.cx) / p.fx, b = (v - p.cy) / p.fy;
				const double d[3] = {R[0] * a + R[1] * b + R[2], R[3] * a + R[4] * b + R[5], R[6] * a + R[7] * b + R[8]};
				double value = 90;
				if (d[1] < -0.02) {
					auto at = [&](double y, double &x, double &z) {
						const double s = (y - p.p[1]) / d[1];
						x = p.p[0] + s * d[0];
						z = p.p[2] + s * d[2];
					};
					double x, z;
					at(floor + 0.7, x, z);
					const std::vector<float> *tex = &table;
					if (!(x > -1.8 && x < -0.6 && z > -1.6 && z < -0.9)) {
						at(floor, x, z);
						tex = &ground;
					}
					const int i = (int)std::floor(x * 100) & (kTex - 1), j = (int)std::floor(z * 100) & (kTex - 1);
					value = 110 + (*tex)[(size_t)j * kTex + i];
				}
				img[(size_t)v * kSide + u] = (uint8_t)std::clamp(value + 2 * noise(rng), 0.0, 255.0);
			}
		}
		for (double &x : p.p) {
			x += 0.003 * noise(rng);
		}
		m.add(p);
	}
	return m.answer(out);
}

} // namespace

TEST_CASE("ovrn_floor: the floor under someone standing and someone sitting, not the table")
{
	const double floor = GENERATE(-0.42, 0.0, 0.35);
	const double eye = GENERATE(1.15, 1.75);
	CAPTURE(floor, eye);
	ovrn::FloorMeasure::Answer a;
	REQUIRE(measure(floor, eye, 30, a));
	CHECK(a.y == Catch::Approx(floor).margin(0.04));
	CHECK(a.tilt_deg <= 1.5);
}

TEST_CASE("ovrn_floor: a blank floor gives no answer")
{
	ovrn::FloorMeasure::Answer a;
	CHECK_FALSE(measure(0.0, 1.6, 0, a));
}
