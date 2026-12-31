// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  DriverKit's settings file and the settings read from it by more than one part of the driver.
 * @ingroup st_ovrn
 */

#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef _WIN32
#include "os/os_path_windows.hpp"

/*
 * POSIX's, for everything in this driver. An empty value takes the variable away on Windows, where it can't be empty;
 * this driver's readers treat the two alike.
 */
static inline int
setenv(const char *name, const char *value, int overwrite)
{
	return !overwrite && getenv(name) != NULL ? 0 : _putenv_s(name, value);
}
#endif

namespace ovrn {

/*!
 * DriverKit's settings file ($XDG_CONFIG_HOME/PSVR2-DriverKit/settings.conf, KEY=VALUE lines), read by the driver
 * itself so a setting applies however SteamVR is started (from Steam too, not only from DriverKit).
 */
inline std::string
driverkit_config_dir()
{
#ifdef _WIN32
	const char *xdg = getenv("LOCALAPPDATA"); // where the DriverKit app has them too
#else
	const char *xdg = getenv("XDG_CONFIG_HOME");
#endif
	const char *home = getenv("HOME");
	const std::string base = xdg != NULL && *xdg != '\0' ? std::string(xdg)
	                         : home != NULL           ? std::string(home) + "/.config"
	                                                  : std::string();
	return base.empty() ? std::string() : base + "/PSVR2-DriverKit";
}

inline std::string
driverkit_settings_path()
{
	const std::string dir = driverkit_config_dir();
	return dir.empty() ? std::string() : dir + "/settings.conf";
}

/*!
 * The settings DriverKit's SteamVR start worked out for the driver (driver-settings.env next to settings.conf,
 * KEY=VALUE lines, written by launch-steamvr.sh before each start). DriverKit starts SteamVR through Steam, so the
 * start's own environment doesn't reach vrserver; the file carries it, and it is kept so a start from Steam alone
 * gets the same settings. Recordings and debug logs are never in it (DriverKit starts those sessions directly).
 */
inline std::string
driverkit_kept_settings_path()
{
	const std::string dir = driverkit_config_dir();
	return dir.empty() ? std::string() : dir + "/driver-settings.env";
}

/*!
 * Puts the file's settings into this process's environment, each only where the environment doesn't already have
 * that variable (a start's own environment wins). Before anything reads its settings (provider Init). Lines that
 * aren't KEY=VALUE with KEY of A-Z, 0-9 and _ are skipped, as are comments. Returns the names applied, space
 * separated; *out_skipped gets the names that were already set.
 */
inline std::string
apply_kept_settings(const std::string &path, std::string *out_skipped)
{
	std::string applied;
	FILE *f = path.empty() ? NULL : fopen(path.c_str(), "r");
	if (f == NULL) {
		return applied;
	}
	char line[4096];
	while (fgets(line, sizeof(line), f) != NULL) {
		std::string s = line;
		while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) {
			s.pop_back();
		}
#ifdef _WIN32
		s = xrt::auxiliary::os::path_from_utf8(s); // PSVR2_DRIVER_LOG_DIR and other folders
#endif
		const size_t eq = s.find('=');
		if (s.empty() || s[0] == '#' || eq == std::string::npos || eq == 0) {
			continue;
		}
		const std::string key = s.substr(0, eq);
		if (key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) {
			continue;
		}
		std::string *list = &applied;
		if (getenv(key.c_str()) != NULL) {
			list = out_skipped;
		} else if (setenv(key.c_str(), s.c_str() + eq + 1, 0) != 0) {
			continue;
		}
		if (list != NULL) {
			*list += (list->empty() ? "" : " ") + key;
		}
	}
	fclose(f);
	return applied;
}

//! One key's value in DriverKit's settings file (empty: not there, or no file).
inline std::string
driverkit_setting(const char *key)
{
	const std::string path = driverkit_settings_path();
	FILE *f = path.empty() ? NULL : fopen(path.c_str(), "r");
	if (f == NULL) {
		return {};
	}
	std::string value;
	char line[512];
	const size_t n = strlen(key);
	while (fgets(line, sizeof(line), f) != NULL) {
		if (strncmp(line, key, n) == 0 && line[n] == '=') {
			value = line + n + 1;
			while (!value.empty() && (value.back() == '\n' || value.back() == '\r' || value.back() == ' ')) {
				value.pop_back();
			}
		}
	}
	fclose(f);
#ifdef _WIN32
	value = xrt::auxiliary::os::path_from_utf8(value);
#endif
	return value;
}

/*!
 * DriverKit's controller tracking switches, kept in its settings file under the names the drivers read: put into this
 * process's environment, where it doesn't have them. Before the kept settings (apply_kept_settings): those are from
 * DriverKit's last start, so a switch changed since wouldn't reach a start from Steam alone. Returns what was applied.
 */
inline std::string
apply_tracking_switches()
{
	std::string applied;
	for (const char *key : {"T_CONSTELLATION_JOINT", "T_CONSTELLATION_FOUR_LIGHT_RELOCK", "T_CONSTELLATION_FIT_BY_ANGLE", "T_CONSTELLATION_FAR_FEW_LIGHT",
	                        "T_LED_SYNC_STAY_LIT", "PSSENSE_HIDDEN_HAND"}) {
		const std::string v = driverkit_setting(key);
		if ((v == "0" || v == "1") && getenv(key) == NULL && setenv(key, v.c_str(), 0) == 0) {
			applied += (applied.empty() ? "" : " ") + std::string(key) + "=" + v;
		}
	}
	return applied;
}

/*!
 * How hands are tracked, from the settings file (the dropdowns at DriverKit's "Hand tracking"): PSVR2_HAND_RATE 60 or 30 times a
 * second, PSVR2_HAND_CAMERAS 4 or 2. Into this process's environment as the switches above, and before the kept settings for the
 * same reason. Returns what was applied, "PSVR2_HAND_RATE=30 PSVR2_HAND_CAMERAS=2".
 */
inline std::string
apply_hand_modes()
{
	static const char *const modes[2][3] = {{"PSVR2_HAND_RATE", "60", "30"}, {"PSVR2_HAND_CAMERAS", "4", "2"}};
	std::string applied;
	for (const auto &m : modes) {
		const std::string v = driverkit_setting(m[0]);
		if ((v == m[1] || v == m[2]) && getenv(m[0]) == NULL && setenv(m[0], v.c_str(), 0) == 0) {
			applied += (applied.empty() ? "" : " ") + std::string(m[0]) + "=" + v;
		}
	}
	return applied;
}

/*!
 * Thumbstick calibration, from the settings file (DriverKit's "Calibration Joystick" and the drift fix's settings):
 * PSSENSE_STICK_CALIBRATION auto/manual/off, PSSENSE_STICK_CENTER_LEFT_X/Y and _RIGHT_X/Y the manual centres,
 * PSSENSE_STICK_DEADZONE 0..0.5. Into this process's environment as the switches above, and before the kept
 * settings for the same reason.
 * A value the driver would not understand is left out (the driver clamps the centre and deadzone again). Returns
 * what was applied.
 */
inline std::string
apply_stick_calibration()
{
	std::string applied;
	const std::string calib = driverkit_setting("PSSENSE_STICK_CALIBRATION");
	if ((calib == "auto" || calib == "manual" || calib == "off") && getenv("PSSENSE_STICK_CALIBRATION") == NULL &&
	    setenv("PSSENSE_STICK_CALIBRATION", calib.c_str(), 0) == 0) {
		applied += "PSSENSE_STICK_CALIBRATION=" + calib;
	}
	// A number the driver can read: digits, at most one dot, an optional sign.
	auto numeric = [](const std::string &v) {
		size_t i = (!v.empty() && (v[0] == '-' || v[0] == '+')) ? 1 : 0;
		bool dot = false, digit = false;
		for (; i < v.size(); i++) {
			if (v[i] == '.' && !dot) {
				dot = true;
			} else if (v[i] >= '0' && v[i] <= '9') {
				digit = true;
			} else {
				return false;
			}
		}
		return digit;
	};
	for (const char *key : {"PSSENSE_STICK_CENTER_LEFT_X", "PSSENSE_STICK_CENTER_LEFT_Y", "PSSENSE_STICK_CENTER_RIGHT_X",
	                        "PSSENSE_STICK_CENTER_RIGHT_Y", "PSSENSE_STICK_DEADZONE"}) {
		const std::string v = driverkit_setting(key);
		if (v.empty() || !numeric(v) || getenv(key) != NULL || setenv(key, v.c_str(), 0) != 0) {
			continue;
		}
		applied += (applied.empty() ? "" : " ") + std::string(key) + "=" + v;
	}
	return applied;
}

/*!
 * What the headset's cameras do in SteamVR (DriverKit's "Headset cameras in SteamVR"):
 *  - on: as always: SteamVR's camera switched on for the session (see-through on the headset button, Room View)
 *    and the picture streamed while SteamVR reads it.
 *  - noimages: the same SteamVR camera setup, but no picture is ever sent.
 *  - off: no camera for SteamVR at all (no camera component, SteamVR's camera settings left alone).
 *
 * For finding what crashes SteamVR's compositor on an Intel Arc A750 (2026-11-22, 8 dumps): Mesa 26.3.1's Intel
 * Vulkan driver divides by a descriptor binding's array_size of 0 while compiling one of the compositor's shaders
 * (build_packed_binding_table, anv_nir_apply_pipeline_layout.c:2587, still unguarded on Mesa main), about 2 s after
 * every start with this driver and never with Sony's, which sets up no camera view. Which compositor feature builds
 * that shader is the open question: one start per mode answers whether it's the camera view or our picture.
 */
enum class CameraMode
{
	On,
	NoImages,
	Off,
};

inline const char *
camera_mode_name(CameraMode m)
{
	return m == CameraMode::On ? "on" : m == CameraMode::NoImages ? "noimages" : "off";
}

/*!
 * The camera mode: OVRN_CAMERA_MODE (DriverKit's launch), else CAMERA in DriverKit's settings file (SteamVR started
 * from Steam), else on. OVRN_CAMERA=0 (older switch) is off. Anything else is logged by the caller and taken as on.
 */
inline CameraMode
camera_mode(std::string *out_source, std::string *out_invalid)
{
	const char *old = getenv("OVRN_CAMERA");
	if (old != nullptr && strcmp(old, "0") == 0) {
		*out_source = "OVRN_CAMERA=0";
		return CameraMode::Off;
	}
	const char *env = getenv("OVRN_CAMERA_MODE");
	std::string v = env != nullptr ? env : "";
	*out_source = "OVRN_CAMERA_MODE";
	if (v.empty()) {
		v = driverkit_setting("CAMERA");
		*out_source = "DriverKit's setting";
	}
	if (v.empty()) {
		*out_source = "default";
		return CameraMode::On;
	}
	if (v == "on") {
		return CameraMode::On;
	}
	if (v == "noimages") {
		return CameraMode::NoImages;
	}
	if (v == "off") {
		return CameraMode::Off;
	}
	*out_invalid = v;
	*out_source = "default, the setting wasn't on, noimages or off";
	return CameraMode::On;
}

/*!
 * Driver direct mode (ovrn_direct_mode.hpp), off by default: SteamVR hands its finished frames to the driver and
 * Monado's compositor shows them on the headset, instead of SteamVR's compositor driving the headset's display. For
 * GPUs where SteamVR's own output to the headset flickers (Intel Arc: SteamVR-for-Linux #932 reports black frames
 * interleaved with the image, gone with Monado's compositor on the same machine). OVRN_DIRECT_MODE=1 or 0 (tests,
 * DriverKit's launch), else DIRECT_MODE=1 in DriverKit's settings file.
 */
inline bool
direct_mode_wanted(std::string *out_source)
{
#ifdef _WIN32
	// ovrn_direct_mode_windows.hpp
	const char *asked = getenv("OVRN_DIRECT_MODE");
	const bool by_env = asked != nullptr && asked[0] != '\0';
	const bool on = by_env ? strcmp(asked, "1") == 0 : driverkit_setting("DIRECT_MODE") == "1";
	*out_source = on ? "it's on, but not available on Windows yet" : by_env ? "OVRN_DIRECT_MODE" : "DriverKit's setting";
	return false;
#else
	const char *env = getenv("OVRN_DIRECT_MODE");
	if (env != nullptr && env[0] != '\0') {
		*out_source = "OVRN_DIRECT_MODE";
		return strcmp(env, "1") == 0;
	}
	*out_source = "DriverKit's setting";
	return driverkit_setting("DIRECT_MODE") == "1";
#endif
}

/*!
 * The Sense controllers as one gamepad for flat games on Steam's theater screen (ovrn_gamepad.hpp), off by
 * default. OVRN_THEATER_GAMEPAD=1 or 0 (tests, DriverKit's launch), else THEATER_GAMEPAD=1 in DriverKit's settings file.
 */
inline bool
theater_gamepad_wanted()
{
	const char *env = getenv("OVRN_THEATER_GAMEPAD");
	if (env != nullptr && env[0] != '\0') {
		return strcmp(env, "1") == 0;
	}
	return driverkit_setting("THEATER_GAMEPAD") == "1";
}

/*!
 * Flat games in Steam's theater screen at their own rate (theater_feed.c in SteamVR's compositor) instead of Steam's 30
 * pictures a second: always, not a setting. Where it can't (a Wayland game, no shared buffer layout) Steam's picture stays.
 * OVRN_THEATER_FULL_RATE=0 turns it off, to find out whether a problem comes from it.
 */
inline bool
theater_full_rate_wanted()
{
	const char *env = getenv("OVRN_THEATER_FULL_RATE");
	return env == nullptr || strcmp(env, "0") != 0;
}

/*!
 * Test switch (OVRN_DIRECT_MODE_CAMERA=1, off by default): offer the headset cameras in direct mode anyway, to test
 * whether the SteamVRLinuxFixes layer's Facet event-query patch (keep the layer with OVRN_LINUX_FIXES=1) lets
 * SteamVR's camera views run under Facet (SteamVR-for-Linux #909). Without the patch SteamVR's compositor aborts.
 */
inline bool
direct_mode_camera_test()
{
	const char *e = getenv("OVRN_DIRECT_MODE_CAMERA");
	return e != nullptr && strcmp(e, "1") == 0;
}

#ifdef _WIN32
/*!
 * SteamVR's unpublished interfaces (ovrn_steamvr_internal.hpp) and its camera clock on Windows: on, as on Linux, but the
 * interfaces are checked before each session's first use (ovrn_steamvr_check_windows.hpp). OVRN_STEAMVR_INTERNAL=0
 * turns them off, 1 on; without it STEAMVR_INTERNAL=0 in DriverKit's settings file turns them off.
 */
inline bool
steamvr_internal_wanted()
{
	const char *env = getenv("OVRN_STEAMVR_INTERNAL");
	if (env != nullptr && env[0] != '\0') {
		return strcmp(env, "0") != 0;
	}
	return driverkit_setting("STEAMVR_INTERNAL") != "0";
}
#endif

} // namespace ovrn
