// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PSVR2 per-eye gaze accessors: the driver's latest eye-tracking data, one eye at a time
 *         (foveated rendering's driver-side gaze; the contract is the foveation interface spec v0.2 §1).
 *         Additive: the combined path (psvr2_get_combined_gaze, psvr2_interface.h) is untouched.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

struct xrt_device;
struct xrt_vec3;

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * A gaze sample whose packet arrived more than this long ago is stale: the accessors below report it
 * invalid, as the SteamVR plugin's freshness gate does (kEyeStaleNs). A consumer treats a sample with
 * no valid bit as "no tracking".
 */
#define PSVR2_ET_GAZE_STALE_NS (100 * 1000 * 1000)

/*!
 * The latest per-eye gaze of @p eye_idx (0 left, 1 right): a non-blocking latest-sample read under the
 * eye-tracking data lock, the same shape as psvr2_get_combined_gaze but per eye. @p out_dir is the
 * headset's One-Euro-filtered direction (psvr2.h's filtered_gaze_direction), head space, x right, y up,
 * -Z forward, unit length -- the value the face-tracking parameters use. Per-eye directions are not
 * calibrated: the person's calibration (psvr2_eye_calib.h) is combined-only.
 *
 * @p out_valid is the headset's own per-eye validity bit. A packet older than @ref
 * PSVR2_ET_GAZE_STALE_NS reports @p out_valid false and a zeroed @p out_dir (a direction is
 * meaningless without its bit), with the timestamps still reported so the consumer can see how stale it
 * is. @p out_sample_host_ns and @p out_packet_host_ns are the packet's two host monotonic times,
 * derived exactly as psvr2_get_combined_gaze reports them (one timestamp covers both eyes).
 *
 * False when @p eye_idx is not 0 or 1, or before the first gaze packet (eye tracking off or not
 * started), as psvr2_get_combined_gaze does; the outputs are then left untouched.
 *
 * @ingroup drv_psvr2
 */
bool
psvr2_get_eye_gaze(struct xrt_device *xdev,
                   int eye_idx,
                   struct xrt_vec3 *out_dir,
                   bool *out_valid,
                   int64_t *out_sample_host_ns,
                   int64_t *out_packet_host_ns);

/*!
 * The cheap per-eye companion to psvr2_get_eye_gaze: the latest blink amount and pupil diameter of @p
 * eye_idx, the same locking and the same staleness rule. @p out_blink is the driver's interpolated
 * blink (blink_interp), 0.0 open to 1.0 closed, 0.0 when the blink is not valid; @p out_pupil_meters
 * the pupil diameter in meters (the driver's unit), NaN when it is not valid. False as
 * psvr2_get_eye_gaze is.
 *
 * @ingroup drv_psvr2
 */
bool
psvr2_get_eye_blink_pupil(struct xrt_device *xdev,
                          int eye_idx,
                          float *out_blink,
                          bool *out_blink_valid,
                          float *out_pupil_meters,
                          bool *out_pupil_valid);

#ifdef __cplusplus
}
#endif