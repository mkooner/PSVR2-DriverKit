// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows only: the headset driver's side of tests_psvr2_tracking_source_windows.
 */

#pragma once

#include "xrt/xrt_defines.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! A headset with nothing but its clocks, gyro and position, and the source the controllers' tracker asks for the head.
struct tracking_source_rig;

//! @p hw2host_ns: host clock minus headset clock, 0: not known yet.
struct tracking_source_rig *
tracking_source_rig_create(int64_t hw2host_ns);

void
tracking_source_rig_destroy(struct tracking_source_rig *rig);

//! A gyro sample (rad/s) at @p vts_ns, headset clock.
void
tracking_source_rig_gyro(struct tracking_source_rig *rig, int64_t vts_ns, const struct xrt_vec3 *gyro);

//! A position of the headset at @p vts_ns, headset clock.
void
tracking_source_rig_pose(struct tracking_source_rig *rig, int64_t vts_ns, const struct xrt_pose *pose);

//! What the tracker gets when it asks for @p host_ns, host clock.
struct xrt_space_relation
tracking_source_rig_ask(struct tracking_source_rig *rig, int64_t host_ns);

#ifdef __cplusplus
}
#endif
