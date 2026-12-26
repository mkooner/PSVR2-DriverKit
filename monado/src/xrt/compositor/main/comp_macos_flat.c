// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief macOS-only "flat" setting: lens distortion off (WP-09). See the header.
 *
 * Compiled only in the macOS branch of compositor/main/CMakeLists.txt. The
 * distortion models and the identity mesh helper are Monado's own
 * (xrt_defines.h, u_distortion_mesh.h); nothing here is new distortion code.
 */

#include "main/comp_macos_flat.h"

#include "xrt/xrt_device.h"
#include "util/u_debug.h"
#include "util/u_distortion_mesh.h"
#include "util/u_logging.h"

DEBUG_GET_ONCE_BOOL_OPTION(macos_flat, "XRT_MACOS_FLAT", false)

bool
comp_macos_flat_enabled(void)
{
	return debug_get_bool_option_macos_flat();
}

void
comp_macos_flat_apply(struct xrt_device *xdev)
{
	if (!comp_macos_flat_enabled()) {
		return;
	}
	if (xdev == NULL || xdev->hmd == NULL) {
		U_LOG_W("XRT_MACOS_FLAT=1 set but the device has no HMD parts; nothing to flatten");
		return;
	}

	uint32_t before = xdev->hmd->distortion.models;

	// Drop any driver-provided mesh and ask for the identity mesh instead.
	// The compositor's fill-in (u_distortion_mesh_fill_in_compute, called right
	// after this in compositor_check_and_prepare_xdev) then regenerates the
	// meshuv from compute_distortion, which is now the identity. Setting the
	// NONE bit keeps that fill-in's "none nor compute" check happy whatever
	// the driver declared.
	xdev->hmd->distortion.models &= ~XRT_DISTORTION_MODEL_MESHUV;
	xdev->hmd->distortion.models |= XRT_DISTORTION_MODEL_NONE;
	xdev->compute_distortion = u_distortion_mesh_none;

	U_LOG_W("XRT_MACOS_FLAT=1: lens distortion off for xdev '%s' (distortion models 0x%x -> 0x%x); "
	        "flat picture, for the headset's 1080p mode",
	        xdev->str,
	        before,
	        xdev->hmd->distortion.models);
}