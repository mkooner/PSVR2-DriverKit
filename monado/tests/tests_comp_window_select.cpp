// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Where the picture of a PS VR2 goes on Windows, without a setting and with each XRT_COMPOSITOR_FORCE_MSWIN*.
 * Needs no headset and takes no display, opens no window: a window only comes with an app.
 */
#include "catch_amalgamated.hpp"

#include "xrt/xrt_config_have.h"
#ifdef XRT_HAVE_WINRT
#include "comp_window_direct_core_card.hpp"
#endif

#include "xrt/xrt_compositor.h"
#include "xrt/xrt_device.h"
#include "xrt/xrt_vulkan_includes.h"

#include "util/u_debug.h"
#include "util/u_logging.h"

#include "main/comp_main_interface.h"
#include "main/comp_mswin_headset.h"
#include "main/comp_settings.h"
#include "simulated/simulated_interface.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace {

struct Log
{
	std::mutex mutex;
	std::string text;

	Log()
	{
		u_log_set_sink(
		    [](const char *, int, const char *, enum u_logging_level, const char *format, va_list args, void *data) {
			    char line[2048];
			    vsnprintf(line, sizeof(line), format, args);
			    Log *log = (Log *)data;
			    std::lock_guard<std::mutex> lock(log->mutex);
			    log->text += std::string(line) + "\n";
		    },
		    this);
	}
	~Log()
	{
		u_log_set_sink(nullptr, nullptr);
	}
	bool
	has(const char *part)
	{
		std::lock_guard<std::mutex> lock(mutex);
		return text.find(part) != std::string::npos;
	}
};

//! A simulated headset with the PS VR2's name and screen.
struct Headset
{
	xrt_device *xdev = nullptr;

	Headset(enum xrt_device_name name)
	{
		const xrt_pose centre = {{0, 0, 0, 1}, {0, 1.6f, 0}};
		xdev = simulated_hmd_create(SIMULATED_MOVEMENT_STATIONARY, &centre);
		REQUIRE(xdev != nullptr);
		xdev->name = name;
		xdev->hmd->screens[0].w_pixels = 4000;
		xdev->hmd->screens[0].h_pixels = 2040;
	}
	~Headset()
	{
		xrt_device_destroy(&xdev);
	}
};

bool
asked_for()
{
	return debug_get_bool_option("XRT_COMPOSITOR_FORCE_MSWIN", false);
}

//! The way to the headset's own display that was asked for, or nullptr.
const char *
asked_for_direct()
{
	if (debug_get_bool_option("XRT_COMPOSITOR_FORCE_MSWIN_DIRECT_CORE", false)) {
		return "direct_mswin_core";
	}
	return debug_get_bool_option("XRT_COMPOSITOR_FORCE_MSWIN_DIRECT", false) ? "direct_mswin" : nullptr;
}

//! Whether there is a graphics card for Vulkan at all, asked without the code under test.
bool
has_vulkan()
{
	VkApplicationInfo app = {};
	app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	app.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo info = {};
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &app;
	VkInstance instance = VK_NULL_HANDLE;
	const auto create = (PFN_vkCreateInstance)vkGetInstanceProcAddr(nullptr, "vkCreateInstance");
	if (create == nullptr || create(&info, nullptr, &instance) != VK_SUCCESS) {
		return false;
	}
	const auto enumerate =
	    (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
	const auto destroy = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
	uint32_t count = 0;
	const VkResult ret = enumerate(instance, &count, nullptr);
	destroy(instance, nullptr);
	return ret == VK_SUCCESS && count > 0;
}

//! Whether the compositor starts with this headset.
bool
starts(Headset &headset)
{
	xrt_system_compositor *xsysc = nullptr;
	const xrt_result_t xret = comp_main_create_system_compositor(headset.xdev, nullptr, nullptr, &xsysc);
	if (xret == XRT_SUCCESS) {
		xrt_syscomp_destroy(&xsysc);
		return true;
	}
	CHECK(xret == XRT_ERROR_VULKAN);
	return false;
}

#ifdef XRT_HAVE_WINRT
//! In place of looking at the real displays: these tests never see a headset that is plugged in.
struct Finder
{
	static inline mswin_headset_result result;
	static inline int calls;

	Finder(mswin_headset_result r)
	{
		result = r;
		calls = 0;
		mswin_headset_replace_find([](mswin_headset_display *out) {
			calls++;
			if (result == MSWIN_HEADSET_FOUND) {
				*out = {};
				// No graphics card has this one, so nothing can be taken.
				memset(out->adapter_luid, 0xee, sizeof(out->adapter_luid));
				out->connected = true;
				out->usage = MSWIN_HEADSET_USAGE_HEADSET;
			}
			return result;
		});
	}
	~Finder()
	{
		mswin_headset_replace_find(nullptr);
	}
};
#endif

} // namespace

TEST_CASE("window setting")
{
	Headset headset(XRT_DEVICE_PSVR2);
	comp_settings settings = {};
	comp_settings_init(&settings, headset.xdev);

	if (asked_for()) {
		REQUIRE(settings.target_identifier != nullptr);
		CHECK(std::string(settings.target_identifier) == "mswin");
		CHECK(settings.preferred.width == 2000);
		CHECK(settings.preferred.height == 1020);
	} else {
		if (asked_for_direct() != nullptr) {
			REQUIRE(settings.target_identifier != nullptr);
			CHECK(std::string(settings.target_identifier) == asked_for_direct());
		} else {
			CHECK(settings.target_identifier == nullptr);
		}
		CHECK(settings.preferred.width == 4000);
		CHECK(settings.preferred.height == 2040);
	}
}

#ifdef XRT_HAVE_WINRT
//! Without a setting, the way for AMD and Intel looks first whether it is the right one, then the one for NVIDIA looks.
static int
expected_calls()
{
	return asked_for_direct() != nullptr ? 1 : 2;
}

TEST_CASE("PS VR2 without its own display gets no window, and why is said")
{
	if (asked_for()) {
		SKIP("with XRT_COMPOSITOR_FORCE_MSWIN there is a window");
	}
	const auto [result, why] = GENERATE(table<mswin_headset_result, const char *>({
	    {MSWIN_HEADSET_NOT_FOUND, "The PS VR2's display wasn't found"},
	    {MSWIN_HEADSET_HIDDEN, "windows/headset-display.md"},
	    {MSWIN_HEADSET_HIDDEN_BY_AMD, "AMD's driver knows it, but keeps its display from Windows"},
	    {MSWIN_HEADSET_NO_LIST, "Windows didn't list its displays"},
	}));
	Finder finder(result);
	Log log;
	Headset headset(XRT_DEVICE_PSVR2);

	CHECK_FALSE(starts(headset));
	CHECK(Finder::calls == expected_calls());
	CHECK(log.has(why));
	if (asked_for_direct() == nullptr || std::string(asked_for_direct()) == "direct_mswin_core") {
		CHECK(log.has("No picture in the PS VR2 itself"));
		CHECK(log.has("XRT_COMPOSITOR_FORCE_MSWIN=true"));
		CHECK(log.has("XRT_COMPOSITOR_NULL=true"));
	}
	if (asked_for_direct() != nullptr) {
		CHECK(log.has("Failed to init"));
	}
}

//! Not run by itself: needs an AMD or Intel card, and no setting. The whole compositor, up to where the display is ready.
TEST_CASE("PS VR2 on a real AMD or Intel card: shown through Windows, on that card", "[.][needgpu]")
{
	bool any = false;
	for (const Card &card : list_cards()) {
		if (card.vendor != 0x1002 && card.vendor != 0x8086) {
			continue;
		}
		any = true;
		INFO(card.name);
		CardDisplay::begin(card);
		{
			Log log;
			Headset headset(XRT_DEVICE_PSVR2);
			CHECK(starts(headset));
			INFO(log.text);
			printf("%s", log.text.c_str());
			CHECK(log.has("through Windows' own display functions"));
			CHECK(log.has("VK_NV_acquire_winrt_display no"));
			CHECK(log.has("Took the PS VR2's display through Windows: 4000x2040@89.91"));
			CHECK(log.has("Gave the PS VR2's display back"));
		}
		CardDisplay::end();
	}
	if (!any) {
		SKIP("no AMD or Intel card");
	}
}

TEST_CASE("PS VR2 whose display can't be taken gets no window either")
{
	if (asked_for()) {
		SKIP("with XRT_COMPOSITOR_FORCE_MSWIN there is a window");
	}
	if (!has_vulkan()) {
		SKIP("no Vulkan");
	}
	Finder finder(MSWIN_HEADSET_FOUND);
	Log log;
	Headset headset(XRT_DEVICE_PSVR2);

	CHECK_FALSE(starts(headset));
	CHECK(Finder::calls == expected_calls());
	CHECK_FALSE(log.has("Creating window"));
	CHECK_FALSE(log.has("Took the PS VR2's display"));
	// The second where no driver has VK_EXT_direct_mode_display, the third on Windows 10 with the way for AMD and Intel.
	CHECK((log.has("another graphics card") || log.has("no Vulkan driver here can use a display directly") ||
	       log.has("needs Windows 11")));
}
#else
TEST_CASE("PS VR2 gets no window without asking, and why is said")
{
	if (asked_for()) {
		SKIP("with XRT_COMPOSITOR_FORCE_MSWIN there is a window");
	}
	Log log;
	Headset headset(XRT_DEVICE_PSVR2);
	CHECK_FALSE(starts(headset));
	CHECK(log.has("made without XRT_HAVE_WINRT"));
	CHECK(log.has("No picture in the PS VR2 itself"));
}
#endif

TEST_CASE("PS VR2 gets a window when asked for")
{
	if (!asked_for()) {
		SKIP("needs XRT_COMPOSITOR_FORCE_MSWIN");
	}
	if (!has_vulkan()) {
		SKIP("no Vulkan");
	}
#ifdef XRT_HAVE_WINRT
	Finder finder(MSWIN_HEADSET_NOT_FOUND);
#endif
	Log log;
	Headset headset(XRT_DEVICE_PSVR2);
	CHECK(starts(headset));
	CHECK_FALSE(log.has("No picture in the PS VR2 itself"));
#ifdef XRT_HAVE_WINRT
	CHECK(Finder::calls == 0);
#endif
}

TEST_CASE("another headset gets a window without asking")
{
	if (asked_for_direct() != nullptr) {
		SKIP("the setting asks for the PS VR2's own display");
	}
	if (!has_vulkan()) {
		SKIP("no Vulkan");
	}
	Headset headset(XRT_DEVICE_GENERIC_HMD);
	CHECK(starts(headset));
}
