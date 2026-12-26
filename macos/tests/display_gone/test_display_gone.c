// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//
// Unit tests for the WP-09 gone-display decision (comp_macos_display.h).
// The decision is a pure function of (online, reconfiguration flags), so it
// runs with no display, no headset and no runtime: the "display gone" cases
// that cannot happen on this Mac (no display to unplug) are covered here with
// synthetic flag combinations. See run-tests.sh.

#include <stdio.h>

#include "main/comp_macos_display.h"

static int checks = 0;
static int failures = 0;

static void
check(bool got, bool want, const char *what)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL: %s: got %s, want %s\n", what, got ? "gone" : "not-gone", want ? "gone" : "not-gone");
	}
}

int
main(void)
{
	// The healthy case: online, no flags (the throttled poll's normal answer).
	check(comp_macos_display_gone_decision(true, 0), false, "online, no flags");

	// Polling finds the display offline: gone.
	check(comp_macos_display_gone_decision(false, 0), true, "offline, no flags");

	// The reconfiguration callback reports removal: gone, online or not.
	check(comp_macos_display_gone_decision(true, kCGDisplayRemoveFlag), true, "remove flag, online");
	check(comp_macos_display_gone_decision(false, kCGDisplayRemoveFlag), true, "remove flag, offline");

	// A disabled display hosts no windows: gone.
	check(comp_macos_display_gone_decision(true, kCGDisplayDisabledFlag), true, "disabled flag");

	// Benign reconfigurations must NOT count as gone — in particular a mode
	// change (the WP-05 tool sets modes on external displays) and the
	// begin-configuration announcement that precedes every change.
	check(comp_macos_display_gone_decision(true, kCGDisplaySetModeFlag), false, "set-mode flag");
	check(comp_macos_display_gone_decision(true, kCGDisplayBeginConfigurationFlag), false,
	      "begin-configuration flag");
	check(comp_macos_display_gone_decision(true, kCGDisplayAddFlag), false, "add flag");
	check(comp_macos_display_gone_decision(true, kCGDisplayEnabledFlag), false, "enabled flag");
	check(comp_macos_display_gone_decision(true, kCGDisplayMovedFlag | kCGDisplaySetMainFlag), false,
	      "moved + set-main flags");
	check(comp_macos_display_gone_decision(true, kCGDisplayMirrorFlag), false, "mirror flag");
	check(comp_macos_display_gone_decision(true, kCGDisplayUnMirrorFlag), false, "un-mirror flag");
	check(comp_macos_display_gone_decision(true, kCGDisplayDesktopShapeChangedFlag), false,
	      "desktop-shape-changed flag");

	// Combinations: any gone bit wins; the callback delivers several flags at
	// once (begin-configuration arrives together with the change).
	check(comp_macos_display_gone_decision(true, kCGDisplayBeginConfigurationFlag | kCGDisplayRemoveFlag), true,
	      "begin-configuration + remove");
	check(comp_macos_display_gone_decision(true, kCGDisplaySetModeFlag | kCGDisplayDisabledFlag), true,
	      "set-mode + disabled");
	check(comp_macos_display_gone_decision(false, kCGDisplayBeginConfigurationFlag), true, "offline + begin-config");

	// Every bit set: the remove bit is in the mask, so gone.
	check(comp_macos_display_gone_decision(true, 0xFFFFFFFFu), true, "all flags");

	// A flag word with benign bits only (0-4: begin/moved/set-main/set-mode/
	// add, and 8: enabled — no remove (bit 5), no disabled (bit 9)): still
	// not gone. Guards against an over-broad mask.
	check(comp_macos_display_gone_decision(true, (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 8)),
	      false, "benign bits only (0-4, 8)");

	printf("%d checks, %d failures\n", checks, failures);
	return failures == 0 ? 0 : 1;
}