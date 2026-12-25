// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode on Windows for AMD and Intel, against stand-ins for Windows and the Vulkan driver. Needs no headset
 * and touches no display. What it can't show: that Windows and such a driver behave like the stand-ins.
 */
#include "catch_amalgamated.hpp"

#include "xrt/xrt_windows.h"

#include <d3d11_4.h>

#include "comp_window_direct_core_fake.h"

#include "os/os_time.h"
#include "util/u_logging.h"

#include "xrt/xrt_vulkan_includes.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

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
	int
	count(const std::string &part) const
	{
		int n = 0;
		for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1)) {
			n++;
		}
		return n;
	}
	bool
	has(const char *part) const
	{
		return count(part) > 0;
	}
};

// Like the PS VR2's: full size at two rates, and what must not be taken.
const mswin_scanout_mode ALL_MODES[] = {
    {1920, 1080, 60000, 1000, false},   {4000, 2040, 119880, 1000, false}, {4000, 2040, 89910, 1000, false},
    {4000, 2040, 240000, 1000, true},   {1920, 1080, 120000, 1000, false},
};
const uint32_t FULL_120 = 1;
const uint32_t FULL_90 = 2;

core_fake
make_fake()
{
	core_fake fake = {};
	fake.modes = ALL_MODES;
	fake.mode_count = 5;
	fake.refresh_hz = 89.91;
	return fake;
}

bool
has(const core_fake &fake, const char *event)
{
	return std::string(fake.events).find(event) != std::string::npos;
}

int
count(const core_fake &fake, const std::string &event)
{
	const std::string events = fake.events;
	int n = 0;
	for (size_t at = events.find(event); at != std::string::npos; at = events.find(event, at + 1)) {
		n++;
	}
	return n;
}

//! What has to be true after every test, however it went.
void
check_all_given_back(const core_fake &fake)
{
	CHECK(fake.vulkan_objects_alive == 0);
	CHECK_FALSE(fake.display_taken);
	CHECK_FALSE(fake.wrong);
}

//! Starts and ends at once.
bool
opens(core_fake &fake)
{
	const bool ok = core_fake_open(&fake);
	core_fake_close(&fake);
	check_all_given_back(fake);
	return ok;
}

} // namespace

TEST_CASE("core: takes the display and gives it back")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));

	CHECK(fake.display_taken);
	CHECK(fake.width == 4000);
	CHECK(fake.height == 2040);
	CHECK(fake.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
	CHECK(fake.chosen_format == MSWIN_SCANOUT_FORMAT_R10G10B10A2);
	CHECK(fake.storage);
	// The mode comes last: nothing on the display changes before all else is ready.
	CHECK(std::string(fake.events) == "check take modes images mode ");
	CHECK(log.has("Took the PS VR2's display through Windows: 4000x2040@89.91"));

	core_fake_close(&fake);
	CHECK(std::string(fake.events) == "check take modes images mode idle release destroy ");
	CHECK(log.count("Gave the PS VR2's display back") == 1);
	check_all_given_back(fake);
}

TEST_CASE("core: display mode")
{
	Log log;
	core_fake fake = make_fake();

	SECTION("90 Hz")
	{
		REQUIRE(opens(fake));
		CHECK(fake.chosen_mode == FULL_90);
		CHECK(fake.frame_rate_hz == Catch::Approx(89.91));
	}
	SECTION("120 Hz")
	{
		fake.refresh_hz = 119.88;
		REQUIRE(opens(fake));
		CHECK(fake.chosen_mode == FULL_120);
		CHECK(fake.frame_rate_hz == Catch::Approx(119.88));
	}
	SECTION("rates as fractions")
	{
		const mswin_scanout_mode modes[] = {{4000, 2040, 1041120000, 8685600, false}, {4000, 2040, 90, 1, false}};
		fake.modes = modes;
		fake.mode_count = 2;
		fake.refresh_hz = 119.88;
		REQUIRE(opens(fake));
		CHECK(fake.chosen_mode == 0);
		CHECK(fake.frame_rate_hz == Catch::Approx(119.867).epsilon(0.001));
	}
	SECTION("a rate it doesn't have: the fastest full size, and says so")
	{
		fake.refresh_hz = 72;
		REQUIRE(opens(fake));
		CHECK(fake.chosen_mode == FULL_120);
		CHECK(log.has("No full-size display mode at the device's 72.00 Hz"));
	}
	SECTION("one that was asked for")
	{
		fake.desired_mode = 1 + (int)FULL_120;
		REQUIRE(opens(fake));
		CHECK(fake.chosen_mode == FULL_120);
	}
	SECTION("one that was asked for and isn't the full size: none that is smaller, and says so")
	{
		// Also not one with another height or interlaced.
		const int wrong = GENERATE(0, 3, 4);
		fake.desired_mode = 1 + wrong;
		REQUIRE(opens(fake));
		CHECK(fake.chosen_mode == FULL_90);
		CHECK(fake.width == 4000);
		CHECK(log.has("only 4000x2040 without interlacing can"));
	}
	SECTION("one that was asked for and doesn't exist")
	{
		fake.desired_mode = 1 + 7;
		REQUIRE(opens(fake));
		CHECK(fake.chosen_mode == FULL_90);
		CHECK(log.has("The display mode 7 that was asked for can't be used"));
	}
	SECTION("only small or interlaced ones: none")
	{
		const mswin_scanout_mode modes[] = {{1920, 1080, 89910, 1000, false}, {4000, 2040, 89910, 1000, true}};
		fake.modes = modes;
		fake.mode_count = 2;
		CHECK_FALSE(opens(fake));
		CHECK_FALSE(has(fake, "mode "));
		CHECK(log.has("has no mode that fits"));
		CHECK(log.has("XRT_COMPOSITOR_FORCE_MSWIN=true"));
	}
	SECTION("none at all")
	{
		fake.mode_count = 0;
		CHECK_FALSE(opens(fake));
		CHECK_FALSE(has(fake, "mode "));
	}
}

TEST_CASE("core: format")
{
	Log log;
	core_fake fake = make_fake();

	SECTION("8 bits where 10 don't work")
	{
		SECTION("on the display")
		{
			fake.no_10_bit_mode = true;
		}
		SECTION("in Direct3D")
		{
			fake.no_10_bit_texture = true;
		}
		SECTION("in Vulkan")
		{
			fake.no_10_bit_vulkan = true;
		}
		SECTION("only seen when the mode is set")
		{
			fake.no_10_bit_apply = true;
		}
		REQUIRE(opens(fake));
		CHECK(fake.format == VK_FORMAT_B8G8R8A8_UNORM);
		CHECK(fake.chosen_format == MSWIN_SCANOUT_FORMAT_B8G8R8A8);
		// The first try had given the display back.
		CHECK(count(fake, "take ") == 2);
		CHECK(count(fake, "release ") == 2);
	}
	SECTION("without compute shaders")
	{
		fake.graphics = true;
		REQUIRE(opens(fake));
		CHECK(fake.format == VK_FORMAT_B8G8R8A8_SRGB);
		CHECK(fake.chosen_format == MSWIN_SCANOUT_FORMAT_B8G8R8A8_SRGB);
		CHECK_FALSE(fake.storage);
	}
}

TEST_CASE("core: no headset")
{
	const auto [found, why] = GENERATE(table<mswin_headset_result, const char *>({
	    {MSWIN_HEADSET_NOT_FOUND, "The PS VR2's display wasn't found"},
	    {MSWIN_HEADSET_HIDDEN, "windows/headset-display.md"},
	    {MSWIN_HEADSET_NO_LIST, "Windows didn't list its displays"},
	}));
	Log log;
	core_fake fake = make_fake();
	fake.found = found;

	CHECK_FALSE(opens(fake));
	CHECK(std::string(fake.events).empty());
	CHECK(log.has(why));
	CHECK(log.has("No picture in the PS VR2 itself"));
}

TEST_CASE("core: Windows 10")
{
	Log log;
	core_fake fake = make_fake();
	fake.check = MSWIN_SCANOUT_OLD_WINDOWS;

	CHECK_FALSE(opens(fake));
	CHECK(std::string(fake.events) == "check destroy ");
	CHECK(log.has("needs Windows 11"));
	CHECK(log.has("No picture in the PS VR2 itself"));
}

TEST_CASE("core: the display can't be taken")
{
	const auto [result, why] = GENERATE(table<mswin_scanout_result, const char *>({
	    {MSWIN_SCANOUT_DENIED, "check that SteamVR is closed"},
	    {MSWIN_SCANOUT_ON_DESKTOP, "Remove display from desktop"},
	    {MSWIN_SCANOUT_REMOTE, "Remote Desktop"},
	    {MSWIN_SCANOUT_GONE, "display is gone"},
	    {MSWIN_SCANOUT_DEVICE_LOST, "was reset"},
	    {MSWIN_SCANOUT_FAILED, "can't be used through Windows (from the stand-in)"},
	}));
	Log log;
	core_fake fake = make_fake();
	fake.take = result;

	CHECK_FALSE(opens(fake));
	// Asked once, not again for every format.
	CHECK(count(fake, "take ") == 1);
	CHECK_FALSE(has(fake, "mode"));
	CHECK(log.count(why) == 1);
	CHECK(log.has("No picture in the PS VR2 itself"));
}

TEST_CASE("core: the displays change while it is taken")
{
	Log log;
	core_fake fake = make_fake();

	SECTION("a few times: starts again and gets it")
	{
		fake.changes = 2;
		REQUIRE(opens(fake));
		CHECK(count(fake, "take ") == 3);
		CHECK(fake.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
	}
	SECTION("all the time: gives up")
	{
		fake.changes = -1;
		CHECK_FALSE(opens(fake));
		CHECK(count(fake, "take ") == 5);
		CHECK(log.has("keep changing"));
	}
	SECTION("lost to another program at the last moment")
	{
		fake.set_mode = MSWIN_SCANOUT_DENIED;
		CHECK_FALSE(opens(fake));
		CHECK(count(fake, "take ") == 1);
		CHECK(log.has("check that SteamVR is closed"));
	}
}

TEST_CASE("core: graphics card")
{
	Log log;
	core_fake fake = make_fake();
	bool can_acquire = true;

	SECTION("the headset's is in use")
	{
		CHECK(core_fake_find_gpu(&fake, &can_acquire) == 0);
		CHECK_FALSE(can_acquire);
	}
	SECTION("one that can take displays itself: for the other direct mode")
	{
		fake.can_acquire = true;
		CHECK(core_fake_find_gpu(&fake, &can_acquire) == 0);
		CHECK(can_acquire);
	}
	SECTION("the headset is on another one")
	{
		fake.other_gpu_used = true;
		fake.other_gpus = 1;
		CHECK(core_fake_find_gpu(&fake, &can_acquire) == 1);
		CHECK_FALSE(opens(fake));
		// Its display isn't touched.
		CHECK_FALSE(has(fake, "take"));
		CHECK(log.has("XRT_COMPOSITOR_FORCE_GPU_INDEX=1 "));
	}
	SECTION("the headset is on one that Vulkan doesn't list")
	{
		fake.other_gpu_used = true;
		CHECK(core_fake_find_gpu(&fake, &can_acquire) == -1);
		CHECK_FALSE(can_acquire);
		CHECK_FALSE(opens(fake));
		CHECK_FALSE(has(fake, "take"));
		CHECK(log.has("Vulkan doesn't list that card"));
	}
}

//! What decides between NVIDIA's way and this one when nothing is set.
TEST_CASE("core: chosen without a setting")
{
	core_fake fake = make_fake();

	SECTION("the headset is on a card whose driver can't take displays")
	{
		CHECK(core_fake_detect(&fake));
		// Also if that isn't the first card.
		fake.other_gpu_used = true;
		fake.other_gpus = 1;
		CHECK(core_fake_detect(&fake));
	}
	SECTION("not on one that can: that is the other direct mode's")
	{
		fake.can_acquire = true;
		CHECK_FALSE(core_fake_detect(&fake));
	}
	SECTION("not if the driver doesn't tell: it can be an NVIDIA card")
	{
		fake.can_acquire = true;
		fake.no_extension_list = true;
		CHECK_FALSE(core_fake_detect(&fake));
	}
	SECTION("not on a card that Vulkan doesn't list")
	{
		fake.other_gpu_used = true;
		CHECK_FALSE(core_fake_detect(&fake));
	}
	SECTION("not without the headset in Windows' list")
	{
		fake.found = GENERATE(MSWIN_HEADSET_NOT_FOUND, MSWIN_HEADSET_HIDDEN, MSWIN_HEADSET_NO_LIST);
		CHECK_FALSE(core_fake_detect(&fake));
	}
	SECTION("not for another headset")
	{
		fake.other_headset = true;
		CHECK_FALSE(core_fake_detect(&fake));
	}
}

//! The user's monitors: the last check before Windows is asked for a display.
TEST_CASE("core: which display may be taken")
{
	mswin_headset_display headset = {};
	headset.adapter_luid[0] = 7;
	headset.target_id = 45317;
	headset.connected = true;
	headset.usage = MSWIN_HEADSET_USAGE_HEADSET;
	const uint8_t edid[12] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x4d, 0xd9, 0x07, 0xc2};
	memcpy(headset.edid, edid, sizeof(edid));
	headset.edid_size = 128;
	mswin_headset_display now = headset;

	SECTION("the headset")
	{
		CHECK(mswin_scanout_may_take(&now, &headset) == MSWIN_SCANOUT_OK);
		now.usage = MSWIN_HEADSET_USAGE_SPECIAL;
		CHECK(mswin_scanout_may_take(&now, &headset) == MSWIN_SCANOUT_OK);
	}
	SECTION("not the headset as a monitor of the desktop")
	{
		now.usage = MSWIN_HEADSET_USAGE_DESKTOP;
		CHECK(mswin_scanout_may_take(&now, &headset) == MSWIN_SCANOUT_ON_DESKTOP);
		// Nor any other use that Windows may have one day.
		now.usage = (mswin_headset_usage)3;
		CHECK(mswin_scanout_may_take(&now, &headset) == MSWIN_SCANOUT_ON_DESKTOP);
	}
	SECTION("nothing else")
	{
		SECTION("another display at the headset's output")
		{
			now.edid[10] = 0x08;
		}
		SECTION("an ordinary monitor at the headset's output")
		{
			now.edid[8] = 0x10;
			now.edid[9] = 0xac;
			now.usage = MSWIN_HEADSET_USAGE_DESKTOP;
		}
		SECTION("one without an EDID")
		{
			now.edid_size = 0;
		}
		SECTION("the same output of another graphics card")
		{
			now.adapter_luid[0] = 8;
		}
		SECTION("a difference only at the end of the card's number")
		{
			now.adapter_luid[7] = 1;
		}
		SECTION("another output")
		{
			now.target_id = 45318;
		}
		SECTION("unplugged")
		{
			now.connected = false;
		}
		CHECK(mswin_scanout_may_take(&now, &headset) == MSWIN_SCANOUT_GONE);
	}
}

namespace {

//! Direct3D's fence, which signals the event of an older wait before the value is reached.
struct FakeFence final : ID3D11Fence
{
	uint64_t completed = 1;
	//! This many events come too early.
	int early = 0;
	//! Then this value is reached.
	uint64_t next = 0;
	int asked = 0;

	HRESULT STDMETHODCALLTYPE
	QueryInterface(REFIID, void **out) override
	{
		*out = nullptr;
		return E_NOINTERFACE;
	}
	ULONG STDMETHODCALLTYPE
	AddRef() override
	{
		return 1;
	}
	ULONG STDMETHODCALLTYPE
	Release() override
	{
		return 1;
	}
	void STDMETHODCALLTYPE
	GetDevice(ID3D11Device **out) override
	{
		*out = nullptr;
	}
	HRESULT STDMETHODCALLTYPE
	GetPrivateData(REFGUID, UINT *, void *) override
	{
		return E_NOTIMPL;
	}
	HRESULT STDMETHODCALLTYPE
	SetPrivateData(REFGUID, UINT, const void *) override
	{
		return E_NOTIMPL;
	}
	HRESULT STDMETHODCALLTYPE
	SetPrivateDataInterface(REFGUID, const IUnknown *) override
	{
		return E_NOTIMPL;
	}
	HRESULT STDMETHODCALLTYPE
	CreateSharedHandle(const SECURITY_ATTRIBUTES *, DWORD, LPCWSTR, HANDLE *) override
	{
		return E_NOTIMPL;
	}
	UINT64 STDMETHODCALLTYPE
	GetCompletedValue() override
	{
		return completed;
	}
	HRESULT STDMETHODCALLTYPE
	SetEventOnCompletion(UINT64, HANDLE event) override
	{
		asked++;
		if (early > 0) {
			early--;
			SetEvent(event);
		} else if (next != 0) {
			completed = next;
			SetEvent(event);
		}
		return S_OK;
	}
};

} // namespace

TEST_CASE("core: waiting for a fence")
{
	const int64_t ms = 1000 * 1000;
	const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	REQUIRE(event != nullptr);
	FakeFence fence;
	bool waited = false;

	SECTION("reached before")
	{
		waited = true;
		CHECK(mswin_scanout_wait_fence(&fence, event, 1, 1000 * ms, &waited));
		CHECK_FALSE(waited);
		CHECK(fence.asked == 0);
	}
	SECTION("the event of an older picture doesn't end the wait")
	{
		fence.early = 2;
		fence.next = 3;
		CHECK(mswin_scanout_wait_fence(&fence, event, 3, 1000 * ms, &waited));
		CHECK(waited);
		CHECK(fence.asked == 3);
	}
	SECTION("nor does one that had come before")
	{
		SetEvent(event);
		const int64_t start_ns = os_monotonic_get_ns();
		CHECK_FALSE(mswin_scanout_wait_fence(&fence, event, 3, 30 * ms, &waited));
		CHECK(os_monotonic_get_ns() - start_ns >= 30 * ms);
		CHECK_FALSE(waited);
	}
	SECTION("events that are always too early: ends after the time all the same")
	{
		fence.early = 1000 * 1000 * 1000;
		const int64_t start_ns = os_monotonic_get_ns();
		CHECK_FALSE(mswin_scanout_wait_fence(&fence, event, 3, 30 * ms, &waited));
		CHECK(os_monotonic_get_ns() - start_ns >= 30 * ms);
		CHECK_FALSE(waited);
	}
	CloseHandle(event);
}

TEST_CASE("core: pictures")
{
	Log log;
	core_fake fake = make_fake();

	SECTION("in turn, and each is waited for after it was shown")
	{
		REQUIRE(core_fake_open(&fake));
		fake.events[0] = '\0';
		for (int i = 0; i < 3; i++) {
			CHECK(core_fake_draw(&fake));
		}
		CHECK(std::string(fake.events) ==
		      "wait submit:1 show:0:1 wait submit:2 show:1:2 wait submit:3 show:0:3 wait ");
	}
	SECTION("without a shared fence: finished before they are shown")
	{
		fake.no_fence = true;
		REQUIRE(core_fake_open(&fake));
		CHECK(log.has("can't share a Direct3D fence"));
		fake.events[0] = '\0';
		CHECK(core_fake_draw(&fake));
		CHECK(std::string(fake.events) == "wait submit:0 idle show:0:0 wait ");
	}
	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: timing comes from the display")
{
	core_fake fake = make_fake();
	fake.wait_ns = 3 * 1000 * 1000;
	REQUIRE(core_fake_open(&fake));
	const int64_t period_ns = (int64_t)(1e9 / 89.91);

	// How far the next picture is planned from a whole number of refreshes after the last one seen.
	const auto off_ns = [&] {
		const int64_t rest = (core_fake_predict() - fake.shown_at_ns) % period_ns;
		return rest > period_ns / 2 ? period_ns - rest : std::abs(rest);
	};

	for (int i = 0; i < 3; i++) {
		CHECK(core_fake_draw(&fake));
		CHECK(off_ns() < 1000 * 1000);
	}

	// A late picture: it was on the display before anybody waited, so when isn't known and the plan stays.
	const int64_t before_ns = core_fake_predict();
	fake.wait_ns = 0;
	CHECK(core_fake_draw(&fake));
	const int64_t moved_ns = core_fake_predict() - before_ns;
	CHECK(moved_ns % period_ns == 0);

	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: the headset turns its display off and on")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));

	fake.present = MSWIN_SCANOUT_POWERED_OFF;
	for (int i = 0; i < 3; i++) {
		CHECK(core_fake_draw(&fake));
	}
	CHECK(fake.display_taken);
	CHECK(log.count("display is off, waiting") == 1);

	fake.present = MSWIN_SCANOUT_OK;
	for (int i = 0; i < 3; i++) {
		CHECK(core_fake_draw(&fake));
	}
	CHECK(log.count("display is on again") == 1);

	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: the headset turns its display off while a picture is waited for")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));
	CHECK(core_fake_draw(&fake));

	fake.wait = MSWIN_SCANOUT_POWERED_OFF;
	fake.present = MSWIN_SCANOUT_POWERED_OFF;
	for (int i = 0; i < 3; i++) {
		CHECK(core_fake_draw(&fake));
	}
	CHECK(fake.display_taken);
	CHECK(log.count("display is off, waiting") == 1);
	CHECK_FALSE(log.has("Gave the PS VR2's display back"));

	fake.wait = MSWIN_SCANOUT_OK;
	fake.present = MSWIN_SCANOUT_OK;
	CHECK(core_fake_draw(&fake));
	CHECK(log.count("display is on again") == 1);

	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: a picture takes longer than a second")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));
	CHECK(core_fake_draw(&fake));

	// The same picture is waited for again. Until then the renderer gets no image: the stand-in checks that.
	fake.timeouts = 2;
	fake.events[0] = '\0';
	CHECK(core_fake_draw(&fake));
	CHECK(std::string(fake.events) == "submit:2 show:1:2 wait wait wait ");
	CHECK(log.count("Waited a second for the PS VR2's display") == 2);
	CHECK(fake.display_taken);
	CHECK(core_fake_draw(&fake));

	// Not for ever.
	fake.timeouts = -1;
	fake.events[0] = '\0';
	CHECK(core_fake_draw(&fake));
	CHECK(count(fake, "wait ") == 3);
	CHECK(log.count("stopped showing pictures") == 1);
	CHECK_FALSE(fake.display_taken);
	CHECK_FALSE(core_fake_draw(&fake));

	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: Windows' displays change while pictures are shown")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));
	CHECK(core_fake_draw(&fake));
	fake.events[0] = '\0';

	SECTION("seen by present: taken again, with the same images, once the copy is finished")
	{
		fake.changes_at_present = 1;
		CHECK(core_fake_draw(&fake));
		CHECK(std::string(fake.events) == "submit:2 show:1:2 wait release take modes mode ");
	}
	SECTION("seen by the wait")
	{
		fake.changes_at_wait = 1;
		CHECK(core_fake_draw(&fake));
		CHECK(std::string(fake.events) == "submit:2 show:1:2 wait release take modes mode ");
	}
	SECTION("the display isn't back in the list at once")
	{
		fake.changes_at_present = 1;
		fake.gone = 2;
		CHECK(core_fake_draw(&fake));
		CHECK(count(fake, "take ") == 3);
	}
	SECTION("and again while it is taken")
	{
		fake.changes_at_present = 1;
		fake.changes = 2;
		CHECK(core_fake_draw(&fake));
		CHECK(count(fake, "take ") == 3);
	}
	SECTION("many times, but each time long after the last")
	{
		for (int i = 0; i < 8; i++) {
			fake.changes_at_present = 1;
			for (int k = 0; k < 502; k++) {
				fake.events[0] = '\0';
				REQUIRE(core_fake_draw(&fake));
			}
		}
		CHECK(log.count("Took the PS VR2's display again") == 8);
	}

	CHECK(fake.display_taken);
	CHECK(fake.chosen_mode == FULL_90);
	CHECK(fake.chosen_format == MSWIN_SCANOUT_FORMAT_R10G10B10A2);
	CHECK(log.has("Took the PS VR2's display again"));
	CHECK_FALSE(log.has("Gave the PS VR2's display back"));
	fake.events[0] = '\0';
	CHECK(core_fake_draw(&fake));
	CHECK(count(fake, "show:") == 1);
	CHECK(fake.display_taken);

	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: Windows' displays change, and the headset's can't be taken again")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));
	CHECK(core_fake_draw(&fake));
	fake.events[0] = '\0';
	const mswin_scanout_mode other_modes[] = {{1920, 1080, 89910, 1000, false}, {4000, 2040, 89910, 1000, true}};

	SECTION("it is a monitor of the desktop now: asked for once, never taken")
	{
		fake.changes_at_present = 1;
		fake.take = MSWIN_SCANOUT_ON_DESKTOP;
		CHECK(core_fake_draw(&fake));
		CHECK(count(fake, "take ") == 1);
		CHECK_FALSE(has(fake, "mode"));
		CHECK(log.has("Remove display from desktop"));
	}
	SECTION("another program has it now")
	{
		fake.changes_at_wait = 1;
		fake.take = MSWIN_SCANOUT_DENIED;
		CHECK(core_fake_draw(&fake));
		CHECK(count(fake, "take ") == 1);
		CHECK(log.has("Another program may have it"));
	}
	SECTION("it was unplugged")
	{
		fake.changes_at_present = 1;
		fake.gone = 100;
		CHECK(core_fake_draw(&fake));
		CHECK(count(fake, "take ") == 5);
		CHECK(log.count("display is gone") == 1);
	}
	SECTION("it has no such mode any more")
	{
		fake.changes_at_present = 1;
		fake.modes = other_modes;
		fake.mode_count = 2;
		CHECK(core_fake_draw(&fake));
		CHECK_FALSE(has(fake, "mode "));
		CHECK(log.has("has no mode that fits"));
	}
	SECTION("it can be taken, but never shows a picture")
	{
		fake.changes_at_present = -1;
		for (int i = 0; i < 6; i++) {
			CHECK(core_fake_draw(&fake));
		}
		CHECK(count(fake, "take ") == 5);
		CHECK(log.count("keep changing") == 1);
	}

	CHECK_FALSE(fake.display_taken);
	CHECK(log.count("Gave the PS VR2's display back") == 1);
	const std::string events = fake.events;
	CHECK_FALSE(core_fake_draw(&fake));
	CHECK(events == fake.events);

	core_fake_close(&fake);
	check_all_given_back(fake);
}

/*
 * After a reset of the graphics card the renderer's own work fails: it doesn't present and doesn't ask for an image any
 * more, but begins one picture after the other.
 */
TEST_CASE("core: the graphics card is reset while the renderer works")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));
	std::string why = "The graphics card or its driver was reset";

	SECTION("Direct3D says so: given back with the next picture")
	{
		CHECK(core_fake_draw(&fake));
		fake.draw_fails = true;
		CHECK(core_fake_draw(&fake));
		CHECK(fake.display_taken);

		fake.alive = MSWIN_SCANOUT_DEVICE_LOST;
		CHECK(core_fake_draw(&fake));
	}
	SECTION("before the renderer has its first image: it still gets one")
	{
		fake.alive = MSWIN_SCANOUT_DEVICE_LOST;
		CHECK(core_fake_draw(&fake));
		CHECK_FALSE(has(fake, "submit"));
	}
	SECTION("nobody says so, but no picture is finished: given back after a few, and no reset is claimed")
	{
		CHECK(core_fake_draw(&fake));
		fake.draw_fails = true;
		int more = 0;
		while (more < 100 && core_fake_draw(&fake)) {
			more++;
		}
		CHECK(more == 11);
		why = "The last 10 pictures for the PS VR2 couldn't be finished";
		CHECK_FALSE(log.has("was reset"));
	}
	SECTION("only when the image is handed over")
	{
		fake.submit_fails = true;
		CHECK(core_fake_draw(&fake));
		CHECK_FALSE(has(fake, "show"));
		CHECK(log.has("Vulkan: VK_ERROR_DEVICE_LOST"));
	}

	CHECK_FALSE(fake.display_taken);
	CHECK(log.count(why) == 1);
	CHECK(log.count("Gave the PS VR2's display back") == 1);
	CHECK_FALSE(core_fake_draw(&fake));

	core_fake_close(&fake);
	CHECK(count(fake, "release ") == 1);
	check_all_given_back(fake);
}

TEST_CASE("core: a few pictures that fail aren't the end")
{
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));

	for (int i = 0; i < 5; i++) {
		fake.draw_fails = true;
		for (int k = 0; k < 9; k++) {
			CHECK(core_fake_draw(&fake));
		}
		fake.draw_fails = false;
		CHECK(core_fake_draw(&fake));
	}
	CHECK(fake.display_taken);
	CHECK_FALSE(log.has("was reset"));

	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: the display is lost")
{
	const auto [result, why] = GENERATE(table<mswin_scanout_result, const char *>({
	    {MSWIN_SCANOUT_DEVICE_LOST, "was reset"},
	    {MSWIN_SCANOUT_GONE, "display is gone"},
	    {MSWIN_SCANOUT_DENIED, "Another program may have it"},
	    {MSWIN_SCANOUT_TIMEOUT, "stopped showing pictures"},
	    {MSWIN_SCANOUT_FAILED, "can't be used through Windows"},
	}));
	const bool while_waiting = GENERATE(false, true);
	Log log;
	core_fake fake = make_fake();
	REQUIRE(core_fake_open(&fake));
	CHECK(core_fake_draw(&fake));

	(while_waiting ? fake.wait : fake.present) = result;
	CHECK(core_fake_draw(&fake));

	// Given back at once, not only at the end of the service.
	CHECK_FALSE(fake.display_taken);
	CHECK(log.count(why) == 1);

	// The renderer doesn't get to draw any more, and nothing asks Windows again.
	const std::string events = fake.events;
	CHECK_FALSE(core_fake_draw(&fake));
	CHECK_FALSE(core_fake_draw(&fake));
	CHECK(events == fake.events);

	core_fake_close(&fake);
	CHECK(count(fake, "release ") == 1);
	CHECK(count(fake, "destroy ") == 1);
	CHECK(log.count(why) == 1);
	check_all_given_back(fake);
}

TEST_CASE("core: lost before the first picture")
{
	Log log;
	core_fake fake = make_fake();
	fake.wait = MSWIN_SCANOUT_DEVICE_LOST;
	REQUIRE(core_fake_open(&fake));

	// The renderer goes on after an error in acquire: nothing may be shown then.
	CHECK(core_fake_draw(&fake));
	CHECK_FALSE(has(fake, "show"));
	CHECK_FALSE(core_fake_draw(&fake));

	core_fake_close(&fake);
	check_all_given_back(fake);
}

TEST_CASE("core: the copy's time is in the log at debug level")
{
	Log log;
	core_fake fake = make_fake();
	fake.copy_ns = 450 * 1000;

	SECTION("debug")
	{
		fake.debug = true;
	}
	SECTION("otherwise it isn't even measured")
	{
		fake.debug = false;
	}
	REQUIRE(core_fake_open(&fake));
	CHECK(fake.measured == fake.debug);
	for (int i = 0; i < 500; i++) {
		core_fake_draw(&fake);
	}
	CHECK(log.count("on the graphics card: 0.450 ms on average, 0.450 ms at most") == (fake.debug ? 1 : 0));

	core_fake_close(&fake);
	check_all_given_back(fake);
}

//! The real one, but only what it does without a display: ask Windows whether it has the functions, start and end.
TEST_CASE("core: the real calls start and end without a display")
{
	mswin_scanout *s = mswin_scanout_create(true);
	REQUIRE(s != nullptr);

	const mswin_scanout_result result = s->check(s);
	INFO(s->detail);
	CHECK((result == MSWIN_SCANOUT_OK || result == MSWIN_SCANOUT_OLD_WINDOWS));

	// Nothing was taken, so there is nothing to show, to wait for or to give back.
	bool waited = true;
	CHECK(s->check_alive(s) == MSWIN_SCANOUT_OK);
	CHECK(s->present(s, 0, 0) == MSWIN_SCANOUT_FAILED);
	CHECK(s->wait_shown(s, 1000 * 1000, &waited) == MSWIN_SCANOUT_OK);
	CHECK_FALSE(waited);
	int64_t copy_ns = 0;
	CHECK_FALSE(s->get_copy_time(s, &copy_ns));
	s->release(s);
	s->release(s);
	s->destroy(s);
}
