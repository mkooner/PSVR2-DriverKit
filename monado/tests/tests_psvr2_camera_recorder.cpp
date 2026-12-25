// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The PS VR2 camera recorder: what goes in comes back out of the file, with its time and head pose, and it ends by itself.
 */
#include "psvr2_camera_recorder.h"
#include "os/os_time.h"
#include "util/u_logging.h"

#include "catch_amalgamated.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstdarg>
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
	//! How many whole records a reader finds: like the replay tools it stops at a torn one.
	int
	whole() const
	{
		std::ifstream f(path, std::ios::binary);
		const std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
		int n = 0;
		for (size_t at = 8; at + 16 <= b.size(); n++) {
			at += 16 + (size_t)get<uint32_t>(b, at + 8);
			if (at > b.size()) {
				break;
			}
		}
		return n;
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

namespace {

//! The drive's stand-in: what it does to every transfer, and what it was asked. The recorder's writer thread uses it.
struct Drive
{
	decltype(::psvr2_camera_recorder_drive) before = ::psvr2_camera_recorder_drive;
	static inline int transfers, stuck_at, full_at, flush_fails_at, writes_after_end;
	static inline int64_t each_ns, stuck_ns;
	static inline std::vector<long> flushed; //!< the file's size at every flush
	static inline std::vector<std::string> said;

	Drive()
	{
		transfers = stuck_at = full_at = flush_fails_at = writes_after_end = 0;
		each_ns = stuck_ns = 0;
		flushed.clear();
		said.clear();
		::psvr2_camera_recorder_drive = {write, flush, 1 << 30, 0};
		u_log_set_sink(
		    [](const char *, int, const char *, u_logging_level, const char *format, va_list args, void *) {
			    char s[512];
			    vsnprintf(s, sizeof(s), format, args);
			    if (strstr(s, "stopped") != nullptr) {
				    said.push_back(s);
			    }
		    },
		    nullptr);
	}
	~Drive()
	{
		u_log_set_sink(nullptr, nullptr);
		::psvr2_camera_recorder_drive = before;
	}
	static size_t
	write(const void *data, size_t size, size_t count, FILE *f)
	{
		writes_after_end += full_at != 0 && transfers >= full_at;
		if (count > 1) { // a transfer's bytes
			transfers++;
			os_nanosleep(transfers == stuck_at ? stuck_ns : each_ns);
			if (transfers == full_at) {
				return fwrite(data, size, count / 2, f);
			}
		}
		return fwrite(data, size, count, f);
	}
	static int
	flush(FILE *f)
	{
		flushed.push_back(ftell(f));
		return (int)flushed.size() == flush_fails_at ? -1 : fflush(f);
	}
};

//! Offers @p n transfers of 4096 bytes, one a ms or all at once; returns the longest a push took, in ms.
double
offer(psvr2_camera_recorder *rec, int n, bool at_once = false)
{
	int64_t longest = 0;
	for (int i = 1; i <= n; i++) {
		const std::vector<uint8_t> data(4096, (uint8_t)i);
		const psvr2_camera_note note = {};
		const int64_t t = os_monotonic_get_ns();
		psvr2_camera_recorder_push(rec, i * 1000000, data.data(), data.size(), &note);
		longest = std::max(longest, os_monotonic_get_ns() - t);
		if (!at_once) {
			os_nanosleep(1000000);
		}
	}
	return longest / 1e6;
}

constexpr long RECORD = 16 + 4096;

} // namespace

TEST_CASE("camera recorder: the file, byte for byte, however often it's flushed")
{
	const bool often = GENERATE(false, true);
	Files files;
	const auto before = ::psvr2_camera_recorder_drive;
	if (often) {
		::psvr2_camera_recorder_drive.flush_bytes = 10000; // with this system's own flush
	}
	psvr2_camera_recorder *rec = psvr2_camera_recorder_create(files.path.c_str(), 0.0f, 4096, 0.0f);
	REQUIRE(rec != nullptr);
	offer(rec, 30);
	psvr2_camera_recorder_destroy(&rec);
	::psvr2_camera_recorder_drive = before;

	std::string want("PV2C\1\0\0\0", 8);
	for (uint64_t i = 1; i <= 30; i++) {
		const uint64_t host = i * 1000000;
		const uint32_t rest[2] = {4096, 0};
		want.append((const char *)&host, 8).append((const char *)rest, 8).append(4096, (char)i);
	}
	std::ifstream f(files.path, std::ios::binary);
	CHECK(std::string((std::istreambuf_iterator<char>(f)), {}) == want);
	CHECK(files.lines().size() == 30);
}

TEST_CASE("camera recorder: flushed each time enough is written")
{
	Files files;
	Drive drive;
	::psvr2_camera_recorder_drive.flush_bytes = 10000;
	psvr2_camera_recorder *rec = psvr2_camera_recorder_create(files.path.c_str(), 0.0f, 4096, 0.0f);
	REQUIRE(rec != nullptr);
	offer(rec, 10);
	psvr2_camera_recorder_destroy(&rec);
	CHECK(Drive::flushed == std::vector<long>{8 + 3 * RECORD, 8 + 6 * RECORD, 8 + 9 * RECORD});
	CHECK(files.records().size() == 10);
	CHECK(Drive::said.empty());
}

TEST_CASE("camera recorder: a drive that's stuck ends the recording, and nobody waits for it")
{
	Files files;
	Drive drive;
	Drive::stuck_at = 3;
	Drive::stuck_ns = 400 * 1000000LL;
	::psvr2_camera_recorder_drive.max_behind_ns = 100 * 1000000LL;
	psvr2_camera_recorder *rec = psvr2_camera_recorder_create(files.path.c_str(), 0.0f, 4096, 0.0f);
	REQUIRE(rec != nullptr);
	CHECK(offer(rec, 60) < 200.0); // it's stuck for 400
	psvr2_camera_recorder_destroy(&rec);
	CHECK(files.records().size() == 3); // the one it was stuck on is whole, what waited behind it isn't written
	CHECK(files.lines().size() == 3);
	REQUIRE(Drive::said.size() == 1);
	CHECK(Drive::said[0].find("behind") != std::string::npos);
	CHECK(Drive::said[0].find("3 transfers") != std::string::npos);
}

TEST_CASE("camera recorder: a drive that's too slow ends the recording, by time or by a full ring")
{
	const bool by_time = GENERATE(true, false);
	Files files;
	Drive drive;
	Drive::each_ns = 10 * 1000000LL;
	::psvr2_camera_recorder_drive.max_behind_ns = (by_time ? 100 : 100000) * 1000000LL;
	psvr2_camera_recorder *rec = psvr2_camera_recorder_create(files.path.c_str(), 0.0f, 4096, 0.0f);
	REQUIRE(rec != nullptr);
	offer(rec, by_time ? 60 : 400, true);
	psvr2_camera_recorder_destroy(&rec);
	const auto r = files.records();
	CHECK(r.size() > 0);
	CHECK(r.size() < 30);
	for (size_t i = 0; i < r.size(); i++) {
		CHECK(r[i].first == (i + 1) * 1000000); // no hole
	}
	CHECK(files.lines().size() == r.size());
	CHECK(Drive::said.size() == 1);
}

TEST_CASE("camera recorder: a drive that takes no more ends the recording")
{
	const bool in_flush = GENERATE(false, true);
	Files files;
	Drive drive;
	(in_flush ? Drive::flush_fails_at : Drive::full_at) = in_flush ? 1 : 4;
	::psvr2_camera_recorder_drive.flush_bytes = 4 * RECORD;
	psvr2_camera_recorder *rec = psvr2_camera_recorder_create(files.path.c_str(), 0.0f, 4096, 0.0f);
	REQUIRE(rec != nullptr);
	offer(rec, 30);
	psvr2_camera_recorder_destroy(&rec);
	CHECK(files.whole() == 3 + in_flush);
	CHECK(files.lines().size() == 3);
	CHECK(Drive::transfers == 4);
	CHECK(Drive::writes_after_end == 0);
	REQUIRE(Drive::said.size() == 1);
	CHECK(Drive::said[0].find("full?") != std::string::npos);
}

TEST_CASE("camera recorder: only Windows is flushed for, and only there a slow drive ends it")
{
	const auto &d = ::psvr2_camera_recorder_drive;
#ifdef XRT_OS_WINDOWS
	CHECK(d.flush != nullptr);
	CHECK(d.flush_bytes <= 4u << 20);
	CHECK(d.max_behind_ns > 0);
	CHECK(d.max_behind_ns <= 1000000000); // SteamVR ends itself when a log line takes 11 s
#else
	CHECK(d.flush == nullptr);
	CHECK(d.max_behind_ns == 0);
#endif
}
