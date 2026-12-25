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
#include <functional>
#include <utility>

namespace {

constexpr int64_t kMs = 1000000;
constexpr int64_t kImuStep = 500000;       // 2 kHz
constexpr int64_t kHeadStep = 16666667;    // 60 Hz
constexpr int64_t kHeadLate = 24 * kMs;    // a pose arrives this long after its time
constexpr int64_t kPictureLate = 8 * kMs;  // a picture's LEDs do
constexpr int64_t kStart = 1000 * kMs;
const xrt_vec3 kSensor = {0, 0, -0.105f}; // the gyro and accelerometer, in front of the head's middle

// Looking left and right by 25 degrees (up to 110 deg/s) while leaning 15 cm to each side (up to 0.6 m/s).
double
yaw(double t)
{
	return 25.0 * M_PI / 180.0 * std::sin(2 * M_PI * 0.7 * t);
}

double
lean(double t)
{
	return 0.15 * std::sin(2 * M_PI * 0.6 * t);
}

xrt_pose
head(int64_t ts)
{
	const double t = (double)(ts - kStart) / 1e9;
	xrt_pose p = XRT_POSE_IDENTITY;
	p.orientation.y = (float)std::sin(yaw(t) / 2);
	p.orientation.w = (float)std::cos(yaw(t) / 2);
	p.position = {(float)lean(t), 1.6f, 0.0f};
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

//! What the headset's gyro and accelerometer measure on a head that turns by turn(t) (rad, round y) and leans by lean(t) (m, along x).
struct Imu
{
	using Curve = std::function<double(double)>;
	m_ff_vec3_f32 *gyro = nullptr, *accel = nullptr;
	Curve turn, lean;
	double neck; //!< the head's middle is this far (m) in front of what it turns round
	explicit Imu(Curve turn_ = [](double) { return 0.0; }, Curve lean_ = [](double) { return 0.0; }, double neck_ = 0)
	    : turn(std::move(turn_)), lean(std::move(lean_)), neck(neck_)
	{
		m_ff_vec3_f32_alloc(&gyro, 1024);
		m_ff_vec3_f32_alloc(&accel, 1024);
	}
	~Imu()
	{
		m_ff_vec3_f32_free(&gyro);
		m_ff_vec3_f32_free(&accel);
	}
	Imu(const Imu &) = delete;
	Imu &
	operator=(const Imu &) = delete;
	void
	upTo(int64_t &next, int64_t until)
	{
		for (; next <= until; next += kImuStep) {
			const double t = (double)(next - kStart) / 1e9, h = 1e-4;
			const xrt_vec3 w = {0, (float)((turn(t) - turn(t - 2 * h)) / (2 * h)), 0};
			m_ff_vec3_f32_push(gyro, &w, (uint64_t)next);
			// The mean over the sample's half ms at the sensor's place, and gravity.
			const double m = t - 2.5e-4, r = neck - kSensor.z, c = std::cos(turn(m)), s = std::sin(turn(m));
			const auto x = [&](double q) { return lean(q) - r * std::sin(turn(q)); };
			const auto z = [&](double q) { return -r * std::cos(turn(q)); };
			const double ax = (x(m + h) - 2 * x(m) + x(m - h)) / (h * h), az = (z(m + h) - 2 * z(m) + z(m - h)) / (h * h);
			const xrt_vec3 f = {(float)(c * ax - s * az), (float)MATH_GRAVITY_M_S2, (float)(s * ax + c * az)};
			m_ff_vec3_f32_push(accel, &f, (uint64_t)next);
		}
	}
	xrt_pose
	head(double t) const
	{
		xrt_pose p = XRT_POSE_IDENTITY;
		p.orientation.y = (float)std::sin(turn(t) / 2);
		p.orientation.w = (float)std::cos(turn(t) / 2);
		p.position = {(float)(lean(t) - neck * std::sin(turn(t))), 0, (float)(-neck * std::cos(turn(t)))};
		return p;
	}
};

//! How far a picture 26 ms after each pose of the headset is placed off, in mm, over 1.5 s.
struct Ride
{
	float worst = 0;       //!< anywhere
	float worst_newest = 0; //!< with the newest pose as it is
	float past = 0;        //!< beyond the place where the head comes to rest
};

/*!
 * The head of @p imu, its poses at 60 Hz beginning @p phase of a step later. From the step @p corrected on the headset has it
 * 12 mm further right.
 */
Ride
ride(const Imu::Curve &turn, const Imu::Curve &lean, double neck, double phase, int corrected = 1000)
{
	Imu imu(turn, lean, neck);
	psvr2_head_at h = {};
	int64_t next = kStart - 40 * kMs;
	Ride r;
	const float rest = (float)lean(10.0);
	for (int i = 0; i < 90; i++) {
		const int64_t ts = kStart + (int64_t)((i + phase) * kHeadStep), picture = ts + 26 * kMs;
		const float error = i >= corrected ? 0.012f : 0.0f;
		imu.upTo(next, ts + kHeadLate);
		xrt_pose p = imu.head((double)(ts - kStart) / 1e9), right = imu.head((double)(picture - kStart) / 1e9), out;
		p.position.x += error;
		right.position.x += error;
		psvr2_head_at_push(&h, ts, &p, &kSensor, imu.accel);
		if (!psvr2_head_at_get(&h, imu.gyro, picture, &out)) {
			r.worst = 1e9f; // not a check for each picture: 150,000 lines in the log
			break;
		}
		if (i == 0) {
			continue; // no speed yet
		}
		r.worst = std::max(r.worst, m_vec3_len(m_vec3_sub(out.position, right.position)) * 1000);
		r.worst_newest = std::max(r.worst_newest, m_vec3_len(m_vec3_sub(p.position, right.position)) * 1000);
		r.past = std::max(r.past, (out.position.x - rest - error) * 1000);
	}
	return r;
}

//! From rest to rest over 0 to 1, as a head does it (the least jerk).
double
smooth(double u)
{
	u = std::clamp(u, 0.0, 1.0);
	return u * u * u * (10 - 15 * u + 6 * u * u);
}

} // namespace

TEST_CASE("psvr2 head at the picture's time: a lying controller stays put while the head moves", "[psvr2][head_at]")
{
	Imu imu(yaw, lean);
	psvr2_head_at h = {};
	int64_t next_imu = kStart - 40 * kMs, next_head = kStart;
	float worst = 0, worst_newest = 0;
	int pictures = 0;
	for (int64_t picture = kStart + 200 * kMs; picture < kStart + 5000 * kMs; picture += kHeadStep) {
		const int64_t now = picture + kPictureLate;
		imu.upTo(next_imu, now - kMs);
		for (; next_head + kHeadLate <= now; next_head += kHeadStep) {
			const xrt_pose p = head(next_head);
			psvr2_head_at_push(&h, next_head, &p, &kSensor, imu.accel);
		}
		xrt_pose used;
		REQUIRE(psvr2_head_at_get(&h, imu.gyro, picture, &used));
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
	Imu imu;
	psvr2_head_at h = {};
	xrt_pose out;
	CHECK_FALSE(psvr2_head_at_get(&h, imu.gyro, kStart, &out)); // no pose yet

	xrt_pose p = head(kStart);
	psvr2_head_at_push(&h, kStart, &p, &kSensor, imu.accel);
	CHECK_FALSE(psvr2_head_at_get(&h, imu.gyro, kStart, &out));              // its own time
	CHECK_FALSE(psvr2_head_at_get(&h, imu.gyro, kStart - 5 * kMs, &out));    // older: the history's
	CHECK_FALSE(psvr2_head_at_get(&h, imu.gyro, kStart + 101 * kMs, &out));  // the headset stopped sending
	// One pose and no gyro: that pose.
	REQUIRE(psvr2_head_at_get(&h, imu.gyro, kStart + 20 * kMs, &out));
	CHECK(m_vec3_len(m_vec3_sub(out.position, p.position)) < 1e-6f);
	CHECK(std::fabs(out.orientation.w - p.orientation.w) < 1e-6f);
}

TEST_CASE("psvr2 head at the picture's time: a jump of the headset's position isn't a speed", "[psvr2][head_at]")
{
	Imu imu;
	psvr2_head_at h = {};
	xrt_pose a = XRT_POSE_IDENTITY, b = XRT_POSE_IDENTITY, out;
	b.position.x = 2.65f; // as at the start of the 16:01 session
	psvr2_head_at_push(&h, kStart, &a, &kSensor, imu.accel);
	psvr2_head_at_push(&h, kStart + kHeadStep, &b, &kSensor, imu.accel);
	REQUIRE(psvr2_head_at_get(&h, imu.gyro, kStart + kHeadStep + 20 * kMs, &out));
	CHECK(std::fabs(out.position.x - 2.65f) < 1e-5f);

	// Nor is a long gap.
	psvr2_head_at_push(&h, kStart + 500 * kMs, &a, &kSensor, imu.accel);
	REQUIRE(psvr2_head_at_get(&h, imu.gyro, kStart + 520 * kMs, &out));
	CHECK(std::fabs(out.position.x) < 1e-5f);
}

TEST_CASE("psvr2 head at the picture's time: a small correction of the headset's position isn't a speed either", "[psvr2][head_at]")
{
	Imu imu;
	const int64_t ahead = 26 * kMs;
	const auto off = [&](const psvr2_head_at &h, int64_t newest, float x) {
		xrt_pose out;
		REQUIRE(psvr2_head_at_get(&h, imu.gyro, newest + ahead, &out));
		return std::fabs(out.position.x - x) * 1000;
	};
	// The head lies still and the headset moves it by 12 mm at once: 18 mm too far before.
	int64_t next = kStart - 40 * kMs;
	imu.upTo(next, kStart + 400 * kMs);
	psvr2_head_at h = {};
	xrt_pose p = XRT_POSE_IDENTITY;
	for (int i = 0; i < 20; i++) {
		p.position.x = i < 10 ? 0.0f : 0.012f;
		psvr2_head_at_push(&h, kStart + i * kHeadStep, &p, &kSensor, imu.accel);
		INFO("step " << i);
		CHECK(off(h, kStart + i * kHeadStep, p.position.x) < 0.01f);
	}
	// The same while the head moves at 0.3 m/s: it goes on at its own speed.
	h = {};
	for (int i = 0; i < 20; i++) {
		const auto at = [&](int64_t ts) { return 0.3f * (float)(ts - kStart) / 1e9f + (i < 10 ? 0.0f : 0.012f); };
		const int64_t ts = kStart + i * kHeadStep;
		p.position.x = at(ts);
		psvr2_head_at_push(&h, ts, &p, &kSensor, imu.accel);
		if (i > 0) {
			INFO("moving, step " << i);
			CHECK(off(h, ts, at(ts + ahead)) < 0.1f);
		}
	}
}

TEST_CASE("psvr2 head at the picture's time: a head that moves briskly is followed", "[psvr2][head_at]")
{
	/*
	 * Up to 6.4, 7.2 and 8.9 m/s^2, and a shaken head (up to 280 deg/s). The limits: what a steady speed can't do better (3.5,
	 * 4.0, 4.9 and 2.5 mm).
	 */
	const auto none = [](double) { return 0.0; };
	const struct
	{
		const char *what;
		Imu::Curve turn, lean;
		float limit, limit_newest;
	} moves[] = {
	    {"10 cm in 0.3 s", none, [](double t) { return 0.10 * smooth((t - 0.5) / 0.3); }, 3.7f, 15.0f},
	    {"20 cm in 0.4 s", none, [](double t) { return 0.20 * smooth((t - 0.5) / 0.4); }, 4.2f, 23.0f},
	    {"10 cm to each side, 1.5 times a second", none, [](double t) { return 0.10 * std::sin(2 * M_PI * 1.5 * t); }, 5.1f, 23.0f},
	    {"15 degrees to each side, 3 times a second", [](double t) { return M_PI / 12 * std::sin(2 * M_PI * 3 * t); }, none, 2.7f, 5.0f},
	};
	for (const auto &m : moves) {
		for (int phase = 0; phase < 8; phase++) {
			INFO(m.what << ", phase " << phase);
			const Ride r = ride(m.turn, m.lean, 0.05, phase / 8.0);
			CHECK(r.worst < m.limit);
			CHECK(r.worst_newest > m.limit_newest); // the test sees the fault
			// The headset corrects itself in the middle of it, whatever the step: no worse.
			float worst = 0;
			for (int corrected = 10; corrected < 80; corrected++) {
				worst = std::max(worst, ride(m.turn, m.lean, 0.05, phase / 8.0, corrected).worst);
			}
			CHECK(worst < m.limit);
		}
	}
}

TEST_CASE("psvr2 head at the picture's time: a head that stops isn't carried on past its place", "[psvr2][head_at]")
{
	// 0.4 m/s from 0.3 s on, brought to rest between 0.8 and 0.85 s (8 m/s^2).
	const auto lean = [](double t) {
		const double v = 0.4, up = std::clamp(t - 0.2, 0.0, 0.1), on = std::clamp(t - 0.3, 0.0, 0.5), down = std::clamp(t - 0.8, 0.0, 0.05);
		return 0.5 * v / 0.1 * up * up + v * on + v * down - 0.5 * v / 0.05 * down * down;
	};
	for (int phase = 0; phase < 8; phase++) {
		INFO("phase " << phase);
		const Ride r = ride([](double) { return 0.0; }, lean, 0.05, phase / 8.0);
		CHECK(r.past < 4.7f); // 4.4: the speed of the last step, 8 ms old in the middle and 26 ms carried on
		CHECK(r.worst < 4.7f);
	}
}

TEST_CASE("psvr2 head at the picture's time: without the accelerometer the last step's speed counts", "[psvr2][head_at]")
{
	const auto lean = [](double t) { return 0.10 * std::sin(2 * M_PI * 1.5 * t); };
	Imu imu([](double) { return 0.0; }, lean), none;
	psvr2_head_at h = {};
	int64_t next = kStart - 40 * kMs;
	xrt_pose before = XRT_POSE_IDENTITY;
	for (int i = 0; i < 60; i++) {
		const int64_t ts = kStart + i * kHeadStep;
		const bool gone = i >= 20 && i < 40; // its samples stop for a while: a gap in them, not only none
		if (gone) {
			next = ts + kHeadLate + kImuStep;
		} else {
			imu.upTo(next, ts + kHeadLate);
		}
		xrt_pose p = XRT_POSE_IDENTITY, out;
		p.position.x = (float)lean((double)(ts - kStart) / 1e9);
		psvr2_head_at_push(&h, ts, &p, &kSensor, i < 10 ? none.accel : imu.accel);
		REQUIRE(psvr2_head_at_get(&h, imu.gyro, ts + 26 * kMs, &out));
		if (i > 0) {
			INFO("step " << i);
			const float last = (p.position.x - before.position.x) / (float)time_ns_to_s(kHeadStep);
			CHECK(std::fabs(out.position.x - p.position.x - last * 0.026f) < 1e-5f);
		}
		// The first step it is there for again only gives the next one something to go on from.
		CHECK(h.speeds == (i == 0 ? 0u : i <= 10 ? 1u : i <= 20 ? (uint32_t)std::min(i - 9, 5) : i <= 42 ? 1u : (uint32_t)std::min(i - 41, 5)));
		before = p;
	}
}

TEST_CASE("psvr2 head at the picture's time: samples that come late don't count, and are used again once they're there", "[psvr2][head_at]")
{
	// As recorded on a busy PC: the stream stands still for up to 0.1 s, then all of it comes at once.
	const auto lean = [](double t) { return 0.10 * std::sin(2 * M_PI * 1.5 * t); };
	Imu imu([](double) { return 0.0; }, lean);
	psvr2_head_at h = {};
	int64_t next = kStart - 40 * kMs;
	for (int i = 0; i < 40; i++) {
		const int64_t ts = kStart + i * kHeadStep;
		if (i < 19 || i >= 26) {
			imu.upTo(next, ts + kHeadLate);
		} else if (i == 19) {
			imu.upTo(next, ts + kHeadStep - kImuStep); // the last sample of step 20 isn't there in time
		}
		const xrt_pose p = imu.head((double)(ts - kStart) / 1e9);
		psvr2_head_at_push(&h, ts, &p, &kSensor, imu.accel);
		INFO("step " << i);
		CHECK(h.speeds == (i < 20 ? (uint32_t)std::min(i, 5) : i <= 26 ? 1u : (uint32_t)std::min(i - 25, 5)));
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
	Imu imu;
	int64_t next = kStart - 40 * kMs;
	psvr2_head_at h = {};
	float worst = -1;
	int pictures = 0;
	for (int i = 0; i < n; i++) {
		xrt_pose p = XRT_POSE_IDENTITY, out;
		p.position = place(i);
		imu.upTo(next, kStart + poses[i].us * 1000 + kHeadLate);
		psvr2_head_at_push(&h, kStart + poses[i].us * 1000, &p, &kSensor, imu.accel);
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
		REQUIRE(psvr2_head_at_get(&h, imu.gyro, kStart + us * 1000, &out));
		worst = std::max(worst, m_vec3_len(m_vec3_sub(out.position, later)) - m_vec3_len(m_vec3_sub(p.position, later)));
		pictures++;
	}
	INFO("at worst " << worst * 1000 << " mm further off than the newest pose as it is (15 with the last step's speed)");
	CHECK(pictures == 31);
	CHECK(worst < 0.005f);
}

TEST_CASE("psvr2 head at the picture's time: nodding and turning at once, 26 to 28 ms ahead", "[psvr2][head_at]")
{
	/*
	 * A head that already looks 30 degrees to the side and 40 down nods for 14 ms, then turns, both at 230 deg/s round its own
	 * axes. Turning a point one step after the other says where it has to be, without multiplying rotations. In the wrong
	 * order (the room's axes for the head's, or the turn before the nod) points 1 m away are 2.7 mm or more off.
	 */
	const xrt_vec3 x_axis = {1, 0, 0}, y_axis = {0, 1, 0}, nod = {4, 0, 0}, turn = {0, 4, 0}, other = {0, 0, 4};
	xrt_quat side, down;
	math_quat_from_angle_vector(30.0f * (float)M_PI / 180.0f, &y_axis, &side);
	math_quat_from_angle_vector(-40.0f * (float)M_PI / 180.0f, &x_axis, &down);
	const auto start = [&](xrt_vec3 v) {
		math_quat_rotate_vec3(&down, &v, &v);
		math_quat_rotate_vec3(&side, &v, &v);
		return v;
	};
	xrt_pose p = XRT_POSE_IDENTITY;
	math_quat_rotate(&side, &down, &p.orientation);
	p.position = {0.1f, 1.6f, -0.2f};

	Imu imu;
	for (int64_t ts = kStart - 20 * kMs; ts <= kStart + 28 * kMs; ts += kImuStep) {
		// Up to the pose's own time it turned some other way: that is in the pose already.
		m_ff_vec3_f32_push(imu.gyro, ts <= kStart ? &other : ts <= kStart + 14 * kMs ? &nod : &turn, (uint64_t)ts);
	}
	psvr2_head_at h = {};
	psvr2_head_at_push(&h, kStart, &p, &kSensor, imu.accel);
	for (int64_t ms : {26, 27, 28}) {
		INFO(ms << " ms ahead");
		xrt_pose out;
		REQUIRE(psvr2_head_at_get(&h, imu.gyro, kStart + ms * kMs, &out));
		CHECK(m_vec3_len(m_vec3_sub(out.position, p.position)) < 1e-6f); // one pose: no speed
		xrt_quat nodded, turned;
		math_quat_from_angle_vector(4.0f * 0.014f, &x_axis, &nodded);
		math_quat_from_angle_vector(4.0f * (float)(ms - 14) / 1000.0f, &y_axis, &turned);
		for (const xrt_vec3 &at : {xrt_vec3{1, 0, 0}, xrt_vec3{0, 1, 0}, xrt_vec3{0, 0, -1}}) {
			xrt_vec3 right = at, got;
			math_quat_rotate_vec3(&turned, &right, &right);
			math_quat_rotate_vec3(&nodded, &right, &right);
			right = start(right);
			math_quat_rotate_vec3(&out.orientation, &at, &got);
			INFO("point " << at.x << " " << at.y << " " << at.z);
			CHECK(m_vec3_len(m_vec3_sub(got, right)) < 1e-4f);
		}
	}
}

TEST_CASE("psvr2 head at the picture's time: gyro samples missing or with one time", "[psvr2][head_at]")
{
	Imu imu;
	psvr2_head_at h = {};
	xrt_pose p = XRT_POSE_IDENTITY, out;
	psvr2_head_at_push(&h, kStart, &p, &kSensor, imu.accel);
	const xrt_vec3 w = {0, 2.0f, 0}; // rad/s
	m_ff_vec3_f32_push(imu.gyro, &w, (uint64_t)(kStart - kMs));
	m_ff_vec3_f32_push(imu.gyro, &w, (uint64_t)(kStart + 4 * kMs));
	m_ff_vec3_f32_push(imu.gyro, &w, (uint64_t)(kStart + 4 * kMs));
	m_ff_vec3_f32_push(imu.gyro, &w, (uint64_t)(kStart + 9 * kMs));
	for (int64_t ms : {2, 4, 7, 9, 20}) {
		REQUIRE(psvr2_head_at_get(&h, imu.gyro, kStart + ms * kMs, &out));
		CHECK(std::fabs(2 * std::asin(out.orientation.y) - 2.0 * (double)ms / 1000) < 1e-4);
	}
}
