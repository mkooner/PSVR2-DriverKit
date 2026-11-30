// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//
// Does the PS VR2 report its power button? Prints every change in the 32-byte status header of the headset's status
// stream (byte 2 is the function button) and in the IMU records' status field. Sends the headset no Sony commands: it
// only opens the status interface, as the driver does, and reads. Close SteamVR and Monado first.
//
// Build: gcc -O2 -Wall -o psvr2statuswatch psvr2statuswatch.c $(pkg-config --cflags --libs libusb-1.0)
#include <libusb.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define HDR 32
enum { kIface = 7, kEp = 0x88, kImuSize = 24, kImuStatus = 22 };

static volatile sig_atomic_t quit;
static void on_sig(int s) { (void)s; quit = 1; }

static double now_s(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}

struct phase { const char *text; double len; };

int main(void)
{
	static const struct phase phases[] = {
	    {"KEEP STILL, touch nothing (learning which bytes change by themselves)", 5},
	    {"Press the FUNCTION button twice (checks that this tool works)", 8},
	    {"TAP the POWER button once (short tap, don't hold)", 8},
	    {"TAP the POWER button once more", 8},
	    {"Wait, touch nothing", 5},
	};
	const int nphases = sizeof(phases) / sizeof(phases[0]);
	signal(SIGINT, on_sig);
	setvbuf(stdout, NULL, _IOLBF, 0);

	libusb_context *ctx;
	if (libusb_init(&ctx) < 0) return 1;
	libusb_device_handle *dev = libusb_open_device_with_vid_pid(ctx, 0x054c, 0x0cde);
	if (!dev) {
		printf("Can't open the headset: is it on and connected?\n");
		libusb_exit(ctx);
		return 1;
	}
	int r = libusb_claim_interface(dev, kIface);
	bool claimed = r == 0;
	if (claimed) r = libusb_set_interface_alt_setting(dev, kIface, 1);
	if (r < 0) {
		printf("Can't open the status stream: %s%s\n", libusb_error_name(r),
		       r == LIBUSB_ERROR_BUSY ? " (close SteamVR / Monado first)" : "");
		if (claimed) libusb_release_interface(dev, kIface);
		libusb_close(dev);
		libusb_exit(ctx);
		return 1;
	}

	uint8_t buf[1024], prev[HDR];
	uint32_t seen_by[HDR] = {0}; // changes while learning
	uint32_t hits[HDR][8] = {{0}};
	uint32_t imu_hits[8] = {0}, imu_learn = 0;
	uint16_t imu_prev = 0;
	bool have = false, have_imu = false;
	unsigned long packets = 0, errors = 0;
	int ph = 0, rc = 0;
	double start = now_s(), ph_end = start + phases[0].len;
	double last_packet = start;
	bool stalled = false;
	printf("\n>>> %s\n", phases[0].text);

	while (!quit) {
		double t = now_s();
		if (t >= ph_end) {
			if (++ph >= nphases) break;
			ph_end = t + phases[ph].len;
			printf("\n>>> %s  (%.0f s)\a\n", phases[ph].text, phases[ph].len);
		}
		int n = 0;
		r = libusb_interrupt_transfer(dev, kEp, buf, sizeof(buf), &n, 100);
		t = now_s();
		if (r == LIBUSB_ERROR_NO_DEVICE) {
			printf("%7.2f  THE HEADSET LEFT USB (turned off or disconnected)\n", t - start);
			rc = 2;
			break;
		}
		if (r < 0 && r != LIBUSB_ERROR_TIMEOUT) {
			if (errors++ < 5) printf("%7.2f  read error: %s\n", t - start, libusb_error_name(r));
			struct timespec w = {0, 20000000};
			nanosleep(&w, NULL);
		}
		if (r < 0 || n < HDR) {
			if (!stalled && t - last_packet > 0.5) {
				stalled = true;
				printf("%7.2f  no status packets for 0.5 s\n", t - start);
			}
			continue;
		}
		if (stalled) printf("%7.2f  status packets again\n", t - start);
		stalled = false;
		last_packet = t;
		packets++;
		if (!have) {
			printf("%7.2f  first packet (%d bytes), header:", t - start, n);
			for (int i = 0; i < HDR; i++) printf(" %02x", buf[i]);
			printf("\n");
		} else {
			for (int i = 0; i < HDR; i++) {
				if (buf[i] == prev[i]) continue;
				hits[i][ph]++;
				if (ph == 0) seen_by[i]++;
				else if (seen_by[i] == 0)
					printf("%7.2f  byte %2d: %02x -> %02x%s\n", t - start, i, prev[i], buf[i],
					       i == 0 ? "  (display status)" : i == 1 ? "  (wear sensor)" :
					       i == 2 ? "  (FUNCTION button)" : i == 5 ? "  (IPD dial)" : "  <<< unknown byte");
			}
		}
		memcpy(prev, buf, HDR);
		have = true;
		for (int o = HDR; o + kImuSize <= n; o += kImuSize) {
			uint16_t s = buf[o + kImuStatus] | (uint16_t)buf[o + kImuStatus + 1] << 8;
			if (have_imu && s != imu_prev) {
				imu_hits[ph]++;
				if (ph == 0) imu_learn++;
				else if (imu_learn == 0)
					printf("%7.2f  IMU status: %04x -> %04x  <<< unknown\n", t - start, imu_prev, s);
			}
			imu_prev = s;
			have_imu = true;
		}
	}

	printf("\n== Summary: %lu packets in %.1f s, %lu read errors, ended in step %d of %d\n", packets, now_s() - start,
	       errors, ph < nphases ? ph + 1 : nphases, nphases);
	printf("   changes per step (still / function / power 1 / power 2 / wait)\n");
	for (int i = 0; i < HDR; i++) {
		uint32_t sum = 0;
		for (int p = 0; p < nphases; p++) sum += hits[i][p];
		if (!sum) continue;
		printf("   byte %2d:", i);
		for (int p = 0; p < nphases; p++) printf(" %u", hits[i][p]);
		printf("%s\n", seen_by[i] ? "  (changes by itself, not printed above)" : "");
	}
	printf("   IMU status:");
	for (int p = 0; p < nphases; p++) printf(" %u", imu_hits[p]);
	printf("%s\n", imu_learn ? "  (changes by itself)" : "");
	printf("   Function button seen: %s\n", hits[2][1] ? "yes, the tool works" : "NO: the result says nothing");

	if (rc == 0) {
		libusb_set_interface_alt_setting(dev, kIface, 0);
		libusb_release_interface(dev, kIface);
	}
	libusb_close(dev);
	libusb_exit(ctx);
	return rc;
}
