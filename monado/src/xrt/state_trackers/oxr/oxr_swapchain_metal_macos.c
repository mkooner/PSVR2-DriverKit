// Copyright 2026, Collabora, Ltd.
// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Holds Metal swapchain related functions, macOS only (WP-17).
 *
 * Adapted from NikNakk's oxr_swapchain_metal.c (NikNakk/monado macos-upstream-clean, commit
 * 5e3201335aeeb757afe778d3b5031c7b74065d22, BSL-1.0).
 *
 * @ingroup oxr_main
 * @ingroup comp_client
 */

#include "xrt/xrt_gfx_metal.h"

#include "oxr_objects.h"
#include "oxr_logger.h"
#include "oxr_swapchain_common.h"
#include "oxr_xret.h"

#if defined(XRT_OS_OSX) && defined(XR_USE_GRAPHICS_API_METAL)

/*!
 * As implicit_wait_image in oxr_swapchain.c, but with the image going to the app. That one says XRT_BARRIER_TO_COMP,
 * which for Metal would mean waiting for the app's whole command queue a second time every frame.
 */
static XrResult
metal_wait_image(struct oxr_logger *log, struct oxr_swapchain *sc, const XrSwapchainImageWaitInfo *waitInfo)
{
	CHECK_OXR_RET(oxr_swapchain_verify_wait_state(log, sc));
	CHECK_OXR_RET(oxr_swapchain_common_wait(log, sc, waitInfo->timeout));

	if (sc->inflight.index < 0) {
		return oxr_error(log, XR_ERROR_RUNTIME_FAILURE, "Invalid state: sc->inflight.index < 0");
	}

	xrt_result_t xret = xrt_swapchain_barrier_image(sc->swapchain, XRT_BARRIER_TO_APP, (uint32_t)sc->inflight.index);
	OXR_CHECK_XRET(log, sc->sess, xret, xrt_swapchain_barrier_image);

	return oxr_session_success_result(sc->sess);
}

static XrResult
metal_enumerate_images(struct oxr_logger *log,
                       struct oxr_swapchain *sc,
                       uint32_t count,
                       XrSwapchainImageBaseHeader *images)
{
	struct xrt_swapchain_metal *xscm = (struct xrt_swapchain_metal *)sc->swapchain;
	XrSwapchainImageMetalKHR *metal_images = (XrSwapchainImageMetalKHR *)images;

	for (uint32_t i = 0; i < count; i++) {
		if (metal_images[i].type != XR_TYPE_SWAPCHAIN_IMAGE_METAL_KHR) {
			return oxr_error(log, XR_ERROR_VALIDATION_FAILURE,
			                 "(images[%u].type) is not XR_TYPE_SWAPCHAIN_IMAGE_METAL_KHR", i);
		}

		// Borrowed by the app until xrDestroySwapchain, see comp_metal_client_macos.h.
		metal_images[i].texture = xscm->images[i];
	}

	return oxr_session_success_result(sc->sess);
}

XrResult
oxr_swapchain_metal_create(struct oxr_logger *log,
                           struct oxr_session *sess,
                           const XrSwapchainCreateInfo *createInfo,
                           struct oxr_swapchain **out_swapchain)
{
	struct oxr_swapchain *sc;
	XrResult ret;

	ret = oxr_swapchain_common_create(log, sess, createInfo, &sc);
	if (ret != XR_SUCCESS) {
		return ret;
	}

	// Set our API specific function(s).
	sc->enumerate_images = metal_enumerate_images;
	sc->wait_image = metal_wait_image;

	*out_swapchain = sc;

	return XR_SUCCESS;
}

#endif // XRT_OS_OSX && XR_USE_GRAPHICS_API_METAL
