// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * Two pretend Sense controllers, for fake_hidapi.c (what they send over Bluetooth) and fake_libusb.c (their lights, as the
 * headset's cameras see them). PSVR2_FAKE_SENSE=LR turns them on: L the left one, R the right one, l or r one that connects
 * 10 s after the headset. Their lights flash when the driver tells them to, and the cameras see them only if that is while they
 * expose: the driver has to find that moment by itself, as with real ones.
 *
 * Where they are, relative to where the head started (x right, y up, looking along -z): in front of the head and below it,
 * still for 9 s, then 15 cm to the right, 10 cm up and 10 cm away and back, then turned by 30 degrees and back, every 16 s.
 */
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pssense/pssense_led_model.h"

#define SENSE_LATE_NS 10000000000LL

struct sense_pose
{
	double p[3], q[4]; // of the LED model's origin
};

static inline double
sense_bump(double t, double from, double to)
{
	return t <= from || t >= to ? 0.0 : 0.5 * (1.0 - cos(2.0 * M_PI * (t - from) / (to - from)));
}

static inline void
sense_mul(const double a[4], const double b[4], double out[4])
{
	const double r[4] = {
	    a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
	    a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
	    a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
	    a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
	};
	memcpy(out, r, sizeof(r));
}

static inline void
sense_turn(int axis, double degrees, double out[4])
{
	const double h = degrees * M_PI / 360.0;
	out[0] = out[1] = out[2] = 0.0;
	out[axis] = sin(h);
	out[3] = cos(h);
}

static inline void
sense_rotate(const double q[4], const double v[3], double out[3])
{
	const double inv[4] = {-q[0], -q[1], -q[2], q[3]}, p[4] = {v[0], v[1], v[2], 0.0};
	double r[4];
	sense_mul(q, p, r);
	sense_mul(r, inv, r);
	memcpy(out, r, 3 * sizeof(double));
}

static inline struct sense_pose
sense_at(bool left, double t)
{
	t = t < 0.0 ? 0.0 : fmod(t, 16.0);
	const double moved = sense_bump(t, 9.0, 12.0), side = left ? -1.0 : 1.0;
	double lean[4], turned[4];
	// Held so that one camera or the other always sees 8 lights: the driver needs 7 to find a controller from nothing.
	sense_turn(0, 90.0, lean);
	sense_turn(1, side * 10.0 + 30.0 * sense_bump(t, 12.5, 15.5), turned);
	struct sense_pose s = {.p = {side * 0.16 + 0.15 * moved, -0.18 + 0.10 * moved, -0.42 - 0.10 * moved}};
	sense_mul(turned, lean, s.q);
	return s;
}

//! Asked for: 0 no, 1 from the start, 2 later.
static inline int
sense_wanted(bool left)
{
	const char *text = getenv("PSVR2_FAKE_SENSE");
	return text == NULL ? 0 : strchr(text, left ? 'L' : 'R') != NULL ? 1 : strchr(text, left ? 'l' : 'r') != NULL ? 2 : 0;
}

//! The headset's first transfer on the host's clock, 0 before it. In fake_libusb.c.
int64_t
fake_headset_t0(void);

//! Whether that controller's lights are on at some time between the two, on the host's clock. In fake_hidapi.c.
bool
fake_sense_lit(bool left, int64_t from, int64_t to);

static inline bool
sense_there(bool left, int64_t t0, int64_t now)
{
	const int wanted = sense_wanted(left);
	return wanted == 1 || (wanted == 2 && t0 != 0 && now - t0 >= SENSE_LATE_NS);
}
