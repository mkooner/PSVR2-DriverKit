// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode without a headset or a graphics card: a Vulkan driver that only answers what the target asks.
 */

#include "comp_window_direct_fake.h"

#include "main/comp_window_direct.h"

#include "os/os_time.h"
#include "util/u_misc.h"
#include "util/u_pacing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FAKE_DISPLAY ((VkDisplayKHR)(uintptr_t)0x100)
#define FAKE_SURFACE ((VkSurfaceKHR)(uintptr_t)0x300)
#define FAKE_GPU(I) ((VkPhysicalDevice)(uintptr_t)(0x400 + (I)))
#define FAKE_MODE(I) ((VkDisplayModeKHR)(uintptr_t)(0x200 + (I)))
#define FAKE_SWAPCHAIN ((VkSwapchainKHR)(uintptr_t)0x500)
#define FAKE_IMAGE(I) ((VkImage)(uintptr_t)(0x600 + (I)))
#define FAKE_VIEW(I) ((VkImageView)(uintptr_t)(0x700 + (I)))
#define FAKE_SEMAPHORE(I) ((VkSemaphore)(uintptr_t)(0x800 + (I)))

//! The functions get no pointer of ours. One test at a time.
static struct fake_driver *drv;

static VKAPI_ATTR void VKAPI_CALL
get_properties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2 *props)
{
	VkPhysicalDeviceIDProperties *id = props->pNext;
	memcpy(id->deviceLUID, drv->luid, sizeof(drv->luid));
	id->deviceLUID[0] += (uint8_t)((uintptr_t)gpu - (uintptr_t)FAKE_GPU(0));
	id->deviceLUIDValid = VK_TRUE;
}

static VKAPI_ATTR VkResult VKAPI_CALL
enumerate_gpus(VkInstance instance, uint32_t *count, VkPhysicalDevice *gpus)
{
	*count = 1 + drv->other_gpus;
	for (uint32_t i = 0; gpus != NULL && i < *count; i++) {
		gpus[i] = FAKE_GPU(i);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
enumerate_extensions(VkPhysicalDevice gpu, const char *layer, uint32_t *count, VkExtensionProperties *props)
{
	*count = 1;
	if (props != NULL) {
		U_ZERO(props);
		strcpy(props->extensionName,
		       drv->has_extension ? VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME : VK_KHR_SWAPCHAIN_EXTENSION_NAME);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
get_winrt_display(VkPhysicalDevice gpu, uint32_t target_id, VkDisplayKHR *display)
{
	drv->asked_target_id = target_id;
	*display = target_id == drv->target_id ? FAKE_DISPLAY : VK_NULL_HANDLE;
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
acquire_winrt_display(VkPhysicalDevice gpu, VkDisplayKHR display)
{
	drv->acquire_calls++;
	if (display != FAKE_DISPLAY) {
		return VK_ERROR_UNKNOWN;
	}
	if (drv->busy < 0 || drv->acquire_calls <= drv->busy) {
		return drv->busy_unknown ? VK_ERROR_UNKNOWN : VK_ERROR_INITIALIZATION_FAILED;
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
release_display(VkPhysicalDevice gpu, VkDisplayKHR display)
{
	drv->release_calls++;
	drv->released_wrongly = drv->released_wrongly || display != FAKE_DISPLAY || drv->surfaces_alive != 0 ||
	                        drv->swapchains_alive != 0;
	return VK_SUCCESS;
}

static enum mswin_headset_output
switch_off(const struct mswin_headset_display *headset)
{
	drv->switch_off_calls++;
	drv->switched_off_wrongly =
	    drv->switched_off_wrongly || headset->target_id != drv->target_id || drv->release_calls != drv->switch_off_calls;
	return drv->output;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
get_instance_proc_addr(VkInstance instance, const char *name)
{
	if (strcmp(name, "vkGetWinrtDisplayNV") == 0) {
		return (PFN_vkVoidFunction)get_winrt_display;
	}
	if (strcmp(name, "vkAcquireWinrtDisplayNV") == 0) {
		return (PFN_vkVoidFunction)acquire_winrt_display;
	}
	return NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL
get_planes(VkPhysicalDevice gpu, uint32_t *count, VkDisplayPlanePropertiesKHR *props)
{
	*count = drv->no_planes ? 0 : 1;
	if (props != NULL && !drv->no_planes) {
		U_ZERO(props);
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
get_modes(VkPhysicalDevice gpu, VkDisplayKHR display, uint32_t *count, VkDisplayModePropertiesKHR *props)
{
	*count = drv->mode_count;
	for (uint32_t i = 0; props != NULL && i < drv->mode_count; i++) {
		props[i].displayMode = FAKE_MODE(i);
		props[i].parameters.visibleRegion.width = drv->modes[i].width;
		props[i].parameters.visibleRegion.height = drv->modes[i].height;
		props[i].parameters.refreshRate = drv->modes[i].refresh_mhz;
	}
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
get_plane_capabilities(VkPhysicalDevice gpu, VkDisplayModeKHR mode, uint32_t plane, VkDisplayPlaneCapabilitiesKHR *caps)
{
	U_ZERO(caps);
	return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_surface(VkInstance instance,
               const VkDisplaySurfaceCreateInfoKHR *info,
               const VkAllocationCallbacks *allocator,
               VkSurfaceKHR *surface)
{
	if (drv->surface_fails) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	for (uint32_t i = 0; i < drv->mode_count; i++) {
		if (info->displayMode == FAKE_MODE(i)) {
			drv->chosen_mode = (int)i;
		}
	}
	drv->surface_width = info->imageExtent.width;
	drv->surface_height = info->imageExtent.height;
	*surface = FAKE_SURFACE;
	drv->surfaces_alive++;
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
destroy_surface(VkInstance instance, VkSurfaceKHR surface, const VkAllocationCallbacks *allocator)
{
	drv->surfaces_alive--;
}

//! One call for a picture, in which the graphics card can be lost.
static VkResult
picture_call(const char *name, enum fake_lost here)
{
	const size_t used = strlen(drv->events);
	snprintf(drv->events + used, sizeof(drv->events) - used, "%s ", name);
	drv->is_lost = drv->is_lost || (here != FAKE_LOST_NEVER && drv->lost_at == here);
	return drv->is_lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
acquire_image(VkDevice device,
              VkSwapchainKHR swapchain,
              uint64_t timeout,
              VkSemaphore semaphore,
              VkFence fence,
              uint32_t *index)
{
	const VkResult ret = picture_call("acquire", FAKE_LOST_AT_ACQUIRE);
	if (ret == VK_SUCCESS) {
		*index = 1;
	}
	return ret;
}

static VKAPI_ATTR VkResult VKAPI_CALL
queue_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *infos, VkFence fence)
{
	const VkResult ret = picture_call("submit", FAKE_LOST_AT_SUBMIT);
	return ret == VK_SUCCESS && drv->submit_fails ? VK_ERROR_OUT_OF_DEVICE_MEMORY : ret;
}

static VKAPI_ATTR VkResult VKAPI_CALL
queue_present(VkQueue queue, const VkPresentInfoKHR *info)
{
	return picture_call("present", FAKE_LOST_AT_PRESENT);
}

static VKAPI_ATTR VkResult VKAPI_CALL
queue_wait_idle(VkQueue queue)
{
	return picture_call("idle", FAKE_LOST_NEVER);
}

static VKAPI_ATTR void VKAPI_CALL
destroy_swapchain(VkDevice device, VkSwapchainKHR swapchain, const VkAllocationCallbacks *allocator)
{
	drv->swapchains_alive--;
}

static VKAPI_ATTR void VKAPI_CALL
destroy_view(VkDevice device, VkImageView view, const VkAllocationCallbacks *allocator)
{}

static VKAPI_ATTR void VKAPI_CALL
destroy_semaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks *allocator)
{}

//! A compositor with a target, with only what the two calls use.
struct fake
{
	struct comp_compositor *c;
	struct comp_target_swapchain cts;
	struct xrt_device xdev;
	struct xrt_hmd_parts hmd;
};

static struct fake *
fake_begin(struct fake_driver *driver)
{
	drv = driver;
	driver->asked_target_id = 0;
	driver->acquire_calls = 0;
	driver->chosen_mode = -1;
	driver->surface_width = 0;
	driver->surface_height = 0;
	driver->frame_rate_hz = 0;
	driver->surfaces_alive = 0;
	driver->release_calls = 0;
	driver->released_wrongly = false;
	driver->switch_off_calls = 0;
	driver->switched_off_wrongly = false;
	// Stays for the whole program: no test may reach the real one.
	mswin_headset_replace_switch_off(switch_off);
	driver->events[0] = '\0';
	driver->is_lost = false;
	driver->swapchains_alive = 0;
	driver->drew_into_nothing = false;

	struct fake *f = U_TYPED_CALLOC(struct fake);
	f->c = U_TYPED_CALLOC(struct comp_compositor);
	f->xdev.name = XRT_DEVICE_PSVR2;
	f->xdev.hmd = &f->hmd;
	if (driver->refresh_hz > 0) {
		f->hmd.screens[0].nominal_frame_interval_ns = (uint64_t)(1e9 / driver->refresh_hz);
	}
	f->c->xdev = &f->xdev;
	f->c->settings.log_level = U_LOGGING_INFO;
	f->c->settings.desired_mode = -1;
	f->c->frame_interval_ns = 1;
	f->cts.base.c = f->c;

	struct vk_bundle *vk = &f->c->base.vk;
	vk->log_level = U_LOGGING_WARN;
	vk->physical_device = FAKE_GPU(0);
	vk->vkEnumeratePhysicalDevices = enumerate_gpus;
	vk->vkReleaseDisplayEXT = release_display;
	vk->vkDestroySurfaceKHR = destroy_surface;
	vk->vkGetInstanceProcAddr = get_instance_proc_addr;
	vk->vkGetPhysicalDeviceProperties2 = get_properties2;
	vk->vkEnumerateDeviceExtensionProperties = enumerate_extensions;
	vk->vkGetPhysicalDeviceDisplayPlanePropertiesKHR = get_planes;
	vk->vkGetDisplayModePropertiesKHR = get_modes;
	vk->vkGetDisplayPlaneCapabilitiesKHR = get_plane_capabilities;
	vk->vkCreateDisplayPlaneSurfaceKHR = create_surface;

	return f;
}

static void
fake_end(struct fake *f)
{
	free(f->c);
	free(f);
	drv = NULL;
}

bool
fake_take(struct fake_driver *driver, const struct mswin_headset_display *headset)
{
	struct fake *f = fake_begin(driver);
	const bool taken = comp_window_direct_mswin_take(&f->cts, headset);
	const bool has_display = f->cts.display == FAKE_DISPLAY;
	fake_end(f);
	return taken && has_display;
}

bool
fake_create_surface(struct fake_driver *driver)
{
	struct fake *f = fake_begin(driver);
	const VkResult ret = comp_window_direct_create_surface(&f->cts, FAKE_DISPLAY, 4000, 2040);
	driver->frame_rate_hz = 1e9 / (double)f->c->frame_interval_ns;
	fake_end(f);
	return ret == VK_SUCCESS;
}

bool
fake_run_target(struct fake_driver *driver)
{
	struct fake *f = fake_begin(driver);
	struct comp_target *ct = comp_window_direct_mswin_create(f->c);
	const bool ok = comp_target_init_post_vulkan(ct, 4000, 2040);
	ct->destroy(ct);
	fake_end(f);
	return ok;
}

//! From fake_open_target to fake_close_target.
static struct fake *opened;
static struct comp_target *target;
static int32_t acquired;

bool
fake_open_target(struct fake_driver *driver)
{
	opened = fake_begin(driver);
	acquired = -1;

	struct vk_bundle *vk = &opened->c->base.vk;
	vk->main_queue = &vk->queues[0];
	os_mutex_init(&vk->main_queue->mutex);
	vk->vkAcquireNextImageKHR = acquire_image;
	vk->vkQueueSubmit = queue_submit;
	vk->vkQueuePresentKHR = queue_present;
	vk->vkQueueWaitIdle = queue_wait_idle;
	vk->vkDestroySwapchainKHR = destroy_swapchain;
	vk->vkDestroyImageView = destroy_view;
	vk->vkDestroySemaphore = destroy_semaphore;

	target = comp_window_direct_mswin_create(opened->c);
	if (!comp_target_init_post_vulkan(target, 4000, 2040)) {
		return false;
	}

	// What comp_target_swapchain_create_images leaves, without its many questions about the surface.
	struct comp_target_swapchain *cts = (struct comp_target_swapchain *)target;
	cts->swapchain.handle = FAKE_SWAPCHAIN;
	driver->swapchains_alive++;
	target->image_count = 3;
	target->images = U_TYPED_ARRAY_CALLOC(struct comp_target_image, target->image_count);
	for (uint32_t i = 0; i < target->image_count; i++) {
		target->images[i].handle = FAKE_IMAGE(i);
		target->images[i].view = FAKE_VIEW(i);
	}
	target->semaphores.present_complete = FAKE_SEMAPHORE(0);
	target->semaphores.render_complete = FAKE_SEMAPHORE(1);
	return u_pc_fake_create(opened->c->frame_interval_ns, os_monotonic_get_ns(), &cts->upc) == XRT_SUCCESS;
}

static void
acquire(void)
{
	// renderer_acquire_swapchain_image: without a ready target there is no image, after an error it goes on with one.
	if (comp_target_check_ready(target)) {
		uint32_t index = 0;
		(void)comp_target_acquire(target, &index);
		acquired = (int32_t)index;
	}
}

bool
fake_draw(void)
{
	struct vk_bundle *vk = &opened->c->base.vk;

	int64_t frame_id = 0, wake_up_ns = 0, present_ns = 0, slop_ns = 0, display_ns = 0;
	comp_target_update_timings(target);
	comp_target_calc_frame_pacing(target, &frame_id, &wake_up_ns, &present_ns, &slop_ns, &display_ns);
	comp_target_mark_wake_up(target, frame_id, os_monotonic_get_ns());

	comp_target_mark_begin(target, frame_id, os_monotonic_get_ns());
	if (!comp_target_check_ready(target)) {
		comp_target_mark_submit_begin(target, frame_id, os_monotonic_get_ns());
		comp_target_mark_submit_end(target, frame_id, os_monotonic_get_ns());
		return false;
	}

	comp_target_flush(target);
	comp_target_update_timings(target);
	if (acquired < 0) {
		acquire();
	}
	comp_target_update_timings(target);

	if (acquired < 0 || target->images == NULL || target->images[acquired].view == VK_NULL_HANDLE) {
		drv->drew_into_nothing = true;
		return true;
	}
	comp_target_mark_submit_begin(target, frame_id, os_monotonic_get_ns());
	const VkSubmitInfo info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO};
	const VkResult submitted = vk->vkQueueSubmit(vk->main_queue->queue, 1, &info, VK_NULL_HANDLE);
	comp_target_mark_submit_end(target, frame_id, os_monotonic_get_ns());
	if (submitted != VK_SUCCESS) {
		// Keeps its image and tries again with the next picture.
		return true;
	}

	const VkResult presented = comp_target_present(target, vk->main_queue, (uint32_t)acquired, (uint64_t)frame_id,
	                                               present_ns, slop_ns);
	acquired = -1;
	(void)vk->vkQueueWaitIdle(vk->main_queue->queue);
	if (presented == VK_SUCCESS) {
		acquire();
	}
	comp_target_update_timings(target);
	return true;
}

void
fake_close_target(void)
{
	target->destroy(target);
	target = NULL;
	os_mutex_destroy(&opened->c->base.vk.main_queue->mutex);
	fake_end(opened);
	opened = NULL;
}
