// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Holds the Metal specific session functions for XR_KHR_metal_enable (WP-16).
 *
 * The shape of oxr_session_populate_metal follows NikNakk's oxr_session_gfx_metal.c
 * (NikNakk/monado macos-upstream-clean, commit 5e3201335aeeb757afe778d3b5031c7b74065d22,
 * BSL-1.0, copied into this repository's .refs/nikclean). One difference, per the
 * WP-16 plan in docs/macos-port/WORK_PACKAGES.md: xrt_gfx_metal_provider_create takes only
 * the command queue, not the device as well.
 *
 * @author PSVR2-DriverKit macOS port
 * @ingroup oxr_main
 * @ingroup comp_client
 */

#include "xrt/xrt_gfx_metal.h"

#include "oxr_objects.h"
#include "oxr_logger.h"

#if defined(XRT_OS_OSX) && defined(XR_USE_GRAPHICS_API_METAL)

XrResult
oxr_session_populate_metal(struct oxr_logger *log,
                           struct oxr_system *sys,
                           XrGraphicsBindingMetalKHR const *next,
                           struct oxr_session *sess)
{
	struct xrt_compositor_native *xcn = sess->xcn;
	struct xrt_compositor_metal *xcmetal = xrt_gfx_metal_provider_create(xcn, next->commandQueue);
	if (xcmetal == NULL) {
		return oxr_error(log, XR_ERROR_INITIALIZATION_FAILED,
		                 "Failed to create a metal client compositor");
	}

	sess->compositor = &xcmetal->base;

	sess->create_swapchain = oxr_swapchain_metal_create;

	return XR_SUCCESS;
}

#endif // XRT_OS_OSX && XR_USE_GRAPHICS_API_METAL
