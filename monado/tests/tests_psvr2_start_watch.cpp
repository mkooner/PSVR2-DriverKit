// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for noticing a silent PS VR2 at the start (psvr2_start_watch.h).
 */
#include "psvr2/psvr2_start_watch.h"

#include "catch_amalgamated.hpp"

#include <vector>

namespace {

constexpr int64_t ms = 1000000;

struct Run
{
	psvr2_start_watch w = {};
	psvr2_start_seen s = {};
	int64_t t = 5000 * ms;
	std::vector<std::pair<int64_t, int>> did;

	void
	go(int64_t for_ms, uint32_t status_per_s)
	{
		for (int64_t e = t + for_ms * ms; t < e; t += 100 * ms) {
			s.status_reports += status_per_s / 10;
			const int a = psvr2_start_watch_update(&w, t, &s);
			if (a != PSVR2_START_NOTHING) {
				did.push_back({(t - 5000 * ms) / ms, a});
			}
		}
	}
};

} // namespace

TEST_CASE("start watch: a good start is left alone, worn or not")
{
	Run r;
	r.s.calibration = true;
	r.go(60000, 500); // not worn: no camera, no SLAM
	CHECK(r.did.empty());
	CHECK(r.w.stage == 3);
	Run q; // the calibration block came late or never, the rest is there
	q.go(1500, 500);
	q.s.camera = true;
	q.go(60000, 500);
	CHECK(q.did.empty());
	Run p; // slow to wake, as right after being plugged in
	p.go(1700, 0);
	p.s.calibration = true;
	p.go(60000, 500);
	CHECK(p.did.empty());
}

TEST_CASE("start watch: silent from the start: restart, reset, then say so, once each")
{
	Run r;
	r.go(60000, 0);
	REQUIRE(r.did.size() == 3);
	CHECK(r.did[0].second == PSVR2_START_RESTART);
	CHECK(r.did[0].first >= 2000);
	CHECK(r.did[0].first <= 2200);
	CHECK(r.did[1].second == PSVR2_START_RESET);
	CHECK(r.did[1].first - r.did[0].first >= 2000);
	CHECK(r.did[2].second == PSVR2_START_GIVE_UP);
	CHECK(r.did[2].first - r.did[1].first >= 3000);
}

TEST_CASE("start watch: one left over report isn't a working headset (2026-11-29 17:52:36)")
{
	Run r;
	r.s.status_reports = 1;
	r.go(100, 0);
	r.s.status_reports = 2;
	r.go(3000, 0);
	REQUIRE(r.did.size() == 1);
	CHECK(r.did[0].second == PSVR2_START_RESTART);
}

TEST_CASE("start watch: status reports alone, nothing else: also not working")
{
	Run r;
	r.go(3000, 500);
	REQUIRE(r.did.size() == 1);
	CHECK(r.did[0].second == PSVR2_START_RESTART);
}

TEST_CASE("start watch: data after the restart or the reset ends it")
{
	for (int64_t until : {2500, 5500}) {
		Run r;
		r.go(until, 0);
		const size_t tried = r.did.size();
		CHECK(tried == (until < 4000 ? 1u : 2u));
		r.s.calibration = true;
		r.go(30000, 500);
		REQUIRE(r.did.size() == tried + 1);
		CHECK(r.did.back().second == PSVR2_START_REVIVED);
	}
}

TEST_CASE("start watch: what came before the restart doesn't count after it")
{
	Run r;
	r.go(2000, 100);
	r.go(200, 0);
	REQUIRE(r.did.size() == 1);
	r.s.calibration = true; // but the status reports stopped
	r.go(2300, 0);
	REQUIRE(r.did.size() == 2);
	CHECK(r.did[1].second == PSVR2_START_RESET);
}

TEST_CASE("start ready: waits for a headset just plugged in, not for ever")
{
	const char none[16] = {}, spaces[16] = {' ', ' ', 0}, ff[4] = {(char)0xff, (char)0xff, (char)0xff, (char)0xff},
	           ok[16] = {'1', '6', '1', 0}, full[4] = {'1', '2', '3', '4'};
	CHECK_FALSE(psvr2_serial_known(none, 16));
	CHECK_FALSE(psvr2_serial_known(spaces, 16));
	CHECK_FALSE(psvr2_serial_known(ff, 4));
	CHECK(psvr2_serial_known(ok, 16));
	CHECK(psvr2_serial_known(full, 4));
	CHECK(psvr2_ready_stop_waiting(true, true, 0, 0)); // a ready one isn't delayed
	CHECK_FALSE(psvr2_ready_stop_waiting(false, false, 0, 0));
	CHECK_FALSE(psvr2_ready_stop_waiting(false, false, 4900 * ms, 0));
	CHECK(psvr2_ready_stop_waiting(false, false, 5000 * ms, 0));
	CHECK_FALSE(psvr2_ready_stop_waiting(true, false, 3000 * ms, 900 * ms));
	CHECK(psvr2_ready_stop_waiting(true, false, 3000 * ms, 1000 * ms)); // one without a lens calibration
}
