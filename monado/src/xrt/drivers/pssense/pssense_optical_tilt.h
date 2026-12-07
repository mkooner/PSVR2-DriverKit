// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Sense controller tilt from optical tracking: keeps the 3DoF fusion level while the controller is tracked.
 *
 * The 3DoF fusion (m_imu_3dof) corrects its tilt from the accelerometer only while the controller is still (under
 * ~6 deg/s within 0.9 m/s^2 of 1 g for 20 ms), and the gyro bias is measured only in 0.5 s rests
 * (pssense_imu_rest.h). In a game the controller is hardly ever still, so the tilt drifted with nothing to stop it,
 * even while the cameras tracked the controller: a user's Pavlov session (2026-12-06 21:25, catt) had the fusion's up
 * 13-47 deg off six times, and the tracker, which checks every candidate's up against the fusion's (35 deg), turned
 * down 1.3 million candidates in 10 s with 7-10 of the controller's own LEDs on every camera, and stayed lost. In the
 * user's own 2026-11-19 21:18 recording the recorded fusion's up was 38 / 74 deg (median) from the optical one.
 *
 * Every accepted optical pose gives the controller's orientation in the tracking world, whose +Y is gravity's up (the
 * headset's tracking is level; with the camera rig aligned, PSVR2_CAM_ALIGN, the accelerometer at rest agrees with
 * the optical up to 1-2 deg, the 2026-11-19 recordings replayed). So the pose says where gravity's up is in the
 * device frame, and the fusion is turned toward that: about a horizontal axis only, so its heading never changes, by
 * a fraction of the difference per pose (PSSENSE_OPTICAL_TILT_GAIN, at most PSSENSE_OPTICAL_TILT_MAX_STEP_DEG).
 *
 * Whether the fusion's up is known at all: before the first rest the fusion's tilt is wherever it started, and a
 * long time untracked and moving it drifts. The tracker's IMU up checks reject every pose whose up disagrees with it
 * (35 deg), so with an unknown tilt they turned down the correct poses that would have corrected it (the 21:18
 * recording's right controller never rested and its fusion was 74 deg off). So the up counts as known only for
 * PSSENSE_OPTICAL_TILT_KNOWN_NS after something confirmed it: a rest whose gravity the fusion agrees with, or an
 * optical pose it agrees with, each within PSSENSE_OPTICAL_TILT_CONFIRM_DEG. The worst gyro drift measured on these
 * controllers is 0.95 deg/s (a factory bias, sense-20261117), which takes 35 s to reach the 35 deg gate.
 *
 * The device frame is the one the tracker's poses use: the IMU frame turned by PSSENSE_IMU_REF_CORRECTION_DEG
 * (pssense_get_imu_orientation); the caller passes the fusion's orientation of that frame.
 *
 * @ingroup drv_pssense
 */
#pragma once

#include "math/m_api.h"
#include "math/m_mathinclude.h"
#include "math/m_vec3.h"

#include <stdbool.h>
#include <stdint.h>

//! Fraction of the tilt difference taken out per accepted optical pose (60-90 a second: ~0.2-0.3 s time constant).
#define PSSENSE_OPTICAL_TILT_GAIN 0.05f
//! Largest turn per pose, so one bad pose can't throw the fusion.
#define PSSENSE_OPTICAL_TILT_MAX_STEP_DEG 0.25f
//! How close the fusion's up has to be to a rest's gravity or an optical pose's to count as confirmed.
#define PSSENSE_OPTICAL_TILT_CONFIRM_DEG 10.0f
//! How long the up counts as known after it was confirmed (host time).
#define PSSENSE_OPTICAL_TILT_KNOWN_NS (30LL * 1000 * 1000 * 1000)

struct pssense_optical_tilt
{
	//! When the fusion's up was last confirmed (host time, 0: never).
	int64_t confirmed_ns;
	//! Corrections since the stats were last read, their summed and largest difference (degrees).
	uint32_t corrections;
	double err_sum_deg;
	float err_max_deg;
};

//! Whether the fusion's up is known at @p now_ns (host time).
static inline bool
pssense_optical_tilt_up_known(const struct pssense_optical_tilt *t, int64_t now_ns)
{
	return t->confirmed_ns != 0 && now_ns - t->confirmed_ns < PSSENSE_OPTICAL_TILT_KNOWN_NS;
}

/*!
 * A rest at @p now_ns (host time): @p accel_mean its mean accelerometer reading and @p fusion_rot the fusion's
 * orientation, both of the IMU frame. Confirms the up if they agree.
 */
static inline void
pssense_optical_tilt_rest(struct pssense_optical_tilt *t, int64_t now_ns, struct xrt_vec3 accel_mean, const struct xrt_quat *fusion_rot)
{
	math_vec3_normalize(&accel_mean);
	struct xrt_vec3 w;
	math_quat_rotate_vec3(fusion_rot, &accel_mean, &w);
	if (acosf(fminf(1.0f, fmaxf(-1.0f, w.y))) * (180.0f / (float)M_PI) < PSSENSE_OPTICAL_TILT_CONFIRM_DEG) {
		t->confirmed_ns = now_ns;
	}
}

/*!
 * An accepted optical pose at @p now_ns (host time): @p q_dev_world its orientation (device -> tracking world), @p q_dev_fusion the fusion's
 * orientation of the device frame at the same time (device -> fusion world). Turns @p fusion_rot (the fusion's current
 * orientation) toward the tilt the pose implies.
 */
static inline void
pssense_optical_tilt_correct(struct pssense_optical_tilt *t,
                             int64_t now_ns,
                             const struct xrt_quat *q_dev_world,
                             const struct xrt_quat *q_dev_fusion,
                             struct xrt_quat *fusion_rot)
{
	// Gravity's up in the device frame by the optical pose, then where the fusion puts it in its world.
	const struct xrt_vec3 up = {0, 1, 0};
	struct xrt_quat inv;
	math_quat_invert(q_dev_world, &inv);
	struct xrt_vec3 up_dev, w;
	math_quat_rotate_vec3(&inv, &up, &up_dev);
	math_quat_rotate_vec3(q_dev_fusion, &up_dev, &w);
	math_vec3_normalize(&w);

	// Turn w onto the fusion's up (+Y): about w x up, a horizontal axis, so the heading stays.
	const float d = fminf(1.0f, fmaxf(-1.0f, w.y));
	const float err_deg = acosf(d) * (180.0f / (float)M_PI);
	t->corrections++;
	t->err_sum_deg += err_deg;
	t->err_max_deg = fmaxf(t->err_max_deg, err_deg);
	if (err_deg < PSSENSE_OPTICAL_TILT_CONFIRM_DEG) {
		t->confirmed_ns = now_ns;
	}
	struct xrt_vec3 axis;
	math_vec3_cross(&w, &up, &axis);
	const float al = m_vec3_len(axis);
	if (al < 1e-6f) {
		return;
	}
	axis = m_vec3_mul_scalar(axis, 1.0f / al);
	const float step_deg = fminf(err_deg * PSSENSE_OPTICAL_TILT_GAIN, PSSENSE_OPTICAL_TILT_MAX_STEP_DEG);
	struct xrt_quat corr, out;
	math_quat_from_angle_vector(step_deg * ((float)M_PI / 180.0f), &axis, &corr);
	math_quat_rotate(&corr, fusion_rot, &out);
	math_quat_normalize(&out);
	*fusion_rot = out;
}
