// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A frame's background: the headset's cameras, or a sky with a terrace underfoot.
 * @ingroup comp_main
 */

#pragma once

#include "xrt/xrt_passthrough.h"

#ifdef __cplusplus
extern "C" {
#endif

struct vk_bundle;
struct xrt_device;
struct comp_layer_accum;
struct comp_passthrough;

//! NULL if the headset has no cameras to show or something failed (then there's just no background).
struct comp_passthrough *
comp_passthrough_create(struct vk_bundle *vk, struct xrt_device *xdev);

/*!
 * Puts the background below the frame's layers. Render thread, once the previous frame's rendering is done (as
 * @ref comp_renderer_draw leaves it).
 */
void
comp_passthrough_add_layers(struct comp_passthrough *cp,
                            struct comp_layer_accum *cla,
                            enum xrt_background background,
                            int64_t display_time_ns);

//! With the device idle, before Vulkan goes.
void
comp_passthrough_destroy(struct comp_passthrough **cp_ptr);

#ifdef __cplusplus
}
#endif
