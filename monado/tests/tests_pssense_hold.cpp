// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the Sense controllers' position while no camera sees them (pssense_hold.h).
 */
#include "pssense/pssense_hold.h"

#include "catch_amalgamated.hpp"

namespace {

constexpr int64_t ms = 1000000;

float
dist(xrt_vec3 a, xrt_vec3 b)
{
	return m_vec3_len(m_vec3_sub(a, b));
}

xrt_quat
turn(float deg, xrt_vec3 axis)
{
	xrt_quat q;
	math_quat_from_angle_vector(deg * (float)M_PI / 180.0f, &axis, &q);
	return q;
}

} // namespace

TEST_CASE("pssense_hold_handover")
{
	const xrt_vec3 p = {0.2f, 1.1f, -0.4f}, zero = {0, 0, 0};
	const xrt_quat q0 = turn(30, {1, 0, 0});
	const xrt_vec3 imu0 = {5, 5, 5};
	pssense_hold h{};

	SECTION("starts where the controller was shown, whatever the references")
	{
		pssense_hold_start(&h, true, false, 1000 * ms, p, {2, 0, 0});
		CHECK(dist(pssense_hold_position(&h, 1000 * ms, &q0, &imu0), p) < 1e-5f);
	}

	SECTION("follows the integrated motion at first, not later")
	{
		pssense_hold_start(&h, true, false, 1000 * ms, p, {1, 0, 0});
		pssense_hold_position(&h, 1000 * ms, &q0, &imu0);
		const xrt_vec3 soon = {5.02f, 5, 5}, later = {10, 5, 5};
		CHECK(pssense_hold_position(&h, 1020 * ms, &q0, &soon).x - p.x > 0.015f);
		CHECK(dist(pssense_hold_position(&h, 3000 * ms, &q0, &later), p) < 0.02f);
	}

	SECTION("the model's motion leads for longer, and still hands over")
	{
		for (float s = 0.05f; s < 2.0f; s += 0.05f) {
			CHECK(pssense_hold_imu_weight(s, 1.5f, true) > pssense_hold_imu_weight(s, 1.5f, false));
		}
		CHECK(pssense_hold_imu_weight(0.2f, 1.5f, true) > 0.8f);
		CHECK(pssense_hold_imu_weight(2.0f, 1.5f, true) < 0.05f);
	}

	SECTION("the integrated motion's share only falls, sooner for a still hand")
	{
		float last = 1.0f;
		for (float t = 0.0f; t < 3.0f; t += 0.01f) {
			const float w = pssense_hold_imu_weight(t, 1.5f, false);
			CHECK(w <= last + 1e-3f);
			CHECK(pssense_hold_imu_weight(t, 0.0f, false) <= w + 1e-6f);
			last = w;
		}
		CHECK(pssense_hold_imu_weight(0.0f, 0.0f, false) == Catch::Approx(1.0f));
		CHECK(last < 0.001f);
	}

	SECTION("swings with the rotation, and back")
	{
		const xrt_quat back = turn(210, {1, 0, 0});
		pssense_hold_start(&h, true, false, 1000 * ms, p, zero);
		pssense_hold_position(&h, 1000 * ms, &q0, NULL);
		CHECK(dist(pssense_hold_position(&h, 4000 * ms, &back, NULL), p) ==
		      Catch::Approx(2 * PSSENSE_HOLD_SWING_M).margin(1e-4));
		CHECK(dist(pssense_hold_position(&h, 5000 * ms, &q0, NULL), p) < 1e-5f);
	}

	SECTION("a run away or broken integration doesn't carry it off")
	{
		pssense_hold_start(&h, true, false, 1000 * ms, p, {1, 0, 0});
		pssense_hold_position(&h, 1000 * ms, &q0, &imu0);
		const xrt_vec3 far = {500, 5, 5}, bad = {NAN, 5, 5};
		for (int64_t t = 1010; t < 5000; t += 10) {
			CHECK(dist(pssense_hold_position(&h, t * ms, &q0, &far), p) < 0.8f);
			CHECK(dist(pssense_hold_position(&h, t * ms, &q0, &bad), p) < 0.8f);
		}
	}

	SECTION("a new hold takes new references")
	{
		const xrt_quat q1 = turn(90, {1, 0, 0});
		const xrt_vec3 imu1 = {-3, 0, 2};
		pssense_hold_start(&h, true, false, 1000 * ms, p, zero);
		pssense_hold_position(&h, 1000 * ms, &q0, &imu0);
		pssense_hold_start(&h, true, false, 5000 * ms, p, zero);
		CHECK(dist(pssense_hold_position(&h, 5000 * ms, &q1, &imu1), p) < 1e-5f);
	}
}

TEST_CASE("pssense_hold_switched_off")
{
	// As before: 150 ms of the last velocity, whatever the rotation and the integration say.
	const xrt_vec3 p = {0.2f, 1.1f, -0.4f};
	pssense_hold h{};
	pssense_hold_start(&h, false, false, 1000 * ms, p, {1, 0, -2});
	for (int64_t t = 900; t < 4000; t += 7) {
		const xrt_quat q = turn((float)t, {0, 1, 0});
		const xrt_vec3 imu = {(float)t, 0, 0};
		const double s = t > 1000 ? (t - 1000) / 1000.0 : 0.0;
		const float travel = (float)(0.15 * (1.0 - exp(-s / 0.15)));
		CHECK(dist(pssense_hold_position(&h, t * ms, &q, &imu), {p.x + travel, p.y, p.z - 2 * travel}) < 1e-5f);
	}
}
