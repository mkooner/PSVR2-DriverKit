// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief macOS-only "flat" setting: lens distortion off (WP-09).
 *
 * The headset's future 1080p mode is a flat screen, not VR: the picture must
 * reach the panel undistorted. With XRT_MACOS_FLAT=1 the compositor renders
 * every device's projection with the identity distortion mesh instead of the
 * driver's lens model, the same path the simulated HMD already uses.
 *
 * Linux and Windows never see this: the file is only compiled in the macOS
 * branch of compositor/main/CMakeLists.txt, and the one call site in
 * comp_compositor.c is inside an XRT_OS_OSX guard.
 *
 * @ingroup comp_main
 */

#pragma once

#include <stdbool.h>

struct xrt_device;

/*!
 * True when XRT_MACOS_FLAT=1 was set.
 */
bool
comp_macos_flat_enabled(void);

/*!
 * Force @p xdev's distortion to the identity (flat) mesh when flat mode is
 * on; a no-op otherwise. Must be called before the compositor fills in the
 * distortion mesh for the device (comp_compositor.c's
 * compositor_check_and_prepare_xdev, at device attach). Clears the MESHUV
 * model bit and swaps in u_distortion_mesh_none, so the compositor's own
 * fill-in regenerates the mesh from the identity function.
 *
 * This changes the in-process device's distortion function only; the driver
 * and its files are untouched.
 */
void
comp_macos_flat_apply(struct xrt_device *xdev);