// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Generator for per-process unique @ref xrt_device_id values.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup aux_util
 */

#pragma once

#include "xrt/xrt_device.h"


#ifdef __cplusplus
extern "C" {
#endif


/*!
 * Generate a new per-process unique device ID.
 *
 * @ingroup aux_util
 */
struct xrt_device_id
u_device_id_generate(void);

/*!
 * Assign a newly generated ID to the given device.
 *
 * @ingroup aux_util
 */
void
u_device_id_assign(struct xrt_device *xdev);

/*!
 * Check that the given device has a non-zero ID, logs an error and asserts if
 * it doesn't. A NULL device passes the check.
 *
 * @ingroup aux_util
 */
void
u_device_id_check_xdev(const struct xrt_device *xdev);

/*!
 * Check that all of the given devices have a non-zero ID, logs a list of all
 * of the devices that don't and then asserts. NULL devices pass the check.
 * @p xdevs may only be NULL if @p xdev_count is zero.
 *
 * @ingroup aux_util
 */
void
u_device_id_check_xdevs(struct xrt_device *const *xdevs, size_t xdev_count);


#ifdef __cplusplus
}
#endif
