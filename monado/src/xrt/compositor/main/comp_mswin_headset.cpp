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

//! The connected displays that Windows knows, whether the desktop uses them or not.
std::vector<mswin_headset_display>
list_displays()
{
	std::vector<mswin_headset_display> displays;

	const auto manager = display::Core::DisplayManager::Create(display::Core::DisplayManagerOptions::None);
	for (const auto &target : manager.GetCurrentTargets()) {
		if (!target.IsConnected()) {
			continue;
		}
		const auto monitor = target.TryGetMonitor();
		if (monitor == nullptr) {
			continue;
		}

		mswin_headset_display d = {};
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
			continue; // A display without an EDID isn't the headset, and mustn't hide it.
		}

		displays.push_back(d);
	}
	manager.Close();

	return displays;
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

extern "C" enum mswin_headset_result
mswin_headset_find(struct mswin_headset_display *out_display)
{
	if (replaced_find != nullptr) {
		return replaced_find(out_display);
	}

	std::vector<mswin_headset_display> displays;
	bool listed = false;

	try {
		// On a thread of its own, so the caller's COM apartment stays as it is.
		std::thread([&] {
			try {
				winrt::init_apartment();
			} catch (const winrt::hresult_error &) {
				return;
			}
			try {
				displays = list_displays();
				listed = true;
			} catch (const winrt::hresult_error &e) {
				U_LOG_W("Windows didn't list its displays: %s (0x%08x)",
				        winrt::to_string(e.message()).c_str(), (unsigned)e.code().value);
			} catch (const std::exception &e) {
				U_LOG_W("Windows didn't list its displays: %s", e.what());
			}
			// What winrt keeps for the next time must not outlive the apartment.
			winrt::clear_factory_cache();
			winrt::uninit_apartment();
		}).join();

		if (!listed) {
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
