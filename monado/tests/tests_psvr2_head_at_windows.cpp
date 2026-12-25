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
		worst_newest = std::max(worst_newest, controller_off(head(picture), h.pose));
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

TEST_CASE("psvr2 head at the picture's time: a small correction of the headset's position isn't a speed either", "[psvr2][head_at]")
{
	Gyro gyro;
	const int64_t ahead = 26 * kMs;
	const auto off = [&](const psvr2_head_at &h, int64_t newest, float x) {
		xrt_pose out;
		REQUIRE(psvr2_head_at_get(&h, gyro.ff, newest + ahead, &out));
		return std::fabs(out.position.x - x) * 1000;
	};
	// The head lies still and the headset moves it by 12 mm at once: 18 mm too far before.
	psvr2_head_at h = {};
	xrt_pose p = XRT_POSE_IDENTITY;
	for (int i = 0; i < 20; i++) {
		p.position.x = i < 10 ? 0.0f : 0.012f;
		psvr2_head_at_push(&h, kStart + i * kHeadStep, &p);
		INFO("step " << i);
		CHECK(off(h, kStart + i * kHeadStep, p.position.x) < 0.01f);
	}
	// The same while the head moves at 0.3 m/s: it goes on at its own speed.
	h = {};
	for (int i = 0; i < 20; i++) {
		const auto at = [&](int64_t ts) { return 0.3f * (float)(ts - kStart) / 1e9f + (i < 10 ? 0.0f : 0.012f); };
		const int64_t ts = kStart + i * kHeadStep;
		p.position.x = at(ts);
		psvr2_head_at_push(&h, ts, &p);
		if (i > 0) {
			INFO("moving, step " << i);
			CHECK(off(h, ts, at(ts + ahead)) < 0.1f);
		}
	}
}

TEST_CASE("psvr2 head at the picture's time: a head that starts and stops is followed within three steps", "[psvr2][head_at]")
{
	Gyro gyro;
	psvr2_head_at h = {};
	xrt_pose p = XRT_POSE_IDENTITY, out;
	for (int i = 0; i < 30; i++) { // 0.4 m/s from step 10 to step 20
		p.position.x = 0.4f * (float)(std::clamp(i, 10, 20) - 10) * (float)kHeadStep / 1e9f;
		psvr2_head_at_push(&h, kStart + i * kHeadStep, &p);
		REQUIRE(psvr2_head_at_get(&h, gyro.ff, kStart + i * kHeadStep + 26 * kMs, &out));
		const float ahead = (out.position.x - p.position.x) / 0.026f;
		INFO("step " << i << ": " << ahead << " m/s");
		if (i >= 13 && i <= 20) {
			CHECK(std::fabs(ahead - 0.4f) < 0.001f);
		} else if (i <= 10 || i >= 23) {
			CHECK(std::fabs(ahead) < 0.001f);
		}
	}
}

/*
 * The headset's positions (us, mm) of the recording of 2026-12-24 16:28 from 105.55 s on: the head lies still (the gyro turns
 * at 1 deg/s) and the headset moves it by up to 93 mm in steps. A picture 26 ms after each is judged by the headset's own later
 * answer for that time, against the newest pose as it is.
 */
TEST_CASE("psvr2 head at the picture's time: the headset correcting itself, as recorded", "[psvr2][head_at]")
{
	const struct
	{
		int64_t us;
		float x, y, z;
	} poses[] = {
	    {0, 0.00f, 0.00f, 0.00f}, {16683, -0.14f, -2.59f, 0.40f}, {33307, -1.01f, -2.09f, 5.75f},
	    {49990, -0.67f, 4.72f, 15.12f}, {66440, -1.13f, 2.59f, 16.49f}, {83123, -1.47f, 0.32f, 17.45f},
	    {99967, -20.94f, 79.20f, -27.41f}, {116650, -21.03f, 78.37f, -27.35f}, {133208, -21.14f, 77.56f, -27.29f},
	    {149891, -20.46f, 74.62f, -27.33f}, {166626, -20.56f, 73.98f, -27.33f}, {183309, -20.70f, 73.16f, -27.27f},
	    {199964, -20.89f, 72.44f, -27.24f}, {216648, -21.25f, 72.70f, -27.44f}, {233340, -24.06f, 81.80f, -28.31f},
	    {250023, -24.16f, 81.15f, -28.16f}, {266642, -27.55f, 96.24f, -33.10f}, {283325, -27.71f, 98.44f, -33.74f},
	    {300031, -29.80f, 104.20f, -34.57f}, {316715, -29.82f, 103.98f, -34.43f}, {333382, -30.93f, 110.58f, -36.65f},
	    {350066, -30.99f, 110.50f, -36.60f}, {366767, -32.87f, 114.89f, -37.83f}, {383450, -32.67f, 115.74f, -38.14f},
	    {400097, -32.68f, 117.18f, -38.21f}, {416780, -32.75f, 117.23f, -38.15f}, {433468, -35.06f, 119.81f, -39.39f},
	    {450151, -35.10f, 119.86f, -39.29f}, {466864, -35.17f, 119.87f, -39.18f}, {483547, -37.77f, 121.53f, -39.66f},
	    {500217, -39.73f, 123.10f, -40.66f}, {516901, -39.70f, 123.22f, -40.51f}, {533569, -39.68f, 123.28f, -40.30f},
	    {550252, -39.67f, 123.46f, -40.07f},
	};
	const int n = (int)(sizeof(poses) / sizeof(poses[0]));
	const auto place = [&](int i) { return xrt_vec3{poses[i].x / 1000, poses[i].y / 1000, poses[i].z / 1000}; };
	Gyro gyro;
	psvr2_head_at h = {};
	float worst = -1;
	int pictures = 0;
	for (int i = 0; i < n; i++) {
		xrt_pose p = XRT_POSE_IDENTITY, out;
		p.position = place(i);
		psvr2_head_at_push(&h, kStart + poses[i].us * 1000, &p);
		const int64_t us = poses[i].us + 26000;
		int k = i;
		while (k + 1 < n && poses[k + 1].us <= us) {
			k++;
		}
		if (i == 0 || k + 1 >= n) {
			continue;
		}
		const float u = (float)(us - poses[k].us) / (float)(poses[k + 1].us - poses[k].us);
		const xrt_vec3 later = m_vec3_lerp(place(k), place(k + 1), u);
		REQUIRE(psvr2_head_at_get(&h, gyro.ff, kStart + us * 1000, &out));
		worst = std::max(worst, m_vec3_len(m_vec3_sub(out.position, later)) - m_vec3_len(m_vec3_sub(p.position, later)));
		pictures++;
	}
	INFO("at worst " << worst * 1000 << " mm further off than the newest pose as it is (15 with the last step's speed)");
	CHECK(pictures == 31);
	CHECK(worst < 0.007f);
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
