// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Recolor without a compositor: for the SteamVR driver in SteamVR's own mode (direct mode off), where SteamVR's
 *         compositor draws the camera views from the driver's pictures. Only built with XRT_FEATURE_RECOLOR_CAMERA.
 * @ingroup comp_main
 */
#pragma once

#include "xrt/xrt_passthrough.h"

#ifdef __cplusplus
extern "C" {
#endif

struct comp_recolor_host;

/*!
 * Its own Vulkan device, recolor on it, and the passthrough source's pictures coloured as they come, while the SteamVR
 * driver asks for colour (comp_recolor_chroma_wanted): their colour goes to the driver's pictures for SteamVR through
 * comp_recolor_chroma_get. NULL (and a log line) when RECOLOR_CAMERA isn't 1 or the device or recolor can't be set up.
 * @p source must outlive the host.
 */
struct comp_recolor_host *
comp_recolor_host_create(struct xrt_passthrough_source *source);

//! Stops the pictures (no call to the sink after this returns) and frees everything. NULL-safe.
void
comp_recolor_host_destroy(struct comp_recolor_host **host_ptr);

#ifdef __cplusplus
}
#endif
