// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode on Windows: which display is the PS VR2's, taking it, and the refresh rate. Needs no headset and
 * touches no display.
 */
#include "catch_amalgamated.hpp"

#include "comp_window_direct_fake.h"

#include "util/u_logging.h"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Log
{
	std::string text;

	Log()
	{
		u_log_set_sink(
		    [](const char *, int, const char *, enum u_logging_level, const char *format, va_list args, void *data) {
			    char line[2048];
			    vsnprintf(line, sizeof(line), format, args);
			    ((Log *)data)->text += std::string(line) + "\n";
		    },
		    this);
	}
	~Log()
	{
		u_log_set_sink(nullptr, nullptr);
	}
	bool
	has(const char *part) const
	{
		return text.find(part) != std::string::npos;
	}
	int
	count(const std::string &part) const
	{
		int n = 0;
		for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
			n++;
		}
		return n;
	}
};

//! The first 12 bytes of a display's EDID, all that counts.
mswin_headset_display
make_display(uint8_t maker_1, uint8_t maker_2, uint8_t product_low, uint8_t product_high, uint32_t target_id)
{
	mswin_headset_display d = {};
	const uint8_t edid[12] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, maker_1, maker_2, product_low, product_high};
	memcpy(d.edid, edid, sizeof(edid));
	d.edid_size = 128;
	d.target_id = target_id;
	d.connected = true;
	d.adapter_luid[0] = 7;
	return d;
}

mswin_headset_display
make_headset(uint32_t target_id = 45317)
{
	mswin_headset_display d = make_display(0x4d, 0xd9, 0x07, 0xc2, target_id);
	d.usage = MSWIN_HEADSET_USAGE_HEADSET;
	return d;
}

//! The LG that the desktop is on.
mswin_headset_display
make_monitor()
{
	return make_display(0x1e, 0x6d, 0x07, 0x77, 45313);
}

int
choose(const std::vector<mswin_headset_display> &displays)
{
	return mswin_headset_choose(displays.data(), (uint32_t)displays.size());
}

fake_driver
make_driver()
{
	fake_driver driver = {};
	driver.has_extension = true;
	driver.luid[0] = 7;
	driver.target_id = 45317;
	return driver;
}

// Like the PS VR2's: full size at two rates, and small ones.
const fake_mode ALL_MODES[] = {
    {1920, 1080, 60000}, {4000, 2040, 119880}, {4000, 2040, 89910}, {1920, 1080, 120000},
};

} // namespace

TEST_CASE("the PS VR2 is found by its EDID")
{
	CHECK(choose({make_headset()}) == 0);
	// Whatever the desktop thinks of it, and wherever it is in the list.
	CHECK(choose({make_monitor(), make_headset()}) == 1);
	CHECK(choose({make_headset(), make_monitor()}) == 0);
	mswin_headset_display on_desktop = make_headset();
	on_desktop.usage = MSWIN_HEADSET_USAGE_DESKTOP;
	CHECK(choose({make_monitor(), on_desktop}) == 1);
	// With the maker that windows/headset-display.ps1 gives it.
	CHECK(choose({make_monitor(), make_display(0x62, 0x54, 0x07, 0xc2, 45317)}) == 1);
}

TEST_CASE("nothing else is taken for the PS VR2")
{
	CHECK(choose({}) == -1);
	CHECK(choose({make_monitor()}) == -1);

	// Another Sony display, and the same product number from another maker.
	CHECK(choose({make_display(0x4d, 0xd9, 0x08, 0xc2, 1)}) == -1);
	CHECK(choose({make_display(0x1e, 0x6d, 0x07, 0xc2, 1)}) == -1);
	CHECK(choose({make_display(0x62, 0x54, 0x08, 0xc2, 1)}) == -1);

	// Another headset.
	mswin_headset_display other = make_display(0x59, 0x36, 0x01, 0x00, 1);
	other.usage = MSWIN_HEADSET_USAGE_HEADSET;
	CHECK(choose({other}) == -1);

	mswin_headset_display unplugged = make_headset();
	unplugged.connected = false;
	CHECK(choose({unplugged}) == -1);
	CHECK(choose({unplugged, make_headset()}) == 1);

	mswin_headset_display no_edid = make_headset();
	no_edid.edid_size = 0;
	CHECK(choose({no_edid}) == -1);
	no_edid.edid_size = 11;
	CHECK(choose({no_edid}) == -1);
}

//! An EDID with one CTA-861 extension: a video block, then one of a vendor.
static std::vector<uint8_t>
make_edid(uint8_t a, uint8_t b, uint8_t c, uint8_t version)
{
	std::vector<uint8_t> edid(256);
	edid[126] = 1;
	uint8_t *cta = edid.data() + 128;
	const uint8_t start[] = {0x02, 0x03, 4 + 3 + 22, 0, /* video */ 0x42, 0x10, 0x04, /* vendor, 21 bytes */ 0x75, a, b, c, version};
	memcpy(cta, start, sizeof(start));
	return edid;
}

TEST_CASE("what the headset says itself, in Microsoft's block of its EDID")
{
	const auto read = [](const std::vector<uint8_t> &e) { return (int)mswin_headset_read_mark(e.data(), (uint32_t)e.size()); };

	CHECK(read(make_edid(0x5c, 0x12, 0xca, 1)) == 1);
	CHECK(read(make_edid(0x5c, 0x12, 0xca, 2)) == 2);
	CHECK(read(make_edid(0x5c, 0x12, 0xca, 3)) == 3);
	// HDMI's block isn't one, nor is one without any, nor one that is cut off.
	CHECK(read(make_edid(0x03, 0x0c, 0x00, 2)) == 0);
	CHECK(read(std::vector<uint8_t>(128)) == 0);
	CHECK(read({}) == 0);
	std::vector<uint8_t> cut = make_edid(0x5c, 0x12, 0xca, 2);
	cut.resize(200);
	CHECK(read(cut) == 0);
	std::vector<uint8_t> ends_early = make_edid(0x5c, 0x12, 0xca, 2);
	ends_early[128 + 2] = 9;
	CHECK(read(ends_early) == 0);
	// Another kind of extension with the same bytes.
	std::vector<uint8_t> other = make_edid(0x5c, 0x12, 0xca, 2);
	other[128] = 0x70;
	CHECK(read(other) == 0);
	// Garbage ends too.
	CHECK(read(std::vector<uint8_t>(512, 0x02)) == 0);
	CHECK(read(std::vector<uint8_t>(512, 0xff)) == 0);
}

TEST_CASE("the display in words, without its serial number")
{
	mswin_headset_display headset = make_headset();
	headset.mark = 2;
	// EDID bytes 12 to 15.
	const uint8_t serial[4] = {0x78, 0x56, 0x34, 0x12};
	memcpy(headset.edid + 12, serial, sizeof(serial));
	char text[256];
	mswin_headset_describe(&headset, text, sizeof(text));
	CHECK(std::string(text) == "SNY c207, output 45317 of graphics card 00000000:00000007, for Windows it's a headset, by "
	                           "itself a headset for other programs (mark 2)");

	headset.usage = MSWIN_HEADSET_USAGE_DESKTOP;
	headset.mark = 0;
	mswin_headset_describe(&headset, text, sizeof(text));
	CHECK(std::string(text).find("for Windows it's a monitor, by itself an ordinary monitor (mark 0)") != std::string::npos);
}

//! The real lists of this PC, read only, for a look at the log. Not run by itself.
TEST_CASE("this PC in the log", "[.][pc]")
{
	Log log;
	const auto start = std::chrono::steady_clock::now();
	mswin_headset_display headset = {};
	const mswin_headset_result result = mswin_headset_find(&headset);
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
	printf("%sresult %d after %d ms\n", log.text.c_str(), (int)result, (int)ms.count());
	CHECK(log.has("Graphics card "));
	CHECK(log.has("driver "));
	const std::string once = log.text;
	mswin_headset_find(&headset);
	CHECK(log.text == once);
}

TEST_CASE("taking the display")
{
	Log log;
	fake_driver driver = make_driver();
	const mswin_headset_display headset = make_headset();

	SECTION("at once")
	{
		CHECK(fake_take(&driver, &headset));
		CHECK(driver.asked_target_id == 45317);
		CHECK(driver.acquire_calls == 1);
	}
	SECTION("after it was busy for a moment")
	{
		driver.busy = 2;
		CHECK(fake_take(&driver, &headset));
		CHECK(driver.acquire_calls == 3);
	}
	SECTION("busy with an unknown error")
	{
		driver.busy = 2;
		driver.busy_unknown = true;
		CHECK(fake_take(&driver, &headset));
		CHECK(driver.acquire_calls == 3);
	}
	SECTION("busy for good: gives up soon and says why")
	{
		driver.busy = -1;
		const auto start = std::chrono::steady_clock::now();
		CHECK_FALSE(fake_take(&driver, &headset));
		CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(3));
		CHECK(log.has("couldn't be taken"));
		CHECK(log.has("SteamVR is closed"));
	}
	SECTION("the desktop has it")
	{
		driver.busy = -1;
		mswin_headset_display on_desktop = headset;
		on_desktop.usage = MSWIN_HEADSET_USAGE_DESKTOP;
		CHECK_FALSE(fake_take(&driver, &on_desktop));
		CHECK(log.has("monitor of the desktop"));
		CHECK(log.has("Remove display from desktop"));
		CHECK(log.has("update it with Sony's PlayStation VR2 App"));
		CHECK(log.has("vkAcquireWinrtDisplayNV: "));
		CHECK_FALSE(log.has("Restart the PC"));
	}
	SECTION("the desktop has it although the headset says what it is")
	{
		driver.busy = -1;
		mswin_headset_display on_desktop = headset;
		on_desktop.usage = MSWIN_HEADSET_USAGE_DESKTOP;
		on_desktop.mark = 2;
		CHECK_FALSE(fake_take(&driver, &on_desktop));
		CHECK(log.has("monitor of the desktop"));
		CHECK(log.has("Restart the PC"));
		CHECK_FALSE(log.has("PlayStation VR2 App"));
	}
	SECTION("the driver doesn't offer it")
	{
		driver.target_id = 1;
		CHECK_FALSE(fake_take(&driver, &headset));
		CHECK(driver.acquire_calls == 0);
		CHECK(log.has("doesn't give it to Vulkan"));
	}
	SECTION("a driver without the extension")
	{
		driver.has_extension = false;
		CHECK_FALSE(fake_take(&driver, &headset));
		CHECK(driver.acquire_calls == 0);
		CHECK(log.has("VK_NV_acquire_winrt_display"));
	}
	SECTION("on another graphics card")
	{
		driver.luid[0] = 8;
		CHECK_FALSE(fake_take(&driver, &headset));
		CHECK(driver.acquire_calls == 0);
		CHECK(log.has("another graphics card"));
		CHECK(log.has("Vulkan doesn't list that card"));
	}
	SECTION("on another graphics card that can be chosen")
	{
		driver.luid[0] = 5;
		driver.other_gpus = 2;
		CHECK_FALSE(fake_take(&driver, &headset));
		CHECK(driver.acquire_calls == 0);
		CHECK(log.has("XRT_COMPOSITOR_FORCE_GPU_INDEX=2 "));
	}
}

TEST_CASE("giving the display back")
{
	Log log;
	fake_driver driver = {};
	driver.has_extension = true;
	driver.modes = ALL_MODES;
	driver.mode_count = 4;
	driver.refresh_hz = 89.91;

	SECTION("after use, when nothing is on it any more")
	{
		CHECK(fake_run_target(&driver));
		CHECK(driver.chosen_mode == 2);
		CHECK(driver.release_calls == 1);
		// Else SteamVR can't take it afterwards.
		CHECK(driver.switch_off_calls == 1);
		CHECK(log.has("output is off"));
	}
	SECTION("its output stays on: says so")
	{
		driver.output = MSWIN_HEADSET_OUTPUT_UNKNOWN;
		CHECK(fake_run_target(&driver));
		CHECK(driver.switch_off_calls == 1);
		CHECK(log.has("may still be on"));
		CHECK_FALSE(log.has("output is off"));
	}
	SECTION("the headset was turned off meanwhile")
	{
		driver.output = MSWIN_HEADSET_OUTPUT_GONE;
		CHECK(fake_run_target(&driver));
		CHECK(driver.switch_off_calls == 1);
		CHECK_FALSE(log.has("may still be on"));
	}
	SECTION("no display plane")
	{
		driver.no_planes = true;
		CHECK_FALSE(fake_run_target(&driver));
		CHECK(log.has("no display plane"));
		CHECK(driver.chosen_mode == -1);
		CHECK(driver.release_calls == 1);
	}
	SECTION("no mode")
	{
		driver.mode_count = 0;
		CHECK_FALSE(fake_run_target(&driver));
		CHECK(driver.release_calls == 1);
	}
	SECTION("no surface")
	{
		driver.surface_fails = true;
		CHECK_FALSE(fake_run_target(&driver));
		CHECK(log.has("Failed to create surface"));
		CHECK(driver.release_calls == 1);
	}
	SECTION("not one that was never taken")
	{
		driver.busy = -1;
		CHECK_FALSE(fake_run_target(&driver));
		CHECK(driver.release_calls == 0);
		CHECK(driver.switch_off_calls == 0);
	}
	CHECK(driver.surfaces_alive == 0);
	CHECK_FALSE(driver.released_wrongly);
	CHECK_FALSE(driver.switched_off_wrongly);
}

namespace {

//! For fake_open_target.
fake_driver
make_open_driver()
{
	fake_driver driver = {};
	driver.has_extension = true;
	driver.modes = ALL_MODES;
	driver.mode_count = 4;
	driver.refresh_hz = 89.91;
	return driver;
}

} // namespace

TEST_CASE("pictures: only the renderer's own calls")
{
	Log log;
	fake_driver driver = make_open_driver();
	REQUIRE(fake_open_target(&driver));

	for (int i = 0; i < 3; i++) {
		CHECK(fake_draw());
	}
	// The wait is the renderer's, after each present. None is added.
	CHECK(std::string(driver.events) ==
	      "acquire submit present idle acquire submit present idle acquire submit present idle acquire ");
	CHECK(driver.release_calls == 0);

	fake_close_target();
	CHECK(driver.release_calls == 1);
	CHECK(log.count("Gave the PS VR2's display back") == 1);
	CHECK(driver.surfaces_alive == 0);
	CHECK(driver.swapchains_alive == 0);
	CHECK_FALSE(driver.released_wrongly);
	CHECK_FALSE(driver.drew_into_nothing);
}

TEST_CASE("the graphics card is lost: the display is given back at once")
{
	Log log;
	fake_driver driver = make_open_driver();
	REQUIRE(fake_open_target(&driver));
	std::string why = "The graphics card or its driver was reset";

	SECTION("at the renderer's submit: with the next picture, which isn't drawn")
	{
		CHECK(fake_draw());
		driver.lost_at = FAKE_LOST_AT_SUBMIT;
		CHECK(fake_draw());
		CHECK_FALSE(fake_draw());
	}
	SECTION("at the acquire after a picture")
	{
		CHECK(fake_draw());
		driver.lost_at = FAKE_LOST_AT_ACQUIRE;
		CHECK(fake_draw());
	}
	SECTION("at the acquire that a picture starts with: that one still has its images")
	{
		driver.lost_at = FAKE_LOST_AT_ACQUIRE;
		CHECK(fake_draw());
		CHECK(driver.release_calls == 0);
		CHECK_FALSE(fake_draw());
	}
	SECTION("at present")
	{
		CHECK(fake_draw());
		driver.lost_at = FAKE_LOST_AT_PRESENT;
		CHECK(fake_draw());
	}
	SECTION("Vulkan doesn't say it, but no picture is finished any more: no reset is claimed")
	{
		CHECK(fake_draw());
		driver.submit_fails = true;
		int more = 0;
		while (more < 100 && fake_draw()) {
			more++;
		}
		CHECK(more == 10);
		why = "The last 10 pictures for the PS VR2 couldn't be finished";
		CHECK_FALSE(log.has("was reset"));
	}

	CHECK(driver.release_calls == 1);
	CHECK(driver.surfaces_alive == 0);
	CHECK(driver.swapchains_alive == 0);
	CHECK(log.count(why) == 1);
	CHECK(log.count("Gave the PS VR2's display back") == 1);

	// The compositor goes on, and nothing asks Vulkan again.
	const std::string events = driver.events;
	for (int i = 0; i < 3; i++) {
		CHECK_FALSE(fake_draw());
	}
	CHECK(events == driver.events);

	fake_close_target();
	CHECK(driver.release_calls == 1);
	CHECK(log.count(why) == 1);
	CHECK_FALSE(driver.released_wrongly);
	CHECK_FALSE(driver.drew_into_nothing);
}

TEST_CASE("a few pictures that fail aren't the end")
{
	Log log;
	fake_driver driver = make_open_driver();
	REQUIRE(fake_open_target(&driver));

	for (int i = 0; i < 5; i++) {
		driver.submit_fails = true;
		for (int k = 0; k < 9; k++) {
			CHECK(fake_draw());
		}
		driver.submit_fails = false;
		CHECK(fake_draw());
	}
	CHECK(driver.release_calls == 0);
	CHECK_FALSE(log.has("was reset"));

	fake_close_target();
	CHECK(driver.release_calls == 1);
	CHECK_FALSE(driver.released_wrongly);
	CHECK_FALSE(driver.drew_into_nothing);
}

TEST_CASE("display mode")
{
	Log log;
	fake_driver driver = make_driver();
	driver.modes = ALL_MODES;
	driver.mode_count = 4;

	SECTION("90 Hz")
	{
		driver.refresh_hz = 89.91;
		REQUIRE(fake_create_surface(&driver));
		CHECK(driver.chosen_mode == 2);
		CHECK(driver.frame_rate_hz == Catch::Approx(89.91));
	}
	SECTION("120 Hz")
	{
		driver.refresh_hz = 119.88;
		REQUIRE(fake_create_surface(&driver));
		CHECK(driver.chosen_mode == 1);
		CHECK(driver.frame_rate_hz == Catch::Approx(119.88));
	}
	SECTION("a rate it doesn't have: the fastest full size, and says so")
	{
		driver.refresh_hz = 72;
		REQUIRE(fake_create_surface(&driver));
		CHECK(driver.chosen_mode == 1);
		CHECK(log.has("No full-size display mode at the device's 72.00 Hz"));
	}
	SECTION("never a small mode for the sake of the rate")
	{
		const fake_mode modes[] = {{1920, 1080, 89910}, {4000, 2040, 119880}};
		driver.modes = modes;
		driver.mode_count = 2;
		driver.refresh_hz = 89.91;
		REQUIRE(fake_create_surface(&driver));
		CHECK(driver.chosen_mode == 1);
	}
	SECTION("no modes")
	{
		driver.mode_count = 0;
		CHECK_FALSE(fake_create_surface(&driver));
		CHECK(driver.chosen_mode == -1);
		return;
	}
	CHECK(driver.surface_width == 4000);
	CHECK(driver.surface_height == 2040);
}
