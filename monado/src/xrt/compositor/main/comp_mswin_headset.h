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

	//! See mswin_headset_read_mark, of the whole EDID.
	uint8_t mark;
};

enum mswin_headset_result
{
	MSWIN_HEADSET_FOUND,

	//! No display of a PS VR2 at all.
	MSWIN_HEADSET_NOT_FOUND,

	//! Connected, but NVIDIA's driver keeps it from Windows.
	MSWIN_HEADSET_HIDDEN,

	//! AMD's driver knows it, but Windows doesn't.
	MSWIN_HEADSET_HIDDEN_BY_AMD,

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
 * What a display says about itself to Windows, in Microsoft's block of its EDID. Windows only gives displays with one to
 * programs, and keeps them off the desktop.
 *
 * @param edid The whole EDID, with its extension blocks.
 * @return the block's version: 1 a headset for Windows Mixed Reality, 2 a headset for other programs, 3 a special display.
 *         0: there is none.
 */
uint8_t
mswin_headset_read_mark(const uint8_t *edid, uint32_t size);

/*!
 * One display in words, for the log: its output, maker and product, what Windows uses it for and what it says itself.
 * Never its serial number.
 */
void
mswin_headset_describe(const struct mswin_headset_display *display, char *out_text, uint32_t size);

/*!
 * Looks for the PS VR2 among the displays that Windows knows, on every graphics card. The log gets the Windows version, the
 * graphics cards with their drivers and all connected displays, once and again when something of it has changed.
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

namespace winrt::Windows::Devices::Display::Core {
struct DisplayManager;
struct DisplayTarget;
} // namespace winrt::Windows::Devices::Display::Core

/*!
 * What mswin_headset_switch_off does, for a @p manager that has the display already: another one wouldn't get it. Doesn't give
 * it back. Throws winrt::hresult_error.
 *
 * @param target        The PS VR2's and no other, the caller has seen to that.
 * @param[out] out_took Whether @p manager has the display afterwards.
 * @return MSWIN_HEADSET_OUTPUT_OFF or MSWIN_HEADSET_OUTPUT_UNKNOWN.
 */
enum mswin_headset_output
mswin_headset_switch_off_with(const winrt::Windows::Devices::Display::Core::DisplayManager &manager,
                              const winrt::Windows::Devices::Display::Core::DisplayTarget &target,
                              bool &out_took);
#endif
