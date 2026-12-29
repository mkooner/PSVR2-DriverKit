// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS service: pictures that another process can draw into.
 * @ingroup comp_util
 */

#import <Metal/Metal.h>

#include "util/comp_shareable_macos.h"
#include "util/u_handles.h"
#include "util/u_misc.h"

#if !__has_feature(objc_arc)
#error "Build this file with ARC"
#endif

VkResult
comp_make_shareable_macos(struct vk_bundle *vk, const struct xrt_swapchain_create_info *info, struct vk_image_collection *vkic)
{
	const uint32_t count = vkic->image_count;
	xrt_graphics_buffer_handle_t made[ARRAY_SIZE(vkic->images)] = {0};
	struct xrt_image_native natives[ARRAY_SIZE(vkic->images)] = {0};

	VkResult ret = vk_ic_get_handles(vk, vkic, ARRAY_SIZE(made), made);
	if (ret != VK_SUCCESS) {
		vk_ic_destroy(vk, vkic);
		return ret;
	}

	@autoreleasepool {
		for (uint32_t i = 0; i < count; i++) {
			id<MTLTexture> from = (__bridge id<MTLTexture>)made[i];
			MTLTextureDescriptor *to = [MTLTextureDescriptor new];
			to.textureType = from.textureType;
			to.pixelFormat = from.pixelFormat;
			to.width = from.width;
			to.height = from.height;
			to.depth = from.depth;
			to.mipmapLevelCount = from.mipmapLevelCount;
			to.sampleCount = from.sampleCount;
			to.arrayLength = from.arrayLength;
			to.usage = from.usage;
			to.storageMode = MTLStorageModePrivate; // the only one that can be shared
			id<MTLTexture> texture = [from.device newSharedTextureWithDescriptor:to];
			if (texture == nil) {
				VK_ERROR(vk, "No shareable Metal texture of format %lu, %lux%lu", (unsigned long)from.pixelFormat,
				         (unsigned long)from.width, (unsigned long)from.height);
				ret = VK_ERROR_FORMAT_NOT_SUPPORTED;
				break;
			}
			natives[i].handle = (__bridge_retained void *)texture;
		}
	}

	for (uint32_t i = 0; i < count; i++) {
		u_graphics_buffer_unref(&made[i]);
	}
	vk_ic_destroy(vk, vkic);

	if (ret == VK_SUCCESS) {
		ret = vk_ic_from_natives(vk, info, natives, count, vkic); // takes the handles if it succeeds
	}
	if (ret != VK_SUCCESS) {
		for (uint32_t i = 0; i < count; i++) {
			if (xrt_graphics_buffer_is_valid(natives[i].handle)) {
				u_graphics_buffer_unref(&natives[i].handle);
			}
		}
	}
	return ret;
}
