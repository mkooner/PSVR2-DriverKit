// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Sense controller tilt guard: levels the 3DoF fusion during play, but only once its up has drifted far.
 *
 * The fusion levels itself only while the controller is still (m_imu_3dof gravity correction: under ~6 deg/s for
 * 20 ms) and the gyro bias is measured only in 0.5 s rest windows (pssense_imu_rest.h). A bias that moves between
 * rests tilts the fusion's up: one user's controllers (2026-12-06 logs) measured 1.3-1.4 deg/s at rest, moving
 * 0.35 deg/s within a session (another user's: 0.4-0.9, moving 0.13). The tracker checks every pose's up against the
 * fusion's (35 deg gate, plus the ~27 deg IMU mounting it learns), so once the tilt grew, correct poses were rejected
 * and the controller stayed lost with its LEDs in view (learned up 35-62 deg off; normally 20-27).
 *
 * The accelerometer gives gravity whenever the controller isn't being whipped: over 0.2 s windows of samples whose
 * length is within PSSENSE_TILT_GRAVITY_TOL of 1 g and whose rotation is under PSSENSE_TILT_MAX_GYRO, with the
 * directions agreeing (mean resultant over PSSENSE_TILT_MIN_R), the window's mean direction is where gravity really
 * is. Only when that is more than PSSENSE_TILT_ON_DEG (12) from the fusion's up does the guard act: it turns the fusion
 * back toward level at PSSENSE_TILT_RATE_DPS until the error is under PSSENSE_TILT_OFF_DEG. Smaller errors are left to
 * the fusion's own correction, so a controller that doesn't drift far is untouched.
 *
 * @ingroup drv_pssense
 */
#pragma once

#include "math/m_api.h"
#include "math/m_mathinclude.h"
#include "math/m_vec3.h"

#include <stdbool.h>
#include <stdint.h>

#define PSSENSE_TILT_WINDOW_NS (200 * 1000 * 1000LL)
#define PSSENSE_TILT_MIN_SAMPLES 20
#define PSSENSE_TILT_GRAVITY_TOL 0.6f                          // m/s^2
#define PSSENSE_TILT_MAX_GYRO (60.0f * (float)M_PI / 180.0f)   // rad/s
#define PSSENSE_TILT_MIN_R 0.995f                               // directions within ~6 deg of each other
#define PSSENSE_TILT_ON_DEG 12.0f
#define PSSENSE_TILT_OFF_DEG 3.0f
#define PSSENSE_TILT_RATE_DPS 15.0f

struct pssense_tilt_guard
{
	int64_t window_start_ns;
	int64_t last_ns;
	uint32_t n;
	struct xrt_vec3 sum; //!< sum of the qualifying samples' gravity directions in the fusion's world frame
	bool active;         //!< correcting (the error went over PSSENSE_TILT_ON_DEG and isn't under OFF yet)
	float error_deg;     //!< the last window's error
	float max_error_deg; //!< the largest window error since it was last read (for the log)
	struct xrt_vec3 axis; //!< world axis to turn about toward level
	float remaining_rad;  //!< how much of the last window's error is still to be turned out
	uint32_t engaged;     //!< how many times it switched on
};

/*!
 * Feed one sample after the fusion's own update: @p accel body-frame m/s^2, @p gyro_unbiased rad/s, @p rot the
 * fusion's orientation (turned toward level in place while active).
 *
 * @return true when it switched on with this sample.
 */
static inline bool
pssense_tilt_guard_push(struct pssense_tilt_guard *g,
                        int64_t ts_ns,
                        const struct xrt_vec3 *accel,
                        const struct xrt_vec3 *gyro_unbiased,
                        struct xrt_quat *rot)
{
	bool switched_on = false;
	const float dt = g->last_ns != 0 && ts_ns > g->last_ns ? (float)(ts_ns - g->last_ns) * 1e-9f : 0.0f;
	g->last_ns = ts_ns;
	if (g->window_start_ns == 0 || ts_ns < g->window_start_ns) {
		g->window_start_ns = ts_ns;
		g->n = 0;
		g->sum = (struct xrt_vec3){0, 0, 0};
	}

	const float a_len = m_vec3_len(*accel);
	if (fabsf(a_len - 9.81f) < PSSENSE_TILT_GRAVITY_TOL && m_vec3_len(*gyro_unbiased) < PSSENSE_TILT_MAX_GYRO) {
		struct xrt_vec3 a_world;
		math_quat_rotate_vec3(rot, accel, &a_world);
		g->sum = m_vec3_add(g->sum, m_vec3_mul_scalar(a_world, 1.0f / a_len));
		g->n++;
	}

	if (ts_ns - g->window_start_ns >= PSSENSE_TILT_WINDOW_NS) {
		if (g->n >= PSSENSE_TILT_MIN_SAMPLES) {
			const struct xrt_vec3 mean = m_vec3_mul_scalar(g->sum, 1.0f / (float)g->n);
			const float r = m_vec3_len(mean);
			if (r > PSSENSE_TILT_MIN_R) {
				const struct xrt_vec3 dir = m_vec3_mul_scalar(mean, 1.0f / r);
				const float err = acosf(fminf(1.0f, fmaxf(-1.0f, dir.y)));
				g->error_deg = err * (180.0f / (float)M_PI);
				g->max_error_deg = fmaxf(g->max_error_deg, g->error_deg);
				if (!g->active && g->error_deg > PSSENSE_TILT_ON_DEG) {
					g->active = true;
					g->engaged++;
					switched_on = true;
				} else if (g->active && g->error_deg < PSSENSE_TILT_OFF_DEG) {
					g->active = false;
				}
				if (g->active) {
					// Turn gravity's direction onto up: about dir x up.
					const struct xrt_vec3 up = {0, 1, 0};
					struct xrt_vec3 axis;
					math_vec3_cross(&dir, &up, &axis);
					const float al = m_vec3_len(axis);
					if (al > 1e-6f) {
						g->axis = m_vec3_mul_scalar(axis, 1.0f / al);
						g->remaining_rad = err - PSSENSE_TILT_OFF_DEG * 0.5f * ((float)M_PI / 180.0f);
					}
				} else {
					g->remaining_rad = 0.0f;
				}
			}
		}
		g->window_start_ns = ts_ns;
		g->n = 0;
		g->sum = (struct xrt_vec3){0, 0, 0};
	}

	if (g->active && g->remaining_rad > 0.0f && dt > 0.0f) {
		const float step = fminf(g->remaining_rad, PSSENSE_TILT_RATE_DPS * ((float)M_PI / 180.0f) * dt);
		struct xrt_quat corr, out;
		math_quat_from_angle_vector(step, &g->axis, &corr);
		math_quat_rotate(&corr, rot, &out);
		math_quat_normalize(&out);
		*rot = out;
		g->remaining_rad -= step;
	}
	return switched_on;
}
