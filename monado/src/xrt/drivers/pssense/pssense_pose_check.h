// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Sense controller: notices a shown rotation that the cameras' poses or gravity contradict. Log only.
 *
 * 2026-11-29 16:13 run: the left controller's rotation was 55-145 deg off for minutes at the right position, and the log
 * couldn't tell whether the cameras' poses were wrong or only the pose fused from them. Nothing here changes a pose.
 *
 * Gravity is the accelerometer turned into the 3DoF IMU world and averaged over about a second there: the hand's own
 * accelerations average out, and the gyro only has to hold over that second, so it doesn't share the 3DoF's slow drift.
 *
 * @ingroup drv_pssense
 */

#pragma once

#include "math/m_api.h"
#include "math/m_vec3.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#define PSSENSE_POSE_CHECK_DEG 30.0f
#define PSSENSE_POSE_CHECK_CLEAR_DEG 20.0f
//! Off (or right again) this long before it is said.
#define PSSENSE_POSE_CHECK_HOLD_NS (500 * 1000 * 1000LL)
#define PSSENSE_POSE_CHECK_REPEAT_NS (10 * 1000 * 1000 * 1000LL)
#define PSSENSE_POSE_CHECK_EVERY_NS (20 * 1000 * 1000LL)
#define PSSENSE_POSE_CHECK_GRAVITY_TAU_S 1.0f
//! A gap in the checks (no fresh fixes) longer than this: the time off starts over.
#define PSSENSE_POSE_CHECK_GAP_NS (200 * 1000 * 1000LL)

enum pssense_pose_check_event
{
	PSSENSE_POSE_CHECK_NOTHING = 0,
	PSSENSE_POSE_CHECK_WRONG, //!< has been off, or still is (every PSSENSE_POSE_CHECK_REPEAT_NS)
	PSSENSE_POSE_CHECK_RIGHT, //!< agrees again
};

struct pssense_pose_check
{
	// Gravity, in the 3DoF IMU world.
	struct xrt_vec3 accel_mean;
	int64_t accel_last_ns, accel_first_ns;

	bool wrong;
	int64_t last_check_ns, since_ns, wrong_since_ns, last_said_ns;
};

struct pssense_pose_check_angles
{
	float fused_vs_optical; //!< whole rotation
	float fused_vs_gravity; //!< up only
	float optical_vs_gravity;
	float imu_tilt; //!< the 3DoF IMU world's up from gravity
};

static inline float
pssense_pose_check_vec_deg(const struct xrt_vec3 *a, const struct xrt_vec3 *b)
{
	float l = m_vec3_len(*a) * m_vec3_len(*b);
	if (!(l > 1e-6f)) {
		return 0.0f;
	}
	float c = m_vec3_dot(*a, *b) / l;
	return (float)(acosf(c > 1.0f ? 1.0f : (c < -1.0f ? -1.0f : c)) * 180.0 / M_PI);
}

static inline float
pssense_pose_check_quat_deg(const struct xrt_quat *a, const struct xrt_quat *b)
{
	float d = fabsf(a->x * b->x + a->y * b->y + a->z * b->z + a->w * b->w);
	return (float)(2.0f * acosf(d > 1.0f ? 1.0f : d) * 180.0 / M_PI);
}

//! One IMU sample: @p q_imu the 3DoF orientation after it.
static inline void
pssense_pose_check_push_accel(struct pssense_pose_check *c,
                              int64_t imu_ns,
                              const struct xrt_quat *q_imu,
                              const struct xrt_vec3 *accel)
{
	struct xrt_vec3 w;
	math_quat_rotate_vec3(q_imu, accel, &w);
	int64_t dt_ns = imu_ns - c->accel_last_ns;
	if (c->accel_first_ns == 0 || dt_ns < 0 || dt_ns > 500 * 1000 * 1000LL) {
		c->accel_mean = w;
		c->accel_first_ns = imu_ns;
	} else {
		float k = 1.0f - expf(-(float)(dt_ns * 1e-9) / PSSENSE_POSE_CHECK_GRAVITY_TAU_S);
		c->accel_mean = m_vec3_lerp(c->accel_mean, w, k);
	}
	c->accel_last_ns = imu_ns;
}

//! The 3DoF world was turned (levelled): the average starts over.
static inline void
pssense_pose_check_restart_gravity(struct pssense_pose_check *c)
{
	c->accel_first_ns = 0;
}

//! Whether gravity has been averaged long enough (two time constants).
static inline bool
pssense_pose_check_have_gravity(const struct pssense_pose_check *c)
{
	return c->accel_first_ns != 0 &&
	       c->accel_last_ns - c->accel_first_ns >= (int64_t)(2e9f * PSSENSE_POSE_CHECK_GRAVITY_TAU_S);
}

//! How far @p q_pose's up is from gravity, with the 3DoF orientation @p q_imu at the same time.
static inline float
pssense_pose_check_up_deg(const struct pssense_pose_check *c, const struct xrt_quat *q_pose, const struct xrt_quat *q_imu)
{
	struct xrt_quat inv;
	struct xrt_vec3 up = {0, 1, 0}, pose_up, gravity_up;
	math_quat_invert(q_pose, &inv);
	math_quat_rotate_vec3(&inv, &up, &pose_up);
	math_quat_invert(q_imu, &inv);
	math_quat_rotate_vec3(&inv, &c->accel_mean, &gravity_up);
	return pssense_pose_check_vec_deg(&pose_up, &gravity_up);
}

/*!
 * The fused pose at a time against the last camera pose before it, with the 3DoF orientations at both times. Moving the
 * camera's pose on by the IMU's turn since then keeps a fast swing from looking like an error.
 */
static inline struct pssense_pose_check_angles
pssense_pose_check_measure(const struct pssense_pose_check *c,
                           const struct xrt_quat *q_fused,
                           const struct xrt_quat *q_imu_now,
                           const struct xrt_quat *q_optical,
                           const struct xrt_quat *q_imu_then)
{
	struct xrt_quat inv, turn, expected;
	math_quat_invert(q_imu_then, &inv);
	math_quat_rotate(&inv, q_imu_now, &turn);
	math_quat_rotate(q_optical, &turn, &expected);

	struct pssense_pose_check_angles a = {0.0f, 0.0f, 0.0f, 0.0f};
	a.fused_vs_optical = pssense_pose_check_quat_deg(q_fused, &expected);
	if (pssense_pose_check_have_gravity(c)) {
		struct xrt_vec3 up = {0, 1, 0};
		a.fused_vs_gravity = pssense_pose_check_up_deg(c, q_fused, q_imu_now);
		a.optical_vs_gravity = pssense_pose_check_up_deg(c, q_optical, q_imu_then);
		a.imu_tilt = pssense_pose_check_vec_deg(&c->accel_mean, &up);
	}
	return a;
}

//! Whether it's time for another check.
static inline bool
pssense_pose_check_due(const struct pssense_pose_check *c, int64_t now_ns)
{
	return c->last_check_ns == 0 || now_ns < c->last_check_ns ||
	       now_ns - c->last_check_ns >= PSSENSE_POSE_CHECK_EVERY_NS;
}

//! What to say about a check's angles at @p now_ns.
static inline enum pssense_pose_check_event
pssense_pose_check_update(struct pssense_pose_check *c, int64_t now_ns, const struct pssense_pose_check_angles *a)
{
	if (c->last_check_ns != 0 &&
	    (now_ns < c->last_check_ns || now_ns - c->last_check_ns > PSSENSE_POSE_CHECK_GAP_NS)) {
		c->since_ns = 0;
	}
	c->last_check_ns = now_ns;

	const float worst = fmaxf(a->fused_vs_optical, fmaxf(a->fused_vs_gravity, a->optical_vs_gravity));
	const bool change = c->wrong ? worst < PSSENSE_POSE_CHECK_CLEAR_DEG : worst > PSSENSE_POSE_CHECK_DEG;
	if (change) {
		if (c->since_ns == 0) {
			c->since_ns = now_ns;
		}
		if (now_ns - c->since_ns >= PSSENSE_POSE_CHECK_HOLD_NS) {
			c->wrong = !c->wrong;
			if (c->wrong) {
				c->wrong_since_ns = c->since_ns;
			}
			c->since_ns = 0;
			c->last_said_ns = now_ns;
			return c->wrong ? PSSENSE_POSE_CHECK_WRONG : PSSENSE_POSE_CHECK_RIGHT;
		}
		return PSSENSE_POSE_CHECK_NOTHING;
	}
	c->since_ns = 0;
	if (c->wrong && now_ns - c->last_said_ns >= PSSENSE_POSE_CHECK_REPEAT_NS) {
		c->last_said_ns = now_ns;
		return PSSENSE_POSE_CHECK_WRONG;
	}
	return PSSENSE_POSE_CHECK_NOTHING;
}

/*
 * What to do about a wrong rotation.
 *
 * In both sessions with the fault (2026-11-29 16:13 and 17:47) losses of 0.6-1.5 s changed nothing, and it ended at a
 * 2.2 s one, over which the fusion leaves out its IMU link and drops what it carried along (over 512 samples). So the
 * carried state is what is wrong, and starting the fusion over ends it. How it gets wrong isn't known.
 *
 * Only while gravity says that the cameras are right and the fusion isn't: a run of wrong camera poses (the LED ring
 * matched a step off) must not become the new state. In two healthy recordings the fused rotation was at most 17 deg
 * from the cameras' (5943 comparisons); the fault's readings were 29-96.
 *
 * An error about the vertical only leaves the fused up right, so gravity can't tell which is wrong: not acted on.
 */
#define PSSENSE_POSE_FIX_FUSED_DEG 25.0f
#define PSSENSE_POSE_FIX_OPTICAL_GRAVITY_DEG 15.0f
//! The fusion's up must be this much further from gravity than the cameras'.
#define PSSENSE_POSE_FIX_WORSE_DEG 12.0f
#define PSSENSE_POSE_FIX_HOLD_NS (150 * 1000 * 1000LL)
#define PSSENSE_POSE_FIX_AGAIN_NS (1000 * 1000 * 1000LL)

struct pssense_pose_fix
{
	int64_t since_ns, last_ns, restarted_ns;
	uint32_t restarts;
};

//! Whether the cameras' rotation is to be shown instead of the fused one; @p out_restart: start the fusion over.
static inline bool
pssense_pose_fix_update(struct pssense_pose_fix *f,
                        int64_t now_ns,
                        bool have_gravity,
                        const struct pssense_pose_check_angles *a,
                        bool *out_restart)
{
	*out_restart = false;
	const bool wrong = have_gravity && a->fused_vs_optical > PSSENSE_POSE_FIX_FUSED_DEG &&
	                   a->optical_vs_gravity < PSSENSE_POSE_FIX_OPTICAL_GRAVITY_DEG &&
	                   a->fused_vs_gravity > a->optical_vs_gravity + PSSENSE_POSE_FIX_WORSE_DEG;
	if (!wrong) {
		f->since_ns = 0;
		return false;
	}
	if (f->since_ns == 0 || now_ns < f->last_ns || now_ns - f->last_ns > PSSENSE_POSE_CHECK_GAP_NS) {
		f->since_ns = now_ns;
	}
	f->last_ns = now_ns;
	if (now_ns - f->since_ns < PSSENSE_POSE_FIX_HOLD_NS) {
		return false;
	}
	if (f->restarted_ns == 0 || now_ns - f->restarted_ns >= PSSENSE_POSE_FIX_AGAIN_NS || now_ns < f->restarted_ns) {
		f->restarted_ns = now_ns;
		f->restarts++;
		*out_restart = true;
	}
	return true;
}

//! The cameras' rotation moved on by the IMU's turn since.
static inline struct xrt_quat
pssense_pose_check_expected(const struct xrt_quat *q_optical, const struct xrt_quat *q_imu_then, const struct xrt_quat *q_imu_now)
{
	struct xrt_quat inv, turn, out;
	math_quat_invert(q_imu_then, &inv);
	math_quat_rotate(&inv, q_imu_now, &turn);
	math_quat_rotate(q_optical, &turn, &out);
	math_quat_normalize(&out);
	return out;
}
