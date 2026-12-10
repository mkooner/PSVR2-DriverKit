// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Recolor without a compositor, see comp_recolor_host.h.
 * @ingroup comp_main
 *
 * The same steps as the compositor's passthrough for recolor (comp_passthrough.c, on_picture): each picture uploaded as
 * a grey image, then comp_recolor_run, which also hands its colour to the SteamVR driver's pictures (comp_recolor_chroma)
 * while the driver asks for it. Nothing is drawn or shown here. Recolor needs no device extensions (its program talks
 * through shared memory), so the device is a plain one on Monado's default GPU choice; on a PC with two GPUs that may
 * not be the one SteamVR draws on, which only costs a copy through system memory, not correctness.
 */

#include "util/u_debug.h"
#include "util/u_extension_list.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "os/os_time.h"
#include "vk/vk_helpers.h"
#include "vk/vk_cmd_pool.h"
#include "util/comp_vulkan.h"

#include "comp_recolor.h"
#include "comp_recolor_chroma.h"
#include "comp_recolor_host.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

//! How often the host tells recolor and the cameras it's still wanted (recolor's own limit is 1 s, the cameras' 2 s).
#define HOST_TICK_NS (200 * (int64_t)U_TIME_1MS_IN_NS)

struct comp_recolor_host
{
	struct vk_bundle vk;
	bool vk_ok;
	struct vk_cmd_pool pool;
	bool pool_ok;
	struct comp_recolor *recolor;
	struct xrt_passthrough_source *source;

	//! The source's thread only.
	VkBuffer staging;
	VkDeviceMemory staging_memory;
	void *mapped;
	VkImage grey;
	VkDeviceMemory grey_memory;
	VkImageView grey_view;
	struct comp_recolor_image colour;
	uint32_t width, height; //!< One eye's, from the first picture.
	bool failed;

	pthread_t ticker;
	bool ticker_ok;
	volatile bool stop;
};

static const VkImageSubresourceRange whole = {
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .levelCount = 1,
    .layerCount = 1,
};

static bool
make_device(struct comp_recolor_host *h)
{
	static const char *instance_ext[] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
	struct u_extension_list *req_inst = u_extension_list_create_from_array(instance_ext, ARRAY_SIZE(instance_ext));
	struct u_extension_list *opt_inst = u_extension_list_create();
	struct u_extension_list *req_dev = u_extension_list_create();
	struct u_extension_list *opt_dev = u_extension_list_create();
	struct comp_vulkan_arguments args = {
	    .get_instance_proc_address = vkGetInstanceProcAddr,
	    .required_instance_version = VK_MAKE_VERSION(1, 0, 0),
	    .required_instance_extensions = req_inst,
	    .optional_instance_extensions = opt_inst,
	    .required_device_extensions = req_dev,
	    .optional_device_extensions = opt_dev,
	    .log_level = U_LOGGING_WARN,
	    .only_compute_queue = false,
	    .selected_gpu_index = -1,
	    .client_gpu_index = -1,
	    .timeline_semaphore = false,
	};
	struct comp_vulkan_results res = {0};
	const bool ok = comp_vulkan_init_bundle(&h->vk, &args, &res);
	u_extension_list_destroy(&req_inst);
	u_extension_list_destroy(&opt_inst);
	u_extension_list_destroy(&req_dev);
	u_extension_list_destroy(&opt_dev);
	return ok;
}

static bool
make_grey(struct comp_recolor_host *h, uint32_t w, uint32_t hh)
{
	struct vk_bundle *vk = &h->vk;
	const VkDeviceSize size = (VkDeviceSize)w * hh * sizeof(uint16_t);
	if (vk_buffer_init(vk, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
	                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &h->staging,
	                   &h->staging_memory) != VK_SUCCESS ||
	    vk->vkMapMemory(vk->device, h->staging_memory, 0, VK_WHOLE_SIZE, 0, &h->mapped) != VK_SUCCESS) {
		return false;
	}
	const VkExtent2D extent = {w, hh};
	if (vk_create_image_simple(vk, extent, VK_FORMAT_R16_UNORM,
	                           VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &h->grey_memory,
	                           &h->grey) != VK_SUCCESS) {
		return false;
	}
	// As the compositor's grey images: one channel read as grey.
	const VkComponentMapping grey_mapping = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R,
	                                         VK_COMPONENT_SWIZZLE_ONE};
	return vk_create_view_swizzle(vk, h->grey, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R16_UNORM, whole, grey_mapping,
	                              &h->grey_view) == VK_SUCCESS;
}

//! The staging buffer into the grey image, waited for.
static bool
upload(struct comp_recolor_host *h, uint32_t w, uint32_t hh)
{
	struct vk_bundle *vk = &h->vk;
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	vk_cmd_pool_lock(&h->pool);
	VkResult ret =
	    vk_cmd_pool_create_and_begin_cmd_buffer_locked(vk, &h->pool, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, &cmd);
	if (ret != VK_SUCCESS) {
		vk_cmd_pool_unlock(&h->pool);
		return false;
	}
	vk_cmd_image_barrier_locked(vk, cmd, h->grey, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
	                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, whole);
	const VkBufferImageCopy region = {
	    .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
	    .imageExtent = {w, hh, 1},
	};
	vk->vkCmdCopyBufferToImage(cmd, h->staging, h->grey, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	vk_cmd_image_barrier_locked(vk, cmd, h->grey, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
	                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, whole);
	ret = vk_cmd_pool_end_submit_wait_and_free_cmd_buffer_locked(vk, &h->pool, cmd);
	vk_cmd_pool_unlock(&h->pool);
	return ret == VK_SUCCESS;
}

//! The source's thread.
static void
on_picture(void *user, const struct xrt_passthrough_frame *frame)
{
	struct comp_recolor_host *h = user;
	if (h->failed) {
		return;
	}
	if (h->width == 0) {
		h->width = frame->width;
		h->height = frame->height;
		if (!make_grey(h, frame->width * 2, frame->height)) {
			U_LOG_E("Recolor (SteamVR's own mode): the GPU's images couldn't be made, the pictures stay grey");
			h->failed = true;
			return;
		}
	}
	if (frame->width != h->width || frame->height != h->height) {
		return;
	}
	// NULL: recolor makes its picture from the raw ones and said it doesn't need this one (raw_only).
	if (frame->pixels != NULL) {
		memcpy(h->mapped, frame->pixels, (size_t)frame->width * 2 * frame->height * sizeof(uint16_t));
		if (!upload(h, frame->width * 2, frame->height)) {
			return;
		}
	}
	comp_recolor_run(h->recolor, &h->pool, frame, h->grey_view, &h->colour);
	__atomic_store_n(&h->source->raw_only, comp_recolor_raw_next(h->recolor), __ATOMIC_RELAXED);
}

/*!
 * While the driver asks for colour (its pictures for SteamVR, comp_recolor_chroma_request), recolor is told it's
 * wanted and the cameras are kept going, as the compositor does every frame; otherwise both stop by themselves.
 */
static void *
ticker(void *user)
{
	struct comp_recolor_host *h = user;
	while (!h->stop) {
		if (comp_recolor_chroma_wanted()) {
			h->source->keep_alive(h->source);
			comp_recolor_want(h->recolor, true, false);
		}
		os_nanosleep(HOST_TICK_NS);
	}
	return NULL;
}

struct comp_recolor_host *
comp_recolor_host_create(struct xrt_passthrough_source *source)
{
	if (source == NULL) {
		return NULL;
	}
	const char *on = getenv("RECOLOR_CAMERA");
	if (on == NULL || strcmp(on, "1") != 0) {
		return NULL;
	}
	struct comp_recolor_host *h = U_TYPED_CALLOC(struct comp_recolor_host);
	h->source = source;
	h->vk_ok = make_device(h);
	h->pool_ok = h->vk_ok && vk_cmd_pool_init(&h->vk, &h->pool, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT) == VK_SUCCESS;
	h->recolor = h->pool_ok ? comp_recolor_create(&h->vk) : NULL;
	if (h->recolor == NULL) {
		U_LOG_W("Recolor (SteamVR's own mode): %s, the pictures stay grey",
		        !h->vk_ok ? "no Vulkan device" : !h->pool_ok ? "no command pool" : "recolor couldn't be set up");
		comp_recolor_host_destroy(&h);
		return NULL;
	}
	h->ticker_ok = pthread_create(&h->ticker, NULL, ticker, h) == 0;
	source->set_sink(source, on_picture, h);
	VkPhysicalDeviceProperties props = {0};
	h->vk.vkGetPhysicalDeviceProperties(h->vk.physical_device, &props);
	U_LOG_I("Recolor (SteamVR's own mode): ready on '%s'; SteamVR's camera views get colour while it reads them",
	        props.deviceName);
	return h;
}

void
comp_recolor_host_destroy(struct comp_recolor_host **host_ptr)
{
	struct comp_recolor_host *h = *host_ptr;
	if (h == NULL) {
		return;
	}
	*host_ptr = NULL;
	if (h->source != NULL) {
		h->source->set_sink(h->source, NULL, NULL); // no picture comes after this
		__atomic_store_n(&h->source->raw_only, false, __ATOMIC_RELAXED);
	}
	h->stop = true;
	if (h->ticker_ok) {
		pthread_join(h->ticker, NULL);
	}
	struct vk_bundle *vk = &h->vk;
	if (h->vk_ok) {
		comp_recolor_image_destroy(h->recolor, &h->colour);
		comp_recolor_destroy(&h->recolor);
		if (h->grey_view != VK_NULL_HANDLE) {
			vk->vkDestroyImageView(vk->device, h->grey_view, NULL);
		}
		if (h->grey != VK_NULL_HANDLE) {
			vk->vkDestroyImage(vk->device, h->grey, NULL);
		}
		if (h->grey_memory != VK_NULL_HANDLE) {
			vk->vkFreeMemory(vk->device, h->grey_memory, NULL);
		}
		if (h->staging != VK_NULL_HANDLE) {
			vk->vkDestroyBuffer(vk->device, h->staging, NULL);
		}
		if (h->staging_memory != VK_NULL_HANDLE) {
			vk->vkFreeMemory(vk->device, h->staging_memory, NULL);
		}
		if (h->pool_ok) {
			vk_cmd_pool_destroy(vk, &h->pool);
		}
	}
	if (vk->device != VK_NULL_HANDLE) {
		vk->vkDestroyDevice(vk->device, NULL);
		vk->device = VK_NULL_HANDLE;
	}
	vk_deinit_mutex(vk);
	if (vk->instance != VK_NULL_HANDLE) {
		vk->vkDestroyInstance(vk->instance, NULL);
		vk->instance = VK_NULL_HANDLE;
	}
	free(h);
}
