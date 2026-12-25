// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode on Windows: the PS VR2's own display, taken from Windows for Vulkan.
 *
 * What comp_window_direct_randr.c is on X11. Windows lists the display (comp_mswin_headset.cpp) and
 * VK_NV_acquire_winrt_display takes it; mode, surface, swapchain and timing are the code that Linux uses.
 *
 * @ingroup comp_main
 */

#include "os/os_time.h"

#include "util/u_misc.h"

#include "main/comp_mswin_headset.h"
#include "main/comp_window_direct.h"

#include <string.h>


/*
 *
 * Private structs.
 *
 */

/*!
 * Direct mode "window" into the PS VR2, on Windows.
 *
 * @implements comp_target_swapchain
 */
struct comp_window_direct_mswin
{
	//! Its display is set from when it's taken until it's given back.
	struct comp_target_swapchain base;

	struct mswin_headset_display headset;
};


/*
 *
 * Functions.
 *
 */

static inline struct vk_bundle *
get_vk(struct comp_target *ct)
{
	return &ct->c->base.vk;
}

static void
_flush(struct comp_target *ct)
{
	(void)ct;
}

static void
_update_window_title(struct comp_target *ct, const char *title)
{
	(void)ct;
	(void)title;
}

static bool
has_extension(const VkExtensionProperties *props, uint32_t count, const char *name)
{
	for (uint32_t i = 0; i < count; i++) {
		if (strcmp(props[i].extensionName, name) == 0) {
			return true;
		}
	}
	return false;
}

//! Before there is an instance: without these one can't be made, and that error wouldn't say what it's about.
static bool
has_instance_extensions(void)
{
	struct vk_bundle loader = {.log_level = U_LOGGING_WARN};
	VkExtensionProperties *props = NULL;
	uint32_t count = 0;

	if (vk_get_loader_functions(&loader, vkGetInstanceProcAddr) != VK_SUCCESS ||
	    vk_enumerate_instance_extensions_properties(&loader, NULL, &count, &props) != VK_SUCCESS) {
		return false;
	}
	const bool has = has_extension(props, count, VK_KHR_DISPLAY_EXTENSION_NAME) &&
	                 has_extension(props, count, VK_EXT_DIRECT_MODE_DISPLAY_EXTENSION_NAME);
	free(props);
	return has;
}

//! The device extension is optional for the compositor, which turns it on where there is one.
static bool
has_acquire_extension(struct vk_bundle *vk)
{
	VkExtensionProperties *props = NULL;
	uint32_t count = 0;

	if (vk_enumerate_physical_device_extension_properties(vk, vk->physical_device, NULL, &count, &props) !=
	    VK_SUCCESS) {
		return false;
	}
	const bool has = has_extension(props, count, VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME);
	free(props);
	return has;
}

static bool
is_on_gpu(struct vk_bundle *vk, VkPhysicalDevice gpu, const struct mswin_headset_display *headset)
{
	VkPhysicalDeviceIDProperties id = {
	    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES,
	};
	VkPhysicalDeviceProperties2 props = {
	    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
	    .pNext = &id,
	};
	vk->vkGetPhysicalDeviceProperties2(gpu, &props);

	return id.deviceLUIDValid == VK_TRUE &&
	       memcmp(id.deviceLUID, headset->adapter_luid, sizeof(headset->adapter_luid)) == 0;
}

static void
log_other_gpu(struct comp_compositor *c, struct vk_bundle *vk, const struct mswin_headset_display *headset)
{
	VkPhysicalDevice *gpus = NULL;
	uint32_t count = 0;
	int index = -1;

	if (vk_enumerate_physical_devices(vk, &count, &gpus) == VK_SUCCESS) {
		for (uint32_t i = 0; i < count && index < 0; i++) {
			index = is_on_gpu(vk, gpus[i], headset) ? (int)i : -1;
		}
		free(gpus);
	}

	if (index >= 0) {
		COMP_ERROR(c, "The PS VR2 is plugged into another graphics card than the one this service uses. "
		              "XRT_COMPOSITOR_FORCE_GPU_INDEX=%d chooses the right one.",
		           index);
	} else {
		COMP_ERROR(c, "The PS VR2 is plugged into another graphics card than the one this service uses, and "
		              "Vulkan doesn't list that card. Plug the headset into the other one.");
	}
}

bool
comp_window_direct_mswin_take(struct comp_target_swapchain *cts, const struct mswin_headset_display *headset)
{
	struct comp_compositor *c = cts->base.c;
	struct vk_bundle *vk = get_vk(&cts->base);

	if (!is_on_gpu(vk, vk->physical_device, headset)) {
		log_other_gpu(c, vk, headset);
		return false;
	}

	// Of the physical device, so from the instance.
	PFN_vkGetWinrtDisplayNV get_display =
	    (PFN_vkGetWinrtDisplayNV)vk->vkGetInstanceProcAddr(vk->instance, "vkGetWinrtDisplayNV");
	PFN_vkAcquireWinrtDisplayNV acquire_display =
	    (PFN_vkAcquireWinrtDisplayNV)vk->vkGetInstanceProcAddr(vk->instance, "vkAcquireWinrtDisplayNV");

	if (!has_acquire_extension(vk) || get_display == NULL || acquire_display == NULL) {
		COMP_ERROR(c, "Windows has the PS VR2's display, but this graphics card's Vulkan driver can't take it "
		              "(no " VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME ").");
		return false;
	}

	VkDisplayKHR display = VK_NULL_HANDLE;
	VkResult ret = get_display(vk->physical_device, headset->target_id, &display);
	if (ret != VK_SUCCESS || display == VK_NULL_HANDLE) {
		COMP_ERROR(c, "Windows has the PS VR2's display, but the graphics driver doesn't give it to Vulkan: %s",
		           ret != VK_SUCCESS ? vk_str_result(ret) : "vkGetWinrtDisplayNV gave none");
		return false;
	}

	/*
	 * As on X11, a failure is looked into a few times. Not X11's 3 s for a headset that the desktop uses as a monitor:
	 * those are for the desktop to let go after comp_x11_headset.c has turned it off there. Windows gives a program only
	 * displays that are marked as a headset or as not for the desktop, so waiting for a monitor can't help.
	 */
	const int64_t start_ns = os_monotonic_get_ns();
	while (true) {
		ret = acquire_display(vk->physical_device, display);
		const bool in_use = ret == VK_ERROR_INITIALIZATION_FAILED || ret == VK_ERROR_UNKNOWN;
		if (!in_use || os_monotonic_get_ns() - start_ns > 300 * U_TIME_1MS_IN_NS) {
			break;
		}
		os_nanosleep(50 * U_TIME_1MS_IN_NS);
	}
	if (ret != VK_SUCCESS) {
		COMP_ERROR(c, "The PS VR2's display couldn't be taken (vkAcquireWinrtDisplayNV: %s). %s",
		           vk_str_result(ret),
		           headset->usage == MSWIN_HEADSET_USAGE_DESKTOP
		               ? "Windows uses it as a monitor of the desktop. \"Remove display from desktop\" in Windows' display "
		                 "settings would take it off there, but Windows has that only in Enterprise, IoT Enterprise and Pro "
		                 "for Workstations. What else can be done: windows/headset-display.md."
		               : "Another program may have it: check that SteamVR is closed.");
		return false;
	}

	cts->display = display;
	return true;
}

static bool
comp_window_direct_mswin_init(struct comp_target *ct)
{
	struct comp_window_direct_mswin *w = (struct comp_window_direct_mswin *)ct;

	switch (mswin_headset_find(&w->headset)) {
	case MSWIN_HEADSET_FOUND: break;
	case MSWIN_HEADSET_NOT_FOUND:
		COMP_ERROR(ct->c, "The PS VR2's display wasn't found. Check that the headset is on and its DisplayPort "
		                  "cable is plugged into the graphics card.");
		return false;
	case MSWIN_HEADSET_HIDDEN:
		COMP_ERROR(ct->c, "The PS VR2 is connected, but NVIDIA's driver keeps its display from Windows, so this "
		                  "service can't take it. What can be done about it: windows/headset-display.md.");
		return false;
	case MSWIN_HEADSET_NO_LIST:
		COMP_ERROR(ct->c, "Windows didn't list its displays, so the PS VR2's couldn't be looked for.");
		return false;
	}

	if (!has_instance_extensions()) {
		COMP_ERROR(ct->c, "Windows has the PS VR2's display, but no Vulkan driver here can use a display directly "
		                  "(no " VK_EXT_DIRECT_MODE_DISPLAY_EXTENSION_NAME ").");
		return false;
	}

	static const char *const usage[] = {"a monitor", "a headset", "not for the desktop"};
	COMP_INFO(ct->c, "Found the PS VR2's display: output %u, for Windows it's %s", w->headset.target_id,
	          usage[w->headset.usage]);

	return true;
}

static bool
comp_window_direct_mswin_init_swapchain(struct comp_target *ct, uint32_t width, uint32_t height)
{
	struct comp_window_direct_mswin *w = (struct comp_window_direct_mswin *)ct;
	struct vk_bundle *vk = get_vk(ct);

	if (!comp_window_direct_mswin_take(&w->base, &w->headset)) {
		return false;
	}
	COMP_INFO(ct->c, "Took the PS VR2's display");

	// The code shared with Linux uses the first plane without looking whether there is one.
	uint32_t plane_count = 0;
	VkResult ret = vk->vkGetPhysicalDeviceDisplayPlanePropertiesKHR(vk->physical_device, &plane_count, NULL);
	if (ret != VK_SUCCESS || plane_count == 0) {
		COMP_ERROR(ct->c, "The graphics driver has no display plane for the PS VR2: %s", vk_str_result(ret));
		return false;
	}

	ret = comp_window_direct_create_surface(&w->base, w->base.display, width, height);
	if (ret != VK_SUCCESS) {
		COMP_ERROR(ct->c, "Failed to create surface! '%s'", vk_str_result(ret));
		return false;
	}

	return true;
}

static void
comp_window_direct_mswin_destroy(struct comp_target *ct)
{
	struct comp_window_direct_mswin *w = (struct comp_window_direct_mswin *)ct;
	struct vk_bundle *vk = get_vk(ct);

	comp_target_swapchain_cleanup(&w->base);

	// Without this it ends with the process, also after a crash (vkAcquireWinrtDisplayNV's description).
	if (w->base.display != VK_NULL_HANDLE) {
		vk->vkReleaseDisplayEXT(vk->physical_device, w->base.display);
		w->base.display = VK_NULL_HANDLE;
		COMP_INFO(ct->c, "Gave the PS VR2's display back");
	}

	free(w);
}

struct comp_target *
comp_window_direct_mswin_create(struct comp_compositor *c)
{
	struct comp_window_direct_mswin *w = U_TYPED_CALLOC(struct comp_window_direct_mswin);

	// As the direct mode for NVIDIA on Linux.
	comp_target_swapchain_init_and_set_fnptrs(&w->base, COMP_TARGET_FORCE_FAKE_DISPLAY_TIMING);

	w->base.base.name = "direct";
	w->base.display = VK_NULL_HANDLE;
	w->base.base.destroy = comp_window_direct_mswin_destroy;
	w->base.base.flush = _flush;
	w->base.base.init_pre_vulkan = comp_window_direct_mswin_init;
	w->base.base.init_post_vulkan = comp_window_direct_mswin_init_swapchain;
	w->base.base.set_title = _update_window_title;
	w->base.base.c = c;

	return &w->base.base;
}


/*
 *
 * Factory
 *
 */

static const char *instance_extensions[] = {
    VK_KHR_DISPLAY_EXTENSION_NAME,
    VK_EXT_DIRECT_MODE_DISPLAY_EXTENSION_NAME,
};

static const char *optional_device_extensions[] = {
    VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME,
};

static bool
detect(const struct comp_target_factory *ctf, struct comp_compositor *c)
{
	return false;
}

static bool
create_target(const struct comp_target_factory *ctf, struct comp_compositor *c, struct comp_target **out_ct)
{
	// Other headsets go on to the window.
	if (c->xdev->name != XRT_DEVICE_PSVR2) {
		return false;
	}

	struct comp_target *ct = comp_window_direct_mswin_create(c);
	if (ct == NULL) {
		return false;
	}

	*out_ct = ct;

	return true;
}

const struct comp_target_factory comp_target_factory_direct_mswin = {
    .name = "Windows Direct-Mode",
    .identifier = "direct_mswin",
    .requires_vulkan_for_create = false,
    .is_deferred = false,
    .required_instance_version = 0,
    .required_instance_extensions = instance_extensions,
    .required_instance_extension_count = ARRAY_SIZE(instance_extensions),
    .optional_device_extensions = optional_device_extensions,
    .optional_device_extension_count = ARRAY_SIZE(optional_device_extensions),
    .detect = detect,
    .create_target = create_target,
};
