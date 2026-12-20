// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Gets the PS VR2's display from an X11 desktop that uses it as a monitor, so it can be taken for VR.
 * @ingroup comp_main
 *
 * On X11 one thing at a time has a display: vkAcquireXlibDisplayEXT fails while the desktop shows a picture on it. Some
 * desktops turn a headset on as a new monitor when it wakes up (with NVIDIA's driver; SteamVR for Linux issue 926, and
 * Ignition issue 3 for what helps), and again after it's turned off. So this is done around the call itself.
 *
 * Plain C with only libc: also built into the Vulkan layer for SteamVR's compositor. libxcb is opened when it's needed.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

//! Gets a line to log, without a line break.
typedef void (*x11_headset_log_fn)(const char *line);

//! Tries to take the display: a VkResult.
typedef int (*x11_headset_take_fn)(void *ctx);

/*!
 * Turns the PS VR2 (by its EDID) off as a monitor of the desktop on @p display_name (NULL: $DISPLAY), as
 * `xrandr --output ... --off`. Other monitors are left alone, and nothing happens if the desktop doesn't use the headset.
 *
 * @return how many outputs were turned off, or -1 if the X server can't be asked.
 */
int
x11_headset_free(const char *display_name, x11_headset_log_fn log);

/*!
 * Calls @p take with the display free. Again for up to 3 s if that fails while the desktop keeps turning the headset on.
 *
 * @return what @p take returned last.
 */
int
x11_headset_take(const char *display_name, x11_headset_take_fn take, void *ctx, x11_headset_log_fn log);

#ifdef __cplusplus
}
#endif
