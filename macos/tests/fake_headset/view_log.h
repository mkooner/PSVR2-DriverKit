// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * One line for each answer of xrLocateViews an app got, to the file named by PSVR2_VIEW_LOG: the host's clock (as the fake
 * headset's recording), the display time asked for (XrTime), the validity flags, and each view's position and orientation.
 */
#pragma once

#include <openxr/openxr.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static inline void
view_log(const XrViewLocateInfo *info, const XrViewState *state, uint32_t count, const XrView *views)
{
	static FILE *f;
	if (f == NULL) {
		const char *path = getenv("PSVR2_VIEW_LOG");
		f = path != NULL ? fopen(path, "w") : NULL;
		if (f == NULL) {
			return;
		}
	}
	fprintf(f, "%llu %lld %llu", (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW), (long long)info->displayTime,
	        (unsigned long long)state->viewStateFlags);
	for (uint32_t i = 0; i < count; i++) {
		const XrPosef *p = &views[i].pose;
		fprintf(f, " %.6f %.6f %.6f %.7f %.7f %.7f %.7f", p->position.x, p->position.y, p->position.z, p->orientation.x,
		        p->orientation.y, p->orientation.z, p->orientation.w);
	}
	fputc('\n', f);
	fflush(f);
}
