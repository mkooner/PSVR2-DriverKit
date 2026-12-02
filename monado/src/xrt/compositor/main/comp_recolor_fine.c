// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The cameras' own pictures straightened on the GPU, and lined up with the one before (RECOLOR_FINE).
 * @ingroup comp_main
 */

#include "comp_recolor_fine.h"

#include "util/u_logging.h"
#include "util/u_misc.h"

#include "shaders/recolor_straight.comp.h"
#include "shaders/recolor_small.comp.h"
#include "shaders/recolor_align.comp.h"
#include "shaders/recolor_colour.comp.h"

#include <stdlib.h>
#include <string.h>

enum
{
	STRAIGHT,
	SMALL_NOW,
	ALIGN,
	SMALL_THEN,
	COLOUR,
	PASSES,
};

struct push_straight
{
	int32_t raw[2];
	int32_t lens;
	float edge;
};

struct push_align
{
	float turn[2][4], was[2][4];
	float angles[2];
	float noise;
	int32_t tiles, valid;
};

struct image
{
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
};

struct buffer
{
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *mapped;
};

struct comp_recolor_fine
{
	struct vk_bundle *vk;
	uint32_t w, h, sw, sh, cw, ch;
	struct image picture, now, then, colour;
	struct buffer raw, lens, motion;
	VkSampler sampler;
	VkDescriptorPool pool;
	VkDescriptorSetLayout set_layout[PASSES];
	VkDescriptorSet set[PASSES];
	VkPipelineLayout layout[PASSES];
	VkPipeline pipeline[PASSES];
	bool there; //!< The images have their layout.
};

static bool
make_image(struct comp_recolor_fine *rf, struct image *o, uint32_t w, uint32_t h)
{
	const VkExtent2D e = {w, h};
	const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	return vk_create_image_simple(rf->vk, e, VK_FORMAT_R16G16B16A16_SFLOAT,
	                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT, &o->memory,
	                              &o->image) == VK_SUCCESS &&
	       vk_create_view(rf->vk, o->image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16G16B16A16_SFLOAT, r, &o->view) ==
	           VK_SUCCESS;
}

//! In the GPU's own memory where the CPU can write that too; else in the CPU's.
static bool
make_buffer(struct comp_recolor_fine *rf, struct buffer *o, VkDeviceSize size, bool mapped)
{
	struct vk_bundle *vk = rf->vk;
	const VkMemoryPropertyFlags gpu = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	const VkMemoryPropertyFlags cpu = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	const VkMemoryPropertyFlags tries[2] = {mapped ? gpu | cpu : gpu, mapped ? cpu : gpu};
	for (int i = 0; i < 2; i++) {
		if (vk_buffer_init(vk, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, tries[i], &o->buffer, &o->memory) ==
		    VK_SUCCESS) {
			return !mapped || vk->vkMapMemory(vk->device, o->memory, 0, VK_WHOLE_SIZE, 0, &o->mapped) == VK_SUCCESS;
		}
		if (o->buffer != VK_NULL_HANDLE) {
			vk->vkDestroyBuffer(vk->device, o->buffer, NULL);
			o->buffer = VK_NULL_HANDLE;
		}
	}
	return false;
}

//! 's' a sampled image, 'i' a storage image, 'b' a storage buffer, in the order they're bound.
static bool
make_pass(struct comp_recolor_fine *rf, int pass, const uint32_t *code, size_t size, const char *kinds, uint32_t push)
{
	struct vk_bundle *vk = rf->vk;
	VkDescriptorSetLayoutBinding b[4] = {0};
	const uint32_t n = (uint32_t)strlen(kinds);
	for (uint32_t i = 0; i < n; i++) {
		b[i].binding = i;
		b[i].descriptorType = kinds[i] == 's'   ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
		                      : kinds[i] == 'i' ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
		                                        : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
		b[i].descriptorCount = 1;
		b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	const VkDescriptorSetLayoutCreateInfo li = {
	    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n, .pBindings = b};
	const VkShaderModuleCreateInfo si = {
	    .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size, .pCode = code};
	const VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
	VkShaderModule shader = VK_NULL_HANDLE;
	bool ok = vk->vkCreateDescriptorSetLayout(vk->device, &li, NULL, &rf->set_layout[pass]) == VK_SUCCESS &&
	          vk->vkCreateShaderModule(vk->device, &si, NULL, &shader) == VK_SUCCESS;
	const VkPipelineLayoutCreateInfo ci = {
	    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
	    .setLayoutCount = 1,
	    .pSetLayouts = &rf->set_layout[pass],
	    .pushConstantRangeCount = push > 0 ? 1 : 0,
	    .pPushConstantRanges = &range,
	};
	ok = ok && vk->vkCreatePipelineLayout(vk->device, &ci, NULL, &rf->layout[pass]) == VK_SUCCESS &&
	     vk_create_compute_pipeline(vk, VK_NULL_HANDLE, shader, rf->layout[pass], NULL, &rf->pipeline[pass]) ==
	         VK_SUCCESS &&
	     vk_create_descriptor_set(vk, rf->pool, rf->set_layout[pass], &rf->set[pass]) == VK_SUCCESS;
	if (shader != VK_NULL_HANDLE) {
		vk->vkDestroyShaderModule(vk->device, shader, NULL);
	}
	return ok;
}

static void
bind_image(struct comp_recolor_fine *rf, int pass, uint32_t binding, VkImageView view, bool storage)
{
	const VkDescriptorImageInfo info = {storage ? VK_NULL_HANDLE : rf->sampler, view, VK_IMAGE_LAYOUT_GENERAL};
	const VkWriteDescriptorSet w = {
	    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
	    .dstSet = rf->set[pass],
	    .dstBinding = binding,
	    .descriptorCount = 1,
	    .descriptorType = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
	    .pImageInfo = &info,
	};
	rf->vk->vkUpdateDescriptorSets(rf->vk->device, 1, &w, 0, NULL);
}

static void
bind_buffer(struct comp_recolor_fine *rf, int pass, uint32_t binding, VkBuffer buffer)
{
	const VkDescriptorBufferInfo info = {buffer, 0, VK_WHOLE_SIZE};
	const VkWriteDescriptorSet w = {
	    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
	    .dstSet = rf->set[pass],
	    .dstBinding = binding,
	    .descriptorCount = 1,
	    .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
	    .pBufferInfo = &info,
	};
	rf->vk->vkUpdateDescriptorSets(rf->vk->device, 1, &w, 0, NULL);
}

struct comp_recolor_fine *
comp_recolor_fine_create(struct vk_bundle *vk, const struct xrt_passthrough_frame *f, uint32_t w, uint32_t h)
{
	struct comp_recolor_fine *rf = U_TYPED_CALLOC(struct comp_recolor_fine);
	rf->vk = vk;
	rf->w = w;
	rf->h = h;
	rf->sw = 1024;
	rf->sh = 512;
	const struct vk_descriptor_pool_info pi = {
	    .sampler_per_descriptor_count = 2,
	    .storage_image_per_descriptor_count = 1,
	    .storage_buffer_per_descriptor_count = 2,
	    .descriptor_count = PASSES,
	};
	const size_t lens = (size_t)f->lens_size * f->lens_size * 2 * sizeof(float);
	bool ok = w % rf->sw == 0 && h % rf->sh == 0 &&
	          vk_create_sampler(vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, &rf->sampler) == VK_SUCCESS &&
	          vk_create_descriptor_pool(vk, &pi, &rf->pool) == VK_SUCCESS && make_image(rf, &rf->picture, w, h) &&
	          make_image(rf, &rf->now, rf->sw, rf->sh) && make_image(rf, &rf->then, rf->sw, rf->sh) &&
	          make_image(rf, &rf->colour, f->width * 2, f->height) &&
	          make_buffer(rf, &rf->raw, (VkDeviceSize)f->raw_stride * f->raw_size * 2, true) &&
	          make_buffer(rf, &rf->lens, lens * 2, true) && make_buffer(rf, &rf->motion, RECOLOR_TILES_BYTES, false) &&
	          make_pass(rf, STRAIGHT, shaders_recolor_straight_comp, sizeof(shaders_recolor_straight_comp), "bbi",
	                    sizeof(struct push_straight)) &&
	          make_pass(rf, SMALL_NOW, shaders_recolor_small_comp, sizeof(shaders_recolor_small_comp), "si", 0) &&
	          make_pass(rf, SMALL_THEN, shaders_recolor_small_comp, sizeof(shaders_recolor_small_comp), "si", 0) &&
	          make_pass(rf, ALIGN, shaders_recolor_align_comp, sizeof(shaders_recolor_align_comp), "ssb",
	                    sizeof(struct push_align)) &&
	          make_pass(rf, COLOUR, shaders_recolor_colour_comp, sizeof(shaders_recolor_colour_comp), "sbi", 56);
	if (!ok) {
		U_LOG_W("Recolor: the fine picture couldn't be set up");
		comp_recolor_fine_destroy(&rf);
		return NULL;
	}
	for (int i = 0; i < 2; i++) {
		memcpy((uint8_t *)rf->lens.mapped + i * lens, f->lens[i], lens);
	}
	bind_buffer(rf, STRAIGHT, 0, rf->raw.buffer);
	bind_buffer(rf, STRAIGHT, 1, rf->lens.buffer);
	bind_image(rf, STRAIGHT, 2, rf->picture.view, true);
	bind_image(rf, SMALL_NOW, 0, rf->picture.view, false);
	bind_image(rf, SMALL_NOW, 1, rf->now.view, true);
	bind_image(rf, SMALL_THEN, 1, rf->then.view, true);
	bind_image(rf, ALIGN, 0, rf->now.view, false);
	bind_image(rf, ALIGN, 1, rf->then.view, false);
	bind_buffer(rf, ALIGN, 2, rf->motion.buffer);
	bind_image(rf, COLOUR, 2, rf->colour.view, true);
	rf->cw = f->width * 2;
	rf->ch = f->height;
	return rf;
}

VkImageView
comp_recolor_fine_view(struct comp_recolor_fine *rf)
{
	return rf->picture.view;
}

VkBuffer
comp_recolor_fine_motion(struct comp_recolor_fine *rf)
{
	return rf->motion.buffer;
}

//! What a pass wrote can be read by the next.
static void
barrier(struct comp_recolor_fine *rf, VkCommandBuffer cmd)
{
	const VkMemoryBarrier b = {
	    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
	    .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
	    .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
	};
	rf->vk->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
	                             &b, 0, NULL, 0, NULL);
}

static void
run(struct comp_recolor_fine *rf, VkCommandBuffer cmd, int pass, const void *push, uint32_t size, uint32_t x, uint32_t y)
{
	struct vk_bundle *vk = rf->vk;
	vk->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rf->pipeline[pass]);
	vk->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rf->layout[pass], 0, 1, &rf->set[pass], 0, NULL);
	if (size > 0) {
		vk->vkCmdPushConstants(cmd, rf->layout[pass], VK_SHADER_STAGE_COMPUTE_BIT, 0, size, push);
	}
	vk->vkCmdDispatch(cmd, x, y, 1);
	barrier(rf, cmd);
}

void
comp_recolor_fine_before(struct comp_recolor_fine *rf,
                         VkCommandBuffer cmd,
                         const struct xrt_passthrough_frame *f,
                         const float turn[2][4],
                         const float was[2][4],
                         float noise,
                         bool valid,
                         bool align)
{
	const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	struct image *all[4] = {&rf->picture, &rf->now, &rf->then, &rf->colour};
	for (int i = 0; i < 4 && !rf->there; i++) {
		vk_cmd_image_barrier_locked(rf->vk, cmd, all[i]->image, 0,
		                            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
		                            VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, r);
	}
	// Nothing of ours is running: every picture waits for its end.
	const size_t bytes = (size_t)f->raw_stride * f->raw_size;
	for (int i = 0; i < 2; i++) {
		memcpy((uint8_t *)rf->raw.mapped + i * bytes, f->raw[i], bytes);
	}
	const struct push_straight ps = {
	    .raw = {(int32_t)f->raw_stride, (int32_t)f->raw_size},
	    .lens = (int32_t)f->lens_size,
	    .edge = 24.0f,
	};
	run(rf, cmd, STRAIGHT, &ps, sizeof(ps), (rf->w + 7) / 8, (rf->h + 7) / 8);
	rf->there = rf->there || !align;
	if (!align) {
		return;
	}
	run(rf, cmd, SMALL_NOW, NULL, 0, rf->sw / 8, rf->sh / 8);
	struct push_align pa = {
	    .angles = {f->horizontal_angle, f->vertical_angle},
	    .noise = noise,
	    .tiles = RECOLOR_TILES,
	    .valid = valid && rf->there,
	};
	memcpy(pa.turn, turn, sizeof(pa.turn));
	memcpy(pa.was, was, sizeof(pa.was));
	run(rf, cmd, ALIGN, &pa, sizeof(pa), RECOLOR_TILES * 2, RECOLOR_TILES);
	rf->there = true;
}

void
comp_recolor_fine_after(struct comp_recolor_fine *rf, VkCommandBuffer cmd, VkImageView cleaned)
{
	bind_image(rf, SMALL_THEN, 0, cleaned, false);
	run(rf, cmd, SMALL_THEN, NULL, 0, rf->sw / 8, rf->sh / 8);
}

void
comp_recolor_fine_colours(struct comp_recolor_fine *rf,
                          VkCommandBuffer cmd,
                          VkImageView cleaned,
                          VkBuffer room,
                          const void *push,
                          uint32_t push_size)
{
	bind_image(rf, COLOUR, 0, cleaned, false);
	bind_buffer(rf, COLOUR, 1, room);
	run(rf, cmd, COLOUR, push, push_size, (rf->cw + 7) / 8, (rf->ch + 7) / 8);
}

VkImageView
comp_recolor_fine_colour_view(struct comp_recolor_fine *rf)
{
	return rf->colour.view;
}

VkImage
comp_recolor_fine_colour_image(struct comp_recolor_fine *rf, uint32_t *w, uint32_t *h)
{
	*w = rf->cw;
	*h = rf->ch;
	return rf->colour.image;
}

bool
comp_recolor_buffer(
    struct vk_bundle *vk, VkDeviceSize size, VkBuffer *buffer, VkDeviceMemory *memory, void **mapped)
{
	struct comp_recolor_fine rf = {.vk = vk};
	struct buffer b = {0};
	const bool ok = make_buffer(&rf, &b, size, true);
	*buffer = b.buffer;
	*memory = b.memory;
	*mapped = b.mapped;
	return ok;
}

static void
drop_image(struct comp_recolor_fine *rf, struct image *o)
{
	struct vk_bundle *vk = rf->vk;
	if (o->view != VK_NULL_HANDLE) {
		vk->vkDestroyImageView(vk->device, o->view, NULL);
	}
	if (o->image != VK_NULL_HANDLE) {
		vk->vkDestroyImage(vk->device, o->image, NULL);
	}
	if (o->memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, o->memory, NULL);
	}
}

static void
drop_buffer(struct comp_recolor_fine *rf, struct buffer *o)
{
	struct vk_bundle *vk = rf->vk;
	if (o->buffer != VK_NULL_HANDLE) {
		vk->vkDestroyBuffer(vk->device, o->buffer, NULL);
	}
	if (o->memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, o->memory, NULL);
	}
}

void
comp_recolor_fine_destroy(struct comp_recolor_fine **rf_ptr)
{
	struct comp_recolor_fine *rf = *rf_ptr;
	if (rf == NULL) {
		return;
	}
	*rf_ptr = NULL;
	struct vk_bundle *vk = rf->vk;
	for (int i = 0; i < PASSES; i++) {
		if (rf->pipeline[i] != VK_NULL_HANDLE) {
			vk->vkDestroyPipeline(vk->device, rf->pipeline[i], NULL);
		}
		if (rf->layout[i] != VK_NULL_HANDLE) {
			vk->vkDestroyPipelineLayout(vk->device, rf->layout[i], NULL);
		}
		if (rf->set_layout[i] != VK_NULL_HANDLE) {
			vk->vkDestroyDescriptorSetLayout(vk->device, rf->set_layout[i], NULL);
		}
	}
	if (rf->pool != VK_NULL_HANDLE) {
		vk->vkDestroyDescriptorPool(vk->device, rf->pool, NULL);
	}
	if (rf->sampler != VK_NULL_HANDLE) {
		vk->vkDestroySampler(vk->device, rf->sampler, NULL);
	}
	drop_image(rf, &rf->picture);
	drop_image(rf, &rf->now);
	drop_image(rf, &rf->then);
	drop_image(rf, &rf->colour);
	drop_buffer(rf, &rf->raw);
	drop_buffer(rf, &rf->lens);
	drop_buffer(rf, &rf->motion);
	free(rf);
}
