// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS test aid: saves finished pictures and GPU times of the off-screen target.
 * @ingroup comp_main
 */
#pragma once

#include "xrt/xrt_config_os.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * Call when the GPU is done with a frame. Does nothing unless XRT_MACOS_PICTURE_DIR names a folder. Then every frame adds
 * "frame,gpu_start_ns,gpu_end_ns" to gpu.csv there, and frame number XRT_MACOS_PICTURE_AT (0: none) is saved as
 * picture.rgba (raw, 8 bits per channel, no header) and picture.png.
 *
 * @param texture The id<MTLTexture> of the finished picture.
 */
void
comp_macos_picture_frame(void *texture, int64_t frame_id, int64_t gpu_start_ns, int64_t gpu_end_ns);

#ifdef __cplusplus
}
#endif
