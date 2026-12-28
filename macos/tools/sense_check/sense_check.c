// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
// Shows what the PS VR2 Sense controllers send to a Mac: buttons, stick, triggers, motion. Only reads: no vibration, no lights.
// The packets are decoded with the driver's own pssense_protocol.h; buttons and motion as in pssense_driver.c.
// Reading the calibration is what makes a controller send full reports over Bluetooth.
#include "pssense_protocol.h"
#include <hidapi.h>
#include <hidapi_darwin.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { N_BUTTONS = 13 };
struct bit { const char *name; uint8_t byte, mask; };
static const struct bit names[2][N_BUTTONS] = {
    {{"PS", 1, 16}, {"grip touch", 2, 8}, {"trigger touch", 1, 128}, {"stick touch", 2, 4}, {"Create", 1, 1}, {"Square", 0, 1},
     {"Square touch", 2, 2}, {"Triangle", 0, 8}, {"Triangle touch", 2, 1}, {"L1 grip", 0, 16}, {"L2 trigger", 0, 64}, {"L3 stick", 1, 4}},
    {{"PS", 1, 16}, {"grip touch", 2, 8}, {"trigger touch", 1, 128}, {"stick touch", 2, 4}, {"Options", 1, 2}, {"Cross", 0, 2},
     {"Cross touch", 2, 2}, {"Circle", 0, 4}, {"Circle touch", 2, 1}, {"R1 grip", 0, 32}, {"R2 trigger", 0, 128}, {"R3 stick", 1, 8}},
};
struct ctl
{
	hid_device *dev;
	bool cal, any;
	double gyro_bias[3], gyro_scale[3], acc_bias[3], acc_scale[3];
	unsigned long full, simple, other, crc_bad, lost, presses[N_BUTTONS];
	uint8_t last[3], sx[2], sy[2], trig[2], battery;
	uint32_t seq, ticks;
	double turned[3], fastest, g_sum, g_n, g_min, g_max;
};
static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

static uint32_t crc32_seeded(uint8_t seed, const uint8_t *p, size_t n)
{
	uint32_t c = 0xffffffff;
	for (size_t i = 0; i <= n; i++) {
		c ^= i == 0 ? seed : p[i - 1];
		for (int b = 0; b < 8; b++) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
	}
	return ~c;
}

static bool read_calibration(struct ctl *c, const char *hand)
{
	uint8_t raw[CALIBRATION_DATA_LENGTH] = {0};
	int parts = 0;
	for (int tries = 0; tries < 6 && parts != 3; tries++) {
		struct pssense_feature_report r = {.report_id = CALIBRATION_DATA_FEATURE_REPORT_ID};
		int got = hid_get_feature_report(c->dev, (uint8_t *)&r, sizeof(r));
		if (got != (int)sizeof(r) || crc32_seeded(FEATURE_REPORT_CRC32_SEED, (uint8_t *)&r, sizeof(r) - 4) != r.crc) {
			printf("%s: calibration read %d gave %d bytes or a bad checksum\n", hand, tries, got);
			continue;
		}
		const int second = r.part_id == CALIBRATION_DATA_PART_ID_2;
		memcpy(raw + (second ? sizeof(r.data) : 0), r.data, sizeof(r.data));
		parts |= second ? 2 : 1;
	}
	if (parts != 3) return false;
	struct pssense_calibration_data d;
	memcpy(&d, raw, sizeof(d));
	const double gp[3] = {d.gyro_plus_x, d.gyro_plus_y, d.gyro_plus_z}, gm[3] = {d.gyro_minus_x, d.gyro_minus_y, d.gyro_minus_z};
	const double gb[3] = {d.gyro_bias_x, d.gyro_bias_y, d.gyro_bias_z};
	const double ap[3] = {d.accel_plus_x, d.accel_plus_y, d.accel_plus_z}, am[3] = {d.accel_minus_x, d.accel_minus_y, d.accel_minus_z};
	double ref = (d.gyro_speed_ref1 + d.gyro_speed_ref2) * 0.5; // degrees per second here
	if (!(ref > 0)) ref = 540;
	for (int i = 0; i < 3; i++) {
		c->gyro_bias[i] = gb[i];
		c->gyro_scale[i] = ref / ((fabs(gp[i] - gb[i]) + fabs(gm[i] - gb[i])) / 2);
		c->acc_bias[i] = (ap[i] + am[i]) / 2;
		c->acc_scale[i] = 1 / (ap[i] - c->acc_bias[i]); // in g
	}
	return true;
}

static void packet(struct ctl *c, int h, const struct pssense_input_report_common *d, double t)
{
	const char *hand = h ? "RIGHT" : "LEFT ";
	for (int i = 0; i < N_BUTTONS && names[h][i].name; i++) {
		const struct bit b = names[h][i];
		const bool is = d->buttons[b.byte] & b.mask, was = c->last[b.byte] & b.mask;
		if (is && !was && c->any) {
			c->presses[i]++;
			printf("%6.1f s  %s %s\n", t, hand, b.name);
		}
	}
	for (int bit = 0; bit < 24; bit++) { // the ones the driver has no name for
		bool named = false;
		for (int i = 0; i < N_BUTTONS && names[h][i].name; i++) named |= names[h][i].byte == bit / 8 && names[h][i].mask == 1 << bit % 8;
		if (!named && c->any && (d->buttons[bit / 8] & ~c->last[bit / 8] & 1 << bit % 8)) printf("%6.1f s  %s unnamed button: byte %d, bit %d\n", t, hand, bit / 8, bit % 8);
	}
	memcpy(c->last, d->buttons, 3);
	if (!c->any) {
		c->sx[0] = c->sx[1] = d->thumbstick_x; c->sy[0] = c->sy[1] = d->thumbstick_y;
		c->trig[0] = c->trig[1] = d->trigger_value; c->g_min = 99;
	}
#define RANGE(r, v) do { if ((v) < (r)[0]) (r)[0] = (v); if ((v) > (r)[1]) (r)[1] = (v); } while (0)
	RANGE(c->sx, d->thumbstick_x); RANGE(c->sy, d->thumbstick_y); RANGE(c->trig, d->trigger_value);
	c->battery = d->battery_state;
	if (c->any && d->seq_no != c->seq + 1) c->lost++;
	const double dt = c->any ? (double)(uint32_t)(d->imu_ticks - c->ticks) / 3e6 : 0;
	double speed = 0, g = 0;
	for (int i = 0; i < 3 && c->cal; i++) {
		const double w = ((int16_t)d->gyro[i] - c->gyro_bias[i]) * c->gyro_scale[i], a = ((int16_t)d->accel[i] - c->acc_bias[i]) * c->acc_scale[i];
		speed += w * w; g += a * a;
		if (dt > 0 && dt < 0.1) c->turned[i] += fabs(w) > 3 ? fabs(w) * dt : 0;
	}
	speed = sqrt(speed); g = sqrt(g);
	if (speed > c->fastest) c->fastest = speed;
	if (c->cal && speed < 3) { c->g_sum += g; c->g_n++; if (g < c->g_min) c->g_min = g; if (g > c->g_max) c->g_max = g; }
	c->seq = d->seq_no; c->ticks = d->imu_ticks; c->any = true;
}

int main(int argc, char **argv)
{
	const double secs = argc > 1 ? atof(argv[1]) : 60;
	struct ctl c[2] = {0};
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGINT, on_sig); signal(SIGTERM, on_sig);
	if (hid_init() != 0) return 1;
	hid_darwin_set_open_exclusive(0); // shared: macOS keeps them too
	for (int h = 0; h < 2; h++) {
		const char *hand = h ? "RIGHT" : "LEFT ";
		c[h].dev = hid_open(0x054c, h ? 0x0e46 : 0x0e45, NULL);
		if (!c[h].dev) { printf("%s: can't open: %ls\n", hand, hid_error(NULL)); continue; }
		c[h].cal = read_calibration(&c[h], hand);
		hid_set_nonblocking(c[h].dev, 1);
		printf("%s: opened, motion calibration %s\n", hand, c[h].cal ? "read" : "NOT read");
	}
	if (!c[0].dev && !c[1].dev) return 2;
	const double t0 = now();
	while (!stop && now() - t0 < secs) {
		for (int h = 0; h < 2; h++) {
			uint8_t b[256];
			for (int n; c[h].dev && (n = hid_read(c[h].dev, b, sizeof(b))) != 0;) {
				if (n < 0) { printf("%s: went away: %ls\n", h ? "RIGHT" : "LEFT ", hid_error(c[h].dev)); hid_close(c[h].dev); c[h].dev = NULL; break; }
				struct pssense_bluetooth_input_report r;
				if (n == (int)sizeof(r) && b[0] == INPUT_REPORT_ID_BLUETOOTH) {
					memcpy(&r, b, sizeof(r));
					if (crc32_seeded(INPUT_REPORT_CRC32_SEED, b, sizeof(r) - 4) != r.crc) { c[h].crc_bad++; continue; }
					c[h].full++;
					packet(&c[h], h, &r.common, now() - t0);
				} else if (b[0] == INPUT_REPORT_ID_USB) c[h].simple++;
				else c[h].other++;
			}
		}
		nanosleep(&(struct timespec){0, 1000000}, NULL);
	}
	const double ran = now() - t0;
	for (int h = 0; h < 2; h++) {
		const struct ctl *k = &c[h];
		printf("\n== %s: %.0f full reports a second, %lu simple, %lu other, %lu bad checksums, %lu gaps in %.0f s, battery %d of 10\n", h ? "RIGHT" : "LEFT",
		       (double)k->full / ran, k->simple, k->other, k->crc_bad, k->lost, ran, k->battery & 15);
		if (!k->any) continue;
		printf("stick across %d to %d, up/down %d to %d (0 to 255, rest about 128); trigger %d to %d\n", k->sx[0], k->sx[1], k->sy[0], k->sy[1], k->trig[0], k->trig[1]);
		if (k->cal) printf("turned %.0f, %.0f, %.0f degrees about its three axes; fastest %.0f deg/s; at rest it feels %.3f g (%.3f to %.3f)\n", k->turned[0],
		                   k->turned[1], k->turned[2], k->fastest, k->g_n > 0 ? k->g_sum / k->g_n : 0, k->g_min, k->g_max);
		printf("pressed:"); for (int i = 0; i < N_BUTTONS && names[h][i].name; i++) printf(" %s %lu%s", names[h][i].name, k->presses[i], k->presses[i] ? "," : " (NOT SEEN),");
		puts("");
		if (k->dev) hid_close(k->dev);
	}
	hid_exit();
	return 0;
}
