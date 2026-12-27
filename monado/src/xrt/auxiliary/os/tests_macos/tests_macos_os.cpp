// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests of the clock, sleep, thread name and rename functions on macOS.
 */

#include "os/os_rename.h"
#include "os/os_threading.h"
#include "os/os_time.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include <pthread.h>
#include <time.h>
#include <unistd.h>

TEST_CASE("os_monotonic_get_ns is the uptime clock that nothing adjusts")
{
	const int64_t before = (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	const int64_t now = os_monotonic_get_ns();
	const int64_t after = (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	CHECK(before <= now);
	CHECK(now <= after);
}

TEST_CASE("os_monotonic_get_ns never goes back")
{
	int64_t last = os_monotonic_get_ns();
	bool went_back = false;
	for (int i = 0; i < 100000; i++) {
		const int64_t now = os_monotonic_get_ns();
		went_back = went_back || now < last;
		last = now;
	}
	CHECK_FALSE(went_back);
}

TEST_CASE("os_precise_sleeper sleeps long enough, and not much longer")
{
	struct os_precise_sleeper sleeper = {};
	SECTION("initialised")
	{
		os_precise_sleeper_init(&sleeper);
	}
	SECTION("only zeroed") {}

	for (const int32_t wanted : {100 * 1000, 2 * 1000 * 1000, 8 * 1000 * 1000}) {
		int64_t shortest = INT64_MAX;
		// The best of 20, and of up to 200 while the machine is too busy for one good one.
		const int64_t good = wanted + 2 * 1000 * 1000;
		for (int i = 0; i < 20 || (i < 200 && shortest >= good); i++) {
			const int64_t start = os_monotonic_get_ns();
			os_precise_sleeper_nanosleep(&sleeper, wanted);
			shortest = std::min(shortest, os_monotonic_get_ns() - start);
		}
		CAPTURE(wanted, shortest);
		CHECK(shortest >= wanted);
		CHECK(shortest < good);
	}
	os_precise_sleeper_deinit(&sleeper);
}

TEST_CASE("os_precise_sleeper returns at once when there is nothing to wait for")
{
	struct os_precise_sleeper sleeper = {};
	os_precise_sleeper_init(&sleeper);
	for (const int32_t wanted : {0, -1, INT32_MIN}) {
		const int64_t start = os_monotonic_get_ns();
		os_precise_sleeper_nanosleep(&sleeper, wanted);
		CHECK(os_monotonic_get_ns() - start < 1000 * 1000 * 1000);
	}
	os_precise_sleeper_deinit(&sleeper);
}

TEST_CASE("os_thread_name_self names the calling thread")
{
	std::string name;
	std::thread([&] {
		os_thread_name_self("psvr2 test");
		char buffer[64] = {};
		pthread_getname_np(pthread_self(), buffer, sizeof(buffer));
		name = buffer;
	}).join();
	CHECK(name == "psvr2 test");
}

TEST_CASE("XRT_RENAME replaces a file that exists")
{
	char dir[] = "/tmp/tests_macos_os.XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string from = std::string(dir) + "/new";
	const std::string to = std::string(dir) + "/old";
	for (const std::string &path : {from, to}) {
		FILE *f = fopen(path.c_str(), "w");
		REQUIRE(f != nullptr);
		fputs(path == from ? "new" : "old", f);
		fclose(f);
	}

	CHECK(XRT_RENAME(from.c_str(), to.c_str()) == 0);
	CHECK(access(from.c_str(), F_OK) != 0);
	char content[8] = {};
	FILE *f = fopen(to.c_str(), "r");
	REQUIRE(f != nullptr);
	fgets(content, sizeof(content), f);
	fclose(f);
	CHECK(std::string(content) == "new");

	unlink(to.c_str());
	rmdir(dir);
}
