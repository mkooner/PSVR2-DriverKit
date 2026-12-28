// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//
// The display watch itself (comp_macos_display.c) with macOS' real answers. For a display that is gone, CGDisplayIsOnline
// answers -1, not 0; the watch took that for "online" and never noticed a real removal (2026-12-28).
//   test_display_watch            the main display is kept, an ID that no display has is gone. Opens and changes nothing.
//   test_display_watch ID SECS    exit 0 as soon as that display is noticed gone, 1 if it isn't within SECS.
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "main/comp_macos_display.h"

static bool
gone_within(uint32_t id, double secs)
{
	struct comp_macos_display_watch *w = comp_macos_display_watch_start(id);
	bool gone = false;
	for (int i = 0; i < secs * 20 && !gone; i++) {
		usleep(50000);
		gone = comp_macos_display_watch_gone(w);
	}
	comp_macos_display_watch_stop(&w);
	return gone;
}

int
main(int argc, char **argv)
{
	if (argc == 3) {
		return gone_within((uint32_t)strtoul(argv[1], NULL, 0), atof(argv[2])) ? 0 : 1;
	}
	const uint32_t none = 0x7ffffff0;
	struct comp_macos_display_info info;
	int failures = 0;
#define CHECK(ok, what)                                                                                                \
	if (!(ok)) {                                                                                                   \
		failures++;                                                                                            \
		printf("FAIL: %s\n", what);                                                                            \
	}
	CHECK(comp_macos_display_query(CGMainDisplayID(), &info) && info.online && info.active, "the main display is online");
	CHECK(!comp_macos_display_query(none, &info), "a display that isn't there has no mode");
	CHECK(!info.online && !info.active && !info.builtin, "a display that isn't there is not online, active or built in");
	CHECK(!gone_within(CGMainDisplayID(), 1), "the main display is not gone");
	CHECK(gone_within(none, 1), "a display that isn't there is noticed as gone");
	printf("display watch: 5 checks, %d failures\n", failures);
	return failures == 0 ? 0 : 1;
}
