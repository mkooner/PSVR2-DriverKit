// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Where a Sense controller is shown while no camera sees it.
 * @ingroup drv_pssense
 *
 * Its rotation stays good (the gyro), its position doesn't: integrating the accelerometer is good for a few hundred ms
 * and off by decimetres within a second. Two guesses, then, and a handover between them: the integrated motion, and a
 * hand model, the position where it was last seen swinging with the controller's rotation about a point behind it, as a
 * hand does about the wrist and forearm. Each has an expected error that grows with time, and the shown position is
 * their mean weighted by it: the integrated motion leads at first, the hand model takes over within half a second.
 *
 * Simulated losses on the 2026-11-19 recordings (psvr2-test/analysis/predict_bench, this code, from the fusion's own
 * state), fast motion, mean cm off after 0.1 / 0.25 / 0.5 / 1 / 2 s hidden:
 *
 *   coasting on the last velocity (the handover off)   2.3  11.9  23.7  26.6  28.8
 *   standing still from the last fix                   9.5  13.4  13.6  15.8  16.8
 *   the handover                                       2.3   7.1   8.6  11.0  11.8
 *
 * After a large turn it still is a guess, 10 cm or more off.
 *
 * Those are the sensor fusion's motion. The model over all cameras (joint_estimator.hpp) knows its speed and the
 * accelerometer's error better, so its motion leads for longer (pssense_hold_start's good_motion). Two sessions of
 * 2026-12-13, fast swings close to the headset, mean cm off when the cameras found the controller again after 0.2-0.3 /
 * 0.3-0.45 / 0.45-0.7 s: 8.1 17.7 15.6 and 11.5 16.8 20.5 with the fusion's errors below, 2.8 7.7 9.9 and 5.2 9.1 12.4
 * with the model's. The fusion's motion with the model's errors was worse in one recording of three (4 to 5 cm).
 */
#pragma once

#include "xrt/xrt_defines.h"
#include "math/m_api.h"
#include "math/m_vec3.h"
#include "util/u_time.h"

#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Without the handover: the last velocity runs out with this time constant.
#define PSSENSE_HOLD_COAST_TAU_S 0.15f

//! With it: the hold starts this long after the last optical fix.
#define PSSENSE_HOLD_AFTER_MS 100
//! The controller swings about a point this far behind it (its +Z). 15 to 25 cm did about as well.
#ifndef PSSENSE_HOLD_SWING_M
#define PSSENSE_HOLD_SWING_M 0.20f
#endif
//! The integrated motion's expected error: this velocity error, and this much wrong acceleration.
#ifndef PSSENSE_HOLD_IMU_VEL_ERR
#define PSSENSE_HOLD_IMU_VEL_ERR 0.4f
#define PSSENSE_HOLD_IMU_ACCEL_ERR 20.0f
//! The hand model's: at first, at most (reached with the time constant), and the speed from which it is that much.
#define PSSENSE_HOLD_HAND_ERR_MIN_M 0.005f
#define PSSENSE_HOLD_HAND_ERR_MAX_M 0.2f
#define PSSENSE_HOLD_HAND_ERR_TAU_S 0.15f
#endif
#define PSSENSE_HOLD_HAND_ERR_FULL_SPEED 1.1f
//! The same for the motion of the model over all cameras.
#define PSSENSE_HOLD_MODEL_VEL_ERR 0.1f
#define PSSENSE_HOLD_MODEL_ACCEL_ERR 1.5f
//! Further than this speed would take it, the integrated motion has run away.
#define PSSENSE_HOLD_IMU_MAX_SPEED 6.0f

struct pssense_hold
{
	bool handover;    //!< Integrated motion to hand model; else coasting on the last velocity.
	bool good_motion; //!< The integrated motion is the model's over all cameras, not the sensor fusion's.
	timepoint_ns start_ns;
	struct xrt_vec3 base_pos; //!< Shown position when the hold started.
	struct xrt_vec3 vel;      //!< Last tracked velocity.
	struct xrt_quat base_rot; //!< The IMU's rotation at the hold's first pose.
	bool have_base_rot;
	struct xrt_vec3 base_imu_pos; //!< The integrated position at the hold's first pose.
	bool have_base_imu_pos;
};

static inline void
pssense_hold_start(struct pssense_hold *h,
                   bool handover,
                   bool good_motion,
                   timepoint_ns at_ns,
                   struct xrt_vec3 pos,
                   struct xrt_vec3 vel)
{
	h->handover = handover;
	h->good_motion = good_motion;
	h->start_ns = at_ns;
	h->base_pos = pos;
	h->vel = vel;
	h->have_base_rot = false;
	h->have_base_imu_pos = false;
}

//! The integrated motion's share of the shown position, @p t seconds into the hold (1 at its start).
static inline float
pssense_hold_imu_weight(float t, float speed, bool good_motion)
{
	const float vel_err = good_motion ? PSSENSE_HOLD_MODEL_VEL_ERR : PSSENSE_HOLD_IMU_VEL_ERR;
	const float accel_err = good_motion ? PSSENSE_HOLD_MODEL_ACCEL_ERR : PSSENSE_HOLD_IMU_ACCEL_ERR;
	const float moving = fminf(1.0f, (speed + 0.1f) / (PSSENSE_HOLD_HAND_ERR_FULL_SPEED + 0.1f));
	const float grown = PSSENSE_HOLD_HAND_ERR_MAX_M * moving * (1.0f - expf(-t / PSSENSE_HOLD_HAND_ERR_TAU_S));
	const float hand2 = PSSENSE_HOLD_HAND_ERR_MIN_M * PSSENSE_HOLD_HAND_ERR_MIN_M + grown * grown;
	const float v = vel_err * t, a = 0.5f * accel_err * t * t;
	return hand2 / (hand2 + v * v + a * a);
}

/*!
 * The position to show at @p at_ns. @p rot is the IMU's rotation then and @p imu_pos the fusion's position integrated
 * on from the last fix, NULL where there is none. The first ones given are the references, so the position goes on from
 * where it was.
 */
static inline struct xrt_vec3
pssense_hold_position(struct pssense_hold *h,
                      timepoint_ns at_ns,
                      const struct xrt_quat *rot,
                      const struct xrt_vec3 *imu_pos)
{
	const float t = fmaxf(0.0f, (float)time_ns_to_s(at_ns - h->start_ns));
	if (!h->handover) {
		const float travel = PSSENSE_HOLD_COAST_TAU_S * (1.0f - expf(-t / PSSENSE_HOLD_COAST_TAU_S));
		return m_vec3_add(h->base_pos, m_vec3_mul_scalar(h->vel, travel));
	}

	struct xrt_vec3 hand = {0.0f, 0.0f, 0.0f};
	if (rot != NULL) {
		if (!h->have_base_rot) {
			h->base_rot = *rot;
			h->have_base_rot = true;
		}
		const struct xrt_vec3 arm = {0.0f, 0.0f, -PSSENSE_HOLD_SWING_M};
		struct xrt_vec3 then, now;
		math_quat_rotate_vec3(&h->base_rot, &arm, &then);
		math_quat_rotate_vec3(rot, &arm, &now);
		hand = m_vec3_sub(now, then);
	}
	if (imu_pos == NULL) {
		return m_vec3_add(h->base_pos, hand);
	}
	if (!h->have_base_imu_pos) {
		h->base_imu_pos = *imu_pos;
		h->have_base_imu_pos = true;
	}
	struct xrt_vec3 moved = m_vec3_sub(*imu_pos, h->base_imu_pos);
	const float len = m_vec3_len(moved), most = PSSENSE_HOLD_IMU_MAX_SPEED * t;
	if (!(len <= most)) {
		moved = len > 0.0f && isfinite(len) ? m_vec3_mul_scalar(moved, most / len) : hand;
	}
	const float w = pssense_hold_imu_weight(t, m_vec3_len(h->vel), h->good_motion);
	return m_vec3_add(h->base_pos, m_vec3_add(m_vec3_mul_scalar(moved, w), m_vec3_mul_scalar(hand, 1.0f - w)));
}

#ifdef __cplusplus
}
#endif
