// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Keeps an app from getting a swapchain image back while the compositor may still read it, macOS only (KI-22).
 *
 * xrWaitSwapchainImage waits until an image's use count is 0, but the shared code never counts. Here each layer counts one use
 * of each image it shows, so an image in several layers or frames is counted several times:
 *
 *  - A frame's slot holds its uses from xrEndFrame until the slot is cleared: a newer frame has taken its place, whether this
 *    one was shown once, many times or never, or its session has ended. The render loop only takes a newer frame after
 *    xrt_comp_layer_commit has returned, and that waits for the compositor's GPU work.
 *  - The app's threads can clear the delivered slot too (xrEndSession, a discarded frame, the session destroyed) while the
 *    compositor is drawing it. So the render loop holds uses of its own, with a reference to the swapchain, for what it is
 *    drawing, until that commit has returned.
 *
 * @ingroup comp_multi
 */

#pragma once

#include "xrt/xrt_compositor.h"

#ifdef __cplusplus
extern "C" {
#endif

struct multi_layer_slot;
struct multi_layer_entry;

//! An image the render loop is drawing from.
struct comp_multi_image_read
{
	struct xrt_swapchain *xsc;
	uint32_t index;
};

//! What the render loop is drawing from. Only the render loop's thread touches it.
struct comp_multi_image_reads
{
	struct comp_multi_image_read *reads;
	uint32_t count;
	uint32_t capacity;
};

//! The app has ended this frame: count its images as used.
void
comp_multi_image_use_take(struct multi_layer_slot *slot);

//! Before a slot is cleared and lets go of its swapchains. Does nothing if they weren't counted.
void
comp_multi_image_use_drop(struct multi_layer_slot *slot);

//! The render loop hands this layer to the native compositor.
void
comp_multi_image_reads_add(struct comp_multi_image_reads *cmir, const struct multi_layer_entry *layer);

//! The native compositor's GPU work is done.
void
comp_multi_image_reads_done(struct comp_multi_image_reads *cmir);

void
comp_multi_image_reads_fini(struct comp_multi_image_reads *cmir);

#ifdef __cplusplus
}
#endif
