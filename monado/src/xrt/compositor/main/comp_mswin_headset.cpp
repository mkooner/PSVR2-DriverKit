// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Finds the PS VR2's display on Windows, by its EDID. Only looks, takes nothing.
 * @ingroup comp_main
 */

#include "xrt/xrt_windows.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Devices.Display.h>
#include <winrt/Windows.Devices.Display.Core.h>

#include "comp_mswin_headset.h"

#include "util/u_logging.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <thread>
#include <vector>

namespace {

namespace display = winrt::Windows::Devices::Display;

//! EDID bytes 8 to 11: SNY, product 0xc207. As in comp_x11_headset.c.
constexpr uint8_t PS_VR2[4] = {0x4d, 0xd9, 0x07, 0xc2};
//! The same headset with the maker XRT, from windows/headset-display.ps1: for NVIDIA's driver to show it to Windows.
constexpr uint8_t PS_VR2_SHOWN[4] = {0x62, 0x54, 0x07, 0xc2};

bool
is_ps_vr2(const uint8_t *edid, uint32_t size)
{
	return size >= 12 && (memcmp(edid + 8, PS_VR2, sizeof(PS_VR2)) == 0 ||
	                      memcmp(edid + 8, PS_VR2_SHOWN, sizeof(PS_VR2_SHOWN)) == 0);
}

mswin_headset_usage
usage_of(display::DisplayMonitorUsageKind kind)
{
	switch (kind) {
	case display::DisplayMonitorUsageKind::HeadMounted: return MSWIN_HEADSET_USAGE_HEADSET;
	case display::DisplayMonitorUsageKind::SpecialPurpose: return MSWIN_HEADSET_USAGE_SPECIAL;
	default: return MSWIN_HEADSET_USAGE_DESKTOP;
	}
}

//! False: nothing is connected there, or it has no EDID. That isn't the headset, and mustn't hide it.
bool
describe(const display::Core::DisplayTarget &target, mswin_headset_display &d)
{
	d = {};
	if (!target.IsConnected()) {
		return false;
	}
	const auto monitor = target.TryGetMonitor();
	if (monitor == nullptr) {
		return false;
	}

	const auto adapter = target.Adapter().Id();
	static_assert(sizeof(adapter.LowPart) + sizeof(adapter.HighPart) == sizeof(d.adapter_luid));
	memcpy(d.adapter_luid, &adapter.LowPart, sizeof(adapter.LowPart));
	memcpy(d.adapter_luid + sizeof(adapter.LowPart), &adapter.HighPart, sizeof(adapter.HighPart));
	d.target_id = target.AdapterRelativeId();
	d.connected = true;
	d.usage = usage_of(target.UsageKind());

	try {
		const auto edid = monitor.GetDescriptor(display::DisplayMonitorDescriptorKind::Edid);
		d.edid_size = (std::min)((uint32_t)edid.size(), (uint32_t)sizeof(d.edid));
		std::copy_n(edid.begin(), d.edid_size, d.edid);
	} catch (const winrt::hresult_error &) {
		return false;
	}
	return true;
}

//! The connected displays that Windows knows, whether the desktop uses them or not.
std::vector<mswin_headset_display>
list_displays()
{
	std::vector<mswin_headset_display> displays;

	const auto manager = display::Core::DisplayManager::Create(display::Core::DisplayManagerOptions::None);
	for (const auto &target : manager.GetCurrentTargets()) {
		mswin_headset_display d;
		if (describe(target, d)) {
			displays.push_back(d);
		}
	}
	manager.Close();

	return displays;
}

/*!
 * Takes the display once more, with nothing on it, and asks Windows what it has afterwards. Microsoft doesn't say that giving a
 * display back ends its picture, so only what is read back counts.
 */
mswin_headset_output
switch_off(const mswin_headset_display &headset)
{
	namespace core = display::Core;

	const auto manager = core::DisplayManager::Create(core::DisplayManagerOptions::None);
	const auto targets = winrt::single_threaded_vector<core::DisplayTarget>();
	for (const auto &target : manager.GetCurrentTargets()) {
		mswin_headset_display d;
		// By its EDID too: nothing else may be switched off, whatever is on that output by now.
		if (targets.Size() == 0 && describe(target, d) && d.target_id == headset.target_id &&
		    memcmp(d.adapter_luid, headset.adapter_luid, sizeof(d.adapter_luid)) == 0 &&
		    is_ps_vr2(d.edid, d.edid_size)) {
			targets.Append(target);
		}
	}
	if (targets.Size() == 0) {
		manager.Close();
		return MSWIN_HEADSET_OUTPUT_GONE;
	}

	mswin_headset_output output = MSWIN_HEADSET_OUTPUT_UNKNOWN;
	const auto taken = manager.TryAcquireTargetsAndCreateEmptyState(targets);
	if (taken.ErrorCode() != core::DisplayManagerResult::Success) {
		U_LOG_W("The PS VR2's display can't be switched off: taking it gave %d (0x%08x)", (int)taken.ErrorCode(),
		        (unsigned)(int32_t)taken.ExtendedErrorCode());
	} else {
		const auto applied = taken.State().TryApply(core::DisplayStateApplyOptions::None);
		const auto now = manager.TryAcquireTargetsAndReadCurrentState(targets);
		const bool read = now.ErrorCode() == core::DisplayManagerResult::Success;
		if (read && now.State().GetPathForTarget(targets.GetAt(0)) == nullptr) {
			output = MSWIN_HEADSET_OUTPUT_OFF;
		} else {
			U_LOG_W("Switching off the PS VR2's display gave %d (0x%08x), and Windows %s", (int)applied.Status(),
			        (unsigned)(int32_t)applied.ExtendedErrorCode(),
			        read ? "still has a picture on it" : "doesn't say what is on it");
		}
		manager.ReleaseTarget(targets.GetAt(0));
	}
	manager.Close();
	return output;
}

//! On a thread of its own, so the caller's COM apartment stays as it is. False: it failed, @p failed with the reason is in the log.
template <typename F>
bool
with_windows(const char *failed, F call)
{
	bool good = false;
	std::thread([&] {
		try {
			winrt::init_apartment();
		} catch (const winrt::hresult_error &) {
			return;
		}
		try {
			call();
			good = true;
		} catch (const winrt::hresult_error &e) {
			U_LOG_W("%s: %s (0x%08x)", failed, winrt::to_string(e.message()).c_str(), (unsigned)e.code().value);
		} catch (const std::exception &e) {
			U_LOG_W("%s: %s", failed, e.what());
		}
		// What winrt keeps for the next time must not outlive the apartment.
		winrt::clear_factory_cache();
		winrt::uninit_apartment();
	}).join();
	return good;
}

/*
 * NVIDIA's driver keeps headsets it has marked for its own direct mode from Windows, but still tells about them through
 * NVAPI. Only to say so instead of "not connected": without NVIDIA's driver this is false. Functions and numbers from
 * nvapi.h and nvapi_interface.h, which NVIDIA publishes (github.com/NVIDIA/nvapi).
 */
struct NvDisplayId // NV_GPU_DISPLAYIDS_V2, whose version number is 3
{
	uint32_t version, connector, id, flags;
};
struct NvEdid // NV_EDID_V3
{
	uint32_t version;
	uint8_t data[256];
	uint32_t size, edid_id, offset;
};
static_assert(sizeof(NvDisplayId) == 16 && sizeof(NvEdid) == 272);
constexpr uint32_t NV_IS_CONNECTED = 1u << 6;

template <typename T>
constexpr uint32_t
nv_version(uint32_t number)
{
	return (uint32_t)sizeof(T) | (number << 16);
}

bool
hidden_by_nvidia()
{
	// Stays loaded: NVIDIA's Vulkan driver uses it in this process too.
	const HMODULE dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (dll == nullptr) {
		return false;
	}
	const auto query = (void *(__cdecl *)(uint32_t))GetProcAddress(dll, "nvapi_QueryInterface");
	if (query == nullptr) {
		return false;
	}
	const auto initialize = (int(__cdecl *)())query(0x0150e828);
	const auto enum_gpus = (int(__cdecl *)(void **, uint32_t *))query(0xe5ac921f);
	const auto get_ids = (int(__cdecl *)(void *, NvDisplayId *, uint32_t *))query(0x785210a2);
	const auto get_edid = (int(__cdecl *)(void *, uint32_t, NvEdid *))query(0x37d32e69);
	if (initialize == nullptr || enum_gpus == nullptr || get_ids == nullptr || get_edid == nullptr ||
	    initialize() != 0) {
		return false;
	}

	void *gpus[64] = {};
	uint32_t gpu_count = 0;
	if (enum_gpus(gpus, &gpu_count) != 0) {
		return false;
	}
	for (uint32_t g = 0; g < gpu_count; g++) {
		uint32_t count = 0;
		if (get_ids(gpus[g], nullptr, &count) != 0 || count == 0) {
			continue;
		}
		std::vector<NvDisplayId> ids(count, NvDisplayId{nv_version<NvDisplayId>(3), 0, 0, 0});
		if (get_ids(gpus[g], ids.data(), &count) != 0) {
			continue;
		}
		ids.resize((std::min)((size_t)count, ids.size()));
		for (const NvDisplayId &id : ids) {
			NvEdid edid = {};
			edid.version = nv_version<NvEdid>(3);
			if ((id.flags & NV_IS_CONNECTED) != 0 && get_edid(gpus[g], id.id, &edid) == 0 &&
			    is_ps_vr2(edid.data, edid.size)) {
				return true;
			}
		}
	}
	return false;
}

mswin_headset_find_fn replaced_find = nullptr;
mswin_headset_switch_off_fn replaced_switch_off = nullptr;

} // namespace


/*
 *
 * 'Exported' functions.
 *
 */

extern "C" int
mswin_headset_choose(const struct mswin_headset_display *displays, uint32_t count)
{
	for (uint32_t i = 0; i < count; i++) {
		if (displays[i].connected && is_ps_vr2(displays[i].edid, displays[i].edid_size)) {
			return (int)i;
		}
	}
	return -1;
}

extern "C" void
mswin_headset_replace_find(mswin_headset_find_fn find)
{
	replaced_find = find;
}

extern "C" void
mswin_headset_replace_switch_off(mswin_headset_switch_off_fn switch_off)
{
	replaced_switch_off = switch_off;
}

extern "C" enum mswin_headset_output
mswin_headset_switch_off(const struct mswin_headset_display *headset)
{
	if (replaced_switch_off != nullptr) {
		return replaced_switch_off(headset);
	}

	mswin_headset_output output = MSWIN_HEADSET_OUTPUT_UNKNOWN;
	try {
		if (!with_windows("Switching off the PS VR2's display failed", [&] { output = switch_off(*headset); })) {
			return MSWIN_HEADSET_OUTPUT_UNKNOWN;
		}
		// Not listed can also mean hidden: that happens before this when SteamVR is started meanwhile.
		if (output == MSWIN_HEADSET_OUTPUT_GONE && hidden_by_nvidia()) {
			U_LOG_W("NVIDIA's driver hides the PS VR2's display already, so it can't be switched off");
			output = MSWIN_HEADSET_OUTPUT_UNKNOWN;
		}
	} catch (const std::exception &e) {
		U_LOG_W("Switching off the PS VR2's display failed: %s", e.what());
	}
	return output;
}

extern "C" enum mswin_headset_result
mswin_headset_find(struct mswin_headset_display *out_display)
{
	if (replaced_find != nullptr) {
		return replaced_find(out_display);
	}

	std::vector<mswin_headset_display> displays;

	try {
		if (!with_windows("Windows didn't list its displays", [&] { displays = list_displays(); })) {
			return MSWIN_HEADSET_NO_LIST;
		}
		const int index = mswin_headset_choose(displays.data(), (uint32_t)displays.size());
		if (index >= 0) {
			*out_display = displays[index];
			return MSWIN_HEADSET_FOUND;
		}
		if (hidden_by_nvidia()) {
			return MSWIN_HEADSET_HIDDEN;
		}
	} catch (const std::exception &e) {
		U_LOG_W("Looking for the PS VR2's display failed: %s", e.what());
		return MSWIN_HEADSET_NO_LIST;
	}

	return MSWIN_HEADSET_NOT_FOUND;
}
