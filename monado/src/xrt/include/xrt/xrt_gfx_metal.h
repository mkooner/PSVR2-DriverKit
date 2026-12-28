// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Header defining the Metal graphics interface, for XR_KHR_metal_enable.
 *
 * The shapes of the structs and of @ref xrt_gfx_metal_provider_create are the ones
 * docs/macos-port/WORK_PACKAGES.md gives for WP-16, so that WP-17 can rely on them.
 * The provider itself comes with WP-17; until then it returns NULL (WP-16).
 *
 * @author PSVR2-DriverKit macOS port
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt/xrt_compositor.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(XRT_OS_OSX) || defined(XRT_DOXYGEN)

/*!
 * Base class for a Metal client swapchain. The images are the driver's Metal
 * textures (id<MTLTexture>); the app draws into them directly, no copy.
 *
 * @ingroup xrt_iface comp_client
 * @extends xrt_swapchain
 */
struct xrt_swapchain_metal
{
	//! @public Base
	struct xrt_swapchain base;

	//! The Metal textures (id<MTLTexture>) to be used by the caller.
	void *images[XRT_MAX_SWAPCHAIN_IMAGES];
};

/*!
 * Base class for the Metal client compositor, the compositor a session created
 * with an XrGraphicsBindingMetalKHR draws through.
 *
 * @ingroup xrt_iface comp_client
 * @extends xrt_compositor
 */
struct xrt_compositor_metal
{
	//! @public Base
	struct xrt_compositor base;
};

/*!
 * Create a Metal compositor client for a session.
 *
 * @p command_queue is the app's id<MTLCommandQueue> from XrGraphicsBindingMetalKHR.
 *
 * WP-16: returns NULL; the session then fails with a clear message. WP-17 brings
 * the real client (comp_metal_client_macos).
 *
 * @ingroup xrt_iface
 * @public @memberof xrt_compositor_native
 */
struct xrt_compositor_metal *
xrt_gfx_metal_provider_create(struct xrt_compositor_native *xcn, void *command_queue);

#endif // XRT_OS_OSX || XRT_DOXYGEN

#ifdef __cplusplus
}
#endif