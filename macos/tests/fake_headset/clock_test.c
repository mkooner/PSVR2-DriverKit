// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * The driver's clock on USB 2 (psvr2_usb2_macos.h), without the driver: 6 hours of head positions, 60 a second, from a headset
 * whose clock runs 0.12 ms a second fast (psvr2_checks.h), each a little late and now and then 50 ms late, over the start of its
 * 32-bit microsecond counter again and with a pause of 40 minutes. SIMULATED.
 */
#include "psvr2_usb2_macos.h"

#include <stdio.h>
#include <stdlib.h>

#define MS_NS 1000000LL

int
main(void)
{
	struct psvr2_usb2 u = {.on = true};
	struct psvr2_imu_clock clock = {0};
	int64_t ns = 0, offset = 0, last = 0, taken = 0, left_out = 0, worst_ns = 0;
	uint32_t before = 0;
	int wraps = 0, back = 0;
	const int64_t hour = 3600 * 1000 * MS_NS, begin = 77 * hour;
	srand(1);
	for (int64_t at = 0; at < 6 * hour; at += 16683400) {
		if (at > 3 * hour && at < 3 * hour + 40 * 60 * 1000 * MS_NS) {
			continue; // taken off
		}
		const uint32_t us = (uint32_t)(4000000000LL + (at + at / 1000000 * 120) / 1000);
		const int64_t late = rand() % 1000 == 0 ? 50 * MS_NS : rand() % 1500000;
		wraps += us < before;
		before = us;
		if (!psvr2_usb2_time(&u, &clock, us, begin + at + PSVR2_USB2_SLAM_AGE_NS + late, &ns, &offset)) {
			left_out++;
			continue;
		}
		back += ns <= last;
		last = ns;
		const int64_t wrong = llabs(ns + offset - (begin + at)); // the moment of the position, on the PC's clock
		if (taken++ > 60 && wrong > worst_ns) {
			worst_ns = wrong;
		}
	}
	printf("6 h, %d wraps, a pause of 40 min: %lld positions, at most %.2f ms off, %d times backwards, %lld left out\n", wraps,
	       (long long)taken, (double)worst_ns / MS_NS, back, (long long)left_out);
	return worst_ns < 2 * MS_NS && back == 0 && left_out < 120 && wraps >= 4 ? 0 : 1;
}
