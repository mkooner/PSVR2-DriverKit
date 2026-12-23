// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The PS VR2 camera recorder: what goes in comes back out of the file, with its time and head pose, and it ends by itself.
 */
#include "psvr2_camera_recorder.h"
#include "os/os_time.h"

#include "catch_amalgamated.hpp"

#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Files
{
	std::string path = "/tmp/tests_psvr2_camera_recorder_" + std::to_string(getpid()) + ".pv2c", notes = path + ".head.csv";
	~Files()
	{
		std::remove(path.c_str());
		std::remove(notes.c_str());
	}
	template <typename T>
	static T
	get(const std::vector<char> &b, size_t at)
	{
		T v;
		REQUIRE(at + sizeof(v) <= b.size());
		memcpy(&v, &b[at], sizeof(v));
		return v;
	}
	//! The records' arrival times and sizes; every byte of a transfer has to be the low byte of its number.
	std::vector<std::pair<uint64_t, uint32_t>>
	records() const
	{
		std::ifstream f(path, std::ios::binary);
		const std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
		REQUIRE(b.size() >= 8);
		CHECK(memcmp(b.data(), "PV2C", 4) == 0);
		std::vector<std::pair<uint64_t, uint32_t>> r;
		for (size_t at = 8; at < b.size();) {
			const uint64_t host = get<uint64_t>(b, at);
			const uint32_t len = get<uint32_t>(b, at + 8);
			CHECK(get<uint32_t>(b, at + 12) == 0); // none dropped
			REQUIRE(at + 16 + len <= b.size());
			const std::vector<char> want(len, (char)(host / 1000000));
			CHECK(memcmp(&b[at + 16], want.data(), len) == 0);
			r.push_back({host, len});
			at += 16 + len;
		}
		return r;
	}
	std::vector<std::vector<double>>
	lines() const
	{
		std::ifstream f(notes);
		std::vector<std::vector<double>> r;
		for (std::string l; std::getline(f, l);) {
			r.emplace_back();
			std::stringstream s(l);
			for (std::string v; std::getline(s, v, ',');) {
				r.back().push_back(std::stod(v));
			}
		}
		return r;
	}
};

} // namespace

TEST_CASE("camera recorder: both pairs of every moment, each with its time and the head's place")
{
	Files files;
	psvr2_camera_recorder *rec = psvr2_camera_recorder_create(files.path.c_str(), 0.0f, 4096, 0.0f);
	REQUIRE(rec != nullptr);
	for (int i = 1; i <= 100; i++) { // two arrive together
		const std::vector<uint8_t> data(i % 2 ? 4096 : 1000, (uint8_t)i);
		psvr2_camera_note n = {};
		n.exposure_ns = i * 1000000 - 500;
		n.head = {{0, 0, 0, 1}, {i * 0.01f, 1.6f, 0}};
		n.before_ns = i > 1 ? (i - 1) * 1000000 - 500 : 0;
		n.head_before = {{0, 0, 0, 1}, {(i - 1) * 0.01f, 1.65f, 0}};
		psvr2_camera_recorder_push(rec, i * 1000000, data.data(), data.size(), &n);
		if (i % 2 == 0) {
			os_nanosleep(200000);
		}
	}
	psvr2_camera_recorder_destroy(&rec);
	CHECK(rec == nullptr);
	const auto r = files.records();
	const auto l = files.lines();
	REQUIRE(r.size() == 100);
	REQUIRE(l.size() == 100);
	for (int i = 1; i <= 100; i++) {
		CAPTURE(i);
		CHECK(r[i - 1].first == (uint64_t)i * 1000000);
		CHECK(r[i - 1].second == (i % 2 ? 4096u : 1000u));
		REQUIRE(l[i - 1].size() == 17);
		CHECK(l[i - 1][0] == i * 1000000);
		CHECK(l[i - 1][1] == i * 1000000 - 500);
		CHECK(l[i - 1][2] == Catch::Approx(i * 0.01));
		CHECK(l[i - 1][9] == (i > 1 ? (i - 1) * 1000000 - 500 : 0));
		CHECK(l[i - 1][11] == Catch::Approx(1.65));
	}
}

TEST_CASE("camera recorder: ends after its time, and writes no notes when there are none")
{
	Files files;
	psvr2_camera_recorder *rec = psvr2_camera_recorder_create(files.path.c_str(), 0.0f, 64, 0.05f);
	REQUIRE(rec != nullptr);
	for (int i = 1; i <= 100; i++) { // 1 ms apart
		const std::vector<uint8_t> data(64, (uint8_t)i);
		psvr2_camera_recorder_push(rec, i * 1000000, data.data(), data.size(), nullptr);
		os_nanosleep(20000);
	}
	psvr2_camera_recorder_destroy(&rec);
	CHECK(files.records().size() == 51);
	CHECK(files.lines().empty());
}
