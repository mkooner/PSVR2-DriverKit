// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows only: the head pose at a picture's time while the headset's own is still on its way
 *         (psvr2_head_at_windows.h). A controller that lies still has to stay where it is while the head moves.
 */

#include "psvr2_head_at_windows.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr int64_t kMs = 1000000;
constexpr int64_t kImuStep = 500000;       // 2 kHz
constexpr int64_t kHeadStep = 16666667;    // 60 Hz
constexpr int64_t kHeadLate = 24 * kMs;    // a pose arrives this long after its time
constexpr int64_t kPictureLate = 8 * kMs;  // a picture's LEDs do
constexpr int64_t kStart = 1000 * kMs;

// Looking left and right by 25 degrees (up to 110 deg/s) while leaning 15 cm to each side (up to 0.6 m/s).
double
yaw(double t)
{
	return 25.0 * M_PI / 180.0 * std::sin(2 * M_PI * 0.7 * t);
}

xrt_pose
head(int64_t ts)
{
	const double t = (double)(ts - kStart) / 1e9;
	xrt_pose p = XRT_POSE_IDENTITY;
	p.orientation.y = (float)std::sin(yaw(t) / 2);
	p.orientation.w = (float)std::cos(yaw(t) / 2);
	p.position = {(float)(0.15 * std::sin(2 * M_PI * 0.6 * t)), 1.6f, 0.0f};
	return p;
}

// Where a controller lying still seems to be, seen from the true head and placed with the @p used one (m off).
float
controller_off(const xrt_pose &truth, const xrt_pose &used)
{
	xrt_pose lying = XRT_POSE_IDENTITY, inv, rel, placed;
	lying.position = {0.1f, 1.1f, -0.4f};
	math_pose_invert(&truth, &inv);
	math_pose_transform(&inv, &lying, &rel);
	math_pose_transform(&used, &rel, &placed);
	return m_vec3_len(m_vec3_sub(placed.position, lying.position));
}

struct Gyro
{
	m_ff_vec3_f32 *ff = nullptr;
	Gyro() { m_ff_vec3_f32_alloc(&ff, 1024); }
	~Gyro() { m_ff_vec3_f32_free(&ff); }
	void
	upTo(int64_t &next, int64_t until)
	{
		for (; next <= until; next += kImuStep) {
			const double t = (double)(next - kStart) / 1e9, h = 1e-4;
			const xrt_vec3 w = {0, (float)((yaw(t) - yaw(t - 2 * h)) / (2 * h)), 0};
			m_ff_vec3_f32_push(ff, &w, (uint64_t)next);
		}
	}
};

} // namespace

TEST_CASE("psvr2 head at the picture's time: a lying controller stays put while the head moves", "[psvr2][head_at]")
{
	Gyro gyro;
	psvr2_head_at h = {};
	int64_t next_gyro = kStart, next_head = kStart;
	float worst = 0, worst_newest = 0;
	int pictures = 0;
	for (int64_t picture = kStart + 200 * kMs; picture < kStart + 5000 * kMs; picture += kHeadStep) {
		const int64_t now = picture + kPictureLate;
		gyro.upTo(next_gyro, now - kMs);
		for (; next_head + kHeadLate <= now; next_head += kHeadStep) {
			const xrt_pose p = head(next_head);
			psvr2_head_at_push(&h, next_head, &p);
		}
		xrt_pose used;
		REQUIRE(psvr2_head_at_get(&h, gyro.ff, picture, &used));
		worst = std::max(worst, controller_off(head(picture), used));
		worst_newest = std::max(worst_newest, controller_off(head(picture), h.pose[0]));
		pictures++;
	}
	INFO("worst " << worst * 1000 << " mm, with the newest pose as it is " << worst_newest * 1000 << " mm");
	CHECK(pictures > 250);
	CHECK(worst < 0.002f);
	CHECK(worst_newest > 0.015f); // the test sees the fault
}

TEST_CASE("psvr2 head at the picture's time: when the newest pose is right as it is", "[psvr2][head_at]")
{
	Gyro gyro;
	psvr2_head_at h = {};
	xrt_pose out;
	CHECK_FALSE(psvr2_head_at_get(&h, gyro.ff, kStart, &out)); // no pose yet

	xrt_pose p = head(kStart);
	psvr2_head_at_push(&h, kStart, &p);
	CHECK_FALSE(psvr2_head_at_get(&h, gyro.ff, kStart, &out));              // its own time
	CHECK_FALSE(psvr2_head_at_get(&h, gyro.ff, kStart - 5 * kMs, &out));    // older: the history's
	CHECK_FALSE(psvr2_head_at_get(&h, gyro.ff, kStart + 101 * kMs, &out));  // the headset stopped sending
	// One pose and no gyro: that pose.
	REQUIRE(psvr2_head_at_get(&h, gyro.ff, kStart + 20 * kMs, &out));
	CHECK(m_vec3_len(m_vec3_sub(out.position, p.position)) < 1e-6f);
	CHECK(std::fabs(out.orientation.w - p.orientation.w) < 1e-6f);
}

TEST_CASE("psvr2 head at the picture's time: a jump of the headset's position isn't a speed", "[psvr2][head_at]")
{
	Gyro gyro;
	psvr2_head_at h = {};
	xrt_pose a = XRT_POSE_IDENTITY, b = XRT_POSE_IDENTITY, out;
	b.position.x = 2.65f; // as at the start of the 16:01 session
	psvr2_head_at_push(&h, kStart, &a);
	psvr2_head_at_push(&h, kStart + kHeadStep, &b);
	REQUIRE(psvr2_head_at_get(&h, gyro.ff, kStart + kHeadStep + 20 * kMs, &out));
	CHECK(std::fabs(out.position.x - 2.65f) < 1e-5f);

	// Nor is a long gap.
	psvr2_head_at_push(&h, kStart + 500 * kMs, &a);
	REQUIRE(psvr2_head_at_get(&h, gyro.ff, kStart + 520 * kMs, &out));
	CHECK(std::fabs(out.position.x) < 1e-5f);
}

TEST_CASE("psvr2 head at the picture's time: gyro samples missing or with one time", "[psvr2][head_at]")
{
	Gyro gyro;
	psvr2_head_at h = {};
	xrt_pose p = XRT_POSE_IDENTITY, out;
	psvr2_head_at_push(&h, kStart, &p);
	const xrt_vec3 w = {0, 2.0f, 0}; // rad/s
	m_ff_vec3_f32_push(gyro.ff, &w, (uint64_t)(kStart - kMs));
	m_ff_vec3_f32_push(gyro.ff, &w, (uint64_t)(kStart + 4 * kMs));
	m_ff_vec3_f32_push(gyro.ff, &w, (uint64_t)(kStart + 4 * kMs));
	m_ff_vec3_f32_push(gyro.ff, &w, (uint64_t)(kStart + 9 * kMs));
	for (int64_t ms : {2, 4, 7, 9, 20}) {
		REQUIRE(psvr2_head_at_get(&h, gyro.ff, kStart + ms * kMs, &out));
		CHECK(std::fabs(2 * std::asin(out.orientation.y) - 2.0 * (double)ms / 1000) < 1e-4);
	}
}
