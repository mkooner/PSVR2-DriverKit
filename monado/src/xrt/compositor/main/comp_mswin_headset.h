// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Finds the PS VR2's display on Windows, by its EDID. Only looks, takes nothing.
 * @ingroup comp_main
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! What Windows uses a display for (Windows.Devices.Display.DisplayMonitorUsageKind).
enum mswin_headset_usage
{
	//! Part of the desktop, or could be.
	MSWIN_HEADSET_USAGE_DESKTOP = 0,
	//! A headset by its EDID: never part of the desktop, for programs to take.
	MSWIN_HEADSET_USAGE_HEADSET = 1,
	//! Taken off the desktop in Windows' settings, for programs to take.
	MSWIN_HEADSET_USAGE_SPECIAL = 2,
};

//! One display output of one graphics card.
struct mswin_headset_display
{
	//! The graphics card, as VkPhysicalDeviceIDProperties::deviceLUID.
	uint8_t adapter_luid[8];

	//! The output on it: DisplayTarget.AdapterRelativeId, what vkGetWinrtDisplayNV asks for.
	uint32_t target_id;

	bool connected;

	enum mswin_headset_usage usage;

	//! The start of the EDID, and how much of it there is.
	uint8_t edid[128];
	uint32_t edid_size;
};

enum mswin_headset_result
{
	MSWIN_HEADSET_FOUND,

	//! No display of a PS VR2 at all.
	MSWIN_HEADSET_NOT_FOUND,

	//! Connected, but the graphics driver keeps it from Windows.
	MSWIN_HEADSET_HIDDEN,

	//! Windows didn't tell its displays.
	MSWIN_HEADSET_NO_LIST,
};

/*!
 * The first connected PS VR2 among @p displays, by its EDID and nothing else.
 *
 * @return its index, or -1: never another display instead.
 */
int
mswin_headset_choose(const struct mswin_headset_display *displays, uint32_t count);

/*!
 * Looks for the PS VR2 among the displays that Windows knows, on every graphics card.
 *
 * @param[out] out_display Filled in for MSWIN_HEADSET_FOUND.
 */
enum mswin_headset_result
mswin_headset_find(struct mswin_headset_display *out_display);

typedef enum mswin_headset_result (*mswin_headset_find_fn)(struct mswin_headset_display *out_display);

//! For tests: mswin_headset_find calls @p find instead of looking at the real displays. NULL: looks again.
void
mswin_headset_replace_find(mswin_headset_find_fn find);

enum mswin_headset_output
{
	//! Read back from Windows: no picture goes to the display any more.
	MSWIN_HEADSET_OUTPUT_OFF,

	//! Windows doesn't list the display any more, so there was nothing to switch off.
	MSWIN_HEADSET_OUTPUT_GONE,

	//! It may still be on. The log says why.
	MSWIN_HEADSET_OUTPUT_UNKNOWN,
};

/*!
 * Switches off the graphics card's output to @p headset and reads back whether it is off. For after the display was given
 * back: nothing says that this alone ends the picture. Touches no other display.
 */
enum mswin_headset_output
mswin_headset_switch_off(const struct mswin_headset_display *headset);

typedef enum mswin_headset_output (*mswin_headset_switch_off_fn)(const struct mswin_headset_display *headset);

//! For tests: mswin_headset_switch_off calls @p switch_off instead. NULL: the real one again.
void
mswin_headset_replace_switch_off(mswin_headset_switch_off_fn switch_off);

#ifdef __cplusplus
}
#endif
