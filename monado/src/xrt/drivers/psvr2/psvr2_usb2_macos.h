// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2 on a USB 2 port (macOS): the head followed by the headset's own positions (SLAM) alone.
 *
 * On USB 2 the headset runs at 12 Mbit/s and its status interface has no alternate setting 1: no motion samples, wear
 * sensor, lens dial or function button. (From the source of gav's player, cpsvr2.c, MIT; not seen by us.) The driver keeps
 * time by the motion samples and turns the view with them, so here the positions have to do both. No USB traffic in this file.
 *
 * @ingroup drv_psvr2
 */

#pragma once

#include "math/m_api.h"
#include "math/m_clock_tracking.h"
#include "math/m_vec3.h"
#include "util/u_time.h"

#include "psvr2_checks.h"
#include "psvr2_pose_filter.h"

#include <libusb.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

//! This many in a row (0.2 s) that go on from each other before the first is used: at a start old ones come first (psvr2_checks.h).
#define PSVR2_USB2_SETTLE 12
//! How old a position is when it's here, as measured on USB 3 (psvr2_head_at.h). Without motion samples it can't be measured.
#define PSVR2_USB2_SLAM_AGE_NS (24 * (int64_t)U_TIME_1MS_IN_NS)
//! Without a position for this long the head isn't tracked. The pose filter stops predicting then too (max_extrapolation_ns).
#define PSVR2_USB2_QUIET_NS (100 * (int64_t)U_TIME_1MS_IN_NS)
//! How fast the view's rotation goes to the headset's; the default for its position (PSVR2_POSE_POS_TAU).
#define PSVR2_USB2_ORIENT_TAU_S 0.03f
#define PSVR2_USB2_SLAM_HZ 60.0f

struct psvr2_usb2
{
	bool on;               //!< decided when the headset is opened, before any other thread
	uint32_t settled;      //!< positions in a row, up to PSVR2_USB2_SETTLE
	struct xrt_vec3 rate;  //!< how fast the head turns (rad/s, its own axes), from the positions
	timepoint_ns rate_ts;  //!< the position it was last updated with
	int64_t started_ns;    //!< the streams were started
	bool quiet, told_wait; //!< said in the log
	bool fixed_view;       //!< none came in time: a view that stands still until one does (atomic)
};

/*!
 * Whether the headset is on USB 2: its status interface has no alternate setting 1. That's what the driver can't do without;
 * the speed alone wouldn't say whether it's there. From the descriptor the system read when the headset was plugged in,
 * nothing is sent. If it can't be had: false, and setting the interface up decides, as on USB 3.
 */
static inline bool
psvr2_usb2_detect(libusb_device_handle *dev)
{
	struct libusb_config_descriptor *config = NULL;
	if (libusb_get_active_config_descriptor(libusb_get_device(dev), &config) != 0) {
		return false;
	}
	bool there = false;
	for (int i = 0; i < config->bNumInterfaces; i++) {
		for (int k = 0; k < config->interface[i].num_altsetting; k++) {
			const struct libusb_interface_descriptor *d = &config->interface[i].altsetting[k];
			there |= d->bInterfaceNumber == PSVR2_STATUS_INTERFACE && d->bAlternateSetting == 1;
		}
	}
	libusb_free_config_descriptor(config);
	return !there;
}

/*!
 * The clock: a position with the time stamp @p us, here at @p host_ns, takes the place of a motion sample. False: leave it out.
 * Else @p io_ns, the driver's count of the headset's time, is that of this position, and @p io_offset what makes it the PC's.
 */
static inline bool
psvr2_usb2_time(struct psvr2_usb2 *u, struct psvr2_imu_clock *clock, uint32_t us, int64_t host_ns, int64_t *io_ns, int64_t *io_offset)
{
	if (u->settled < PSVR2_USB2_SETTLE) {
		struct psvr2_clock_point now = {us, host_ns, 0};
		u->settled = clock->have && psvr2_clock_follows(&clock->last, us, host_ns, &now) ? u->settled + 1 : 1;
		clock->have = true;
		clock->last = now;
		if (u->settled < PSVR2_USB2_SETTLE) {
			return false;
		}
		*io_ns = (int64_t)us * U_TIME_1US_IN_NS;
	} else {
		int64_t step_ns = 0;
		if (!psvr2_imu_clock_push(clock, us, host_ns, &step_ns)) {
			return false;
		}
		*io_ns += step_ns;
	}
	// By the promptest ones: one that comes late says nothing about the clocks.
	(void)m_clock_offset_a2b(PSVR2_USB2_SLAM_HZ, *io_ns, host_ns - clock->last.late_ns - PSVR2_USB2_SLAM_AGE_NS, io_offset);
	return true;
}

/*!
 * In place of the gyro: how fast the head turns at the rotation @p slam of @p ts, which goes to the filter right after. The
 * part of what the filter had expected that was wrong corrects it, with the gains the filter has for the speed of the position.
 */
static inline void
psvr2_usb2_push_rate(struct psvr2_usb2 *u, struct psvr2_pose_filter *f, timepoint_ns ts, const struct xrt_quat *slam)
{
	const time_duration_ns dt_ns = ts - u->rate_ts;
	if (u->rate_ts != 0 && dt_ns <= 0) {
		return;
	}
	struct xrt_space_relation expected;
	const bool goes_on = u->rate_ts != 0 && dt_ns <= f->params.pos_reset_gap_ns && psvr2_pose_filter_get(f, ts, &expected);
	u->rate_ts = ts;

	struct xrt_vec3 wrong = XRT_VEC3_ZERO;
	if (goes_on) {
		struct xrt_quat back, turn;
		math_quat_invert(&expected.pose.orientation, &back);
		math_quat_rotate(&back, slam, &turn);
		math_quat_normalize(&turn);
		if (turn.w < 0.0f) {
			turn = (struct xrt_quat){-turn.x, -turn.y, -turn.z, -turn.w};
		}
		math_quat_ln_so3(&turn, &wrong);
	}
	if (!goes_on || m_vec3_len(wrong) > f->params.orient_snap_rad) { // the first one, one after a gap, or a jump
		u->rate = (struct xrt_vec3)XRT_VEC3_ZERO;
	} else {
		const float dt = (float)time_ns_to_s(dt_ns);
		const float alpha = 1.0f - expf(-dt / PSVR2_USB2_ORIENT_TAU_S);
		const float beta = alpha * alpha / (2.0f - alpha);
		u->rate = m_vec3_add(u->rate, m_vec3_mul_scalar(wrong, beta / dt));
	}
	psvr2_pose_filter_push_gyro(f, ts, &u->rate);
}
