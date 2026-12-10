// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the driver's own log file (ovrn_driver_log.hpp): Monado's lines in Monado's format.
 */
#include "ovrn_driver_log.hpp"

#include "catch_amalgamated.hpp"

#include <dirent.h>
#include <fstream>
#include <unistd.h>

using namespace ovrn;

namespace {

std::string
format_line(enum u_logging_level level, const char *func, const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	std::string s = driver_log_format(level, func, fmt, args);
	va_end(args);
	return s;
}

std::string
read_all(const std::string &path)
{
	std::ifstream f(path);
	return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("driver log: lines as Monado prints them (what the start script's summary reads)")
{
	CHECK(format_line(U_LOGGING_INFO, "diag_maybe_report", "Tracker report device %d: accepted %u", 0, 600u) ==
	      " INFO [diag_maybe_report] Tracker report device 0: accepted 600");
	CHECK(format_line(U_LOGGING_WARN, "f", "x") == " WARN [f] x");
	CHECK(format_line(U_LOGGING_ERROR, "f", "x\n") == "ERROR [f] x");
	CHECK(format_line(U_LOGGING_DEBUG, "f", "x") == "DEBUG [f] x");
	CHECK(format_line(U_LOGGING_RAW, "f", "raw") == "raw");
}

TEST_CASE("driver log: no dir, no file; a dir gets driver-<stamp>.log with every line until stopped")
{
	DriverLog none;
	CHECK_FALSE(none.start(nullptr, nullptr));
	CHECK_FALSE(none.start("", nullptr));
	CHECK_FALSE(none.start("/nonexistent/driverkit-logs", nullptr));

	char dir[] = "/tmp/ovrn-driver-log-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	std::string path;
	{
		DriverLog log;
		REQUIRE(log.start(dir, &path));
		CHECK(path.find(std::string(dir) + "/driver-") == 0);
		CHECK(path.size() == strlen(dir) + strlen("/driver-YYYYmmdd-HHMMSS.log"));
		CHECK_FALSE(log.start(dir, nullptr)); // one file per driver
		U_LOG_IFL_I(U_LOGGING_INFO, "Lost by the tracker for %.1fs", 0.5);
		U_LOG_IFL_W(U_LOGGING_INFO, "Dropping slow sample %d", 2);
		// Flushed per line: there before stop.
		const std::string so_far = read_all(path);
		CHECK(so_far.find(" INFO [") != std::string::npos);
		CHECK(so_far.find("] Lost by the tracker for 0.5s\n") != std::string::npos);
		CHECK(so_far.find(" WARN [") != std::string::npos);
		log.stop();
		U_LOG_IFL_I(U_LOGGING_INFO, "after stop");
	}
	const std::string all = read_all(path);
	CHECK(all.find("after stop") == std::string::npos);
	unlink(path.c_str());
	rmdir(dir);
}
