// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the checks of what a PS VR2 sends (psvr2_checks.h): wrong data is left out, and good data never is.
 */
#include "psvr2/psvr2_checks.h"

#include "catch_amalgamated.hpp"

#include <cmath>
#include <cstring>
#include <limits>

namespace {

constexpr int64_t ms = 1000000, s = 1000 * ms;

//! A headset sending 2000 samples a second, two to a millisecond, its clock 120 ppm fast, as the real one.
struct Headset
{
	psvr2_imu_clock c = {};
	int64_t made = 0; //!< the PC's clock
	uint32_t start_us;
	int64_t clock_ns = 0;

	explicit Headset(uint32_t start) : start_us(start) {}
	uint32_t
	stamp(int64_t at) const
	{
		return start_us + (uint32_t)((int64_t)((double)at * 1.00012) / ms * 1000);
	}
	bool
	push(uint32_t us, int64_t host)
	{
		int64_t step = 0;
		const bool ok = psvr2_imu_clock_push(&c, us, host, &step);
		REQUIRE(step >= 0);
		clock_ns += step;
		return ok;
	}
	//! For @p ns; every sample comes @p late after it was made. How many were left out.
	int
	run(int64_t ns, int64_t late = 0)
	{
		int out = 0;
		for (const int64_t end = made + ns; made < end; made += ms / 2) {
			out += push(stamp(made), 5 * s + made + late) ? 0 : 1;
		}
		return out;
	}
	//! The driver's clock against the time that went by, since @p from (ns).
	int64_t
	off(int64_t clock_from, int64_t made_from) const
	{
		return (clock_ns - clock_from) - (int64_t)((double)(made - made_from) * 1.00012);
	}
};

} // namespace

TEST_CASE("psvr2_checks: good motion samples are never left out")
{
	SECTION("two hours, over the clock's start from 0")
	{
		Headset h(4000000000u);
		REQUIRE(h.run(s) == 0);
		const int64_t c = h.clock_ns, m = h.made;
		REQUIRE(h.run(7200 * s) == 0);
		REQUIRE(std::llabs(h.off(c, m)) < 2 * ms);
	}
	SECTION("the PC is busy: samples late, or missing")
	{
		for (const int64_t gap : {30 * ms, 100 * ms, 700 * ms, 5 * s, 60 * s}) {
			Headset h(1000);
			REQUIRE(h.run(s) == 0);
			REQUIRE(h.push(h.stamp(h.made), 5 * s + h.made + gap)); // made before, read after
			h.made += gap;                                           // lost
			REQUIRE(h.run(s) == 0);
			REQUIRE(h.run(s / 2, 40 * ms) == 0); // all late for a while
			REQUIRE(h.run(s) == 0);
			REQUIRE(h.c.new_clocks == 0);
		}
	}
	SECTION("what waited at the start comes at once")
	{
		Headset h(1000);
		for (int i = 0; i < 1300; i++, h.made += ms / 2) {
			REQUIRE(h.push(h.stamp(h.made), 5 * s + 650 * ms + i * 1000));
		}
		REQUIRE(h.run(s) == 0);
	}
}

TEST_CASE("psvr2_checks: a wrong time stamp doesn't move the clock")
{
	for (const uint32_t wrong : {0u, 5000000u, 600000000u, 3000000000u, 4294967295u}) {
		Headset h(50000000);
		REQUIRE(h.run(s) == 0);
		const int64_t c = h.clock_ns, m = h.made;
		REQUIRE_FALSE(h.push(wrong, 5 * s + h.made));
		REQUIRE(h.run(s) == 0);
		REQUIRE(std::llabs(h.off(c, m)) < 2 * ms);
	}
	// A little ahead can't be told from late ones before it: at most 100 samples.
	Headset h(50000000);
	h.run(s);
	const int64_t c = h.clock_ns, m = h.made;
	h.push(h.stamp(h.made) + 90000, 5 * s + h.made);
	REQUIRE(h.run(s) < 100);
	REQUIRE(std::llabs(h.off(c, m)) < 100 * ms);
}

TEST_CASE("psvr2_checks: another clock is taken over without a jump")
{
	for (const uint32_t start : {7u, 2000000000u, 4000000000u}) {
		Headset h(900000000);
		h.run(s);
		const int64_t c = h.clock_ns, m = h.made;
		h.start_us = start;
		REQUIRE(h.run(s) == PSVR2_CLOCK_NEW_COUNT - 1);
		REQUIRE(h.c.new_clocks == 1);
		REQUIRE(std::llabs(h.off(c, m)) < 2 * ms);
	}
}

TEST_CASE("psvr2_checks: head positions on the motion samples' clock")
{
	Headset h(4294000000u); // starts from 0 again within the second
	h.run(3 * s);
	psvr2_stream_check k = {};
	int64_t step = 0;
	const auto usable = [&](int64_t made, int64_t now) {
		return psvr2_stream_time_usable(&k, &h.c, h.stamp(made), 5 * s + now, &step);
	};

	REQUIRE(usable(h.made - 8 * ms, h.made));
	REQUIRE(std::llabs(step + 8 * ms) <= ms);
	REQUIRE(usable(h.made - 700 * ms, h.made)); // late
	SECTION("leftovers and ones from the future")
	{
		for (int i = 0; i < 6; i++) {
			REQUIRE_FALSE(usable(h.made - 1028 * s + i * 16 * ms, h.made + i * ms / 2));
		}
		REQUIRE_FALSE(usable(h.made + 600 * s, h.made + 4 * ms));
		REQUIRE(usable(h.made - 8 * ms, h.made + 5 * ms));
	}
	SECTION("the motion samples stop for an hour")
	{
		for (int64_t t = 0; t < 3600 * s; t += 16 * ms) {
			REQUIRE(usable(h.made + t - 8 * ms, h.made + t));
			REQUIRE(std::llabs(step - (int64_t)((double)t * 1.00012) + 8 * ms) <= 2 * ms);
		}
		REQUIRE(k.left_out == 0);
	}
	SECTION("a stream that's off for good is used after half a second")
	{
		int out = 0;
		for (int64_t t = 0; t < 2 * s; t += 16 * ms) {
			out += usable(h.made - 1000 * s + t, h.made + t) ? 0 : 1;
		}
		REQUIRE(out == 32);
	}
	SECTION("the motion samples late: positions aren't from the future")
	{
		h.push(h.stamp(h.made), 5 * s + h.made + 400 * ms);
		REQUIRE(usable(h.made + 392 * ms, h.made + 400 * ms));
	}
	// A position 8 ms before the last sample is 8 ms before it in the driver's count, also over the start from 0.
	REQUIRE(psvr2_time_on_imu_clock(4294966296u, 7000u, 50 * s) == 50 * s - 8 * ms);
	REQUIRE(psvr2_time_on_imu_clock(7000u, 4294966296u, 50 * s) == 50 * s + 8 * ms);
}

TEST_CASE("psvr2_checks: a pose that isn't one")
{
	slam_usb_record r;
	std::memset(&r, 0, sizeof(r));
	const auto put = [](void *to, float v) { std::memcpy(to, &v, sizeof(v)); };
	REQUIRE_FALSE(psvr2_slam_pose_usable(&r)); // no rotation
	put(&r.orient[2], -1.0f);
	put(&r.pos[1], 1.6f);
	REQUIRE(psvr2_slam_pose_usable(&r));
	put(&r.pos[0], 2e6f); // not tracked: slid away
	REQUIRE(psvr2_slam_pose_usable(&r));
	reinterpret_cast<uint8_t *>(&r)[0x0C] = 3; // tracked
	REQUIRE_FALSE(psvr2_slam_pose_usable(&r));
	for (const float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
		put(&r.pos[0], bad);
		REQUIRE_FALSE(psvr2_slam_pose_usable(&r));
		put(&r.pos[0], 0.0f);
		REQUIRE(psvr2_slam_pose_usable(&r));
		put(&r.orient[0], bad);
		REQUIRE_FALSE(psvr2_slam_pose_usable(&r));
		put(&r.orient[0], 0.0f);
	}
}

TEST_CASE("psvr2_checks: blocks and entries within what came")
{
	REQUIRE(psvr2_vd_block_fits(0x400, 5, 0x400));
	REQUIRE_FALSE(psvr2_vd_block_fits(0, 1, 0x400));
	REQUIRE_FALSE(psvr2_vd_block_fits(0x1f, 0, 0x400));
	REQUIRE_FALSE(psvr2_vd_block_fits(0x401, 1, 0x400));
	REQUIRE_FALSE(psvr2_vd_block_fits(0x200, 65535, 0x200));
	REQUIRE(psvr2_vd_entry_fits(0x40, 0x3c0, 0x400));
	REQUIRE_FALSE(psvr2_vd_entry_fits(0x40, 0x3c1, 0x400));
	REQUIRE_FALSE(psvr2_vd_entry_fits(0xffffff00u, 0x200, 0x400));
}
