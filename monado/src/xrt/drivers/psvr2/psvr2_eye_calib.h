// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A person's own eye tracking calibration: optional, the headset's gaze works without it.
 *
 * psvr2-eye-calibration (DriverKit: Settings, "Calibrate eyes") shows dots at known directions and writes what brings the
 * headset's gaze onto them to psvr2-eye-calibration.txt in Monado's config directory; the driver reads it, also while it
 * runs. Both use this file. On the one person measured (2026-11-19) the headset's gaze fell 10 % short sideways and 14 %
 * up and down, 1.8 deg off on average.
 *
 * Angles in degrees, yaw + right, pitch + up:
 *   yaw'   = yaw[0]   + yaw[1]   * yaw + yaw[2]   * pitch
 *   pitch' = pitch[0] + pitch[1] * yaw + pitch[2] * pitch
 *
 * @ingroup drv_psvr2
 */
#pragma once

#include "xrt/xrt_defines.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PSVR2_EYE_CALIB_FILE "psvr2-eye-calibration.txt"
#define PSVR2_EYE_CALIB_HEADER "psvr2-eye-calibration 1"
//! Nobody's gaze is further off than this: a file or a fit outside isn't one.
#define PSVR2_EYE_CALIB_MAX_OFFSET_DEG 8.0f
#define PSVR2_EYE_CALIB_MIN_SCALE 0.75f
#define PSVR2_EYE_CALIB_MAX_SCALE 1.45f
#define PSVR2_EYE_CALIB_MAX_CROSS 0.25f

struct psvr2_eye_calib
{
	float yaw[3];
	float pitch[3];
};

static inline struct psvr2_eye_calib
psvr2_eye_calib_none(void)
{
	struct psvr2_eye_calib c = {{0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
	return c;
}

static inline bool
psvr2_eye_calib_ok(const struct psvr2_eye_calib *c)
{
	// Written so that a NaN fails.
	return fabsf(c->yaw[0]) <= PSVR2_EYE_CALIB_MAX_OFFSET_DEG && fabsf(c->pitch[0]) <= PSVR2_EYE_CALIB_MAX_OFFSET_DEG &&
	       c->yaw[1] >= PSVR2_EYE_CALIB_MIN_SCALE && c->yaw[1] <= PSVR2_EYE_CALIB_MAX_SCALE &&
	       c->pitch[2] >= PSVR2_EYE_CALIB_MIN_SCALE && c->pitch[2] <= PSVR2_EYE_CALIB_MAX_SCALE &&
	       fabsf(c->yaw[2]) <= PSVR2_EYE_CALIB_MAX_CROSS && fabsf(c->pitch[1]) <= PSVR2_EYE_CALIB_MAX_CROSS;
}

static inline void
psvr2_eye_calib_angles(const struct psvr2_eye_calib *c, float *yaw_deg, float *pitch_deg)
{
	const float y = *yaw_deg, p = *pitch_deg;
	*yaw_deg = c->yaw[0] + c->yaw[1] * y + c->yaw[2] * p;
	*pitch_deg = c->pitch[0] + c->pitch[1] * y + c->pitch[2] * p;
}

//! A unit gaze direction (x right, y up, -z forward).
static inline struct xrt_vec3
psvr2_eye_calib_dir(const struct psvr2_eye_calib *c, struct xrt_vec3 d)
{
	const float deg = 180.0f / (float)M_PI;
	const float sy = fmaxf(-1.0f, fminf(1.0f, d.y));
	float pitch = asinf(sy) * deg, yaw = atan2f(d.x, sqrtf(fmaxf(0.0f, 1.0f - d.x * d.x - sy * sy))) * deg;
	psvr2_eye_calib_angles(c, &yaw, &pitch);
	yaw = fmaxf(-85.0f, fminf(85.0f, yaw)) / deg;
	pitch = fmaxf(-85.0f, fminf(85.0f, pitch)) / deg;
	struct xrt_vec3 out = {cosf(pitch) * sinf(yaw), sinf(pitch), -cosf(pitch) * cosf(yaw)};
	return out;
}

/*
 * The file: whole numbers, millionths, so no language's decimal comma gets into it (the driver runs inside SteamVR).
 */

static inline bool
psvr2_eye_calib_write(FILE *f, const struct psvr2_eye_calib *c)
{
	long v[6];
	for (int i = 0; i < 3; i++) {
		v[i] = lroundf(c->yaw[i] * 1e6f);
		v[3 + i] = lroundf(c->pitch[i] * 1e6f);
	}
	return fprintf(f, "%s\nyaw %ld %ld %ld\npitch %ld %ld %ld\n", PSVR2_EYE_CALIB_HEADER, v[0], v[1], v[2], v[3], v[4],
	               v[5]) > 0;
}

//! False, with @p out no calibration, when it isn't a calibration file or can't be a person's.
static inline bool
psvr2_eye_calib_read(FILE *f, struct psvr2_eye_calib *out)
{
	*out = psvr2_eye_calib_none();
	int version = 0;
	long v[6] = {0};
	if (fscanf(f, " psvr2-eye-calibration %d yaw %ld %ld %ld pitch %ld %ld %ld", &version, &v[0], &v[1], &v[2], &v[3],
	           &v[4], &v[5]) != 7 ||
	    version != 1) {
		return false;
	}
	struct psvr2_eye_calib c;
	for (int i = 0; i < 3; i++) {
		c.yaw[i] = (float)v[i] * 1e-6f;
		c.pitch[i] = (float)v[3 + i] * 1e-6f;
	}
	if (!psvr2_eye_calib_ok(&c)) {
		return false;
	}
	*out = c;
	return true;
}

#ifdef __cplusplus
}
#endif
