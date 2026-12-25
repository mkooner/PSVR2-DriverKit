// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows only: what the controllers' tracker gets when it asks the headset driver for the head at a picture's time.
 *         It asks on the PC's clock, the headset's positions and gyro are on the headset's (psvr2_constellation_tracking.c).
 */

#include "psvr2_tracking_source_windows.h"

#include "math/m_mathinclude.h"

#include "catch_amalgamated.hpp"

#include <cmath>

namespace {

constexpr int64_t kMs = 1000000;
constexpr int64_t kImuStep = 500000;               // 2 kHz
constexpr int64_t kHeadStep = 16666667;            // 60 Hz
constexpr int64_t kStart = 1093489 * kMs;          // headset clock
constexpr int64_t kHostAhead = 19765119730000;     // PC clock minus headset clock, as recorded on 2026-12-24
constexpr int kPoses = 20;
constexpr int64_t kNewest = kStart + (kPoses - 1) * kHeadStep;
constexpr double kTurn = M_PI / 2;                 // rad/s to the left
constexpr double kWalk = 0.3;                      // m/s to the right

double
seconds(int64_t vts)
{
	return (double)(vts - kStart) / 1e9;
}

//! Twenty poses of a head that turns and moves steadily, and its gyro up to @p gyro_until.
tracking_source_rig *
moving_head(int64_t hw2host_ns, int64_t gyro_until)
{
	tracking_source_rig *rig = tracking_source_rig_create(hw2host_ns);
	const xrt_vec3 w = {0, (float)kTurn, 0};
	for (int64_t ts = kStart; ts <= gyro_until; ts += kImuStep) {
		tracking_source_rig_gyro(rig, ts, &w);
	}
	for (int i = 0; i < kPoses; i++) {
		const int64_t ts = kStart + i * kHeadStep;
		xrt_pose p = XRT_POSE_IDENTITY;
		p.orientation.y = (float)std::sin(kTurn * seconds(ts) / 2);
		p.orientation.w = (float)std::cos(kTurn * seconds(ts) / 2);
		p.position.x = (float)(kWalk * seconds(ts));
		tracking_source_rig_pose(rig, ts, &p);
	}
	return rig;
}

//! The moment (headset clock, ms after kStart) at which the head was turned as in @p r.
double
turned_at_ms(const xrt_space_relation &r)
{
	return 2 * std::atan2(r.pose.orientation.y, r.pose.orientation.w) / kTurn * 1000;
}

} // namespace

TEST_CASE("psvr2 tracking source: the head at the picture's time, asked on the PC's clock", "[psvr2][head_at]")
{
	tracking_source_rig *rig = moving_head(kHostAhead, kNewest + 30 * kMs);
	// Newer than the newest pose, as pictures are; just after it; and older ones, between two poses.
	for (int64_t vts : {kNewest + 26 * kMs, kNewest + 27 * kMs, kNewest + 28 * kMs, kNewest + kMs, kNewest - kHeadStep / 2,
	                    kNewest - 3 * kHeadStep - 5 * kMs}) {
		const xrt_space_relation r = tracking_source_rig_ask(rig, vts + kHostAhead);
		INFO((double)(vts - kNewest) / 1e6 << " ms after the newest pose");
		CHECK((r.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) != 0);
		CHECK((r.relation_flags & XRT_SPACE_RELATION_POSITION_VALID_BIT) != 0);
		CHECK(std::fabs(turned_at_ms(r) - seconds(vts) * 1000) < 0.1); // an offset 0.1 ms wrong would show
		CHECK(std::fabs(r.pose.position.x - kWalk * seconds(vts)) < 1e-4);
	}
	tracking_source_rig_destroy(rig);
}

TEST_CASE("psvr2 tracking source: the newest pose as it is while the clocks' offset isn't known", "[psvr2][head_at]")
{
	tracking_source_rig *rig = moving_head(0, kNewest + 30 * kMs);
	const xrt_space_relation r = tracking_source_rig_ask(rig, kNewest + 27 * kMs + kHostAhead);
	CHECK((r.relation_flags & XRT_SPACE_RELATION_POSITION_VALID_BIT) != 0);
	CHECK(std::fabs(turned_at_ms(r) - seconds(kNewest) * 1000) < 0.1);
	CHECK(std::fabs(r.pose.position.x - kWalk * seconds(kNewest)) < 1e-4);
	tracking_source_rig_destroy(rig);
}

TEST_CASE("psvr2 tracking source: no pose of the headset yet", "[psvr2][head_at]")
{
	tracking_source_rig *rig = tracking_source_rig_create(kHostAhead);
	CHECK(tracking_source_rig_ask(rig, kNewest + kHostAhead).relation_flags == 0); // the tracker leaves the picture's place out
	tracking_source_rig_destroy(rig);
}
