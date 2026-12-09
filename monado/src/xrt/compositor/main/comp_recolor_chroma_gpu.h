// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The GPU part of comp_recolor_chroma.h, for comp_recolor.c.
 * @ingroup comp_main
 */
#pragma once

#include "comp_recolor_chroma.h"
#include "xrt/xrt_passthrough.h"
#include "vk/vk_helpers.h"
#include "vk/vk_cmd_pool.h"

struct comp_recolor_chroma;

/*!
 * Made with the first picture that has the cameras' lens maps (the table of where each chroma pixel is in the coloured
 * picture comes from them). NULL: it couldn't be (logged).
 */
struct comp_recolor_chroma *
comp_recolor_chroma_create(struct vk_bundle *vk, const struct xrt_passthrough_frame *f);

/*!
 * After a coloured picture was made (its view in shader read only layout): its chroma, waited for, then published for
 * comp_recolor_chroma_get.
 */
bool
comp_recolor_chroma_run(struct comp_recolor_chroma *rch, struct vk_cmd_pool *pool, VkImageView colour, int64_t exposure_ns);

void
comp_recolor_chroma_destroy(struct comp_recolor_chroma **rch_ptr);
