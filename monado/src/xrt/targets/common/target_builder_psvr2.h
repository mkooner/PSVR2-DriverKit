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

#ifdef __cplusplus
}
#endif
