// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Sense controller thumbstick: rest-centre calibration and deadzone.
 *
 * The stick's rest point is not the decoder's zero. Measured on the two captured controllers
 * (2026-12-30, reports/joystick-drift/stick_capture.py): at rest the stick reads +0.016..+0.047 on
 * Y (standard deviation 0, reports at 330-450 Hz), and the point moves ~0.02 between resting on a
 * table and being held. The driver applies no deadzone by design (correct per Valve: games bring
 * their own), so a game with a narrow deadzone -- Half-Life: Alyx -- reads the offset as drift
 * while games with a wider one mask it.
 *
 * The fix learns each stick's true rest point and subtracts it, so rest reads 0. A sample counts
 * towards rest when the stick is untouched and unclicked: the spring centres it whenever no finger
 * is on it, however the hand moves. A 0.5 s window's mean is the candidate rest; the window's
 * per-axis standard deviation must stay under PSSENSE_STICK_CALIB_STD (measured rest stdev is 0,
 * the right stick's 1-LSB jitter is 0.0009; a moved or held stick is far above), and its mean must
 * stay within PSSENSE_STICK_CALIB_MAX_CENTER of zero (measured offsets are <= 0.047; a mean beyond
 * that is something pressing the stick, not rest -- the window is refused whole, so a pressed stick
 * can never move the centre). The first qualifying window sets the centre, later ones move it by
 * PSSENSE_STICK_CALIB_GAIN, following the slow table/in-hand and temperature shifts.
 *
 * Taking the centre out shifts both ends of the travel, so each side of an axis is scaled by its own
 * remaining travel: rest reads 0 and a full push still reads +-1 on every side.
 *
 * The deadzone is a separate user-settable setting (PSSENSE_STICK_DEADZONE, default 0 = off),
 * applied after the centre subtraction with the remaining range rescaled, so full deflection still
 * reaches +-1. It is not a mask for the offset: at its default of 0 the calibration alone is the
 * whole fix.
 *
 * PSSENSE_STICK_CALIBRATION selects the mode: auto (default: learn), manual (use
 * the stick's own PSSENSE_STICK_CENTER_LEFT_X/Y or _RIGHT_X/Y, e.g. a centre measured by DriverKit's
 * Calibration Joystick UI; a stick without one learns, as in auto),
 * or off (no centre correction; the deadzone still applies).
 *
 * @ingroup drv_pssense
 */

#pragma once

#include "xrt/xrt_device.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

//! Rest windows are 0.5 s, like the IMU rest detection (pssense_imu_rest.h).
#define PSSENSE_STICK_CALIB_WINDOW_NS (500 * 1000 * 1000LL)
//! Fewer samples in a window than this and its spread means nothing (rest reports come at 330-450 Hz, so this is only after losses).
#define PSSENSE_STICK_CALIB_MIN_SAMPLES 25
//! A rest window's per-axis standard deviation must stay under this (decoded units). Measured rest: 0 (the right stick's 1-LSB jitter is 0.0009); a moved or held stick is far above.
#define PSSENSE_STICK_CALIB_STD 0.01f
//! The largest |mean| a rest window can have and still be believed (decoded units). Measured rest offsets are <= 0.047; a mean beyond that is a pressed stick, not rest, and the window is refused.
#define PSSENSE_STICK_CALIB_MAX_CENTER 0.10f
//! How far each rest window after the first moves the centre (follows slow drift; the IMU rest bias gain is 0.3).
#define PSSENSE_STICK_CALIB_GAIN 0.25f
//! The ends of the decoder's travel: a byte b reads (b - 128) / 128 on X and its negative on Y, so one end of each axis is 127/128.
#define PSSENSE_STICK_CALIB_SHORT_END (127.0f / 128.0f)
//! Deadzone cap: at 0.5 the stick barely moves at all.
#define PSSENSE_STICK_CALIB_MAX_DEADZONE 0.5f

enum pssense_stick_calib_mode
{
	//! Learn the rest point from untouched samples (default).
	PSSENSE_STICK_CALIB_MODE_AUTO = 0,
	//! Use a fixed centre (@ref pssense_stick_calib::manual_center), learn nothing.
	PSSENSE_STICK_CALIB_MODE_MANUAL,
	//! No centre correction.
	PSSENSE_STICK_CALIB_MODE_OFF,
};

struct pssense_stick_calib
{
	enum pssense_stick_calib_mode mode;
	//! The centre used in manual mode (decoded units); DriverKit's Calibration Joystick UI measures it.
	struct xrt_vec2 manual_center;
	//! 0..PSSENSE_STICK_CALIB_MAX_DEADZONE, applied in every mode after the centre.
	float deadzone;

	//! The centre subtracted now: manual_center in manual mode, the learned one in auto, zero in off.
	struct xrt_vec2 center;
	//! True once the first rest window has set the centre (auto mode only).
	bool learned;
	//! The last decoded stick before the centre, for the debug view and the UI.
	struct xrt_vec2 last_decoded;

	// Rest-window accumulators, as in pssense_imu_rest.h.
	int64_t window_start_ns;
	uint32_t n;
	double sum_x, sum_x2, sum_y, sum_y2;
};

/*!
 * The mode a PSSENSE_STICK_CALIBRATION string names. "manual" and "off" are exact; "auto", NULL
 * and anything else give the default (the driver warns on anything else).
 */
static inline enum pssense_stick_calib_mode
pssense_stick_calib_mode_from_string(const char *s)
{
	if (s != NULL && strcmp(s, "manual") == 0) {
		return PSSENSE_STICK_CALIB_MODE_MANUAL;
	}
	if (s != NULL && strcmp(s, "off") == 0) {
		return PSSENSE_STICK_CALIB_MODE_OFF;
	}
	return PSSENSE_STICK_CALIB_MODE_AUTO;
}

static inline void
pssense_stick_calib_window_reset(struct pssense_stick_calib *c, int64_t ts_ns)
{
	c->window_start_ns = ts_ns;
	c->n = 0;
	c->sum_x = c->sum_x2 = c->sum_y = c->sum_y2 = 0.0;
}

//! A manual centre no further out than a rest can be.
static inline float
pssense_stick_calib_bound_center(float v)
{
	return fminf(fmaxf(v, -PSSENSE_STICK_CALIB_MAX_CENTER), PSSENSE_STICK_CALIB_MAX_CENTER);
}

/*!
 * @p manual_center is this stick's own; not a number on either axis means it has none, and in manual
 * mode the stick then learns its centre as in auto (a centre of 0 would bring its drift back).
 */
static inline void
pssense_stick_calib_init(struct pssense_stick_calib *c,
                         enum pssense_stick_calib_mode mode,
                         struct xrt_vec2 manual_center,
                         float deadzone)
{
	const bool has_center = isfinite(manual_center.x) && isfinite(manual_center.y);
	if (mode == PSSENSE_STICK_CALIB_MODE_MANUAL && !has_center) {
		mode = PSSENSE_STICK_CALIB_MODE_AUTO;
	}
	manual_center.x = has_center ? pssense_stick_calib_bound_center(manual_center.x) : 0.0f;
	manual_center.y = has_center ? pssense_stick_calib_bound_center(manual_center.y) : 0.0f;
	c->mode = mode;
	c->manual_center = manual_center;
	// A deadzone outside 0..cap is a mistake, not a setting; fminf/fmaxf also turn a NaN into the bound.
	c->deadzone = fminf(fmaxf(deadzone, 0.0f), PSSENSE_STICK_CALIB_MAX_DEADZONE);
	c->center.x = mode == PSSENSE_STICK_CALIB_MODE_MANUAL ? manual_center.x : 0.0f;
	c->center.y = mode == PSSENSE_STICK_CALIB_MODE_MANUAL ? manual_center.y : 0.0f;
	c->learned = false;
	c->last_decoded.x = 0.0f;
	c->last_decoded.y = 0.0f;
	pssense_stick_calib_window_reset(c, 0);
}

/*!
 * Start over: the centre is learned again from the next rest windows (DriverKit's "Recalibrate").
 * The mode, the manual centre and the deadzone stay; in manual mode the centre goes back to it.
 */
static inline void
pssense_stick_calib_reset(struct pssense_stick_calib *c)
{
	c->center.x = c->mode == PSSENSE_STICK_CALIB_MODE_MANUAL ? c->manual_center.x : 0.0f;
	c->center.y = c->mode == PSSENSE_STICK_CALIB_MODE_MANUAL ? c->manual_center.y : 0.0f;
	c->learned = false;
	pssense_stick_calib_window_reset(c, 0);
}

/*!
 * Feed one decoded stick sample (before any centre subtraction).
 *
 * Untouched and unclicked samples accumulate into a rest window; when the window closes and its
 * spread is small enough, its mean becomes the centre: the first window sets it (clamped), later
 * ones move it by the gain. Touched or clicked samples throw the window away -- the stick is then
 * not at rest, and a held stick must never be learned as one.
 *
 * @return true when this sample closed the first rest window and the centre was just learned.
 */
static inline bool
pssense_stick_calib_push(struct pssense_stick_calib *c,
                         int64_t ts_ns,
                         const struct xrt_vec2 *decoded,
                         bool touched,
                         bool clicked)
{
	c->last_decoded = *decoded;
	if (c->mode != PSSENSE_STICK_CALIB_MODE_AUTO) {
		return false;
	}
	if (touched || clicked) {
		pssense_stick_calib_window_reset(c, ts_ns);
		return false;
	}
	if (c->n == 0 || ts_ns < c->window_start_ns) {
		pssense_stick_calib_window_reset(c, ts_ns);
	}
	c->sum_x += decoded->x;
	c->sum_x2 += (double)decoded->x * decoded->x;
	c->sum_y += decoded->y;
	c->sum_y2 += (double)decoded->y * decoded->y;
	c->n++;

	if (ts_ns - c->window_start_ns < PSSENSE_STICK_CALIB_WINDOW_NS) {
		return false;
	}

	bool rest = c->n >= PSSENSE_STICK_CALIB_MIN_SAMPLES;
	double mx = 0.0, my = 0.0;
	if (rest) {
		mx = c->sum_x / c->n;
		my = c->sum_y / c->n;
		double vx = c->sum_x2 / c->n - mx * mx;
		double vy = c->sum_y2 / c->n - my * my;
		// Rounding can leave the variance slightly negative.
		vx = vx > 0.0 ? vx : 0.0;
		vy = vy > 0.0 ? vy : 0.0;
		if (vx > (double)PSSENSE_STICK_CALIB_STD * PSSENSE_STICK_CALIB_STD ||
		    vy > (double)PSSENSE_STICK_CALIB_STD * PSSENSE_STICK_CALIB_STD ||
		    fabs(mx) > (double)PSSENSE_STICK_CALIB_MAX_CENTER ||
		    fabs(my) > (double)PSSENSE_STICK_CALIB_MAX_CENTER) {
			rest = false;
		}
	}
	pssense_stick_calib_window_reset(c, ts_ns);
	if (!rest) {
		return false;
	}

	// The mean passed the gate, so it is within +-PSSENSE_STICK_CALIB_MAX_CENTER: an EMA between
	// points inside that bound stays inside it, the centre never needs clamping.
	if (!c->learned) {
		c->center.x = (float)mx;
		c->center.y = (float)my;
		c->learned = true;
		return true;
	}
	c->center.x += PSSENSE_STICK_CALIB_GAIN * ((float)mx - c->center.x);
	c->center.y += PSSENSE_STICK_CALIB_GAIN * ((float)my - c->center.y);
	return false;
}

static inline float
pssense_stick_calib_shape(float v, float deadzone)
{
	float a = fabsf(v);
	// Rescale what is left of the range, so full deflection still reaches +-1.
	return a <= deadzone ? 0.0f : copysignf((a - deadzone) / (1.0f - deadzone), v);
}

//! One axis around its centre, each side scaled by the travel it has left: @p lo reads -1, @p center 0, @p hi +1.
static inline float
pssense_stick_calib_axis(float v, float center, float lo, float hi)
{
	return v > center ? (v - center) / (hi - center) : (v - center) / (center - lo);
}

/*!
 * Centre the stick and apply the deadzone, in place. In off mode the stick stays as the controller
 * sends it (but for the deadzone).
 *
 * The result is clamped to [-1, 1], so SteamVR always sees normalized values. No filtering, no
 * smoothing: the value goes out as it arrives.
 */
static inline void
pssense_stick_calib_apply(struct pssense_stick_calib *c, struct xrt_vec2 *v)
{
	float x = v->x;
	float y = v->y;
	if (c->mode != PSSENSE_STICK_CALIB_MODE_OFF) {
		x = pssense_stick_calib_axis(x, c->center.x, -1.0f, PSSENSE_STICK_CALIB_SHORT_END);
		y = pssense_stick_calib_axis(y, c->center.y, -PSSENSE_STICK_CALIB_SHORT_END, 1.0f);
	}
	if (c->deadzone > 0.0f) {
		x = pssense_stick_calib_shape(x, c->deadzone);
		y = pssense_stick_calib_shape(y, c->deadzone);
	}
	v->x = fminf(fmaxf(x, -1.0f), 1.0f);
	v->y = fminf(fmaxf(y, -1.0f), 1.0f);
}