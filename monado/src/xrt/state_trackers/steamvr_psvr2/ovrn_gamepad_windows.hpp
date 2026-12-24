// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: no gamepad for Steam's theater screen. Linux makes one with uinput; Windows has no such thing without
 *         another driver installed (windows/steamvr-plugin.md). The same class as on Linux, never present.
 * @ingroup st_ovrn
 */
#pragma once

// Included by ovrn_gamepad.hpp, after what both systems share.

namespace ovrn {

constexpr const char *kHideHalvesFlag = "";

//! Nothing to hide: that is for Linux's udev rules.
inline bool
hide_half_gamepads(bool hide)
{
	(void)hide;
	return true;
}

inline bool
half_gamepads_visible()
{
	return false;
}

class Gamepad
{
public:
	bool
	present() const
	{
		return false;
	}

	void
	add(int64_t now_ns)
	{
		(void)now_ns;
	}

	void
	remove(const char *why)
	{
		(void)why;
	}

	uint32_t
	pressesTake()
	{
		return 0;
	}

	void
	update(const pad::Sense &in, bool live)
	{
		(void)in;
		(void)live;
	}
};

} // namespace ovrn
