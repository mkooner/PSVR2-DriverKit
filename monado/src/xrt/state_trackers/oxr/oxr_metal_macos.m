// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Metal requirements and command-queue checks for XR_KHR_metal_enable (WP-16).
 *
 * Adapted from NikNakk's oxr_metal.m
 * (NikNakk/monado macos-upstream-clean, commit 5e3201335aeeb757afe778d3b5031c7b74065d22,
 * BSL-1.0, copied into this repository's .refs/nikclean); the foveation and service
 * parts of that tree are not needed here and are not carried over.
 *
 * The three answers xrCreateSession owes a Metal app, per the OpenXR specification:
 *  - the command queue is missing, or its device is not the one the requirements
 *    call returned: XR_ERROR_GRAPHICS_DEVICE_INVALID;
 *  - the requirements were never asked for: XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING
 *    (checked in oxr_session.c, like the other graphics APIs).
 *
 * @author PSVR2-DriverKit macOS port
 * @ingroup oxr_main
 */

#import <Metal/Metal.h>

#include "oxr_objects.h"
#include "oxr_logger.h"

#if defined(XRT_OS_OSX) && defined(XR_USE_GRAPHICS_API_METAL)

XrResult
oxr_metal_get_requirements(struct oxr_logger *log,
                           struct oxr_system *sys,
                           XrGraphicsRequirementsMetalKHR *graphicsRequirements)
{
	if (!sys->suggested_metal_device_valid) {
		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		if (device == nil) {
			return oxr_error(log, XR_ERROR_RUNTIME_FAILURE, "MTLCreateSystemDefaultDevice returned nil");
		}

		// MTLCreateSystemDefaultDevice is NS_RETURNS_RETAINED: this takes the one
		// reference. Keep it (a plain bridge cast, no second retain) and release it
		// once in oxr_metal_cleanup_system.
		sys->suggested_metal_device = (__bridge void *)device;
		sys->suggested_metal_device_valid = true;
	}

	graphicsRequirements->metalDevice = sys->suggested_metal_device;
	return XR_SUCCESS;
}

XrResult
oxr_metal_check_command_queue(struct oxr_logger *log, struct oxr_system *sys, void *command_queue)
{
	if (command_queue == NULL) {
		return oxr_error(log, XR_ERROR_GRAPHICS_DEVICE_INVALID,
		                 "XrGraphicsBindingMetalKHR::commandQueue cannot be NULL");
	}

	if (!sys->suggested_metal_device_valid || sys->suggested_metal_device == NULL) {
		return oxr_error(log, XR_ERROR_VALIDATION_FAILURE, "Has not called xrGetMetalGraphicsRequirementsKHR");
	}

	id<MTLCommandQueue> queue = (__bridge id<MTLCommandQueue>)command_queue;
	id<MTLDevice> device = [queue device];
	if (device == nil) {
		return oxr_error(log, XR_ERROR_GRAPHICS_DEVICE_INVALID,
		                 "XrGraphicsBindingMetalKHR::commandQueue has no backing MTLDevice");
	}

	if ((__bridge void *)device != sys->suggested_metal_device) {
		return oxr_error(log, XR_ERROR_GRAPHICS_DEVICE_INVALID,
		                 "XrGraphicsBindingMetalKHR::commandQueue device must match the device "
		                 "xrGetMetalGraphicsRequirementsKHR returned");
	}

	return XR_SUCCESS;
}

void
oxr_metal_cleanup_system(struct oxr_system *sys)
{
	if (!sys->suggested_metal_device_valid || sys->suggested_metal_device == NULL) {
		return;
	}

	[(id)sys->suggested_metal_device release];
	sys->suggested_metal_device = NULL;
	sys->suggested_metal_device_valid = false;
}

#endif // XRT_OS_OSX && XR_USE_GRAPHICS_API_METAL