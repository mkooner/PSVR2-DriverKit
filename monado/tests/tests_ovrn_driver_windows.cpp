// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: runs the built driver DLL against a fake SteamVR (ovrn_driver_harness, one mode after the other) and
 *         the hand renderer's snapshot, as processes of their own. They get a private settings folder from this test, also
 *         when it isn't started by the test runner. SteamVR isn't started or looked for.
 */
#include "xrt/xrt_windows.h"

#include "catch_amalgamated.hpp"
#include "ovrn_test_windows.hpp"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

/*!
 * The settings folder of this test and all it starts: a new one, never the player's (whose eye calibration, rooms, settings
 * and SteamVR's list of drivers are found through %LOCALAPPDATA%). Without one it throws, and nothing here runs.
 */
const std::string &
private_settings()
{
	static const std::string made = [] {
		char temp[MAX_PATH] = "";
		const DWORD n = GetTempPathA(sizeof(temp), temp);
		std::string dir = std::string(temp, n < sizeof(temp) ? n : 0) + "ovrn-driver-windows-XXXXXX";
		if (mkdtemp(dir.data()) == nullptr || setenv("LOCALAPPDATA", dir.c_str(), 1) != 0) {
			return std::string();
		}
		return dir;
	}();
	const char *now = getenv("LOCALAPPDATA");
	if (made.empty() || now == nullptr || made != now) {
		throw std::runtime_error("no private settings folder for this test");
	}
	return made;
}

//! The exit code; -1: it didn't start, -2: it took too long.
long
run(const char *program, const std::string &arguments)
{
	private_settings();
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
	for (const char *mode : {"", "--predicted", "--late", "--hands", "--hands --loader-busy", "--refresh", "--brightness",
	                         "--see-through", "--camera-off", "--camera-noimages"}) {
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
	std::ifstream f("hands.ppm", std::ios::binary);
	std::string kind;
	int w = 0, h = 0, most = 0;
	REQUIRE(f >> kind >> w >> h >> most);
	f.get();
	REQUIRE((kind == "P6" && w == 2048 && h == 3072)); // 512 px: 4 pictures across, 6 down
	std::vector<unsigned char> px((size_t)w * h * 3);
	REQUIRE(f.read((char *)px.data(), (std::streamsize)px.size()));
	// A hand in each: something drawn over the grey squares (45 or 70), but not everywhere.
	for (int row = 0; row < 6; row++) {
		for (int col = 0; col < 4; col++) {
			int drawn = 0;
			for (int y = row * 512; y < (row + 1) * 512; y++) {
				for (int x = col * 512; x < (col + 1) * 512; x++) {
					const unsigned char *p = &px[((size_t)y * w + x) * 3];
					const int bare = (((x % 1024) / 32 + (y % 512) / 32) & 1) != 0 ? 70 : 45;
					drawn += p[0] != bare || p[1] != bare || p[2] != bare ? 1 : 0;
				}
			}
			INFO("row " << row << ", picture " << col << ": " << drawn * 100 / (512 * 512) << " % drawn");
			CHECK(drawn > 512 * 512 / 20);
			CHECK(drawn < 512 * 512 / 2);
		}
	}
}

#ifdef OVRN_EYE_CALIBRATION_PATH
/*
 * The player's eye calibration is put aside while a new one is measured. Asked to stop, or its console closed, the program
 * puts it back first; also when it hangs in the OpenXR runtime.
 */
TEST_CASE("eye calibration: stopped or closed, the player's calibration is back")
{
	const std::string dir = private_settings() + "/monado", file = dir + "/psvr2-eye-calibration.txt";
	CreateDirectoryA(dir.c_str(), nullptr);
	const auto text = [](const std::string &p) {
		std::ifstream f(p);
		return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	};
	struct Way
	{
		const char *mode;
		bool close; //!< the console's window, else Ctrl+C
	};
	for (const Way &way : {Way{"--test-stop", false}, Way{"--test-stop", true}, Way{"--test-hang", true}}) {
		INFO(way.mode << (way.close ? ", its console closed" : ", Ctrl+C"));
		std::ofstream(file) << "the player's";
		std::string line = std::string("\"") + OVRN_EYE_CALIBRATION_PATH + "\" " + way.mode;
		STARTUPINFOA si = {};
		si.cb = sizeof(si);
		si.dwFlags = STARTF_USESHOWWINDOW;
		si.wShowWindow = SW_HIDE;
		PROCESS_INFORMATION pi = {};
		REQUIRE(CreateProcessA(nullptr, line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi));
		for (int i = 0; i < 500 && GetFileAttributesA(file.c_str()) != INVALID_FILE_ATTRIBUTES; i++) {
			Sleep(10);
		}
		CHECK(GetFileAttributesA(file.c_str()) == INVALID_FILE_ATTRIBUTES); // aside
		// As DriverKit's scripts ask a program without a window: from its own console.
		FreeConsole();
		REQUIRE(AttachConsole(pi.dwProcessId));
		if (way.close) {
			PostMessageA(GetConsoleWindow(), WM_CLOSE, 0, 0);
		} else {
			SetConsoleCtrlHandler(nullptr, TRUE); // not this program
			GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0);
		}
		FreeConsole();
		const DWORD ended = WaitForSingleObject(pi.hProcess, 10000);
		if (ended != WAIT_OBJECT_0) {
			TerminateProcess(pi.hProcess, 1);
		}
		CHECK(ended == WAIT_OBJECT_0);
		CHECK(text(file) == "the player's");
		CHECK(GetFileAttributesA((file + ".before").c_str()) == INVALID_FILE_ATTRIBUTES);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	}
	DeleteFileA(file.c_str());
	RemoveDirectoryA(dir.c_str());
}
#endif
