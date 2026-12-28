// Copyright 2026, Collabora, Ltd.
// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Metal client side glue to compositor implementation, macOS only (WP-17, WP-18).
 *
 * The shape follows NikNakk's comp_metal_client.m (NikNakk/monado macos-upstream-clean, commit
 * 5e3201335aeeb757afe778d3b5031c7b74065d22, BSL-1.0) and comp_vk_client.c. Unlike NikNakk's, it neither allocates nor
 * imports textures: the app gets the textures of the native swapchain themselves.
 *
 * Who owns what (these files are built without ARC, every reference is counted by hand):
 *
 *  - The textures belong to the native swapchain. Each xrt_image_native::handle is one reference to an id<MTLTexture>,
 *    taken in vk_ic_get_handles and given back in comp_swapchain_teardown; the native swapchain's VkImage holds another.
 *  - client_metal_swapchain holds one reference to the native swapchain (xscn), from creation to destroy. While it does,
 *    the textures live. xrt_swapchain_metal::images are the same pointers, BORROWED: never retained, never released here.
 *  - The app borrows them too, until xrDestroySwapchain. Its command buffers keep what they use (Metal does that), and a
 *    picture that the driver still shows is kept by the native swapchain, which is destroyed only after its last use.
 *  - client_metal_compositor holds one reference to the app's command queue, so that the queue outlives the session.
 *    It borrows the native compositor: the session owns that one and destroys it after this one.
 *  - It also holds one reference to the semaphore that says when a frame is finished; the driver's wait thread takes its
 *    own for as long as it waits. comp_metal_sync_macos.h has the rest.
 *
 * @ingroup comp_client
 */

#pragma once

#include "xrt/xrt_gfx_metal.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * The Metal client compositor.
 *
 * @ingroup comp_client
 * @implements xrt_compositor_metal
 */
struct client_metal_compositor
{
	struct xrt_compositor_metal base;

	//! Borrowed, the session owns it.
	struct xrt_compositor_native *xcn;

	//! The app's id<MTLCommandQueue>, one reference held.
	void *command_queue;

	//! Reaches @ref frames_done_value when the GPU is done with a frame, one reference held. NULL: the app's thread waits.
	struct xrt_compositor_semaphore *frames_done;

	//! The last value asked for; only xrEndFrame touches it, and the state tracker lets in one at a time.
	uint64_t frames_done_value;
};

/*!
 * A swapchain whose images are the native swapchain's textures.
 *
 * @ingroup comp_client
 * @implements xrt_swapchain_metal
 */
struct client_metal_swapchain
{
	//! Its images are borrowed from @ref xscn.
	struct xrt_swapchain_metal base;

	//! One reference held; owns the textures.
	struct xrt_swapchain_native *xscn;

	//! Borrowed, outlives all its swapchains.
	struct client_metal_compositor *c;
};

#ifdef __cplusplus
}
#endif
