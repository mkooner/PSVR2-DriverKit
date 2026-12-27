// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The real floor for monado-service: SteamVR's Room Setup as our SteamVR driver saved it, no SteamVR needed.
 * @ingroup ipc
 */

#pragma once

struct xrt_device;
struct xrt_space_overseer;

#ifdef __cplusplus
extern "C" {
#endif

//! Looks for the saved room if there is one, and moves the stage to it when it's recognised.
void
service_room_start(struct xrt_device *head, struct xrt_space_overseer *xso);

//! Before the space overseer and the headset go.
void
service_room_stop(void);

#ifdef __cplusplus
}
#endif
