// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the optional eye tracking calibration (psvr2_eye_calib.h, ec_fit.hpp).
 */
#include "ec_fit.hpp"

#include "catch_amalgamated.hpp"

#include <cstdio>
#include <random>

using namespace ec;

namespace {

const Angles kDots[] = {{0, 0}, {18, 0}, {-18, 0}, {0, 10}, {0, -20}, {14, 8}, {-14, 8}, {14, -16}, {-14, -16}};
const Angles kChecks[] = {{9, 5}, {-9, 5}, {9, -10}, {-9, -10}};

//! Gaze that falls short as measured on 2026-11-19, with noise.
Look
shortGaze(Angles dot, std::mt19937 &rng)
{
	std::normal_distribution<float> n(0, 0.4f);
	return {dot, {0.90f * dot.yaw + 0.2f + n(rng), 0.86f * dot.pitch + 0.6f + n(rng)}};
}

bool
read(const char *text, psvr2_eye_calib &c)
{
	FILE *f = std::tmpfile();
	std::fputs(text, f);
	std::rewind(f);
	const bool ok = psvr2_eye_calib_read(f, &c);
	std::fclose(f);
	return ok;
}

} // namespace

TEST_CASE("eye calibration: none leaves the gaze as it is")
{
	const psvr2_eye_calib c = psvr2_eye_calib_none();
	REQUIRE(psvr2_eye_calib_ok(&c));
	for (float x : {-0.6f, 0.0f, 0.4f}) {
		for (float y : {-0.5f, 0.0f, 0.3f}) {
			const xrt_vec3 d = {x, y, -std::sqrt(1 - x * x - y * y)};
			const xrt_vec3 o = psvr2_eye_calib_dir(&c, d);
			CHECK(std::hypot(o.x - d.x, o.y - d.y, o.z - d.z) < 1e-5);
		}
	}
}

TEST_CASE("eye calibration: brings a gaze that falls short onto dots it wasn't made from")
{
	std::mt19937 rng(1);
	for (int run = 0; run < 50; run++) {
		std::vector<Look> made, checked;
		for (Angles d : kDots) {
			made.push_back(shortGaze(d, rng));
		}
		for (Angles d : kChecks) {
			checked.push_back(shortGaze(d, rng));
		}
		psvr2_eye_calib c;
		REQUIRE(fit(made, c));
		CHECK(meanError(c, checked) < 1.2f);
		CHECK(meanError(c, checked) < meanError(psvr2_eye_calib_none(), checked));
	}
}

TEST_CASE("eye calibration: a fit nobody's eyes need isn't one")
{
	std::vector<Look> mirrored, line;
	for (Angles d : kDots) {
		mirrored.push_back({d, {-d.yaw, d.pitch}});
		line.push_back({d, {d.yaw, 0}});
	}
	psvr2_eye_calib c;
	CHECK_FALSE(fit(mirrored, c));
	CHECK_FALSE(fit(line, c));
	mirrored.resize(5);
	CHECK_FALSE(fit(mirrored, c));
}

TEST_CASE("eye calibration: kept only when it is better")
{
	CHECK(better(1.8f, 1.8f, 0.7f));
	CHECK_FALSE(better(0.8f, 0.8f, 0.75f));
	CHECK_FALSE(better(1.8f, 0.6f, 0.7f)); // the one there was is better
	CHECK_FALSE(better(1.8f, 1.8f, NAN));
}

TEST_CASE("eye calibration: blinks and glances elsewhere are asked again")
{
	std::vector<Angles> steady(100, Angles{9, 4}), away(100, Angles{-20, 4}), moving;
	for (int i = 0; i < 100; i++) {
		moving.push_back({i * 0.2f, 0});
	}
	Angles a;
	CHECK(looked({10, 5}, steady, 110, a));
	CHECK(a.yaw == 9.0f);
	CHECK_FALSE(looked({10, 5}, steady, 200, a));
	CHECK_FALSE(looked({10, 5}, away, 100, a));
	CHECK_FALSE(looked({10, 0}, moving, 100, a));
	CHECK_FALSE(looked({10, 5}, {}, 100, a));
}

TEST_CASE("eye calibration: the file")
{
	const psvr2_eye_calib c = {{0.5f, 1.11f, -0.02f}, {-0.7f, 0.01f, 1.16f}};
	char text[256] = {};
	FILE *f = std::tmpfile();
	REQUIRE(psvr2_eye_calib_write(f, &c));
	std::rewind(f);
	(void)!std::fread(text, 1, sizeof(text) - 1, f);
	std::fclose(f);
	psvr2_eye_calib r;
	REQUIRE(read(text, r));
	CHECK(std::fabs(r.yaw[1] - 1.11f) < 1e-5f);
	CHECK(std::fabs(r.pitch[0] + 0.7f) < 1e-5f);

	for (const char *bad : {"", "hello", "psvr2-eye-calibration 2\nyaw 0 1000000 0\npitch 0 0 1000000\n",
	                        "psvr2-eye-calibration 1\nyaw 0 1000000 0\npitch 0 0\n",
	                        "psvr2-eye-calibration 1\nyaw 0 9000000 0\npitch 0 0 1000000\n"}) {
		CHECK_FALSE(read(bad, r));
		CHECK(r.yaw[1] == 1.0f);
		CHECK(r.pitch[2] == 1.0f);
	}
}
