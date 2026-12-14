// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the Sense controllers' wrong rotation log (pssense_pose_check.h).
 */
#include "pssense/pssense_imu_rest.h"
#include "pssense/pssense_pose_check.h"

#include "catch_amalgamated.hpp"

namespace {

constexpr int64_t ms = 1000000;

xrt_quat
turn(float deg, xrt_vec3 axis)
{
	xrt_quat q;
	math_quat_from_angle_vector(deg * (float)M_PI / 180.0f, &axis, &q);
	return q;
}

xrt_quat
mul(xrt_quat a, xrt_quat b)
{
	xrt_quat q;
	math_quat_rotate(&a, &b, &q);
	return q;
}

//! 4 s of samples with the hand shaking hard; @p tilt is how far the 3DoF world has drifted from gravity.
void
gravity(pssense_pose_check &c, xrt_quat tilt)
{
	for (int i = 0; i < 1600; i++) {
		// True orientation in a level world, the drifted 3DoF one, and the accelerometer in the body.
		const xrt_quat truth = mul(turn(i * 1.7f, {0, 1, 0}), turn(60.0f * sinf(i * 0.05f), {1, 0, 0}));
		const xrt_quat imu = mul(tilt, truth);
		const xrt_vec3 f = {12.0f * sinf(i * 0.11f), 9.81f + 8.0f * cosf(i * 0.13f), 10.0f * cosf(i * 0.17f)};
		xrt_quat inv;
		xrt_vec3 body;
		math_quat_invert(&truth, &inv);
		math_quat_rotate_vec3(&inv, &f, &body);
		pssense_pose_check_push_accel(&c, 1000 * ms + i * 5 * ms / 2, &imu, &body);
	}
}

pssense_pose_check_angles
worst(float deg)
{
	pssense_pose_check_angles a = {};
	a.fused_vs_gravity = deg;
	return a;
}

int
run(pssense_pose_check &c, int64_t &t, float deg, int64_t for_ms, pssense_pose_check_event what)
{
	int n = 0;
	for (int64_t e = t + for_ms * ms; t < e; t += 20 * ms) {
		const pssense_pose_check_angles a = worst(deg);
		n += pssense_pose_check_update(&c, t, &a) == what ? 1 : 0;
	}
	return n;
}

} // namespace

TEST_CASE("pose check: gravity is found while the hand shakes, also when the 3DoF world has drifted")
{
	for (float drift : {0.0f, 40.0f, 73.0f}) {
		pssense_pose_check c = {};
		const xrt_quat tilt = turn(drift, {1, 0, 0});
		gravity(c, tilt);
		CHECK(pssense_pose_check_have_gravity(&c));
		const xrt_quat truth = mul(turn(50, {0, 1, 0}), turn(20, {0, 0, 1}));
		const xrt_quat imu = mul(tilt, truth);
		const pssense_pose_check_angles a = pssense_pose_check_measure(&c, &truth, &imu, &truth, &imu);
		CHECK(a.fused_vs_optical < 0.1f);
		CHECK(a.fused_vs_gravity < 12.0f);
		CHECK(a.optical_vs_gravity < 12.0f);
		CHECK(fabsf(a.imu_tilt - drift) < 12.0f);
	}
}

TEST_CASE("pose check: tells a wrong fused rotation from wrong camera poses")
{
	pssense_pose_check c = {};
	gravity(c, XRT_QUAT_IDENTITY);
	const xrt_quat truth = turn(30, {0, 1, 0});
	const xrt_quat rolled = mul(truth, turn(100, {0, 0, 1}));

	pssense_pose_check_angles a = pssense_pose_check_measure(&c, &rolled, &truth, &truth, &truth);
	CHECK(fabsf(a.fused_vs_optical - 100.0f) < 1.0f);
	CHECK(a.fused_vs_gravity > 85.0f);
	CHECK(a.optical_vs_gravity < 12.0f);

	a = pssense_pose_check_measure(&c, &rolled, &truth, &rolled, &truth);
	CHECK(a.fused_vs_optical < 1.0f);
	CHECK(a.fused_vs_gravity > 85.0f);
	CHECK(a.optical_vs_gravity > 85.0f);
}

TEST_CASE("pose check: a fast swing since the last camera pose isn't an error")
{
	pssense_pose_check c = {};
	gravity(c, XRT_QUAT_IDENTITY);
	const xrt_quat then = turn(10, {1, 0, 0});
	const xrt_quat now = mul(then, turn(60, {0, 1, 0}));
	const pssense_pose_check_angles a = pssense_pose_check_measure(&c, &now, &now, &then, &then);
	CHECK(a.fused_vs_optical < 0.1f);
}

TEST_CASE("pose check: no gravity yet, nothing is compared with it")
{
	pssense_pose_check c = {};
	const xrt_quat rolled = turn(100, {0, 0, 1}), id = XRT_QUAT_IDENTITY;
	CHECK(pssense_pose_check_measure(&c, &rolled, &id, &rolled, &id).fused_vs_gravity == 0.0f);
	gravity(c, XRT_QUAT_IDENTITY);
	CHECK(pssense_pose_check_measure(&c, &rolled, &id, &rolled, &id).fused_vs_gravity > 85.0f);
	pssense_pose_check_restart_gravity(&c);
	CHECK(pssense_pose_check_measure(&c, &rolled, &id, &rolled, &id).fused_vs_gravity == 0.0f);
}

TEST_CASE("pose check: silent when right, one line when wrong, one every 10 s, one when right again")
{
	pssense_pose_check c = {};
	int64_t t = 1000 * ms;
	CHECK(run(c, t, 25, 60000, PSSENSE_POSE_CHECK_WRONG) == 0);
	// Short blips say nothing.
	for (int i = 0; i < 20; i++) {
		CHECK(run(c, t, 120, 400, PSSENSE_POSE_CHECK_WRONG) == 0);
		CHECK(run(c, t, 5, 100, PSSENSE_POSE_CHECK_RIGHT) == 0);
	}
	CHECK(run(c, t, 100, 25000, PSSENSE_POSE_CHECK_WRONG) == 3);
	// In between the two limits it stays wrong.
	CHECK(run(c, t, 25, 1000, PSSENSE_POSE_CHECK_RIGHT) == 0);
	CHECK(run(c, t, 5, 5000, PSSENSE_POSE_CHECK_RIGHT) == 1);
	CHECK(run(c, t, 5, 60000, PSSENSE_POSE_CHECK_WRONG) == 0);
}

TEST_CASE("pose check: time without fresh poses doesn't count")
{
	pssense_pose_check c = {};
	int64_t t = 1000 * ms;
	for (int i = 0; i < 10; i++) {
		CHECK(run(c, t, 100, 300, PSSENSE_POSE_CHECK_WRONG) == 0);
		t += 2000 * ms;
	}
	CHECK_FALSE(pssense_pose_check_due(&c, c.last_check_ns + 5 * ms));
	CHECK(pssense_pose_check_due(&c, c.last_check_ns + 20 * ms));
}

namespace {

pssense_pose_check_angles
angles(float fused_optical, float fused_gravity, float optical_gravity)
{
	pssense_pose_check_angles a = {};
	a.fused_vs_optical = fused_optical;
	a.fused_vs_gravity = fused_gravity;
	a.optical_vs_gravity = optical_gravity;
	return a;
}

//! For @p for_ms, every 20 ms; the restarts asked for, and whether the last one shows the cameras' rotation.
int
fix(pssense_pose_fix &f, int64_t &t, pssense_pose_check_angles a, int64_t for_ms, bool *shown, bool gravity = true)
{
	int n = 0;
	for (int64_t e = t + for_ms * ms; t < e; t += 20 * ms) {
		bool restart = false;
		*shown = pssense_pose_fix_update(&f, t, gravity, &a, &restart);
		n += restart ? 1 : 0;
	}
	return n;
}

} // namespace

TEST_CASE("pose fix: the readings of 2026-11-29 17:47 restart the fusion, where the cameras were right")
{
	// fused from the cameras, fused off gravity, cameras off gravity: as logged.
	const float wrong[4][3] = {{96, 91, 1}, {31, 24, 1}, {33, 20, 1}, {29, 29, 0}};
	for (const auto &r : wrong) {
		pssense_pose_fix f = {};
		int64_t t = 1000 * ms;
		bool shown = false;
		CHECK(fix(f, t, angles(r[0], r[1], r[2]), 300, &shown) == 1);
		CHECK(shown);
	}
	// The cameras' pose wrong too (34 deg off gravity), or right again: nothing.
	for (const auto &r : {angles(5, 32, 34), angles(1, 0, 1)}) {
		pssense_pose_fix f = {};
		int64_t t = 1000 * ms;
		bool shown = true;
		CHECK(fix(f, t, r, 5000, &shown) == 0);
		CHECK_FALSE(shown);
	}
}

TEST_CASE("pose fix: a run of wrong camera poses is never taken over")
{
	for (const auto &a : {angles(96, 2, 90), angles(60, 3, 34), angles(96, 1, 16), angles(170, 2, 4), angles(72, 6, 10),
	                      angles(96, 80, 34), angles(60, 50, 16)}) {
		pssense_pose_fix f = {};
		int64_t t = 1000 * ms;
		bool shown = true;
		CHECK(fix(f, t, a, 5000, &shown) == 0);
		CHECK_FALSE(shown);
	}
}

TEST_CASE("pose fix: healthy differences, short ones and no gravity do nothing")
{
	pssense_pose_fix f = {};
	int64_t t = 1000 * ms;
	bool shown = true;
	CHECK(fix(f, t, angles(17, 18, 2), 5000, &shown) == 0);
	CHECK(fix(f, t, angles(24, 40, 1), 5000, &shown) == 0);
	for (int i = 0; i < 20; i++) {
		CHECK(fix(f, t, angles(96, 91, 1), 100, &shown) == 0);
		CHECK_FALSE(shown);
		CHECK(fix(f, t, angles(2, 2, 1), 20, &shown) == 0);
	}
	CHECK(fix(f, t, angles(96, 91, 1), 5000, &shown, false) == 0);
	CHECK_FALSE(shown);
	// Nor do short ones with gaps between them add up.
	for (int i = 0; i < 20; i++) {
		CHECK(fix(f, t, angles(96, 91, 1), 100, &shown) == 0);
		t += 500 * ms;
	}
}

TEST_CASE("pose fix: one restart, shown right until it has worked; again only after a while")
{
	pssense_pose_fix f = {};
	int64_t t = 1000 * ms;
	bool shown = false;
	CHECK(fix(f, t, angles(96, 91, 1), 1000, &shown) == 1);
	CHECK(shown);
	CHECK(fix(f, t, angles(96, 91, 1), 2000, &shown) == 2);
	CHECK(f.restarts == 3);
	CHECK(fix(f, t, angles(1, 1, 1), 20, &shown) == 0);
	CHECK_FALSE(shown);
}

TEST_CASE("pose fix: the rotation shown is the cameras', turned on with the hand")
{
	const xrt_quat optical = turn(30, {0, 1, 0}), then = turn(10, {1, 0, 0}), turned = turn(40, {0, 0, 1});
	const xrt_quat now = mul(then, turned);
	const xrt_quat e = pssense_pose_check_expected(&optical, &then, &now), want = mul(optical, turned);
	CHECK(pssense_pose_check_quat_deg(&e, &want) < 0.1f);
}

namespace {

//! A moving hand from an unknown attitude; @p slide is an acceleration that doesn't average out (m/s^2).
struct Start
{
	xrt_quat fusion = mul(turn(70.0f, {1, 0, 0}), turn(40.0f, {0, 0, 1}));
	pssense_start_level level = {};
	float off_deg = -1;
	double at_s = -1;

	void
	run(double seconds, float slide, double gap_at_s = -1)
	{
		const xrt_quat tilt = fusion; // the fusion's world against the level one
		for (int i = 1; i < seconds * 400 && at_s < 0; i++) {
			const double t = i / 400.0;
			if (gap_at_s >= 0 && t > gap_at_s && t < gap_at_s + 0.3) {
				continue;
			}
			const auto pose = [](double s) {
				return mul(turn((float)(80 * s), {0, 1, 0}), turn(50.0f * (float)sin(5 * s), {1, 0, 0}));
			};
			const xrt_quat q = pose(t), p = pose(t - 1 / 400.0);
			xrt_quat inv, d;
			math_quat_invert(&p, &inv);
			d = mul(inv, q);
			const float s = d.w < 0 ? -800.0f : 800.0f;
			const xrt_vec3 gyro = {d.x * s, d.y * s, d.z * s};
			const xrt_vec3 f = {slide * (t > 1 ? 1.0f : 0.0f) + 7.0f * (float)sin(13 * t), 9.81f + 6.0f * (float)cos(17 * t),
			                    6.0f * (float)cos(15 * t)};
			math_quat_invert(&q, &inv);
			xrt_vec3 accel, up;
			math_quat_rotate_vec3(&inv, &f, &accel);
			if (!pssense_start_level_push(&level, (int64_t)(t * 1e9) + 1000, &gyro, &accel, &up)) {
				continue;
			}
			at_s = t;
			m_imu_3dof imu = {};
			imu.rot = mul(tilt, q);
			pssense_imu_rest_level(&imu, &up);
			// The level fusion's up, in the body, against the true one.
			const xrt_vec3 y = {0, 1, 0};
			xrt_vec3 a, b;
			math_quat_rotate_vec3(&inv, &y, &a);
			math_quat_invert(&imu.rot, &inv);
			math_quat_rotate_vec3(&inv, &y, &b);
			off_deg = pssense_pose_check_vec_deg(&a, &b);
		}
	}
};

} // namespace

TEST_CASE("pssense_start_level: up from a hand that doesn't rest")
{
	Start s;
	s.run(6, 0);
	REQUIRE(s.at_s > 1.9);
	CHECK(s.at_s < 4);
	CHECK(s.off_deg < 8);
}

TEST_CASE("pssense_start_level: not while the readings disagree")
{
	Start s;
	s.run(2.4, 9);
	CHECK(s.at_s < 0);
}

TEST_CASE("pssense_start_level: samples missing start it over")
{
	Start s;
	s.run(6, 0, 1.5);
	REQUIRE(s.at_s > 3.7);
	CHECK(s.off_deg < 8);
}
