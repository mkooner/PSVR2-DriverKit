// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Recolor's colour for the pictures the SteamVR driver sends SteamVR (see comp_recolor_chroma.h).
 * @ingroup comp_main
 */

#include "comp_recolor_chroma_gpu.h"

#include "os/os_time.h"
#include "util/u_logging.h"
#include "util/u_misc.h"

#include "shaders/recolor_chroma.comp.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

//! A request keeps colour coming this long (the driver asks with every picture, ~60 a second).
#define WANT_NS (300 * 1000 * 1000LL)

static int64_t g_requested_ns;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_uv;
static uint32_t g_w, g_h;
static int64_t g_exposure_ns;

void
comp_recolor_chroma_request(void)
{
	__atomic_store_n(&g_requested_ns, (int64_t)os_monotonic_get_ns(), __ATOMIC_RELAXED);
}

bool
comp_recolor_chroma_wanted(void)
{
	const int64_t t = __atomic_load_n(&g_requested_ns, __ATOMIC_RELAXED);
	return t != 0 && (int64_t)os_monotonic_get_ns() - t < WANT_NS;
}

bool
comp_recolor_chroma_get(uint8_t *uv, size_t size, uint32_t *out_w, uint32_t *out_h, int64_t *out_exposure_ns)
{
	pthread_mutex_lock(&g_lock);
	const size_t need = (size_t)g_w * 2 * g_h;
	const bool ok = g_uv != NULL && need > 0 && size >= need;
	if (ok) {
		memcpy(uv, g_uv, need);
		*out_w = g_w;
		*out_h = g_h;
		*out_exposure_ns = g_exposure_ns;
	}
	pthread_mutex_unlock(&g_lock);
	return ok;
}

struct buffer
{
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *mapped;
};

struct comp_recolor_chroma
{
	struct vk_bundle *vk;
	VkSampler sampler;
	VkDescriptorPool pool;
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	VkDescriptorSet set;
	struct buffer where, out;
	//! Chroma pixels of one camera each way (half its pixels), and per row for both.
	uint32_t cw, ch, w;
	VkImageView bound;
};

/*!
 * A buffer the CPU maps. @p read: the CPU reads it back, so memory the CPU caches comes first: without it every read
 * goes uncached (or across PCIe to the GPU's own memory, the first host-visible kind on GPUs with resizable BAR), which
 * cost ~130 ms per picture in SteamVR (12-08). Without cached memory, the plain kind.
 */
static bool
make_buffer(struct vk_bundle *vk, struct buffer *o, VkDeviceSize size, bool read)
{
	const VkMemoryPropertyFlags cpu = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	const VkMemoryPropertyFlags tries[2] = {read ? cpu | VK_MEMORY_PROPERTY_HOST_CACHED_BIT : cpu, cpu};
	for (int i = 0; i < 2; i++) {
		if (vk_buffer_init(vk, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, tries[i], &o->buffer, &o->memory) ==
		    VK_SUCCESS) {
			return vk->vkMapMemory(vk->device, o->memory, 0, VK_WHOLE_SIZE, 0, &o->mapped) == VK_SUCCESS;
		}
		if (o->buffer != VK_NULL_HANDLE) {
			vk->vkDestroyBuffer(vk->device, o->buffer, NULL);
			o->buffer = VK_NULL_HANDLE;
		}
	}
	return false;
}

static void
free_buffer(struct vk_bundle *vk, struct buffer *o)
{
	if (o->buffer != VK_NULL_HANDLE) {
		vk->vkDestroyBuffer(vk->device, o->buffer, NULL);
	}
	if (o->memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, o->memory, NULL);
	}
	memset(o, 0, sizeof(*o));
}

/*!
 * Where each chroma pixel (2x2 camera pixels) is in the coloured picture (both eyes side by side, each eye's image the
 * lens map spans): the lens map turned around. Each lens map cell is split 4x4 ways, each piece's camera position counts
 * its picture position into the chroma pixel it lands in, and a chroma pixel takes the mean. Pixels nothing landed in
 * (outside the image's angles) stay grey.
 */
static void
fill_where(struct comp_recolor_chroma *rch, const struct xrt_passthrough_frame *f, float *where)
{
	const uint32_t L = f->lens_size, cw = rch->cw, ch = rch->ch;
	const int S = 4;
	float *sum = U_TYPED_ARRAY_CALLOC(float, (size_t)rch->w * ch * 2);
	uint32_t *n = U_TYPED_ARRAY_CALLOC(uint32_t, (size_t)rch->w * ch);
	for (int eye = 0; eye < 2; eye++) {
		const float *lens = f->lens[eye];
		for (uint32_t j = 0; j + 1 < L; j++) {
			for (uint32_t i = 0; i + 1 < L; i++) {
				const float *a = &lens[(j * L + i) * 2], *b = &lens[(j * L + i + 1) * 2];
				const float *c = &lens[((j + 1) * L + i) * 2], *d = &lens[((j + 1) * L + i + 1) * 2];
				if (a[0] < -1000 || b[0] < -1000 || c[0] < -1000 || d[0] < -1000) {
					continue;
				}
				for (int sy = 0; sy < S; sy++) {
					for (int sx = 0; sx < S; sx++) {
						const float fx = (sx + 0.5f) / S, fy = (sy + 0.5f) / S;
						const float x = (1 - fy) * ((1 - fx) * a[0] + fx * b[0]) + fy * ((1 - fx) * c[0] + fx * d[0]);
						const float y = (1 - fy) * ((1 - fx) * a[1] + fx * b[1]) + fy * ((1 - fx) * c[1] + fx * d[1]);
						const int cx = (int)(x / 2), cy = (int)(y / 2);
						if (x < 0 || y < 0 || cx >= (int)cw || cy >= (int)ch) {
							continue;
						}
						// The picture position, both eyes in one texture: the eye's half across, all of it down.
						const float u = (eye + (i + fx) / (L - 1)) * 0.5f, v = (j + fy) / (L - 1);
						const size_t k = (size_t)cy * rch->w + (size_t)eye * cw + cx;
						sum[k * 2] += u;
						sum[k * 2 + 1] += v;
						n[k]++;
					}
				}
			}
		}
	}
	size_t filled = 0;
	for (size_t k = 0; k < (size_t)rch->w * ch; k++) {
		where[k * 2] = n[k] > 0 ? sum[k * 2] / n[k] : -1.0f;
		where[k * 2 + 1] = n[k] > 0 ? sum[k * 2 + 1] / n[k] : -1.0f;
		filled += n[k] > 0 ? 1 : 0;
	}
	U_LOG_I("Recolor: chroma for the SteamVR driver's pictures, %ux%u per camera, %.0f%% of them in the coloured "
	        "picture",
	        cw, ch, 100.0 * filled / ((double)rch->w * ch));
	free(sum);
	free(n);
}

struct comp_recolor_chroma *
comp_recolor_chroma_create(struct vk_bundle *vk, const struct xrt_passthrough_frame *f)
{
	if (f->lens[0] == NULL || f->lens[1] == NULL || f->raw_size == 0 || f->lens_size < 2) {
		return NULL;
	}
	struct comp_recolor_chroma *rch = U_TYPED_CALLOC(struct comp_recolor_chroma);
	rch->vk = vk;
	rch->cw = f->raw_size / 2;
	rch->ch = f->raw_size / 2;
	rch->w = rch->cw * 2;
	const size_t px = (size_t)rch->w * rch->ch;
	const struct vk_descriptor_pool_info pi = {
	    .sampler_per_descriptor_count = 1,
	    .storage_buffer_per_descriptor_count = 2,
	    .descriptor_count = 1,
	};
	VkDescriptorSetLayoutBinding b[3] = {
	    {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	};
	const VkDescriptorSetLayoutCreateInfo li = {
	    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = b};
	const VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 2 * sizeof(int32_t)};
	const VkShaderModuleCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
	                                     .codeSize = sizeof(shaders_recolor_chroma_comp),
	                                     .pCode = shaders_recolor_chroma_comp};
	VkShaderModule shader = VK_NULL_HANDLE;
	bool ok = vk_create_sampler(vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, &rch->sampler) == VK_SUCCESS &&
	          vk_create_descriptor_pool(vk, &pi, &rch->pool) == VK_SUCCESS &&
	          vk->vkCreateDescriptorSetLayout(vk->device, &li, NULL, &rch->set_layout) == VK_SUCCESS &&
	          vk->vkCreateShaderModule(vk->device, &si, NULL, &shader) == VK_SUCCESS;
	const VkPipelineLayoutCreateInfo ci = {
	    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
	    .setLayoutCount = 1,
	    .pSetLayouts = &rch->set_layout,
	    .pushConstantRangeCount = 1,
	    .pPushConstantRanges = &range,
	};
	ok = ok && vk->vkCreatePipelineLayout(vk->device, &ci, NULL, &rch->layout) == VK_SUCCESS &&
	     vk_create_compute_pipeline(vk, VK_NULL_HANDLE, shader, rch->layout, NULL, &rch->pipeline) == VK_SUCCESS &&
	     vk_create_descriptor_set(vk, rch->pool, rch->set_layout, &rch->set) == VK_SUCCESS &&
	     make_buffer(vk, &rch->where, px * 2 * sizeof(float), false) && make_buffer(vk, &rch->out, px * 2, true);
	if (shader != VK_NULL_HANDLE) {
		vk->vkDestroyShaderModule(vk->device, shader, NULL);
	}
	if (!ok) {
		U_LOG_W("Recolor: the chroma for the SteamVR driver's pictures couldn't be set up");
		comp_recolor_chroma_destroy(&rch);
		return NULL;
	}
	fill_where(rch, f, rch->where.mapped);
	const VkDescriptorBufferInfo bw = {rch->where.buffer, 0, VK_WHOLE_SIZE}, bo = {rch->out.buffer, 0, VK_WHOLE_SIZE};
	const VkWriteDescriptorSet w[2] = {
	    {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = rch->set, .dstBinding = 1, .descriptorCount = 1,
	     .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bw},
	    {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = rch->set, .dstBinding = 2, .descriptorCount = 1,
	     .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bo},
	};
	vk->vkUpdateDescriptorSets(vk->device, 2, w, 0, NULL);
	return rch;
}

bool
comp_recolor_chroma_run(struct comp_recolor_chroma *rch, struct vk_cmd_pool *pool, VkImageView colour, int64_t exposure_ns)
{
	if (rch == NULL) {
		return false;
	}
	struct vk_bundle *vk = rch->vk;
	if (colour != rch->bound) {
		const VkDescriptorImageInfo info = {rch->sampler, colour, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
		const VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
		                                .dstSet = rch->set,
		                                .dstBinding = 0,
		                                .descriptorCount = 1,
		                                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
		                                .pImageInfo = &info};
		vk->vkUpdateDescriptorSets(vk->device, 1, &w, 0, NULL);
		rch->bound = colour;
	}
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	vk_cmd_pool_lock(pool);
	VkResult ret =
	    vk_cmd_pool_create_and_begin_cmd_buffer_locked(vk, pool, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, &cmd);
	if (ret != VK_SUCCESS) {
		vk_cmd_pool_unlock(pool);
		return false;
	}
	const int32_t size[2] = {(int32_t)rch->w, (int32_t)rch->ch};
	vk->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rch->pipeline);
	vk->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rch->layout, 0, 1, &rch->set, 0, NULL);
	vk->vkCmdPushConstants(cmd, rch->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(size), size);
	vk->vkCmdDispatch(cmd, (rch->w / 2 + 7) / 8, (rch->ch + 7) / 8, 1);
	const VkMemoryBarrier mb = {
	    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
	    .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
	    .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
	};
	vk->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL,
	                         0, NULL);
	ret = vk_cmd_pool_end_submit_wait_and_free_cmd_buffer_locked(vk, pool, cmd);
	vk_cmd_pool_unlock(pool);
	if (ret != VK_SUCCESS) {
		return false;
	}
	// Already NV12's U, V bytes: published with one copy.
	const size_t bytes = (size_t)rch->w * rch->ch * 2;
	pthread_mutex_lock(&g_lock);
	if (g_uv == NULL) {
		g_uv = U_TYPED_ARRAY_CALLOC(uint8_t, bytes);
	}
	memcpy(g_uv, rch->out.mapped, bytes);
	g_w = rch->w;
	g_h = rch->ch;
	g_exposure_ns = exposure_ns;
	pthread_mutex_unlock(&g_lock);
	return true;
}

void
comp_recolor_chroma_destroy(struct comp_recolor_chroma **rch_ptr)
{
	struct comp_recolor_chroma *rch = *rch_ptr;
	if (rch == NULL) {
		return;
	}
	struct vk_bundle *vk = rch->vk;
	free_buffer(vk, &rch->where);
	free_buffer(vk, &rch->out);
	if (rch->pipeline != VK_NULL_HANDLE) {
		vk->vkDestroyPipeline(vk->device, rch->pipeline, NULL);
	}
	if (rch->layout != VK_NULL_HANDLE) {
		vk->vkDestroyPipelineLayout(vk->device, rch->layout, NULL);
	}
	if (rch->set_layout != VK_NULL_HANDLE) {
		vk->vkDestroyDescriptorSetLayout(vk->device, rch->set_layout, NULL);
	}
	if (rch->pool != VK_NULL_HANDLE) {
		vk->vkDestroyDescriptorPool(vk->device, rch->pool, NULL);
	}
	if (rch->sampler != VK_NULL_HANDLE) {
		vk->vkDestroySampler(vk->device, rch->sampler, NULL);
	}
	free(rch);
	*rch_ptr = NULL;
}
