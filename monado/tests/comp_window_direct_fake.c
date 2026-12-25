// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode without a headset or a graphics card: a Vulkan driver that only answers what the target asks.
 */

#include "comp_window_direct_fake.h"

#include "main/comp_window_direct.h"

#include "util/u_misc.h"

#include <string.h>

#define FAKE_DISPLAY ((VkDisplayKHR)(uintptr_t)0x100)
#define FAKE_SURFACE ((VkSurfaceKHR)(uintptr_t)0x300)
#define FAKE_GPU(I) ((VkPhysicalDevice)(uintptr_t)(0x400 + (I)))
#define FAKE_MODE(I) ((VkDisplayModeKHR)(uintptr_t)(0x200 + (I)))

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
	drv->released_wrongly = drv->released_wrongly || display != FAKE_DISPLAY || drv->surfaces_alive != 0;
	return VK_SUCCESS;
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
