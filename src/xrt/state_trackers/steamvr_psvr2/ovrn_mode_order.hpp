// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Sets up the display mode order layer (targets/steamvr_psvr2/display_mode_order_layer.c) for SteamVR's
 *         compositor: its Vulkan manifest, and the refresh rate SteamVR should keep.
 *
 * SteamVR's compositor keeps 90 Hz when the wanted mode is the first of the headset's size in the display's mode list
 * (119.88 Hz on the PS VR2, issue #10); the layer lists the wanted mode after the others. The driver loads before the
 * compositor starts, so both files are there when it creates its Vulkan instance.
 *
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_log.hpp"

#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace ovrn {

//! The layer's library, next to this driver (<plugin>/bin/linux64).
inline std::string
mode_order_layer_library()
{
	Dl_info info = {};
	if (dladdr(reinterpret_cast<void *>(&mode_order_layer_library), &info) == 0 || info.dli_fname == nullptr) {
		return {};
	}
	std::string p = info.dli_fname;
	const size_t slash = p.rfind('/');
	if (slash == std::string::npos) {
		return {};
	}
	return p.substr(0, slash) + "/libVkLayer_psvr2_display_mode_order.so";
}

//! Where the wanted rate goes (the layer reads the same path).
inline std::string
mode_order_rate_path()
{
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime != nullptr && runtime[0] != '\0') {
		return std::string(runtime) + "/psvr2-driverkit/steamvr-refresh-hz";
	}
	return "/tmp/psvr2-driverkit-" + std::to_string((unsigned)getuid()) + "/steamvr-refresh-hz";
}

//! Vulkan's per-user implicit layer folder.
inline std::string
mode_order_manifest_path()
{
	const char *data = getenv("XDG_DATA_HOME");
	std::string base;
	if (data != nullptr && data[0] != '\0') {
		base = data;
	} else {
		const char *home = getenv("HOME");
		if (home == nullptr || home[0] == '\0') {
			return {};
		}
		base = std::string(home) + "/.local/share";
	}
	return base + "/vulkan/implicit_layer.d/VkLayer_PSVR2_display_mode_order.json";
}

inline bool
mode_order_mkdirs(const std::string &file)
{
	for (size_t i = 1; i < file.size(); i++) {
		if (file[i] == '/') {
			const std::string dir = file.substr(0, i);
			if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
				return false;
			}
		}
	}
	return true;
}

inline std::string
mode_order_read(const std::string &path)
{
	std::ifstream f(path);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

inline bool
mode_order_write(const std::string &path, const std::string &text)
{
	if (!mode_order_mkdirs(path)) {
		return false;
	}
	const std::string tmp = path + ".tmp";
	{
		std::ofstream f(tmp, std::ios::trunc);
		f << text;
		if (!f) {
			return false;
		}
	}
	return rename(tmp.c_str(), path.c_str()) == 0;
}

/*!
 * @p steamvr_display: SteamVR drives the display (not driver direct mode). Writes the layer's manifest (when the
 * library is there; rewritten only when it changed) and the rate SteamVR should keep, or removes the rate in direct
 * mode, where the layer then does nothing.
 */
inline void
mode_order_setup(bool steamvr_display, double refresh_hz)
{
	const std::string lib = mode_order_layer_library();
	const std::string manifest = mode_order_manifest_path();
	const std::string rate = mode_order_rate_path();
	if (lib.empty() || access(lib.c_str(), R_OK) != 0 || manifest.empty()) {
		log("ovrn: display mode order layer: not in this build, SteamVR keeps its own mode order\n");
		return;
	}
	char json[2048];
	snprintf(json, sizeof(json),
	         "{\n"
	         "    \"file_format_version\": \"1.1.0\",\n"
	         "    \"layer\": {\n"
	         "        \"name\": \"VK_LAYER_PSVR2_display_mode_order\",\n"
	         "        \"type\": \"GLOBAL\",\n"
	         "        \"library_path\": \"%s\",\n"
	         "        \"api_version\": \"1.4.0\",\n"
	         "        \"implementation_version\": \"1\",\n"
	         "        \"description\": \"PSVR2-DriverKit: keeps the PS VR2's refresh rate in SteamVR's compositor "
	         "(only active in vrcompositor)\",\n"
	         "        \"disable_environment\": { \"PSVR2_MODE_ORDER_DISABLE\": \"1\" }\n"
	         "    }\n"
	         "}\n",
	         lib.c_str());
	const bool manifest_ok = mode_order_read(manifest) == json || mode_order_write(manifest, json);
	if (!steamvr_display) {
		unlink(rate.c_str());
		log("ovrn: display mode order layer: %s; idle (direct mode: Monado drives the display)\n",
		    manifest_ok ? "registered" : "could not be registered");
		return;
	}
	char hz[64];
	snprintf(hz, sizeof(hz), "%.3f\n", refresh_hz);
	const bool rate_ok = mode_order_write(rate, hz);
	log("ovrn: display mode order layer: %s (%s); SteamVR's compositor keeps %.2f Hz%s\n",
	    manifest_ok ? "registered" : "could not be registered", manifest.c_str(), refresh_hz,
	    rate_ok ? "" : " (the rate could not be written: layer idle)");
}

} // namespace ovrn
