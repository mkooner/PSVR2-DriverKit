// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Header defining the eye-gaze sample provided by devices with eye
 * tracking.
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt/xrt_defines.h"
#include "xrt/xrt_results.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xrt_device;

/*!
 * @struct xrt_gaze_sample
 *
 * One eye-gaze sample: per-eye and combined gaze directions, validity,
 * timestamps, blink and pupil state.
 *
 * Filled in by @ref xrt_device_get_gaze_sample. A direction is only
 * meaningful when its bit in @ref xrt_gaze_valid_flags is set in
 * @ref xrt_gaze_sample::valid_flags.
 *
 * Single source: the device's existing eye-tracking stack. The provider is a
 * thin, locked read over it -- no duplicate tracking, no new thread, and no
 * new filtering (consumers that need smoothing or prediction apply it
 * themselves, with their own state).
 */
struct xrt_gaze_sample
{
	/*!
	 * Unit directions in head space (-Z forward, +Y up, +X right -- the
	 * convention the existing SteamVR vGazeTarget and the OpenXR gaze pose
	 * already use). Per eye, independently; asymmetric gaze is the normal
	 * case.
	 */
	struct xrt_vec3 direction_left;
	struct xrt_vec3 direction_right;

	//! Combined direction, exactly what the device's combined-gaze path returns.
	struct xrt_vec3 direction_combined;

	//! Bitmask of @ref xrt_gaze_valid_flags; a direction is meaningless without its bit.
	uint32_t valid_flags;

	//! Gaze sample time, host monotonic (the existing sample_ns derivation).
	int64_t sample_ns;

	//! Host receive time (the existing packet_ns).
	int64_t packet_ns;

	//! Blink state, 0.0 open .. 1.0 closed, the existing interpolated value.
	float blink_left;
	float blink_right;

	//! Pupil diameter in mm; NaN when invalid.
	float pupil_left;
	float pupil_right;
};

/*!
 * Which directions in @ref xrt_gaze_sample::valid_flags are valid.
 */
enum xrt_gaze_valid_flags
{
	XRT_GAZE_VALID_LEFT_BIT = 1u << 0,
	XRT_GAZE_VALID_RIGHT_BIT = 1u << 1,
	XRT_GAZE_VALID_COMBINED_BIT = 1u << 2,
};

/*!
 * Gaze older than this is stale. The provider clears ALL valid bits when the
 * newest sample is older than this -- consumers must treat a sample with no
 * valid bits as "no tracking".
 */
#define XRT_GAZE_STALE_NS (100 * 1000 * 1000)

/*!
 * Get the newest eye-gaze sample from a device at or before
 * @p at_timestamp_ns.
 *
 * Same contract as @ref xrt_device::get_tracked_pose: latest sample,
 * non-blocking. Returns @ref XRT_ERROR_INPUT_UNSUPPORTED on devices without
 * eye tracking.
 *
 * Directions are head-space and per eye, independently; the combined
 * direction stays exactly what the device's combined-gaze path returns, so
 * existing consumers must not shift. The provider does no filtering: the
 * device's existing filtering and calibration stay as they are.
 *
 * When the newest sample is older than @ref XRT_GAZE_STALE_NS the provider
 * clears all valid bits; a sample with no valid bits set means "no
 * tracking".
 *
 * @param[in] xdev            The device.
 * @param[in] at_timestamp_ns Time to get the sample at.
 * @param[out] out            The gaze sample.
 *
 * @ingroup xrt_iface
 */
xrt_result_t
xrt_device_get_gaze_sample(struct xrt_device *xdev, int64_t at_timestamp_ns, struct xrt_gaze_sample *out);

#ifdef __cplusplus
}
#endif