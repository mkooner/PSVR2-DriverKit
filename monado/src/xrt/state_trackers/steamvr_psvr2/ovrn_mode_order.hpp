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

#ifdef _WIN32
#include "ovrn_mode_order_windows.hpp"
#else

#include "ovrn_log.hpp"

#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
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

/*!
 * Where the wanted rate goes (the layer reads the same path): in the home folder, which the driver and SteamVR's
 * compositor see alike. Started through Steam, the driver (vrserver) runs in Steam's runtime container, where
 * XDG_RUNTIME_DIR is a private folder, while Steam starts vrcompositor on the host (it needs cap_sys_nice): with the file
 * in the runtime folder (until 2026-12-20) the layer never saw it and stayed idle, and SteamVR paced 120 Hz at 90.
 */
inline std::string
mode_order_rate_path()
{
	const char *home = getenv("HOME");
	if (home != nullptr && home[0] == '/') {
		return std::string(home) + "/.local/state/psvr2-driverkit/steamvr-refresh-hz";
	}
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (runtime != nullptr && runtime[0] != '\0') {
		return std::string(runtime) + "/psvr2-driverkit/steamvr-refresh-hz";
	}
	return "/tmp/psvr2-driverkit-" + std::to_string((unsigned)getuid()) + "/steamvr-refresh-hz";
}

//! What the layer did, for the log (it writes to the same path).
inline std::string
mode_order_log_path()
{
	const std::string rate = mode_order_rate_path();
	return rate.substr(0, rate.rfind('/')) + "/display.log";
}

//! How much of it is in the log already.
inline std::streamoff &
mode_order_log_done()
{
	static std::streamoff done = 0;
	return done;
}

//! Puts the layer's new lines in our log, looking once a second (RunFrame).
inline void
mode_order_forward_log(int64_t now_ns)
{
	static int64_t next_ns = 0;
	if (now_ns < next_ns) {
		return;
	}
	next_ns = now_ns + 1000000000;
	std::ifstream f(mode_order_log_path());
	if (!f || !f.seekg(mode_order_log_done())) {
		return;
	}
	std::string line;
	while (std::getline(f, line) && !f.eof()) { // a line without its end is still being written
		log("ovrn: SteamVR's compositor: %s\n", line.c_str());
		mode_order_log_done() += (std::streamoff)line.size() + 1;
	}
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

//! Whether the layer's manifest is in place this session (mode_order_setup), so it loads into SteamVR's compositor.
inline bool &
mode_order_layer_registered()
{
	static bool registered = false;
	return registered;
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
	unlink(mode_order_log_path().c_str()); // the last session's
	mode_order_log_done() = 0;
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
	         "and fills in its Facet renderer's event queries for direct mode (only active in vrcompositor)\",\n"
	         "        \"disable_environment\": { \"PSVR2_MODE_ORDER_DISABLE\": \"1\" }\n"
	         "    }\n"
	         "}\n",
	         lib.c_str());
	const bool manifest_ok = mode_order_read(manifest) == json || mode_order_write(manifest, json);
	const char *off = getenv("PSVR2_MODE_ORDER_DISABLE");
	mode_order_layer_registered() = manifest_ok && !(off != nullptr && off[0] != '\0' && strcmp(off, "0") != 0);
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

/*!
 * Measurement only: the Room View capture in the same layer (room_view_capture.c) logs what SteamVR's compositor feeds
 * its camera shaders while its trigger file exists. OVRN_ROOM_VIEW_CAPTURE=<log path> (or 1: DriverKit's log folder)
 * writes it; otherwise it's removed, so the capture stays off.
 */
inline void
room_view_capture_setup()
{
	const std::string rate = mode_order_rate_path();
	const std::string trigger = rate.substr(0, rate.rfind('/')) + "/room-view-capture";
	const char *want = getenv("OVRN_ROOM_VIEW_CAPTURE");
	if (want == nullptr || want[0] == '\0' || strcmp(want, "0") == 0) {
		unlink(trigger.c_str());
		return;
	}
	std::string out = want;
	if (out == "1") {
		const char *home = getenv("HOME");
		char name[64];
		snprintf(name, sizeof(name), "roomview-capture-%ld.log", (long)time(nullptr));
		out = std::string(home != nullptr ? home : "/tmp") + "/.local/share/PSVR2-DriverKit/kit/logs/" + name;
	}
	const bool ok = mode_order_write(trigger, out + "\n");
	log("ovrn: Room View capture (OVRN_ROOM_VIEW_CAPTURE, measurement): %s -> %s\n", ok ? "on" : "could not be set up",
	    out.c_str());
}

//! There while Steam's theater screen shows a game; written by the layer in SteamVR's compositor (theater_feed.c).
inline std::string
theater_screen_path()
{
	const std::string rate = mode_order_rate_path();
	return rate.substr(0, rate.rfind('/')) + "/theater-screen";
}

/*!
 * Steam's theater screen (theater_feed.c, in the same layer). @p full_rate: flat games there at their own rate. @p watch:
 * tell the driver when the screen is up (the gamepad). Either writes the layer's file with the screen's overlay key, and
 * its third line says when it's only to watch; neither removes it. SteamVR's compositor reads it when it starts.
 */
inline void
theater_feed_setup(bool full_rate, bool watch)
{
	const std::string rate = mode_order_rate_path();
	const std::string file = rate.substr(0, rate.rfind('/')) + "/theater-feed";
	unlink(theater_screen_path().c_str()); // a last session's
	if (!full_rate && !watch) {
		unlink(file.c_str());
		return;
	}
	const bool ok = mode_order_write(file, full_rate ? "valve.steam.desktopgame\n" : "valve.steam.desktopgame\n\nwatch\n");
	log("ovrn: flat games in Steam's theater screen: at %s rate%s\n", full_rate ? "their own" : "Steam's",
	    ok && mode_order_layer_registered() ? "" : " (the layer could not be set up)");
}

} // namespace ovrn

#endif // _WIN32
