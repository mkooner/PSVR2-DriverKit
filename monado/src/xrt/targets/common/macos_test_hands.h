// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS, tests only: pretend Sense controllers and bare hands with a place, for psvr2-xr-models.
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt/xrt_device.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * One for each side with XRT_MACOS_TEST_HANDS, else false and nothing is made. They hang in the air in front of the
 * place where tracking starts, move for the first 10 s and then stay still.
 *
 *   controllers  both sides hold a Sense controller
 *   hands        both hands are bare
 *   turns        controllers, and from 12 s on bare hands
 */
bool
macos_test_hands_create(struct xrt_tracking_origin *origin, struct xrt_device *out_sides[2]);

#ifdef __cplusplus
}
#endif
