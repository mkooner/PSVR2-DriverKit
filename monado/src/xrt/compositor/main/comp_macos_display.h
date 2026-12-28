// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief macOS display selection, mode read-back and gone-display watch (WP-09).
 *
 * The window target (comp_window_macos_wsi.m) picks a display by its
 * CoreGraphics ID (XRT_MACOS_DISPLAY_ID). This file adds the pieces WP-09
 * needs around that choice:
 *
 * - a read-back of the display's current mode, so the borderless full-screen
 *   window can be logged and checked against "that display's mode";
 * - a watch that notices when the chosen display goes away (removed, or
 *   offline), so the runtime can stop presenting and end cleanly instead of
 *   rendering into a display that no longer exists.
 *
 * The gone decision is a pure function (@ref comp_macos_display_gone_decision)
 * with no framework dependencies, so it can be unit tested on its own
 * (macos/tests/display_gone/).
 *
 * Display-mode *changes* are deliberately not done here: they belong to the
 * WP-05 `displays` tool, which refuses the built-in screen. This file only
 * reads.
 *
 * @ingroup comp_main
 */

#pragma once

#include <CoreGraphics/CoreGraphics.h>
#include <stdbool.h>
#include <stdint.h>

/*!
 * Log marker the gone watch prints (once). Scripts and tests grep for this
 * exact substring to notice that the runtime stopped because the display went
 * away. Keep it stable.
 */
#define COMP_MACOS_DISPLAY_GONE_MARKER "DISPLAY-GONE"

/*!
 * Snapshot of a display's state and current mode, from CoreGraphics read-only
 * calls.
 */
struct comp_macos_display_info
{
	//! True when the display answered a mode read-back (it can host a window).
	bool has_mode;
	//! CGDisplayIsBuiltin: the built-in panel. Never change its mode (WP-05 rule).
	bool builtin;
	//! CGDisplayIsOnline at read time.
	bool online;
	//! CGDisplayIsActive at read time.
	bool active;
	//! Current mode's pixel size (not points).
	uint32_t pixel_width;
	uint32_t pixel_height;
	//! Current mode's refresh rate in Hz; 0 when unreadable.
	float refresh_hz;
};

/*!
 * The one gone/not-gone decision, pure so it can be unit tested.
 *
 * A display is gone when it is no longer online (polling) or when the
 * reconfiguration callback reports it removed or disabled. "Disabled" counts
 * as gone because a disabled display hosts no windows. A temporary
 * "not active" state does *not* count: displays go transiently inactive
 * while their mode is being changed (see the WP-05 tool's mode-settle wait),
 * and calling that "gone" would tear down a healthy run.
 *
 * @param online result of CGDisplayIsOnline for the display.
 * @param reconfig_flags CGDisplayChangeSummaryFlags from the reconfiguration
 *        callback, or 0 when the decision comes from polling (no flags).
 */
static inline bool
comp_macos_display_gone_decision(bool online, uint32_t reconfig_flags)
{
	if (!online) {
		return true;
	}
	return (reconfig_flags & (kCGDisplayRemoveFlag | kCGDisplayDisabledFlag)) != 0;
}

struct comp_macos_display_watch;

/*!
 * Also watch where the window server has the output window. In an app that
 * handles no window events (hello_xr) CoreGraphics can go on answering as if
 * the display were still there; the window server has by then moved the window
 * to another display, where nothing of ours must be drawn.
 *
 * @param window_id the window's number (-[NSWindow windowNumber]).
 */
void
comp_macos_display_watch_set_window(struct comp_macos_display_watch *watch, uint32_t window_id);

/*!
 * Read the display's state and current mode. Returns false when the display
 * cannot answer a mode read-back (unknown, or gone), in which case @p out is
 * zeroed. Never changes anything.
 */
bool
comp_macos_display_query(uint32_t display_id, struct comp_macos_display_info *out);

/*!
 * Start watching @p display_id for going away.
 *
 * Two mechanisms, because the callback alone is not enough for a command-line
 * client: the CoreGraphics reconfiguration callback (exact, but only delivered
 * when the host application services events) and a throttled CGDisplayIsOnline
 * poll from @ref comp_macos_display_watch_gone (always works). Both feed the
 * same @ref comp_macos_display_gone_decision.
 *
 * Test hook: with XRT_MACOS_TEST_DISPLAY_GONE=1 the watch reports the display
 * gone after XRT_MACOS_TEST_DISPLAY_GONE_SEC seconds (default 2), without any
 * real event. The log line says SIMULATED. Used to exercise the
 * display-gone response path on a Mac that has no display to unplug.
 *
 * Returns an opaque watch handle, or NULL when the watch could not be set up
 * (the caller keeps running unwatched, with a warning).
 */
struct comp_macos_display_watch *
comp_macos_display_watch_start(uint32_t display_id);

/*!
 * True once the watched display has been reported gone (by callback, poll, or
 * the test hook). Safe to call every frame; the polling check inside is
 * throttled (about every 200 ms). @p watch may be NULL (returns false).
 */
bool
comp_macos_display_watch_gone(struct comp_macos_display_watch *watch);

/*!
 * Stop watching and free the handle. Sets @p watch_ptr to NULL. Safe with
 * NULL.
 */
void
comp_macos_display_watch_stop(struct comp_macos_display_watch **watch_ptr);