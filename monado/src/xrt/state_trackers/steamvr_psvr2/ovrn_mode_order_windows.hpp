// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: our layer in SteamVR's compositor is left out, with all it carries (windows/steamvr-plugin.md says why
 *         for each). The functions of ovrn_mode_order.hpp the shared code calls, doing nothing.
 * @ingroup st_ovrn
 */
#pragma once

#include <cstdint>
#include <string>

namespace ovrn {

inline void
mode_order_setup(bool steamvr_display, double refresh_hz)
{
	(void)steamvr_display;
	(void)refresh_hz;
}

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
{}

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
}

} // namespace ovrn
