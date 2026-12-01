// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Bare hands as OpenXR hand interaction devices (XR_EXT_hand_interaction) for monado-service.
 * @ingroup drv_psvr2
 */

#pragma once

#include "xrt/xrt_device.h"
#include "tracking/t_hand_tracking.h"

#ifdef __cplusplus
extern "C" {
#endif

//! Reads one hand's gesture measurements: psvr2_hand_tracking_get_gestures (or a test's).
typedef bool (*psvr2_hand_gestures_func_t)(struct xrt_device *ht, int hand, struct t_hand_gestures *out);

/*!
 * Wraps the two emulated hand controllers (cemu_devices_create: joints, grip and aim poses, and the pinch used when
 * @p ht has no gesture measurements) in devices with the hand interaction profile's inputs: pinch, aim activate, grasp
 * and the system gesture, decided by the same gesture code as the SteamVR driver's. Returns whether both were made; they
 * then own @p hands, otherwise nothing changed.
 *
 * @ingroup drv_psvr2
 */
bool
psvr2_hand_interaction_create(struct xrt_device *head,
                              struct xrt_device *ht,
                              struct xrt_device *const hands[2],
                              psvr2_hand_gestures_func_t get_gestures,
                              struct xrt_device *out_xdevs[2]);

/*!
 * A controller is in that hand's place (its side is connected): the hand reports itself not tracked meanwhile. @p xdev is
 * one of psvr2_hand_interaction_create's.
 *
 * @ingroup drv_psvr2
 */
void
psvr2_hand_interaction_set_replaced(struct xrt_device *xdev, bool replaced);

#ifdef __cplusplus
}
#endif
