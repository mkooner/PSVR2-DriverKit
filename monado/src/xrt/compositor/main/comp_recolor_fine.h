// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The cameras' own pictures straightened on the GPU, and lined up with the one before (RECOLOR_FINE).
 * @ingroup comp_main
 */
#pragma once

#include "xrt/xrt_passthrough.h"
#include "vk/vk_helpers.h"

#define RECOLOR_TILES 64 //!< Along one eye's picture.
#define RECOLOR_TILES_BYTES (RECOLOR_TILES * RECOLOR_TILES * 2 * 16)

struct comp_recolor_fine;

//! For pictures w x h (both eyes), as fine as they're made; w / 1024 whole. NULL: no.
struct comp_recolor_fine *
comp_recolor_fine_create(struct vk_bundle *vk, const struct xrt_passthrough_frame *f, uint32_t w, uint32_t h);

//! The straightened picture (perceptual brightness, GENERAL), and the tiles' motion.
VkImageView
comp_recolor_fine_view(struct comp_recolor_fine *rf);
VkBuffer
comp_recolor_fine_motion(struct comp_recolor_fine *rf);

//! Before it's cleaned. @p valid: the last cleaned picture is one to line up with. Leaves everything ready to be read.
void
comp_recolor_fine_before(struct comp_recolor_fine *rf,
                         VkCommandBuffer cmd,
                         const struct xrt_passthrough_frame *f,
                         const float turn[2][4],
                         const float was[2][4],
                         float noise,
                         bool valid,
                         bool align);

//! After it's cleaned: the room's colours for the ordinary picture. @p room: the map's buffer.
void
comp_recolor_fine_colours(struct comp_recolor_fine *rf,
                          VkCommandBuffer cmd,
                          VkImageView cleaned,
                          VkBuffer room,
                          const void *push,
                          uint32_t push_size);
VkImageView
comp_recolor_fine_colour_view(struct comp_recolor_fine *rf);
//! The same picture (rgba16f, GENERAL; a and b in x and y) and its size.
VkImage
comp_recolor_fine_colour_image(struct comp_recolor_fine *rf, uint32_t *w, uint32_t *h);

//! Memory the GPU reads fast and the CPU can write, or else the CPU's own.
bool
comp_recolor_buffer(
    struct vk_bundle *vk, VkDeviceSize size, VkBuffer *buffer, VkDeviceMemory *memory, void **mapped);

//! After it's cleaned: the small copy of @p cleaned (GENERAL) for the next one.
void
comp_recolor_fine_after(struct comp_recolor_fine *rf, VkCommandBuffer cmd, VkImageView cleaned);

void
comp_recolor_fine_destroy(struct comp_recolor_fine **rf_ptr);
