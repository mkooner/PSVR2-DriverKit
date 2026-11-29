// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the hand search's background thread (Mercury's hg_background_job.hpp). Run them under
 *         ThreadSanitizer and AddressSanitizer too.
 */
#include "hg_background_job.hpp"

#include "catch_amalgamated.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <vector>

using namespace xrt::tracking::hand::mercury;
using namespace std::chrono_literals;

namespace {

bool
take_within(BackgroundJob &job, std::chrono::milliseconds t)
{
	const auto end = std::chrono::steady_clock::now() + t;
	while (std::chrono::steady_clock::now() < end) {
		if (job.take()) {
			return true;
		}
		std::this_thread::sleep_for(100us);
	}
	return false;
}

} // namespace

TEST_CASE("Background job: runs on another thread, taken once")
{
	BackgroundJob job;
	std::thread::id id;
	CHECK_FALSE(job.take());
	REQUIRE(job.start([&] { id = std::this_thread::get_id(); }));
	REQUIRE(take_within(job, 2000ms));
	CHECK(id != std::this_thread::get_id());
	CHECK(id != std::thread::id{});
	CHECK_FALSE(job.take());
}

TEST_CASE("Background job: starting one doesn't wait for it, and there's one at a time")
{
	BackgroundJob job;
	std::atomic<bool> go{false};
	const auto t = std::chrono::steady_clock::now();
	REQUIRE(job.start([&] {
		while (!go) {
			std::this_thread::sleep_for(1ms);
		}
	}));
	CHECK(std::chrono::steady_clock::now() - t < 100ms);
	CHECK_FALSE(job.take());
	CHECK_FALSE(job.start([] {}));
	go = true;
	REQUIRE(take_within(job, 2000ms));
	REQUIRE(job.start([] {}));
	CHECK(take_within(job, 2000ms));
}

TEST_CASE("Background job: a finished job's data isn't overwritten before it's taken")
{
	BackgroundJob job;
	std::atomic<bool> done{false};
	int result = 0;
	REQUIRE(job.start([&] {
		result = 1;
		done = true;
	}));
	while (!done) {
		std::this_thread::sleep_for(100us);
	}
	std::this_thread::sleep_for(5ms);
	CHECK_FALSE(job.start([&] { result = 2; }));
	REQUIRE(job.take());
	CHECK(result == 1);
}

TEST_CASE("Background job: discarding waits, and forgets")
{
	BackgroundJob job;
	std::atomic<bool> ended{false};
	REQUIRE(job.start([&] {
		std::this_thread::sleep_for(20ms);
		ended = true;
	}));
	job.discard();
	CHECK(ended);
	CHECK_FALSE(job.take());
	job.discard(); // nothing there
	REQUIRE(job.start([] {}));
	CHECK(take_within(job, 2000ms));
}

TEST_CASE("Background job: a job that throws is done, and the next one runs")
{
	BackgroundJob job;
	REQUIRE(job.start([] { throw std::runtime_error("no"); }));
	REQUIRE(take_within(job, 2000ms));
	bool ran = false;
	REQUIRE(job.start([&] { ran = true; }));
	REQUIRE(take_within(job, 2000ms));
	CHECK(ran);
}

TEST_CASE("Background job: ending waits for the running job, whose data then may go")
{
	for (int i = 0; i < 200; i++) {
		auto data = std::make_unique<std::vector<int>>(1000, 0);
		{
			BackgroundJob job;
			REQUIRE(job.start([&] {
				for (int &x : *data) {
					x++;
				}
			}));
			if (i % 3 == 0) {
				std::this_thread::sleep_for(50us);
			}
		}
		CHECK((*data)[999] == 1);
		data.reset();
	}
	BackgroundJob unused;
	BackgroundJob stopped;
	stopped.stop();
	stopped.stop();
	CHECK_FALSE(stopped.start([] {}));
}

TEST_CASE("Background job: many rounds, each result once, and intact")
{
	BackgroundJob job;
	std::vector<int> data(256, 0);
	int taken = 0, started = 0, bad = 0;
	for (int i = 0; i < 20000; i++) {
		if (job.take()) {
			taken++;
			for (int x : data) {
				bad += x != data[0];
			}
		}
		if (i % 97 == 0) {
			job.discard();
			taken = started;
		}
		if (job.start([&data, i] {
			    for (int &x : data) {
				    x = i;
			    }
		    })) {
			started++;
		}
	}
	job.discard();
	CHECK(bad == 0);
	CHECK(started > 200);
	CHECK(taken <= started);
}
