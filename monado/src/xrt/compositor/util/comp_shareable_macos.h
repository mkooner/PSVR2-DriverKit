// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS service: pictures that another process can draw into.
 * @ingroup comp_util
 */

#pragma once

#include "vk/vk_image_allocator.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * Replaces newly made images by the same ones on shareable Metal textures. MoltenVK's own textures can't leave the process,
 * and it can't be told to make others. On failure @p vkic is destroyed.
 */
VkResult
comp_make_shareable_macos(struct vk_bundle *vk, const struct xrt_swapchain_create_info *info, struct vk_image_collection *vkic);

#ifdef __cplusplus
}
#endif
