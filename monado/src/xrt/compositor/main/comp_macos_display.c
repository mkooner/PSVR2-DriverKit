// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief macOS display mode read-back and gone-display watch (WP-09).
 *
 * Adapted from Nick Kennedy's comp_macos_display.m (.refs/nikclean, BSL-1.0):
 * the current-mode read-back pattern (CGDisplayCopyDisplayMode + pixel size +
 * refresh) and the caution around the built-in panel. (Lead addendum at merge,
 * WP-09 review: nikclean's comp_window_macos_wsi.m also carries the same watch
 * building blocks — a reconfiguration callback with the same gone-mask, a
 * check_ready that fails on display-lost, and a throttled poll. What is new
 * here: the pure testable gone decision, the test-injection hook, the
 * DISPLAY-GONE marker contract, the CGDisplayIsOnline poll (nikclean polls
 * CGDisplayIsActive for mode tracking), and the deliberate divergence that a
 * transiently-inactive display is NOT gone.)
 *
 * This file only reads display state. Changing a display's mode is the WP-05
 * `displays` tool's job (it refuses the built-in screen).
 */

#include "main/comp_macos_display.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "xrt/xrt_compiler.h"
#include "os/os_time.h"
#include "util/u_debug.h"
#include "util/u_logging.h"

DEBUG_GET_ONCE_BOOL_OPTION(test_display_gone, "XRT_MACOS_TEST_DISPLAY_GONE", false)
DEBUG_GET_ONCE_NUM_OPTION(test_display_gone_sec, "XRT_MACOS_TEST_DISPLAY_GONE_SEC", 2)

// How often the polling fallback re-checks CGDisplayIsOnline, in ns. The
// reconfiguration callback is exact but is only delivered while the host
// application services events (a command-line client like hello_xr does not),
// so the poll is what actually notices a removal in our runs.
#define COMP_MACOS_DISPLAY_POLL_INTERVAL_NS (200 * 1000 * 1000LL)

struct comp_macos_display_watch
{
	uint32_t display_id;
	//! 1 once gone was decided (callback, poll or test hook). Only 0->1.
	xrt_atomic_s32_t gone;
	//! True once the marker was logged, so it is logged exactly once.
	xrt_atomic_s32_t logged;
	int64_t start_ns;
	bool test_inject;
	int64_t inject_delay_ns;
	int64_t last_poll_ns;
	bool callback_registered;
	//! The output window, or 0; it counts once it was seen on the display.
	uint32_t window_id;
	bool window_arrived;
};

static void
mark_gone(struct comp_macos_display_watch *watch, const char *reason)
{
	watch->gone = 1;
	// Exactly-once marker log (the callback and the poll can both arrive);
	// scripts grep for COMP_MACOS_DISPLAY_GONE_MARKER.
	if (xrt_atomic_s32_cmpxchg(&watch->logged, 0, 1) == 0) {
		U_LOG_E("macOS display %u %s (" COMP_MACOS_DISPLAY_GONE_MARKER "); "
		        "stopping output and closing the window",
		        watch->display_id, reason);
	}
}

/*!
 * CoreGraphics reconfiguration callback. Delivered only while the host
 * application services events; the polling path in watch_gone covers clients
 * that do not. Filters to the watched display.
 */
static void
on_display_reconfig(CGDirectDisplayID display, CGDisplayChangeSummaryFlags flags, void *user_info)
{
	struct comp_macos_display_watch *watch = (struct comp_macos_display_watch *)user_info;
	if (watch == NULL || display != watch->display_id) {
		return;
	}
	// The callback itself reports the state change; online is true here by the
	// time the "after" callback runs (per CGDisplayConfiguration.h).
	if (comp_macos_display_gone_decision(true, (uint32_t)flags)) {
		mark_gone(watch, "was reported removed or disabled by CoreGraphics");
	}
	else {
		U_LOG_W("macOS display %u reconfigured (flags 0x%x); display kept",
		        display,
		        (uint32_t)flags);
	}
}

bool
comp_macos_display_query(uint32_t display_id, struct comp_macos_display_info *out)
{
	memset(out, 0, sizeof(*out));
	if (display_id == kCGNullDirectDisplay) {
		return false;
	}
	// Asked about a display that is gone these answer -1, not 0: only 1 means yes.
	out->builtin = CGDisplayIsBuiltin(display_id) == 1;
	out->online = CGDisplayIsOnline(display_id) == 1;
	out->active = CGDisplayIsActive(display_id) == 1;

	// The mode read-back is the "this display can host a window" proof: it
	// fails for unknown and for removed displays.
	CGDisplayModeRef mode = CGDisplayCopyDisplayMode(display_id);
	if (mode == NULL) {
		return false;
	}
	out->has_mode = true;
	out->pixel_width = (uint32_t)CGDisplayModeGetPixelWidth(mode);
	out->pixel_height = (uint32_t)CGDisplayModeGetPixelHeight(mode);
	double hz = CGDisplayModeGetRefreshRate(mode);
	out->refresh_hz = (isfinite(hz) && hz > 0.0) ? (float)hz : 0.0f;
	CGDisplayModeRelease(mode);
	return true;
}

struct comp_macos_display_watch *
comp_macos_display_watch_start(uint32_t display_id)
{
	if (display_id == kCGNullDirectDisplay) {
		return NULL;
	}
	struct comp_macos_display_watch *watch = calloc(1, sizeof(*watch));
	if (watch == NULL) {
		return NULL;
	}
	watch->display_id = display_id;
	watch->start_ns = os_monotonic_get_ns();
	watch->last_poll_ns = watch->start_ns;
	watch->test_inject = debug_get_bool_option_test_display_gone();
	watch->inject_delay_ns = (int64_t)debug_get_num_option_test_display_gone_sec() * 1000 * 1000 * 1000;

	// Best effort: when the callback cannot be registered the poll still
	// works, so a failure here is a warning, not an error.
	if (CGDisplayRegisterReconfigurationCallback(on_display_reconfig, watch) == kCGErrorSuccess) {
		watch->callback_registered = true;
	}
	else {
		U_LOG_W("macOS display watch: reconfiguration callback unavailable for display %u; "
		        "falling back to online polling only",
		        display_id);
	}

	U_LOG_I("macOS display watch: display %u watched for removal "
	        "(callback=%s, poll=%s, test-hook=%s)",
	        display_id,
	        watch->callback_registered ? "on" : "off",
	        "on",
	        watch->test_inject ? "on" : "off");
	return watch;
}

void
comp_macos_display_watch_set_window(struct comp_macos_display_watch *watch, uint32_t window_id)
{
	if (watch != NULL) {
		watch->window_id = window_id;
	}
}

/*!
 * Has the window server moved our window to another display? Its bounds come
 * from the window server at each call. A window that is on no known display
 * (the displays were rearranged) is left alone.
 */
static bool
window_moved_away(struct comp_macos_display_watch *watch)
{
	if (watch->window_id == 0) {
		return false;
	}
	const void *ids[1] = {(const void *)(uintptr_t)watch->window_id};
	CFArrayRef wanted = CFArrayCreate(NULL, ids, 1, NULL);
	CFArrayRef found = wanted != NULL ? CGWindowListCreateDescriptionFromArray(wanted) : NULL;
	CGRect bounds = CGRectNull;
	if (found != NULL && CFArrayGetCount(found) == 1) {
		CFDictionaryRef window = (CFDictionaryRef)CFArrayGetValueAtIndex(found, 0);
		CFDictionaryRef dict = (CFDictionaryRef)CFDictionaryGetValue(window, kCGWindowBounds);
		if (dict == NULL || !CGRectMakeWithDictionaryRepresentation(dict, &bounds)) {
			bounds = CGRectNull;
		}
	}
	if (found != NULL) {
		CFRelease(found);
	}
	if (wanted != NULL) {
		CFRelease(wanted);
	}
	if (CGRectIsNull(bounds) || CGRectIsEmpty(bounds)) {
		return false;
	}
	CGDirectDisplayID on[8];
	uint32_t count = 0;
	CGPoint middle = CGPointMake(CGRectGetMidX(bounds), CGRectGetMidY(bounds));
	if (CGGetDisplaysWithPoint(middle, 8, on, &count) != kCGErrorSuccess || count == 0) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		if (on[i] == watch->display_id) {
			watch->window_arrived = true;
			return false;
		}
	}
	return watch->window_arrived;
}

bool
comp_macos_display_watch_gone(struct comp_macos_display_watch *watch)
{
	if (watch == NULL) {
		return false;
	}
	if (watch->gone != 0) {
		return true;
	}

	// Test hook: exercise the response path without a display to unplug.
	if (watch->test_inject && os_monotonic_get_ns() - watch->start_ns >= watch->inject_delay_ns) {
		mark_gone(watch, "SIMULATED gone by XRT_MACOS_TEST_DISPLAY_GONE (no real event)");
		return true;
	}

	// Throttled polling fallback.
	int64_t now_ns = os_monotonic_get_ns();
	if (now_ns - watch->last_poll_ns >= COMP_MACOS_DISPLAY_POLL_INTERVAL_NS) {
		watch->last_poll_ns = now_ns;
		// -1, not 0, for a display that is gone (see comp_macos_display_query).
		bool online = CGDisplayIsOnline(watch->display_id) == 1;
		if (comp_macos_display_gone_decision(online, 0)) {
			mark_gone(watch, "went offline (poll)");
			return true;
		}
		if (window_moved_away(watch)) {
			mark_gone(watch, "left: macOS moved the window to another display");
			return true;
		}
	}
	return false;
}

void
comp_macos_display_watch_stop(struct comp_macos_display_watch **watch_ptr)
{
	if (watch_ptr == NULL || *watch_ptr == NULL) {
		return;
	}
	struct comp_macos_display_watch *watch = *watch_ptr;
	if (watch->callback_registered) {
		// Removal can fail if the display is already gone; nothing to do then.
		CGDisplayRemoveReconfigurationCallback(on_display_reconfig, watch);
	}
	// Review finding C1 (2026-12-27): deliberately NOT freed here. CoreGraphics
	// does not guarantee that no in-flight callback delivery remains after
	// CGDisplayRemoveReconfigurationCallback returns, and the callback (main
	// thread) reads watch->display_id and the atomics - freeing here is a narrow
	// use-after-free at teardown. The watch is small and stopped once per display
	// run (usually at process exit), so the bounded leak is the safe trade.
	// If this code is ever reworked: defer the free to the main queue, or keep a
	// generation counter the callback checks. (Compile check of this change was
	// deferred by the owner for speed - see the IMPLEMENTATION_REPORT log,
	// "checks skipped", 2026-12-27.)
	*watch_ptr = NULL;
}