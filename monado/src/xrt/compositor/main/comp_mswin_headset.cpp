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

#include <dxgi1_2.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>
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
		d.mark = mswin_headset_read_mark(edid.data(), (uint32_t)edid.size());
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

mswin_headset_output
switch_off(const mswin_headset_display &headset)
{
	namespace core = display::Core;

	const auto manager = core::DisplayManager::Create(core::DisplayManagerOptions::None);
	core::DisplayTarget found{nullptr};
	for (const auto &target : manager.GetCurrentTargets()) {
		mswin_headset_display d;
		// By its EDID too: nothing else may be switched off, whatever is on that output by now.
		if (found == nullptr && describe(target, d) && d.target_id == headset.target_id &&
		    memcmp(d.adapter_luid, headset.adapter_luid, sizeof(d.adapter_luid)) == 0 &&
		    is_ps_vr2(d.edid, d.edid_size)) {
			found = target;
		}
	}
	if (found == nullptr) {
		manager.Close();
		return MSWIN_HEADSET_OUTPUT_GONE;
	}

	bool took = false;
	const mswin_headset_output output = mswin_headset_switch_off_with(manager, found, took);
	if (took) {
		manager.ReleaseTarget(found);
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

/*
 * The same question to AMD's driver, whether or not it does the same: it isn't known. Functions, structures and numbers from
 * adl_sdk.h, adl_structures.h and adl_defines.h, which AMD publishes under the MIT licence
 * (github.com/GPUOpen-LibrariesAndSDKs/display-library). Only asks, changes nothing.
 */
struct AmdAdapter // AdapterInfo
{
	int size, index;
	char udid[256];
	int bus, device, function, vendor;
	char name[256], display_name[256];
	int present, exist;
	char driver_path[256], driver_path_ext[256], pnp[256];
	int os_display_index;
};
struct AmdDisplay // ADLDisplayInfo
{
	int logical_index, physical_index, logical_adapter, physical_adapter;
	int controller;
	char name[256], maker[256];
	int type, output_type, connector, mask, value;
};
struct AmdEdid // ADLDisplayEDIDData
{
	int size, flag, edid_size, block;
	char data[256];
	int reserved[4];
};
constexpr int AMD_IS_CONNECTED = 1;

void *__stdcall
amd_allocate(int size)
{
	return calloc(1, (size_t)size);
}

bool
hidden_by_amd()
{
	const HMODULE dll = LoadLibraryExW(L"atiadlxx.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (dll == nullptr) {
		return false;
	}
	const auto create =
	    (int(__cdecl *)(void *(__stdcall *)(int), int))GetProcAddress(dll, "ADL_Main_Control_Create");
	const auto destroy = (int(__cdecl *)())GetProcAddress(dll, "ADL_Main_Control_Destroy");
	const auto count_adapters = (int(__cdecl *)(int *))GetProcAddress(dll, "ADL_Adapter_NumberOfAdapters_Get");
	const auto get_adapters = (int(__cdecl *)(AmdAdapter *, int))GetProcAddress(dll, "ADL_Adapter_AdapterInfo_Get");
	const auto get_displays =
	    (int(__cdecl *)(int, int *, AmdDisplay **, int))GetProcAddress(dll, "ADL_Display_DisplayInfo_Get");
	const auto get_edid = (int(__cdecl *)(int, int, AmdEdid *))GetProcAddress(dll, "ADL_Display_EdidData_Get");

	bool hidden = false;
	if (create != nullptr && destroy != nullptr && count_adapters != nullptr && get_adapters != nullptr &&
	    get_displays != nullptr && get_edid != nullptr && create(amd_allocate, 1) == 0) {
		int count = 0;
		std::vector<AmdAdapter> adapters;
		if (count_adapters(&count) == 0 && count > 0 && count < 1000) {
			adapters.resize((size_t)count);
			adapters[0].size = sizeof(AmdAdapter);
			if (get_adapters(adapters.data(), (int)(adapters.size() * sizeof(AmdAdapter))) != 0) {
				adapters.clear();
			}
		}
		// One card can be there several times, each time with the same displays.
		for (const AmdAdapter &adapter : adapters) {
			int display_count = 0;
			AmdDisplay *displays = nullptr;
			if (hidden || get_displays(adapter.index, &display_count, &displays, 0) != 0) {
				continue;
			}
			for (int i = 0; displays != nullptr && i < display_count; i++) {
				AmdEdid edid = {};
				edid.size = sizeof(edid);
				hidden = hidden || ((displays[i].value & AMD_IS_CONNECTED) != 0 &&
				                    get_edid(adapter.index, displays[i].logical_index, &edid) == 0 &&
				                    is_ps_vr2((const uint8_t *)edid.data,
				                              (uint32_t)std::clamp(edid.edid_size, 0, (int)sizeof(edid.data))));
			}
			free(displays);
		}
		destroy();
	}
	FreeLibrary(dll);
	return hidden;
}


/*
 *
 * What a log from another PC has to say.
 *
 */

void
add(std::string &text, const char *format, ...)
{
	char part[512];
	va_list args;
	va_start(args, format);
	vsnprintf(part, sizeof(part), format, args);
	va_end(args);
	text += part;
}

std::string
registry_text(const wchar_t *name)
{
	wchar_t value[64] = {};
	DWORD size = sizeof(value) - sizeof(value[0]);
	if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", name, RRF_RT_REG_SZ, nullptr,
	                 value, &size) != ERROR_SUCCESS) {
		return "?";
	}
	return winrt::to_string(value);
}

void
add_windows(std::string &text)
{
	DWORD revision = 0;
	DWORD size = sizeof(revision);
	RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR", RRF_RT_REG_DWORD, nullptr,
	             &revision, &size);
	add(text, "Windows %s, build %s.%lu, %s\n", registry_text(L"DisplayVersion").c_str(),
	    registry_text(L"CurrentBuildNumber").c_str(), revision, registry_text(L"EditionID").c_str());
}

void
add_cards(std::string &text)
{
	winrt::com_ptr<IDXGIFactory1> factory;
	HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void());
	if (FAILED(hr)) {
		add(text, "Graphics cards: Windows didn't list them (0x%08x)\n", (unsigned)hr);
		return;
	}
	winrt::com_ptr<IDXGIAdapter1> adapter;
	for (UINT i = 0; factory->EnumAdapters1(i, adapter.put()) == S_OK; i++, adapter = nullptr) {
		DXGI_ADAPTER_DESC1 desc = {};
		if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
			continue;
		}
		add(text, "Graphics card %08lx:%08lx: %s (%04x:%04x), driver ", (unsigned long)desc.AdapterLuid.HighPart,
		    desc.AdapterLuid.LowPart, winrt::to_string(desc.Description).c_str(), desc.VendorId, desc.DeviceId);
		LARGE_INTEGER v = {};
		hr = adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v);
		if (SUCCEEDED(hr)) {
			add(text, "%d.%d.%d.%d\n", HIWORD(v.HighPart), LOWORD(v.HighPart), HIWORD(v.LowPart), LOWORD(v.LowPart));
		} else {
			add(text, "unknown (0x%08x)\n", (unsigned)hr);
		}
	}
}

//! Everything about this PC that decides how the headset's display can be used. Again only if something has changed.
void
log_system(const std::vector<mswin_headset_display> &displays, bool listed)
{
	std::string text;
	add_windows(text);
	add_cards(text);
	for (const mswin_headset_display &d : displays) {
		char display[256];
		mswin_headset_describe(&d, display, sizeof(display));
		add(text, "%s: %s\n", mswin_headset_choose(&d, 1) == 0 ? "Display, the PS VR2" : "Display", display);
	}
	if (displays.empty()) {
		text += listed ? "Displays: Windows lists none\n" : "Displays: Windows didn't list them\n";
	}

	static std::mutex mutex;
	static std::string last;
	const std::lock_guard<std::mutex> lock(mutex);
	if (text != last) {
		last = text;
		text.pop_back();
		U_LOG_I("This PC, as Windows describes it:\n%s", text.c_str());
	}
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

extern "C" uint8_t
mswin_headset_read_mark(const uint8_t *edid, uint32_t size)
{
	// learn.microsoft.com/windows-hardware/drivers/display/specialized-monitors-edid-extension: a vendor's data block of a
	// CTA-861 extension, with Microsoft's number, then the version.
	constexpr uint8_t CTA = 0x02;
	constexpr uint8_t VENDOR = 3;
	constexpr uint8_t MICROSOFT[3] = {0x5c, 0x12, 0xca};

	for (uint32_t block = 128; block + 128 <= size; block += 128) {
		const uint8_t *b = edid + block;
		const uint32_t end = (std::min)((uint32_t)b[2], 127u);
		for (uint32_t at = 4; b[0] == CTA && at < end; at += 1 + (b[at] & 0x1f)) {
			const uint32_t length = b[at] & 0x1f;
			if ((b[at] >> 5) == VENDOR && length >= 4 && at + length < end &&
			    memcmp(b + at + 1, MICROSOFT, sizeof(MICROSOFT)) == 0) {
				return b[at + 4];
			}
		}
	}
	return 0;
}

extern "C" void
mswin_headset_describe(const struct mswin_headset_display *d, char *out_text, uint32_t size)
{
	static const char *const usage[] = {"a monitor", "a headset", "not for the desktop"};
	static const char *const marks[] = {"an ordinary monitor", "a headset for Windows Mixed Reality",
	                                    "a headset for other programs", "a special display"};

	uint32_t card[2] = {};
	static_assert(sizeof(card) == sizeof(d->adapter_luid));
	memcpy(card, d->adapter_luid, sizeof(card));

	// Three letters of 5 bits.
	const uint32_t maker = d->edid_size >= 12 ? (uint32_t)(d->edid[8] << 8 | d->edid[9]) : 0;
	const uint32_t product = d->edid_size >= 12 ? (uint32_t)(d->edid[11] << 8 | d->edid[10]) : 0;
	const auto letter = [&](uint32_t shift) { return (char)('@' + ((maker >> shift) & 0x1f)); };

	snprintf(out_text, size, "%c%c%c %04x, output %u of graphics card %08x:%08x, for Windows it's %s, by itself %s (mark %u)",
	         letter(10), letter(5), letter(0), product, d->target_id,
	         card[1], card[0], usage[d->usage], d->mark < std::size(marks) ? marks[d->mark] : "something unknown", d->mark);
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

/*!
 * Takes the display once more, with nothing on it, and asks Windows what it has afterwards. Microsoft doesn't say that giving a
 * display back ends its picture, so only what is read back counts.
 */
enum mswin_headset_output
mswin_headset_switch_off_with(const display::Core::DisplayManager &manager,
                              const display::Core::DisplayTarget &target,
                              bool &out_took)
{
	namespace core = display::Core;

	const auto targets = winrt::single_threaded_vector<core::DisplayTarget>();
	targets.Append(target);
	const auto taken = manager.TryAcquireTargetsAndCreateEmptyState(targets);
	out_took = taken.ErrorCode() == core::DisplayManagerResult::Success;
	if (!out_took) {
		U_LOG_W("The PS VR2's display can't be switched off: taking it gave %d (0x%08x)", (int)taken.ErrorCode(),
		        (unsigned)(int32_t)taken.ExtendedErrorCode());
		return MSWIN_HEADSET_OUTPUT_UNKNOWN;
	}
	const auto applied = taken.State().TryApply(core::DisplayStateApplyOptions::None);
	const auto now = manager.TryAcquireTargetsAndReadCurrentState(targets);
	const bool read = now.ErrorCode() == core::DisplayManagerResult::Success;
	if (read && now.State().GetPathForTarget(target) == nullptr) {
		return MSWIN_HEADSET_OUTPUT_OFF;
	}
	U_LOG_W("Switching off the PS VR2's display gave %d (0x%08x), and Windows %s", (int)applied.Status(),
	        (unsigned)(int32_t)applied.ExtendedErrorCode(),
	        read ? "still has a picture on it" : "doesn't say what is on it");
	return MSWIN_HEADSET_OUTPUT_UNKNOWN;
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
		const bool listed = with_windows("Windows didn't list its displays", [&] { displays = list_displays(); });
		try {
			log_system(displays, listed);
		} catch (const winrt::hresult_error &) {
			// Only the log would have been better.
		}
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
		if (hidden_by_amd()) {
			return MSWIN_HEADSET_HIDDEN_BY_AMD;
		}
	} catch (const std::exception &e) {
		U_LOG_W("Looking for the PS VR2's display failed: %s", e.what());
		return MSWIN_HEADSET_NO_LIST;
	}

	return MSWIN_HEADSET_NOT_FOUND;
}
