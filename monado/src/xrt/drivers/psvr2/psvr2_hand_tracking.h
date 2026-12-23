// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Optical hand tracking from the PS VR2's four cameras: UmeTrack's hands, found by Monado's Mercury.
 *
 * All four cameras whenever hands are wanted (camera mode 0xa: 640x640 straightened pictures, the bottom and the top pair in
 * turn). Only while the room is shown the headset sends mode 0x10 instead, the bottom pair at full size (psvr2_camera_users.h),
 * and hands go on with that. The USB thread offers each transfer; a worker thread gives Mercury a view of each picture, and
 * UmeTrack has its own thread. Hands are reported in the head device's space.
 *
 * Cameras are given after the headset's calibration block is parsed; until then, and while Mercury loads, hands
 * are reported inactive.
 * @ingroup drv_psvr2
 */

#pragma once

#include "xrt/xrt_device.h"
#include "tracking/t_tracking.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Create the hand tracking device; @p head is the PS VR2 HMD (head pose, tracking origin). NULL on failure.
struct xrt_device *
psvr2_hand_tracking_create(struct xrt_device *head);

/*!
 * Give the bottom camera pair's calibration (cameras 0 and 1, T_DISTORTION_PSVR2, 1016x1016) and their poses in the
 * head frame (OpenXR camera axes). Mercury is started on the worker thread at the next frame.
 */
void
psvr2_hand_tracking_set_cameras(struct xrt_device *xdev,
                                const struct t_camera_calibration cams[2],
                                const struct xrt_pose cam_in_head[2]);

/*!
 * Give ALL four cameras' calibration (T_DISTORTION_PSVR2) and their poses in the head frame (OpenXR
 * camera axes). Order: bottom-left, bottom-right, top-left, top-right.
 * @p straight: which way the headset's straightened bottom pictures look in the head frame (psvr2_small_pair.h).
 * Used once, when tracking starts with them.
 */
void
psvr2_hand_tracking_set_all_cameras(struct xrt_device *xdev,
                                    const struct t_camera_calibration cams[4],
                                    const struct xrt_pose cam_in_head[4],
                                    const struct xrt_quat *straight);

/*!
 * Track hands now or not (any thread; cheap when unchanged). Active, all four cameras are asked for (shared with
 * other clients); inactive, frames are ignored and hands report inactive. Starts off.
 */
void
psvr2_hand_tracking_set_active(struct xrt_device *xdev, bool active);

/*!
 * Ends its threads: from here on it asks the head for nothing. The head calls it before it goes away, hands are destroyed
 * after it.
 */
void
psvr2_hand_tracking_stop(struct xrt_device *xdev);

//! Offer one camera transfer, mode 0xa's or 0x10's (USB thread). Copied; takes the place of one not looked at yet.
void
psvr2_hand_tracking_push_transfer(struct xrt_device *xdev, const uint8_t *data, size_t length, int64_t timestamp_ns);

#ifdef __cplusplus
}
#endif
