// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the Windows parts of the SteamVR driver: the display's EDID, OpenVR's struct layout, replacing a
 *         file, timers, and what is off on Windows. No headset, display or SteamVR is needed or touched.
 */
#include "ovrn_test_windows.hpp"

#include "openvr_driver.h"
#include "os/os_rename.h"
#include "ovrn_display_edid_windows.hpp"
#include "ovrn_timer_windows.hpp"

#include "catch_amalgamated.hpp"

#include <dlfcn.h>

#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace ovrn;

/*
 * OpenVR packs these to 4 on Linux and to 8 on Windows. Written out so that a change of the header or of the compiler's
 * packing shows here and not in SteamVR.
 */
static_assert(offsetof(vr::VREvent_t, data) == 16);
static_assert(alignof(vr::VREvent_t) == 8);
static_assert(offsetof(vr::VRControllerState001_t, ulButtonPressed) == 8);
static_assert(offsetof(vr::Compositor_FrameTiming, m_flSystemTimeInSeconds) % 8 == 0);
// Not packed by system: the same as on Linux.
static_assert(offsetof(vr::DriverPose_t, qWorldFromDriverRotation) == 8);
static_assert(offsetof(vr::CameraVideoStreamFrame_t, m_flReferenceCamSyncTime) == 56);

namespace {

void
checksum(std::vector<uint8_t> &e, size_t block)
{
	uint8_t sum = 0;
	for (size_t i = 0; i < 127; i++) {
		sum = (uint8_t)(sum + e[block * 128 + i]);
	}
	e[block * 128 + 127] = (uint8_t)(0 - sum);
}

//! 18 bytes with only what's read: a pixel clock and the size.
void
timing(uint8_t *t, uint32_t w, uint32_t h)
{
	t[0] = 1;
	t[2] = (uint8_t)w;
	t[4] = (uint8_t)((w >> 8) << 4);
	t[5] = (uint8_t)h;
	t[7] = (uint8_t)((h >> 8) << 4);
}

std::vector<uint8_t>
display(uint16_t vendor, uint16_t product, uint32_t w, uint32_t h, bool in_extension = false)
{
	std::vector<uint8_t> e(in_extension ? 256 : 128);
	for (int i = 1; i < 7; i++) {
		e[i] = 0xff;
	}
	e[8] = (uint8_t)vendor;
	e[9] = (uint8_t)(vendor >> 8);
	e[10] = (uint8_t)product;
	e[11] = (uint8_t)(product >> 8);
	if (in_extension) {
		e[126] = 1;
		e[128] = 0x02;
		e[130] = 4 + 8; // after 8 bytes of data blocks
		timing(&e[128 + 12], w, h);
		checksum(e, 1);
	} else {
		timing(&e[54], w, h);
	}
	checksum(e, 0);
	return e;
}

std::string
text(const std::string &path)
{
	std::ifstream f(path);
	return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("edid: the headset's numbers as SteamVR writes them")
{
	// The three letters S, N, Y in 5 bits each, big-endian in the EDID: 4D D9.
	std::vector<uint8_t> e = display(edid::kVendorSony, edid::kProductPsvr2, 4000, 2040);
	CHECK(e[8] == 0x4d);
	CHECK(e[9] == 0xd9);
	CHECK((((e[8] << 8 | e[9]) >> 10) & 31) + 'A' - 1 == 'S');
	CHECK((((e[8] << 8 | e[9]) >> 5) & 31) + 'A' - 1 == 'N');
	CHECK(((e[8] << 8 | e[9]) & 31) + 'A' - 1 == 'Y');
	edid::Ids ids;
	REQUIRE(edid::parse(e.data(), e.size(), &ids));
	CHECK(ids.vendor == 0xD94D);
	CHECK(ids.product == 0xC207);
	CHECK(ids.headset_size);
}

TEST_CASE("edid: what isn't one is refused")
{
	edid::Ids ids;
	std::vector<uint8_t> e = display(edid::kVendorSony, edid::kProductPsvr2, 4000, 2040);
	CHECK_FALSE(edid::parse(nullptr, 0, &ids));
	CHECK_FALSE(edid::parse(e.data(), 127, &ids));
	std::vector<uint8_t> wrong = e;
	wrong[20] ^= 1; // the checksum
	CHECK_FALSE(edid::parse(wrong.data(), wrong.size(), &ids));
	wrong = e;
	wrong[0] = 1; // the header, with a right checksum
	checksum(wrong, 0);
	CHECK_FALSE(edid::parse(wrong.data(), wrong.size(), &ids));
	// An extension that starts its timings past its end, or is cut off, isn't read past.
	std::vector<uint8_t> ext = display(edid::kVendorSony, 1, 4000, 2040, true);
	ext[130] = 250;
	CHECK(edid::parse(ext.data(), ext.size(), &ids));
	CHECK_FALSE(ids.headset_size);
	CHECK(edid::parse(ext.data(), 200, &ids));
}

TEST_CASE("edid: the headset among other displays, and none")
{
	const auto desk = display(0xAC10, 0xA0B1, 3840, 2160), tv = display(edid::kVendorSony, 0x1234, 3840, 2160);
	const auto known = display(edid::kVendorSony, edid::kProductPsvr2, 4000, 2040);
	const auto other = display(edid::kVendorSony, 0xC300, 4000, 2040, true); // another panel of the same size
	const auto fake = display(0xAC10, edid::kProductPsvr2, 4000, 2040);
	edid::Ids ids;
	CHECK_FALSE(edid::pick({}, &ids));
	CHECK_FALSE(edid::pick({desk, tv, fake}, &ids));
	REQUIRE(edid::pick({desk, tv, other}, &ids));
	CHECK(ids.product == 0xC300);
	REQUIRE(edid::pick({other, desk, known}, &ids));
	CHECK(ids.product == edid::kProductPsvr2);
}

TEST_CASE("edid: this PC's displays are read, and without a headset the known numbers are given")
{
	for (const std::vector<uint8_t> &e : edid::readAll(true)) {
		edid::Ids ids;
		CHECK(edid::parse(e.data(), e.size(), &ids));
	}
	std::string source;
	const edid::Ids ids = edid::headset(&source);
	CHECK(ids.vendor == edid::kVendorSony);
	CHECK(ids.product != 0);
	CHECK_FALSE(source.empty());
	WARN("Vid=0x" << std::hex << ids.vendor << " Pid=0x" << ids.product << " " << source);
}

TEST_CASE("a file is replaced by renaming another over it")
{
	char dir[] = "/tmp/ovrn-windows-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string from = std::string(dir) + "/new", to = std::string(dir) + "/old";
	std::ofstream(from) << "new";
	std::ofstream(to) << "old";
	CHECK(XRT_RENAME(from.c_str(), to.c_str()) == 0);
	CHECK(text(to) == "new");
	CHECK(access(from.c_str(), F_OK) != 0);
	CHECK(XRT_RENAME(from.c_str(), to.c_str()) != 0); // nothing to rename: the old one stays
	CHECK(text(to) == "new");
	unlink(to.c_str());
	rmdir(dir);
}

TEST_CASE("timers: sleeping to a 1 ms grid, and vrserver's own settings put back")
{
	PROCESS_POWER_THROTTLING_STATE before = {}, during = {}, after = {};
	before.Version = during.Version = after.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	const auto read = [](PROCESS_POWER_THROTTLING_STATE *s) {
		return GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, s, sizeof(*s)) != 0;
	};
	const bool known = read(&before);
	TimerResolution timers;
	timers.begin();
	timers.begin(); // once is enough
	if (known) {
		REQUIRE(read(&during));
		CHECK((during.StateMask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION) == 0);
	}
	{
		SleepUntil sleep_until;
		const int64_t start = os_monotonic_get_ns();
		int early = 0;
		for (int i = 1; i <= 200; i++) {
			sleep_until(start + i * 1000000LL);
			early += os_monotonic_get_ns() < start + i * 1000000LL - 200000 ? 1 : 0;
		}
		const double took = (os_monotonic_get_ns() - start) / 1e6;
		CHECK(early == 0);
		CHECK(took >= 199.0);
		CHECK(took < 260.0); // 15.6 ms wake-ups would still end here: the mean below is what tells
		int64_t late = 0;
		for (int i = 0; i < 50; i++) {
			const int64_t at = os_monotonic_get_ns() + 1000000;
			sleep_until(at);
			late += os_monotonic_get_ns() - at;
		}
		WARN("woken on average " << late / 50 / 1000 << " us late");
		CHECK(late / 50 < 5000000);
	}
	timers.end();
	timers.end();
	if (known) {
		REQUIRE(read(&after));
		CHECK(after.ControlMask == before.ControlMask);
		CHECK(after.StateMask == before.StateMask);
	}
}

TEST_CASE("the driver's own folder is found from an address in it")
{
	Dl_info info = {};
	REQUIRE(dladdr(reinterpret_cast<const void *>(&text), &info) != 0);
	const std::string path = info.dli_fname;
	CHECK(path.find('\\') == std::string::npos);
	CHECK(path.find("/tests_ovrn_windows.exe") != std::string::npos);
}

TEST_CASE("settings: direct mode stays off and says so, SteamVR's unpublished parts are asked for")
{
	setenv("LOCALAPPDATA", "/nonexistent-ovrn-test", 1);
	std::string source;
	unsetenv("OVRN_DIRECT_MODE");
	CHECK_FALSE(direct_mode_wanted(&source));
	CHECK(source == "DriverKit's setting");
	setenv("OVRN_DIRECT_MODE", "1", 1);
	CHECK_FALSE(direct_mode_wanted(&source));
	CHECK(source == "it's on, but not available on Windows yet");
	setenv("OVRN_DIRECT_MODE", "0", 1);
	CHECK_FALSE(direct_mode_wanted(&source));
	CHECK(source == "OVRN_DIRECT_MODE");
	unsetenv("OVRN_DIRECT_MODE");

	unsetenv("OVRN_STEAMVR_INTERNAL");
	CHECK_FALSE(steamvr_internal_wanted());
	setenv("OVRN_STEAMVR_INTERNAL", "1", 1);
	CHECK(steamvr_internal_wanted());
	setenv("OVRN_STEAMVR_INTERNAL", "0", 1);
	CHECK_FALSE(steamvr_internal_wanted());
	unsetenv("OVRN_STEAMVR_INTERNAL");
}
