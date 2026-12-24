// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: runs the built driver DLL against a fake SteamVR (ovrn_driver_harness, one mode after the other) and
 *         the hand renderer's snapshot, as processes of their own: under the test runner they get this test's private
 *         profile folders. SteamVR isn't started or looked for.
 */
#include "xrt/xrt_windows.h"

#include "catch_amalgamated.hpp"

#include <fstream>
#include <string>

namespace {

//! The exit code; -1: it didn't start, -2: it took too long.
long
run(const char *program, const std::string &arguments)
{
	std::string line = std::string("\"") + program + "\"" + (arguments.empty() ? "" : " ") + arguments;
	STARTUPINFOA si = {};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
		return -1;
	}
	DWORD code = 0;
	if (WaitForSingleObject(pi.hProcess, 240000) != WAIT_OBJECT_0) {
		TerminateProcess(pi.hProcess, 1);
		code = (DWORD)-2;
	} else {
		GetExitCodeProcess(pi.hProcess, &code);
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return (long)code;
}

} // namespace

TEST_CASE("the driver DLL against a fake SteamVR, with the driver's own simulated headset")
{
	for (const char *mode : {"", "--predicted", "--late", "--hands", "--refresh", "--brightness", "--see-through",
	                         "--camera-off", "--camera-noimages"}) {
		INFO("ovrn_driver_harness " << mode);
		CHECK(run(OVRN_HARNESS_PATH, mode) == 0);
	}
}

/*
 * Hidden, run with "[monado]": the headset is simulated, but Monado's prober asks Windows for the Sense controllers first
 * (paired ones are listed even when they're off).
 */
TEST_CASE("the driver DLL against a fake SteamVR, with Monado's simulated headset", "[.][monado]")
{
	for (const char *mode : {"--monado", "--room"}) {
		INFO("ovrn_driver_harness " << mode);
		CHECK(run(OVRN_HARNESS_PATH, mode) == 0);
	}
}

TEST_CASE("the hand renderer draws on this PC's GPU (its snapshot, without SteamVR)")
{
	REQUIRE(run(OVRN_HAND_VIEW_PATH, "--snapshot hands.ppm") == 0);
	std::ifstream f("hands.ppm", std::ios::binary | std::ios::ate);
	REQUIRE(f);
	CHECK((long long)f.tellg() > 2048LL * 3072 * 3); // 512 px: 4 pictures across, 6 down
}
