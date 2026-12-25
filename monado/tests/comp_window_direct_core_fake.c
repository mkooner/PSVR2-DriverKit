// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode for AMD and Intel without a headset or such a graphics card: stand-ins for Windows' display calls
 *         and for the Vulkan driver, which only answer what the target asks and note what it did.
 */

#include "comp_window_direct_core_fake.h"

#include "main/comp_window_direct.h"

#include "os/os_time.h"
#include "util/u_misc.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_GPU(I) ((VkPhysicalDevice)(uintptr_t)(0x400 + (I)))
#define FAKE_TEXTURE(I) ((void *)(uintptr_t)(0x1000 + (I)))
#define FAKE_FENCE ((void *)(uintptr_t)0x2000)

//! The functions get no pointer of ours. One test at a time.
static struct core_fake *fake;
static struct comp_compositor *comp;
static struct comp_target *target;
static struct xrt_device xdev;
static struct xrt_hmd_parts hmd;
static uintptr_t next_handle;
static bool has_textures;
static int32_t acquired;
//! The graphics card may still copy from the textures.
static bool copying;

//! What Vulkan made of a texture.
static struct
{
	uintptr_t memory, image;
	//! Has the barrier that hands the image over.
	uintptr_t handover;
} made[MSWIN_SCANOUT_IMAGES];
//! The texture that was handed over last, or -1.
static int32_t handed_over;

static void
note(const char *format, ...)
{
	const size_t used = strlen(fake->events);
	va_list args;
	va_start(args, format);
	vsnprintf(fake->events + used, sizeof(fake->events) - used, format, args);
	va_end(args);
}


/*
 *
 * Windows.
 *
 */

static void
free_textures(void)
{
	// This kind of handle doesn't keep a texture.
	fake->wrong = fake->wrong || (has_textures && fake->vulkan_objects_alive != 0);
	has_textures = false;
}

static enum mswin_scanout_result
answer(struct mswin_scanout *s, enum mswin_scanout_result result)
{
	snprintf(s->detail, sizeof(s->detail), "%s", result == MSWIN_SCANOUT_OK ? "" : "from the stand-in");
	return result;
}

static enum mswin_scanout_result
scanout_check(struct mswin_scanout *s)
{
	note("check ");
	return answer(s, fake->check);
}

static enum mswin_scanout_result
scanout_take(struct mswin_scanout *s, const struct mswin_headset_display *headset)
{
	note("take ");
	fake->wrong = fake->wrong || fake->display_taken || headset->target_id != 45317 || copying;
	if (fake->gone > 0) {
		fake->gone--;
		return answer(s, MSWIN_SCANOUT_GONE);
	}
	if (fake->take == MSWIN_SCANOUT_OK) {
		fake->display_taken = true;
	}
	return answer(s, fake->take);
}

static enum mswin_scanout_result
scanout_get_modes(struct mswin_scanout *s,
                  enum mswin_scanout_format format,
                  const struct mswin_scanout_mode **out_modes,
                  uint32_t *out_count)
{
	note("modes ");
	fake->wrong = fake->wrong || !fake->display_taken;
	fake->chosen_format = format;
	const bool none = fake->no_10_bit_mode && format == MSWIN_SCANOUT_FORMAT_R10G10B10A2;
	*out_modes = fake->modes;
	*out_count = none ? 0 : fake->mode_count;
	return answer(s, MSWIN_SCANOUT_OK);
}

static enum mswin_scanout_result
scanout_create_images(struct mswin_scanout *s,
                      const struct mswin_headset_display *headset,
                      enum mswin_scanout_format format,
                      uint32_t width,
                      uint32_t height,
                      bool storage,
                      struct mswin_scanout_images *out_images)
{
	note("images ");
	free_textures();
	fake->wrong = fake->wrong || format != fake->chosen_format || headset->adapter_luid[0] != 7;
	fake->storage = storage;
	if (fake->no_10_bit_texture && format == MSWIN_SCANOUT_FORMAT_R10G10B10A2) {
		return answer(s, MSWIN_SCANOUT_FAILED);
	}
	for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
		out_images->textures[i] = FAKE_TEXTURE(i);
	}
	out_images->rendered_fence = FAKE_FENCE;
	has_textures = true;
	return answer(s, MSWIN_SCANOUT_OK);
}

static enum mswin_scanout_result
scanout_set_mode(struct mswin_scanout *s, uint32_t mode_index)
{
	note("mode ");
	fake->wrong = fake->wrong || !fake->display_taken || !has_textures || mode_index >= fake->mode_count;
	fake->chosen_mode = mode_index;
	if (fake->no_10_bit_apply && fake->chosen_format == MSWIN_SCANOUT_FORMAT_R10G10B10A2) {
		return answer(s, MSWIN_SCANOUT_NO_MODE);
	}
	if (fake->changes != 0) {
		fake->changes -= fake->changes > 0 ? 1 : 0;
		return answer(s, MSWIN_SCANOUT_CHANGED);
	}
	return answer(s, fake->set_mode);
}

//! Counts down, negative: always.
static bool
once_more(int *times)
{
	const bool yes = *times != 0;
	*times -= *times > 0 ? 1 : 0;
	return yes;
}

static enum mswin_scanout_result
scanout_present(struct mswin_scanout *s, uint32_t image, uint64_t rendered_value)
{
	note("show:%u:%" PRIu64 " ", image, rendered_value);
	fake->wrong = fake->wrong || !fake->display_taken || image >= MSWIN_SCANOUT_IMAGES || (int32_t)image != handed_over;
	// Also when Windows doesn't take the picture.
	copying = true;
	return answer(s, once_more(&fake->changes_at_present) ? MSWIN_SCANOUT_CHANGED : fake->present);
}

static enum mswin_scanout_result
scanout_wait_shown(struct mswin_scanout *s, int64_t timeout_ns, bool *out_waited)
{
	note("wait ");
	fake->wrong = fake->wrong || !fake->display_taken || timeout_ns <= 0;
	*out_waited = false;
	if (once_more(&fake->timeouts)) {
		return answer(s, MSWIN_SCANOUT_TIMEOUT);
	}
	// As the real one: with these three the copy is finished.
	if (once_more(&fake->changes_at_wait)) {
		copying = false;
		return answer(s, MSWIN_SCANOUT_CHANGED);
	}
	if (fake->wait == MSWIN_SCANOUT_OK || fake->wait == MSWIN_SCANOUT_POWERED_OFF) {
		copying = false;
	}
	*out_waited = fake->wait == MSWIN_SCANOUT_OK && fake->wait_ns > 0;
	if (*out_waited) {
		os_nanosleep(fake->wait_ns);
	}
	fake->shown_at_ns = os_monotonic_get_ns();
	return answer(s, fake->wait);
}

static enum mswin_scanout_result
scanout_check_alive(struct mswin_scanout *s)
{
	fake->wrong = fake->wrong || !fake->display_taken;
	return answer(s, fake->alive);
}

static bool
scanout_get_copy_time(struct mswin_scanout *s, int64_t *out_copy_ns)
{
	*out_copy_ns = fake->copy_ns;
	// One for each picture.
	static uint32_t calls;
	return fake->copy_ns > 0 && ++calls % 2 == 1;
}

static enum mswin_headset_output
scanout_switch_off(struct mswin_scanout *s)
{
	note("off ");
	// Windows' words why there is no picture are still needed.
	snprintf(s->detail, sizeof(s->detail), "from switching off");
	return fake->display_taken ? fake->output : MSWIN_HEADSET_OUTPUT_UNKNOWN;
}

//! The one for a display that is given back.
static enum mswin_headset_output
switch_off_headset(const struct mswin_headset_display *headset)
{
	note("off-afterwards ");
	fake->wrong = fake->wrong || fake->display_taken || headset->target_id != 45317 || headset->adapter_luid[0] != 7;
	return fake->output_afterwards;
}

static bool
scanout_release(struct mswin_scanout *s)
{
	note("release ");
	fake->display_taken = false;
	if (fake->release_fails) {
		snprintf(s->detail, sizeof(s->detail), "not given back, 0x80070005");
	}
	return !fake->release_fails;
}

static void
scanout_destroy(struct mswin_scanout *s)
{
	note("destroy ");
	free_textures();
	fake->display_taken = false;
	free(s);
}

static struct mswin_scanout *
scanout_create(void)
{
	struct mswin_scanout *s = U_TYPED_CALLOC(struct mswin_scanout);
	s->check = scanout_check;
	s->take = scanout_take;
	s->get_modes = scanout_get_modes;
	s->create_images = scanout_create_images;
	s->set_mode = scanout_set_mode;
	s->present = scanout_present;
	s->wait_shown = scanout_wait_shown;
	s->check_alive = scanout_check_alive;
	s->get_copy_time = scanout_get_copy_time;
	s->switch_off = scanout_switch_off;
	s->release = scanout_release;
	s->destroy = scanout_destroy;
	return s;
}

static void
fill_headset(struct mswin_headset_display *out_display)
{
	U_ZERO(out_display);
	out_display->adapter_luid[0] = 7;
	out_display->target_id = 45317;
	out_display->connected = true;
	out_display->usage = MSWIN_HEADSET_USAGE_HEADSET;
	out_display->mark = fake->mark;
}

static enum mswin_headset_result
find_headset(struct mswin_headset_display *out_display)
{
	if (fake->found == MSWIN_HEADSET_FOUND) {
		fill_headset(out_display);
	}
	return fake->found;
}


/*
 *
 * Vulkan.
 *
 */

#define NEW_HANDLE(TYPE) (fake->vulkan_objects_alive++, (TYPE)(uintptr_t)++next_handle)

static VKAPI_ATTR void VKAPI_CALL
get_properties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2 *props)
{
	const uintptr_t index = (uintptr_t)gpu - (uintptr_t)FAKE_GPU(0);
	const uintptr_t headsets = fake->other_gpu_used ? 1 : 0;

	VkPhysicalDeviceIDProperties *id = props->pNext;
	U_ZERO_ARRAY(id->deviceLUID);
	id->deviceLUID[0] = index == headsets ? 7 : (uint8_t)(100 + index);
	id->deviceLUIDValid = VK_TRUE;
}

static VKAPI_ATTR VkResult VKAPI_CALL
enumerate_gpus(VkInstance instance, uint32_t *count, VkPhysicalDevice *gpus)
{
	*count = 1 + fake->other_gpus;
	for (uint32_t i = 0; gpus != NULL && i < *count; i++) {
		gpus[i] = FAKE_GPU(i);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
enumerate_extensions(VkPhysicalDevice gpu, const char *layer, uint32_t *count, VkExtensionProperties *props)
{
	if (fake->no_extension_list) {
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}
	*count = 1;
	if (props != NULL) {
		U_ZERO(props);
		strcpy(props->extensionName,
		       fake->can_acquire ? VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME : VK_KHR_SWAPCHAIN_EXTENSION_NAME);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
get_format_properties(VkPhysicalDevice gpu, VkFormat format, VkFormatProperties *props)
{
	U_ZERO(props);
	props->optimalTilingFeatures = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
	                               VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
}

static VKAPI_ATTR VkResult VKAPI_CALL
get_image_format_properties2(VkPhysicalDevice gpu,
                             const VkPhysicalDeviceImageFormatInfo2 *info,
                             VkImageFormatProperties2 *props)
{
	const VkPhysicalDeviceExternalImageFormatInfo *external_info = info->pNext;
	VkExternalImageFormatProperties *external = props->pNext;
	const bool no = external_info->handleType != VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT ||
	                (fake->no_10_bit_vulkan && info->format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
	external->externalMemoryProperties.externalMemoryFeatures = no ? 0 : VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_image(VkDevice device, const VkImageCreateInfo *info, const VkAllocationCallbacks *allocator, VkImage *image)
{
	*image = NEW_HANDLE(VkImage);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
destroy_image(VkDevice device, VkImage image, const VkAllocationCallbacks *allocator)
{
	fake->vulkan_objects_alive--;
}

static VKAPI_ATTR void VKAPI_CALL
get_image_requirements(VkDevice device, VkImage image, VkMemoryRequirements *requirements)
{
	requirements->size = 4000 * 2040 * 4;
	requirements->alignment = 1;
	requirements->memoryTypeBits = 1;
}

static VKAPI_ATTR VkResult VKAPI_CALL
allocate_memory(VkDevice device,
                const VkMemoryAllocateInfo *info,
                const VkAllocationCallbacks *allocator,
                VkDeviceMemory *memory)
{
	int32_t texture = -1;
	for (const VkBaseInStructure *next = info->pNext; next != NULL; next = next->pNext) {
		if (next->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR) {
			const VkImportMemoryWin32HandleInfoKHR *import = (const VkImportMemoryWin32HandleInfoKHR *)next;
			for (int32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
				texture = import->handle == FAKE_TEXTURE(i) ? i : texture;
			}
		}
	}
	fake->wrong = fake->wrong || texture < 0 || !has_textures;
	*memory = NEW_HANDLE(VkDeviceMemory);
	if (texture >= 0) {
		U_ZERO(&made[texture]);
		made[texture].memory = (uintptr_t)*memory;
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
free_memory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
	fake->vulkan_objects_alive--;
}

static VKAPI_ATTR VkResult VKAPI_CALL
bind_image_memory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
	for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
		if (made[i].memory == (uintptr_t)memory) {
			made[i].image = (uintptr_t)image;
		}
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_image_view(VkDevice device,
                  const VkImageViewCreateInfo *info,
                  const VkAllocationCallbacks *allocator,
                  VkImageView *view)
{
	*view = NEW_HANDLE(VkImageView);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
destroy_image_view(VkDevice device, VkImageView view, const VkAllocationCallbacks *allocator)
{
	fake->vulkan_objects_alive--;
}

static VKAPI_ATTR void VKAPI_CALL
get_semaphore_properties(VkPhysicalDevice gpu,
                         const VkPhysicalDeviceExternalSemaphoreInfo *info,
                         VkExternalSemaphoreProperties *props)
{
	const VkSemaphoreTypeCreateInfo *type = info->pNext;
	fake->wrong = fake->wrong || type == NULL || type->semaphoreType != VK_SEMAPHORE_TYPE_TIMELINE;
	// Only this direction: from Direct3D to Vulkan.
	props->externalSemaphoreFeatures =
	    !fake->no_fence && info->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT
	        ? VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT
	        : 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_semaphore(VkDevice device,
                 const VkSemaphoreCreateInfo *info,
                 const VkAllocationCallbacks *allocator,
                 VkSemaphore *semaphore)
{
	*semaphore = NEW_HANDLE(VkSemaphore);
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
import_semaphore(VkDevice device, const VkImportSemaphoreWin32HandleInfoKHR *info)
{
	fake->wrong = fake->wrong || info->handle != FAKE_FENCE ||
	              info->handleType != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
destroy_semaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks *allocator)
{
	fake->vulkan_objects_alive--;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_command_pool(VkDevice device,
                    const VkCommandPoolCreateInfo *info,
                    const VkAllocationCallbacks *allocator,
                    VkCommandPool *pool)
{
	*pool = NEW_HANDLE(VkCommandPool);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
destroy_command_pool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks *allocator)
{
	fake->vulkan_objects_alive--;
}

static VKAPI_ATTR VkResult VKAPI_CALL
allocate_command_buffers(VkDevice device, const VkCommandBufferAllocateInfo *info, VkCommandBuffer *buffers)
{
	// Go with their pool.
	for (uint32_t i = 0; i < info->commandBufferCount; i++) {
		buffers[i] = (VkCommandBuffer)(uintptr_t)++next_handle;
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
begin_command_buffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info)
{
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
end_command_buffer(VkCommandBuffer cmd)
{
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
pipeline_barrier(VkCommandBuffer cmd,
                 VkPipelineStageFlags src_stage,
                 VkPipelineStageFlags dst_stage,
                 VkDependencyFlags dependencies,
                 uint32_t memory_count,
                 const VkMemoryBarrier *memory,
                 uint32_t buffer_count,
                 const VkBufferMemoryBarrier *buffer,
                 uint32_t image_count,
                 const VkImageMemoryBarrier *image)
{
	// Out of Vulkan, in the layout that the renderer leaves it in.
	fake->wrong = fake->wrong || image_count != 1 || image->dstQueueFamilyIndex != VK_QUEUE_FAMILY_EXTERNAL ||
	              image->srcQueueFamilyIndex != comp->base.vk.main_queue->family_index ||
	              image->oldLayout != VK_IMAGE_LAYOUT_GENERAL;
	for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
		if (image_count == 1 && made[i].image == (uintptr_t)image->image) {
			made[i].handover = (uintptr_t)cmd;
		}
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL
queue_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *infos, VkFence fence)
{
	const VkTimelineSemaphoreSubmitInfo *timeline = infos->pNext;
	note("submit:%" PRIu64 " ", timeline != NULL ? timeline->pSignalSemaphoreValues[0] : 0);
	fake->wrong = fake->wrong || count != 1 || infos->commandBufferCount != 1 ||
	              infos->signalSemaphoreCount != (timeline != NULL ? 1u : 0u);
	handed_over = -1;
	for (int32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
		if (made[i].handover != 0 && made[i].handover == (uintptr_t)infos->pCommandBuffers[0]) {
			handed_over = i;
		}
	}
	return fake->submit_fails ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
queue_wait_idle(VkQueue queue)
{
	note("idle ");
	return VK_SUCCESS;
}


/*
 *
 * Compositor.
 *
 */

static void
begin(struct core_fake *f)
{
	fake = f;
	fake->events[0] = '\0';
	next_handle = 0x5000;
	has_textures = false;
	acquired = -1;
	copying = false;
	U_ZERO_ARRAY(made);
	handed_over = -1;

	U_ZERO(&xdev);
	U_ZERO(&hmd);
	xdev.name = fake->other_headset ? XRT_DEVICE_GENERIC_HMD : XRT_DEVICE_PSVR2;
	xdev.hmd = &hmd;
	if (fake->refresh_hz > 0) {
		hmd.screens[0].nominal_frame_interval_ns = (uint64_t)(1e9 / fake->refresh_hz);
	}

	comp = U_TYPED_CALLOC(struct comp_compositor);
	comp->xdev = &xdev;
	comp->frame_interval_ns = 1;

	struct comp_settings *settings = &comp->settings;
	settings->log_level = fake->debug ? U_LOGGING_DEBUG : U_LOGGING_INFO;
	settings->desired_mode = fake->desired_mode - 1;
	settings->selected_gpu_index = fake->choose_gpu ? -1 : 0;
	settings->use_compute = !fake->graphics;
	if (fake->graphics) {
		settings->formats[settings->format_count++] = VK_FORMAT_B8G8R8A8_SRGB;
		settings->formats[settings->format_count++] = VK_FORMAT_R8G8B8A8_SRGB;
	} else {
		settings->formats[settings->format_count++] = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
		settings->formats[settings->format_count++] = VK_FORMAT_B8G8R8A8_UNORM;
		settings->formats[settings->format_count++] = VK_FORMAT_R8G8B8A8_UNORM;
		// Not one for a display.
		settings->formats[settings->format_count++] = VK_FORMAT_R16G16B16A16_SFLOAT;
	}

	struct vk_bundle *vk = &comp->base.vk;
	vk->log_level = U_LOGGING_WARN;
	vk->physical_device = FAKE_GPU(0);
	vk->main_queue = &vk->queues[0];
	vk->main_queue->family_index = 2;
	os_mutex_init(&vk->main_queue->mutex);
	vk->features.timeline_semaphore = true;
	// Must not be taken instead: it doesn't fit a Direct3D fence.
	vk->external.timeline_semaphore_win32_handle = true;
	vk->device_memory_props.memoryTypeCount = 1;
	vk->device_memory_props.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
	vk->vkEnumeratePhysicalDevices = enumerate_gpus;
	vk->vkEnumerateDeviceExtensionProperties = enumerate_extensions;
	vk->vkGetPhysicalDeviceProperties2 = get_properties2;
	vk->vkGetPhysicalDeviceFormatProperties = get_format_properties;
	vk->vkGetPhysicalDeviceImageFormatProperties2 = get_image_format_properties2;
	vk->vkCreateImage = create_image;
	vk->vkDestroyImage = destroy_image;
	vk->vkGetImageMemoryRequirements = get_image_requirements;
	vk->vkAllocateMemory = allocate_memory;
	vk->vkFreeMemory = free_memory;
	vk->vkBindImageMemory = bind_image_memory;
	vk->vkCreateImageView = create_image_view;
	vk->vkDestroyImageView = destroy_image_view;
	vk->vkGetPhysicalDeviceExternalSemaphorePropertiesKHR = get_semaphore_properties;
	vk->vkCreateSemaphore = create_semaphore;
	vk->vkImportSemaphoreWin32HandleKHR = import_semaphore;
	vk->vkDestroySemaphore = destroy_semaphore;
	vk->vkCreateCommandPool = create_command_pool;
	vk->vkDestroyCommandPool = destroy_command_pool;
	vk->vkAllocateCommandBuffers = allocate_command_buffers;
	vk->vkBeginCommandBuffer = begin_command_buffer;
	vk->vkEndCommandBuffer = end_command_buffer;
	vk->vkCmdPipelineBarrier = pipeline_barrier;
	vk->vkQueueSubmit = queue_submit;
	vk->vkQueueWaitIdle = queue_wait_idle;
}

static void
end(void)
{
	os_mutex_destroy(&comp->base.vk.main_queue->mutex);
	free(comp);
	comp = NULL;
	fake = NULL;
}

static int
look(const struct mswin_headset_display *headset, bool *out_can_acquire)
{
	return comp_window_direct_mswin_core_find_gpu(&comp->base.vk, headset, out_can_acquire);
}

bool
core_fake_open(struct core_fake *f)
{
	begin(f);
	mswin_headset_replace_find(find_headset);
	mswin_headset_replace_switch_off(switch_off_headset);
	mswin_scanout_replace_create(scanout_create);
	comp_window_direct_mswin_core_replace_look(look);

	target = comp_window_direct_mswin_core_create(comp);
	const bool found = comp_target_init_pre_vulkan(target);
	fake->gpu = comp->settings.selected_gpu_index;
	if (found && fake->choose_gpu && fake->gpu >= 0) {
		// As comp_vulkan.c does it.
		comp->base.vk.physical_device = FAKE_GPU(fake->gpu);
	}
	if (!found || !comp_target_init_post_vulkan(target, 4000, 2040)) {
		return false;
	}

	const struct comp_target_create_images_info info = {0};
	comp_target_create_images(target, &info, comp->base.vk.main_queue);
	fake->wrong = fake->wrong || !comp_target_has_images(target) || target->image_count != MSWIN_SCANOUT_IMAGES ||
	              target->final_layout != VK_IMAGE_LAYOUT_GENERAL;
	fake->width = target->width;
	fake->height = target->height;
	fake->format = (int)target->format;
	fake->frame_rate_hz = 1e9 / (double)comp->frame_interval_ns;
	return true;
}

static void
acquire(void)
{
	uint32_t index = 0;
	(void)comp_target_acquire(target, &index);
	// As the renderer, which goes on after an error.
	acquired = (int32_t)index;
	fake->wrong = fake->wrong || (copying && comp_target_check_ready(target));
}

bool
core_fake_draw(struct core_fake *f)
{
	if (!comp_target_check_ready(target)) {
		return false;
	}
	comp_target_flush(target);
	comp_target_update_timings(target);
	if (acquired < 0) {
		// The renderer would get no image then, and draw all the same.
		fake->wrong = fake->wrong || !comp_target_check_ready(target);
		acquire();
	}
	comp_target_update_timings(target);
	if (fake->draw_fails) {
		// Keeps its image and tries again with the next picture.
		return true;
	}
	(void)comp_target_present(target, comp->base.vk.main_queue, (uint32_t)acquired, 0, 0, 0);
	acquired = -1;
	if (comp_target_check_ready(target)) {
		acquire();
	}
	return true;
}

int64_t
core_fake_predict(void)
{
	int64_t frame_id = 0, wake_up_ns = 0, present_ns = 0, slop_ns = 0, display_ns = 0;
	comp_target_calc_frame_pacing(target, &frame_id, &wake_up_ns, &present_ns, &slop_ns, &display_ns);
	return present_ns;
}

void
core_fake_close(struct core_fake *f)
{
	target->destroy(target);
	target = NULL;
	comp_window_direct_mswin_core_replace_look(NULL);
	mswin_scanout_replace_create(NULL);
	mswin_headset_replace_switch_off(NULL);
	mswin_headset_replace_find(NULL);
	end();
}

int
core_fake_find_gpu(struct core_fake *f, bool *out_can_acquire)
{
	begin(f);
	struct mswin_headset_display headset;
	fill_headset(&headset);
	const int index = comp_window_direct_mswin_core_find_gpu(&comp->base.vk, &headset, out_can_acquire);
	end();
	return index;
}

void
core_fake_choose_gpu(struct core_fake *f)
{
	begin(f);
	comp_window_direct_mswin_core_replace_look(look);
	struct mswin_headset_display headset;
	fill_headset(&headset);
	comp_window_direct_mswin_choose_gpu(comp, &headset);
	fake->gpu = comp->settings.selected_gpu_index;
	comp_window_direct_mswin_core_replace_look(NULL);
	end();
}

bool
core_fake_detect(struct core_fake *f)
{
	begin(f);
	mswin_headset_replace_find(find_headset);
	comp_window_direct_mswin_core_replace_look(look);
	const struct comp_target_factory *factory = &comp_target_factory_direct_mswin_core;
	const bool chosen = factory->detect(factory, comp);
	comp_window_direct_mswin_core_replace_look(NULL);
	mswin_headset_replace_find(NULL);
	end();
	return chosen;
}
