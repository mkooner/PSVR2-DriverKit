// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the PS VR2 head pose filter's smoothly ramped SLAM corrections (corr_smooth_tau_s): the reported
 *         velocity has to match how the output position moves (SteamVR predicts every pose with it), without making
 *         the pose itself jerkier.
 */

#include "psvr2_pose_filter.h"
#include "psvr2_slam_watch.h"
#include "math/m_api.h"
#include "math/m_vec3.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <cmath>
#include <random>
#include <vector>

namespace {

constexpr int64_t kImuStep = 500000;    // 2 kHz
constexpr int64_t kSlamStep = 16666667; // 60 Hz
constexpr double kAmp = 0.05, kHz = 0.5; // head moving 5 cm back and forth along x

double
true_x(double t)
{
	return kAmp * std::sin(2 * M_PI * kHz * t);
}

double
true_ax(double t)
{
	return -kAmp * std::pow(2 * M_PI * kHz, 2) * std::sin(2 * M_PI * kHz * t);
}

struct Result
{
	double vel_mismatch_rms; //!< reported velocity vs the output position's own motion (m/s)
	double pose_jitter_rms;  //!< second difference of the output position at 90 Hz (m)
};

Result
run(float corr_smooth_tau_s)
{
	psvr2_pose_filter_params params;
	psvr2_pose_filter_default_params(&params);
	params.accel_enable = true;
	params.pos_blend_ns = 100000000; // 100 ms, as the driver default
	params.corr_smooth_tau_s = corr_smooth_tau_s;
	psvr2_pose_filter f;
	psvr2_pose_filter_init(&f, &params);

	std::mt19937 rng(3);
	std::normal_distribution<double> slam_noise(0.0, 0.0005); // 0.5 mm
	const xrt_vec3 zero = {0, 0, 0};
	const double accel_bias = 0.05; // m/s^2 along x: the accelerometer drifts, SLAM keeps correcting it

	int64_t next_slam = 0;
	std::vector<double> ts, px, vx;
	for (int64_t t = 0; t < 12LL * 1000000000; t += kImuStep) {
		double ts_s = t * 1e-9;
		psvr2_pose_filter_push_gyro(&f, t, &zero);
		xrt_vec3 a = {(float)(true_ax(ts_s) + accel_bias), 9.81f, 0.0f}; // identity orientation: specific force
		psvr2_pose_filter_push_accel(&f, t, &a);
		if (t >= next_slam) {
			xrt_pose p = {{0, 0, 0, 1}, {(float)(true_x(ts_s) + slam_noise(rng)), 1.6f, 0.0f}};
			psvr2_pose_filter_push_slam(&f, t, &p, nullptr);
			next_slam += kSlamStep;
		}
		// Sample the output at 90 Hz, after a 4 s settle (gravity estimate, velocity).
		if (ts_s > 4.0 && (t % 11111111) < kImuStep) {
			xrt_space_relation r0, rm, rp;
			psvr2_pose_filter_get(&f, t, &r0);
			psvr2_pose_filter_get(&f, t - 2000000, &rm);
			psvr2_pose_filter_get(&f, t + 2000000, &rp);
			ts.push_back(ts_s);
			px.push_back(r0.pose.position.x);
			vx.push_back(r0.linear_velocity.x);
		}
	}
	// The output position's own motion between consecutive 90 Hz samples vs the velocity reported at their middle.
	double sum_v = 0, sum_j = 0;
	int nv = 0, nj = 0;
	for (size_t i = 1; i + 1 < px.size(); i++) {
		double v_motion = (px[i + 1] - px[i - 1]) / (ts[i + 1] - ts[i - 1]);
		sum_v += std::pow(vx[i] - v_motion, 2);
		nv++;
		double j = px[i + 1] - 2 * px[i] + px[i - 1];
		sum_j += j * j;
		nj++;
	}
	return {std::sqrt(sum_v / nv), std::sqrt(sum_j / nj)};
}

} // namespace

TEST_CASE("psvr2_pose_filter: smoothly ramped corrections are on by default")
{
	psvr2_pose_filter_params params;
	psvr2_pose_filter_default_params(&params);
	CHECK(params.corr_smooth_tau_s == Catch::Approx(0.03f));
}

TEST_CASE("psvr2_pose_filter: the velocity matches the pose's motion with smoothly ramped corrections")
{
	Result off = run(0.0f);
	Result on = run(0.03f);
	INFO("velocity mismatch rms off " << off.vel_mismatch_rms * 1000 << " mm/s, on " << on.vel_mismatch_rms * 1000
	                                  << " mm/s; pose jitter rms off " << off.pose_jitter_rms * 1e6 << " um, on "
	                                  << on.pose_jitter_rms * 1e6 << " um");
	// The velocity follows the output much better ...
	CHECK(on.vel_mismatch_rms < 0.5 * off.vel_mismatch_rms);
	// ... and the pose itself is no jerkier.
	CHECK(on.pose_jitter_rms <= 1.1 * off.pose_jitter_rms);
}

TEST_CASE("psvr2_pose_filter: no velocity while the position is held without SLAM")
{
	// A still head with a correction still being blended in, then SLAM stops (the headset lost its tracking): the
	// filter holds the position, and the reported velocity has to be zero, not the correction's rate.
	psvr2_pose_filter_params params;
	psvr2_pose_filter_default_params(&params);
	params.accel_enable = true;
	params.pos_blend_ns = 100000000;
	psvr2_pose_filter f;
	psvr2_pose_filter_init(&f, &params);
	const xrt_vec3 zero = {0, 0, 0};
	int64_t t = 0;
	for (; t < 3LL * 1000000000; t += kImuStep) {
		psvr2_pose_filter_push_gyro(&f, t, &zero);
		xrt_vec3 a = {0.0f, 9.81f, 0.0f};
		psvr2_pose_filter_push_accel(&f, t, &a);
		if (t % kSlamStep < kImuStep) {
			// The last SLAM poses step 2 cm, so a correction is pending when SLAM stops.
			float x = t > 2900000000LL ? 0.02f : 0.0f;
			xrt_pose p = {{0, 0, 0, 1}, {x, 1.6f, 0.0f}};
			psvr2_pose_filter_push_slam(&f, t, &p, nullptr);
		}
	}
	for (; t < 4LL * 1000000000; t += kImuStep) { // 1 s without SLAM
		psvr2_pose_filter_push_gyro(&f, t, &zero);
		xrt_vec3 a = {0.0f, 9.81f, 0.0f};
		psvr2_pose_filter_push_accel(&f, t, &a);
	}
	xrt_space_relation r;
	REQUIRE(psvr2_pose_filter_get(&f, t, &r));
	CHECK(m_vec3_len(r.linear_velocity) < 0.001f);
}

TEST_CASE("psvr2_pose_filter: a position the headset doesn't give any more is known, not tracked")
{
	for (const bool accel : {false, true}) {
		for (const bool stuck : {false, true}) { // the records stop, or go on with a position that can't be used
			CAPTURE(accel, stuck);
			psvr2_pose_filter_params params;
			psvr2_pose_filter_default_params(&params);
			params.accel_enable = accel;
			psvr2_pose_filter f;
			psvr2_pose_filter_init(&f, &params);
			const int64_t ms = 1000000;
			const xrt_vec3 turn = {0, 0.5f, 0}, up = {0, 9.8f, 0};
			const auto flags = [&](int64_t t) {
				xrt_space_relation r = {};
				REQUIRE(psvr2_pose_filter_get(&f, t, &r));
				return (int)r.relation_flags;
			};
			const int rest = XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
			                 XRT_SPACE_RELATION_POSITION_VALID_BIT;
			for (int64_t i = 1; i <= 3000; i++) {
				const int64_t t = i * ms;
				psvr2_pose_filter_push_gyro(&f, t, &turn);
				psvr2_pose_filter_push_accel(&f, t, &up);
				xrt_pose p = XRT_POSE_IDENTITY;
				math_quat_from_angle_vector(0.5f * (float)i / 1000.0f, &turn, &p.orientation);
				const bool gone = i > 1000 && i < 2000;
				if (i % 16 == 0 && !gone) {
					psvr2_pose_filter_push_slam(&f, t, &p, nullptr);
				} else if (i % 16 == 0 && stuck) {
					psvr2_pose_filter_push_slam_orientation(&f, t, &p.orientation);
				}
				if (i > 20) {
					const int have = flags(t);
					REQUIRE((have & rest) == rest);
					const bool tracked = (have & XRT_SPACE_RELATION_POSITION_TRACKED_BIT) != 0;
					if (i < 1090 || i > 2020) {
						REQUIRE(tracked);
					} else if (i > 1110 && i < 2000) {
						REQUIRE_FALSE(tracked);
					}
				}
			}
		}
	}
}

TEST_CASE("psvr2_slam_watch: the headset's state, a stuck position and gaps")
{
	psvr2_slam_watch w = {};
	psvr2_slam_state before;
	uint8_t rec[512] = {'S', 'L', 'A', 1, 0, 2};
	const auto put = [&](int64_t ms, float x, uint8_t state, uint8_t restarts) {
		memcpy(rec + 0x10, &x, 4);
		rec[0x0C] = state;
		rec[0x1E0] = restarts;
		rec[0x1E1] = 1;
		return psvr2_slam_watch_push(&w, ms * 1000000, rec, &before);
	};
	CHECK(put(16, 0.1f, 3, 7));
	CHECK(w.now.version == 0x0141);
	CHECK_FALSE(put(32, 0.2f, 3, 7));
	CHECK(put(48, 0.0f, 3, 8)); // it restarted
	CHECK(before.restarts == 7);
	CHECK(put(100, 0.3f, 0, 8)); // not tracking, after a gap
	CHECK(before.state[0] == 3);
	CHECK(w.longest_gap == 52 * 1000000);
	CHECK(w.not_tracking == 1);
	for (int i = 1; i <= 5; i++) {
		put(100 + 16 * i, 0.3f, 3, 8);
		CHECK_FALSE(psvr2_slam_watch_stuck(&w));
	}
	put(200, 0.3f, 3, 8);
	CHECK(psvr2_slam_watch_stuck(&w));
	put(216, 0.3001f, 3, 8);
	CHECK_FALSE(psvr2_slam_watch_stuck(&w));
}

TEST_CASE("psvr2_slam_latch: a session that began on a leftover position starts once the headset's world stands still")
{
	const int64_t ms = 1000000;
	psvr2_slam_latch l = {};
	psvr2_slam_state s = {};
	s.restarts = 188;
	float out[3] = {0, 0, 0}; // where the head is, as passed on
	const auto put = [&](double at_ms, uint8_t state, float height) {
		s.state[0] = state;
		float p[3] = {0, height, 0};
		const bool taken = psvr2_slam_latch_push(&l, 1000 * ms + (int64_t)(at_ms * ms), &s, false, out, p);
		if (taken) {
			memcpy(out, p, sizeof(out));
		}
		return taken;
	};
	// 2026-12-30 21:17:23: left over from the session before; 0 is where that one was (the middle of the new session).
	CHECK(put(0, 1, 0.0f));
	CHECK_FALSE(put(13, 0, 0.0f));
	// Tracking from 35 ms on, its world still on the way down: 1.17 m in 0.4 s. Never passed on.
	double t = 35;
	const auto world = [](double at) { return at < 80 ? -0.3f : at < 200 ? -0.6f : at < 400 ? -0.95f : -1.17f; };
	double began = 0;
	for (; t < 3000; t += 16.7) {
		const float head = t < 1500 ? 0.0f : (float)(0.3 * std::min(1.0, (t - 1500) / 1000)); // then it goes up 0.3 m
		const bool taken = put(t, 3, world(t) + head);
		if (taken && began == 0) {
			began = t;
		}
		CHECK(taken == (began != 0));
		CHECK(std::fabs(out[1] - head) < 0.001f);
	}
	CHECK(began > 900);
	CHECK(began < 1000);
	CHECK(l.latches == 1);
	CHECK(l.offset[1] == Catch::Approx(1.17f));

	// A start that's tracked from the first position on goes on as it always did.
	l = {};
	out[1] = 0;
	for (t = 0; t < 1000; t += 16.7) {
		CHECK(put(t, 3, (float)t * 1e-4f));
		CHECK(out[1] == (float)t * 1e-4f);
	}
	CHECK(l.latches == 0);

	// On a table it tracks about 1 in 16: not a start. Every second one, as worn at times, is.
	for (const int every : {16, 2}) {
		l = {};
		out[1] = 0;
		int taken = 0;
		CHECK(put(0, 1, 0.0f));
		for (int i = 1; i < 120; i++) {
			taken += put(i * 16.7, i % every == 0 ? 3 : 1, -1.0f) ? 1 : 0;
		}
		CHECK((taken > 0) == (every == 2));
		CHECK(out[1] == 0.0f);
	}
}

TEST_CASE("psvr2_pose_filter: the room correction is passed on")
{
	psvr2_pose_filter_params params;
	psvr2_pose_filter_default_params(&params);
	params.accel_enable = true;
	params.pos_blend_ns = 100000000;
	params.corr_smooth_tau_s = 0.03f;
	const xrt_vec3 zero = {0, 0, 0};
	// The head is still; from 8 s on the correction takes out a slide the headset made: 20 cm at 20 cm/s.
	psvr2_pose_filter f;
	psvr2_pose_filter_init(&f, &params);
	int64_t next = 0;
	double added = 0, late = 0, fastest = 0, last = 0;
	for (int64_t t = 0; t < 12LL * 1000000000; t += kImuStep) {
		psvr2_pose_filter_push_gyro(&f, t, &zero);
		const xrt_vec3 a = {0.0f, 9.81f, 0.0f};
		psvr2_pose_filter_push_accel(&f, t, &a);
		if (t >= next) {
			xrt_pose p = {{0, 0, 0, 1}, {(float)added, 1.6f, 0.0f}};
			psvr2_pose_filter_push_slam(&f, t, &p, nullptr);
			const double now = 0.2 * std::min(std::max(t * 1e-9 - 8.0, 0.0), 1.0);
			const xrt_vec3 d = {(float)(now - added), 0, 0};
			psvr2_pose_filter_shift(&f, &d);
			added = now;
			next += kSlamStep;
		}
		xrt_space_relation r;
		if (t > 2LL * 1000000000 && psvr2_pose_filter_get(&f, t, &r)) {
			late = std::max(late, std::fabs(r.pose.position.x - added));
			fastest = std::max(fastest, std::fabs(r.pose.position.x - last) / (kImuStep * 1e-9));
			last = r.pose.position.x;
		}
	}
	xrt_space_relation r;
	psvr2_pose_filter_get(&f, 12LL * 1000000000, &r);
	CHECK(std::fabs(r.pose.position.x - 0.2) < 0.002); // all of it
	CHECK(late < 0.035);                               // blended in over 0.1 s, so behind by that
	CHECK(fastest < 0.25);                             // without steps
}

TEST_CASE("psvr2_pose_filter: the start: one position, then none for seconds, stays where it is")
{
	/*
	 * As monado-service starts (2026-12-25 21:45): a first position the headset had left, the next one it tracked 3 s
	 * later. The first orientation is an old one too, so gravity is first seen tilted.
	 */
	const float old_tilt = GENERATE(0.0f, 0.05f, 0.3f); // rad
	psvr2_pose_filter_params params;
	psvr2_pose_filter_default_params(&params);
	params.accel_enable = true;
	params.pos_blend_ns = 100000000;
	psvr2_pose_filter f;
	psvr2_pose_filter_init(&f, &params);
	const xrt_vec3 zero = {0, 0, 0}, x_axis = {1, 0, 0};
	const xrt_pose head = {{0, 0, 0, 1}, {0, 0, 0}};
	xrt_pose first = head;
	math_quat_from_angle_vector(old_tilt, &x_axis, &first.orientation);
	const int64_t s = 1000000000, start = 10 * s, back = start + 3 * s;
	psvr2_pose_filter_push_slam(&f, start, &first, nullptr);

	auto off = [&](int64_t t) {
		xrt_space_relation r;
		REQUIRE(psvr2_pose_filter_get(&f, t, &r));
		return m_vec3_len(r.pose.position);
	};
	std::mt19937 rng(5);
	std::normal_distribution<float> noise(0.0f, 0.05f);
	float waiting = 0, tracking = 0;
	int64_t next = start + kSlamStep;
	for (int64_t t = start + kImuStep; t < start + 6 * s; t += kImuStep) {
		psvr2_pose_filter_push_gyro(&f, t, &zero);
		const xrt_vec3 a = {0.1f + noise(rng), 9.81f + noise(rng), noise(rng)};
		psvr2_pose_filter_push_accel(&f, t, &a);
		if (t >= next) {
			next += kSlamStep;
			if (t < back) {
				psvr2_pose_filter_push_slam_orientation(&f, t, &head.orientation);
			} else {
				psvr2_pose_filter_push_slam(&f, t, &head, nullptr);
			}
		}
		if (t < back) {
			waiting = std::max(waiting, off(t));
		} else if (t > back + s / 2) { // that turn is blended out by then
			tracking = std::max(tracking, off(t));
		}
	}
	INFO("tilt " << old_tilt << " rad: at most " << 100 * waiting << " cm off waiting, " << 100 * tracking << " cm tracking");
	CHECK(waiting < 0.05f); // the turn of the head about the neck by the old tilt: 0.3 rad x 10 cm
	CHECK(tracking < 0.02f);
}
