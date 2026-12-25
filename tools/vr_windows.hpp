// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// What the OpenVR tools (vr*.cpp) need on Windows, included before openvr.h. No other system sees it.
//
// SteamVR's openvr_api.dll is taken from where SteamVR is, as Linux's rpath does it: nothing to install, link or put beside the
// tools, and it always fits the SteamVR that runs. As in psvr2-hand-view (steamvr_hand_view/main.cpp). SteamVR's folder is
// STEAMVR_DIR (launch-steamvr.ps1 sets it), else the ones SteamVR notes in openvrpaths.vrpath.
//
// Built by windows/build-driver.ps1, which has the include folders.
#pragma once

#define OPENVR_BUILD_STATIC // openvr.h: its functions are in the program, below
#include <openvr.h>

#include "os/os_path_windows.hpp"
#include "ovrn_timer_windows.hpp"

#include <cjson/cJSON.h>
#include <dlfcn.h>
#include <unistd.h> // clock_gettime: CLOCK_MONOTONIC is the driver's clock, which the recordings are lined up with

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace vr_windows {

inline std::vector<std::string>
steamvr_folders()
{
	const auto env = [](const char *name) {
		const char *v = std::getenv(name);
		return std::string(v != nullptr ? v : "");
	};
	std::vector<std::string> out;
	if (!env("STEAMVR_DIR").empty()) {
		out.push_back(env("STEAMVR_DIR"));
	}
	const std::string other = env("VR_PATHREG_OVERRIDE"); // as SteamVR itself
	std::ifstream file(other.empty() ? env("LOCALAPPDATA") + "/openvr/openvrpaths.vrpath" : other);
	std::stringstream text;
	text << file.rdbuf();
	cJSON *json = cJSON_Parse(text.str().c_str());
	const cJSON *r;
	cJSON_ArrayForEach(r, cJSON_GetObjectItem(json, "runtime"))
	{
		if (cJSON_IsString(r)) {
			out.push_back(xrt::auxiliary::os::path_from_utf8(r->valuestring));
		}
	}
	cJSON_Delete(json);
	return out;
}

//! Without it the program ends here, as Linux's loader ends one whose library isn't there.
inline void *
library()
{
	static void *const dll = [] {
		for (const std::string &folder : steamvr_folders()) {
			// Never a DLL from the folder that the tool happens to be started in.
			if (!xrt::auxiliary::os::is_full_path(folder)) {
				continue;
			}
			if (void *so = dlopen((folder + "/bin/win64/openvr_api.dll").c_str(), RTLD_NOW | RTLD_LOCAL)) {
				return so;
			}
		}
		std::fprintf(stderr, "SteamVR's openvr_api.dll wasn't found: is SteamVR installed?\n");
		std::exit(1);
	}();
	return dll;
}

template <typename F>
F *
function(const char *name)
{
	F *f = reinterpret_cast<F *>(dlsym(library(), name));
	if (f == nullptr) {
		std::fprintf(stderr, "SteamVR's openvr_api.dll has no %s\n", name);
		std::exit(1);
	}
	return f;
}

//! Before main.
struct Start
{
	Start()
	{
		timer.begin(); // sleeps of 1 ms: 15.6 without it, longer than a refresh
		SetConsoleCtrlHandler(nullptr, FALSE); // whoever started us may have had Ctrl+C off, which we'd inherit
	}
	ovrn::TimerResolution timer;
};
inline Start g_start;

} // namespace vr_windows

// The functions openvr.h's own code and the tools call.
namespace vr {

VR_INTERFACE uint32_t VR_CALLTYPE
VR_InitInternal2(EVRInitError *error, EVRApplicationType type, const char *startup_info)
{
	return vr_windows::function<decltype(VR_InitInternal2)>("VR_InitInternal2")(error, type, startup_info);
}

VR_INTERFACE void VR_CALLTYPE
VR_ShutdownInternal()
{
	vr_windows::function<decltype(VR_ShutdownInternal)>("VR_ShutdownInternal")();
}

VR_INTERFACE void *VR_CALLTYPE
VR_GetGenericInterface(const char *version, EVRInitError *error)
{
	return vr_windows::function<decltype(VR_GetGenericInterface)>("VR_GetGenericInterface")(version, error);
}

VR_INTERFACE bool VR_CALLTYPE
VR_IsInterfaceVersionValid(const char *version)
{
	return vr_windows::function<decltype(VR_IsInterfaceVersionValid)>("VR_IsInterfaceVersionValid")(version);
}

VR_INTERFACE uint32_t VR_CALLTYPE
VR_GetInitToken()
{
	return vr_windows::function<decltype(VR_GetInitToken)>("VR_GetInitToken")();
}

VR_INTERFACE const char *VR_CALLTYPE
VR_GetVRInitErrorAsEnglishDescription(EVRInitError error)
{
	return vr_windows::function<decltype(VR_GetVRInitErrorAsEnglishDescription)>("VR_GetVRInitErrorAsEnglishDescription")(error);
}

} // namespace vr
