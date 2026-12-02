// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Colour for the camera pictures (RECOLOR_CAMERA=1), from psvr2-recolor. Only built with XRT_FEATURE_RECOLOR_CAMERA.
 * @ingroup comp_main
 */
#pragma once

#include "xrt/xrt_passthrough.h"
#include "vk/vk_helpers.h"
#include "vk/vk_cmd_pool.h"

struct comp_recolor;

//! One slot's coloured picture, made by the first use.
struct comp_recolor_image
{
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view, storage;
	VkDescriptorSet set;
};

//! NULL unless RECOLOR_CAMERA=1.
struct comp_recolor *
comp_recolor_create(struct vk_bundle *vk);

//! Render thread, every frame. @p mixed: an app that asked for the room is shown.
void
comp_recolor_want(struct comp_recolor *rc, bool mixed, bool room);

/*!
 * The source's thread: colours the picture whose grey image is @p grey_view (shader read only), and waits for it. False:
 * there's no colour, show the grey one.
 */
bool
comp_recolor_run(struct comp_recolor *rc,
                 struct vk_cmd_pool *pool,
                 const struct xrt_passthrough_frame *frame,
                 VkImageView grey_view,
                 struct comp_recolor_image *out);

/*!
 * After @ref comp_recolor_run: whether the next picture can come without its straightened grey pixels. Only while the
 * colour picture is shown, made from the raw pictures (RECOLOR_FINE), and the program won't take a small copy from it.
 */
bool
comp_recolor_raw_next(struct comp_recolor *rc);

void
comp_recolor_image_destroy(struct comp_recolor *rc, struct comp_recolor_image *img);

void
comp_recolor_destroy(struct comp_recolor **rc_ptr);
