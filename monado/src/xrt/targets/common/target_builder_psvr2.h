// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief PS VR2 builder options.
 * @ingroup xrt_iface
 */

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * Whether Sense controllers that connect (again) after the start are picked up here: call before the system is
 * created. Only for monado-service, the SteamVR plugin does that itself.
 */
void
t_builder_psvr2_set_service_hotplug(bool enable);

/*!
 * The headset's cameras for the compositor without PSVR2_PASSTHROUGH: call before the system is created. For the SteamVR
 * plugin's direct mode, where Monado's compositor shows them.
 */
void
t_builder_psvr2_set_passthrough(bool enable);

struct xrt_device;
struct xrt_space_overseer;

/*!
 * What finds the real floor: @p start once the system is there, @p stop before its spaces and devices go. Call before the
 * system is created.
 */
void
t_builder_psvr2_set_room(void (*start)(struct xrt_device *head, struct xrt_space_overseer *xso), void (*stop)(void));

/*!
 * The Bluetooth addresses ("88:03:4C:C1:17:6F") of the Sense controllers used since the start, left and right, those that
 * connected later included; empty for a side that had none. Once the system is destroyed.
 */
void
t_builder_psvr2_get_sense_addresses(char out_addresses[2][18]);

#ifdef __cplusplus
}
#endif
