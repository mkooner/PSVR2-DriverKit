// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: our layer in SteamVR's compositor isn't there, nor what it carries. The functions of ovrn_mode_order.hpp,
 *         each saying once what is missing (windows/steamvr-plugin.md has the whole list).
 *
 * The layer repairs SteamVR's Vulkan compositor on Linux. On Windows SteamVR drives the headset's display through the
 * GPU's own direct mode.
 * @ingroup st_ovrn
 */
#pragma once

#include "ovrn_log.hpp"

#include <cstdint>
#include <cstdlib>
#include <string>

namespace ovrn {

inline void
mode_order_setup(bool steamvr_display, double refresh_hz)
{
	(void)steamvr_display;
	log("ovrn: display mode order layer: not on Windows (it repairs SteamVR's Linux compositor): SteamVR picks the "
	    "display's mode itself, the headset runs at %.2f Hz\n",
	    refresh_hz);
}

//! Without the layer SteamVR's compositor has nothing to tell us.
inline void
mode_order_forward_log(int64_t now_ns)
{
	(void)now_ns;
}

inline bool
mode_order_layer_registered()
{
	return false;
}

inline void
room_view_capture_setup()
{
	const char *want = getenv("OVRN_ROOM_VIEW_CAPTURE");
	if (want != nullptr && want[0] != '\0' && want[0] != '0') {
		log("ovrn: Room View capture (OVRN_ROOM_VIEW_CAPTURE, measurement): not on Windows\n");
	}
}

//! Nothing writes it on Windows: no theater screen is ever seen.
inline std::string
theater_screen_path()
{
	return {};
}

inline void
theater_feed_setup(bool full_rate, bool watch)
{
	(void)full_rate;
	(void)watch;
	log("ovrn: flat games in Steam's theater screen: at Steam's rate (our full-rate feed is Linux only)\n");
}

} // namespace ovrn
