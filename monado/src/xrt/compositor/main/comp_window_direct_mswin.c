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

//! How often in a row the renderer may fail to finish a picture. After this the display is given up.
#define MAX_FAILED_DRAWS 10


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

	//! Pictures that the renderer has begun since the last one that it presented. More than 0 between two: one failed.
	uint32_t draws;

	//! Vulkan has said that it lost the graphics card.
	bool device_lost;

	//! The swapchain's own functions, which the ones here call.
	struct
	{
		VkResult (*acquire)(struct comp_target *ct, uint32_t *out_index);
		VkResult (*present)(struct comp_target *ct,
		                    struct vk_bundle_queue *present_queue,
		                    uint32_t index,
		                    uint64_t timeline_semaphore_value,
		                    int64_t desired_present_time_ns,
		                    int64_t present_slop_ns);
		void (*calc_frame_pacing)(struct comp_target *ct,
		                          int64_t *out_frame_id,
		                          int64_t *out_wake_up_time_ns,
		                          int64_t *out_desired_present_time_ns,
		                          int64_t *out_present_slop_ns,
		                          int64_t *out_predicted_display_time_ns);
	} shared;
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

//! Everything that is on the display goes first. Safe to call again.
static void
give_back(struct comp_window_direct_mswin *w)
{
	struct vk_bundle *vk = get_vk(&w->base.base);

	comp_target_swapchain_cleanup(&w->base);

	// Without this it ends with the process, also after a crash (vkAcquireWinrtDisplayNV's description).
	if (w->base.display != VK_NULL_HANDLE) {
		vk->vkReleaseDisplayEXT(vk->physical_device, w->base.display);
		w->base.display = VK_NULL_HANDLE;
		COMP_INFO(w->base.base.c, "Gave the PS VR2's display back");

		// Now, while Windows still lists the display: once it's hidden again, only the graphics driver could.
		comp_window_direct_mswin_log_output(w->base.base.c, mswin_headset_switch_off(&w->headset));
	}
}

static VkResult
wait_queue_idle(struct vk_bundle *vk)
{
	vk_queue_lock(vk->main_queue);
	const VkResult ret = vk->vkQueueWaitIdle(vk->main_queue->queue);
	vk_queue_unlock(vk->main_queue);
	return ret;
}

/*!
 * After a message why: no more pictures until the service is started again. Without the surface the target's check_ready says no, so the
 * renderer stops. Not while it draws: it uses the images until its present, and those go with the display.
 */
static void
give_up(struct comp_window_direct_mswin *w)
{
	(void)wait_queue_idle(get_vk(&w->base.base));

	// The compositor goes on asking for the timing.
	struct u_pacing_compositor *pacer = w->base.upc;
	w->base.upc = NULL;
	give_back(w);
	w->base.upc = pacer;
}

static void
lose_display(struct comp_window_direct_mswin *w, const char *why)
{
	if (w->base.display == VK_NULL_HANDLE) {
		return;
	}
	COMP_ERROR(w->base.base.c, "The graphics card or its driver was reset (%s). Start monado-service again.", why);
	give_up(w);
}

//! The renderer calls this at the start of each picture.
static void
_flush(struct comp_target *ct)
{
	((struct comp_window_direct_mswin *)ct)->draws++;
}

static VkResult
_acquire(struct comp_target *ct, uint32_t *out_index)
{
	struct comp_window_direct_mswin *w = (struct comp_window_direct_mswin *)ct;

	const VkResult ret = w->shared.acquire(ct, out_index);
	if (ret == VK_ERROR_DEVICE_LOST) {
		w->device_lost = true;
		// At the start of a picture the renderer draws it whatever this says, then _calc_frame_pacing is next.
		if (w->draws == 0) {
			lose_display(w, "vkAcquireNextImageKHR: VK_ERROR_DEVICE_LOST");
		}
	}
	return ret;
}

static VkResult
_present(struct comp_target *ct,
         struct vk_bundle_queue *present_queue,
         uint32_t index,
         uint64_t timeline_semaphore_value,
         int64_t desired_present_time_ns,
         int64_t present_slop_ns)
{
	struct comp_window_direct_mswin *w = (struct comp_window_direct_mswin *)ct;

	const VkResult ret = w->shared.present(ct, present_queue, index, timeline_semaphore_value,
	                                       desired_present_time_ns, present_slop_ns);
	w->draws = 0;
	if (ret == VK_ERROR_DEVICE_LOST || w->device_lost) {
		lose_display(w, "vkQueuePresentKHR: VK_ERROR_DEVICE_LOST");
	}
	return ret;
}

/*!
 * The compositor calls this before each picture, so nothing is being drawn here. When the renderer's submit fails, neither
 * present nor acquire are called again: then this is the first place where the display can be given back.
 */
static void
_calc_frame_pacing(struct comp_target *ct,
                   int64_t *out_frame_id,
                   int64_t *out_wake_up_time_ns,
                   int64_t *out_desired_present_time_ns,
                   int64_t *out_present_slop_ns,
                   int64_t *out_predicted_display_time_ns)
{
	struct comp_window_direct_mswin *w = (struct comp_window_direct_mswin *)ct;

	if (w->draws > 0 && w->base.display != VK_NULL_HANDLE) {
		// Asked only after a picture that failed. The renderer has nothing else on the queue then.
		if (w->device_lost || wait_queue_idle(get_vk(ct)) == VK_ERROR_DEVICE_LOST) {
			lose_display(w, "VK_ERROR_DEVICE_LOST");
		} else if (w->draws >= MAX_FAILED_DRAWS) {
			COMP_ERROR(ct->c, "The last %u pictures for the PS VR2 couldn't be finished, the log above says what "
			                  "failed. Start monado-service again.",
			           w->draws);
			give_up(w);
		}
	}

	w->shared.calc_frame_pacing(ct, out_frame_id, out_wake_up_time_ns, out_desired_present_time_ns, out_present_slop_ns,
	                            out_predicted_display_time_ns);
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

bool
comp_window_direct_mswin_find(struct comp_compositor *c, struct mswin_headset_display *out_headset)
{
	switch (mswin_headset_find(out_headset)) {
	case MSWIN_HEADSET_FOUND: break;
	case MSWIN_HEADSET_NOT_FOUND:
		// Only asked for once the headset has answered over USB.
		COMP_ERROR(c, "The PS VR2's display wasn't found: the headset answers over USB, but Windows lists no display for "
		              "it. Check that its DisplayPort cable is plugged into the graphics card itself, not into the "
		              "mainboard, then turn the headset off and on. If that is so, the graphics card's driver keeps the "
		              "display from Windows.");
		return false;
	case MSWIN_HEADSET_HIDDEN:
		COMP_ERROR(c, "The PS VR2 is connected, but NVIDIA's driver keeps its display from Windows, so this service "
		              "can't take it. What can be done about it: windows/headset-display.md.");
		return false;
	case MSWIN_HEADSET_HIDDEN_BY_AMD:
		COMP_ERROR(c, "The PS VR2 is connected, and AMD's driver knows it, but keeps its display from Windows, so this "
		              "service can't take it. Nothing is wrong with the headset or its cable.");
		return false;
	case MSWIN_HEADSET_NO_LIST:
		COMP_ERROR(c, "Windows didn't list its displays, so the PS VR2's couldn't be looked for.");
		return false;
	}

	char text[256];
	mswin_headset_describe(out_headset, text, sizeof(text));
	COMP_INFO(c, "Found the PS VR2's display: %s", text);
	return true;
}

void
comp_window_direct_mswin_log_output(struct comp_compositor *c, enum mswin_headset_output output)
{
	switch (output) {
	case MSWIN_HEADSET_OUTPUT_OFF: COMP_INFO(c, "The PS VR2's output is off"); break;
	case MSWIN_HEADSET_OUTPUT_GONE:
		COMP_INFO(c, "The PS VR2's display isn't connected any more: nothing to switch off");
		break;
	case MSWIN_HEADSET_OUTPUT_UNKNOWN:
		COMP_WARN(c, "The PS VR2's output may still be on: SteamVR may get no picture");
		break;
	}
}

void
comp_window_direct_mswin_log_on_desktop(struct comp_compositor *c, const struct mswin_headset_display *headset)
{
	if (headset->mark == 0) {
		COMP_ERROR(c, "Windows uses the PS VR2's display as a monitor of the desktop, so it can't be taken. The headset "
		              "itself doesn't say that it is a headset, as with software from before Sony's PC support: update it "
		              "with Sony's PlayStation VR2 App on Steam, then start Monado OpenXR again. \"Remove display from "
		              "desktop\" in Windows' display settings would take it off there too, but Windows has that only in "
		              "Enterprise, IoT Enterprise and Pro for Workstations. More: windows/headset-display.md.");
	} else {
		COMP_ERROR(c, "Windows uses the PS VR2's display as a monitor of the desktop although the headset says that it "
		              "isn't one, so it can't be taken. Restart the PC, then start Monado OpenXR again. If the headset's "
		              "entry in Windows was changed, undo that: windows/headset-display.md.");
	}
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
		              "Vulkan doesn't list that card. Install the newest driver for it from the card's maker, or plug the "
		              "headset into the other card.");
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
	if (ret != VK_SUCCESS && headset->usage == MSWIN_HEADSET_USAGE_DESKTOP) {
		COMP_INFO(c, "vkAcquireWinrtDisplayNV: %s", vk_str_result(ret));
		comp_window_direct_mswin_log_on_desktop(c, headset);
		return false;
	}
	if (ret != VK_SUCCESS) {
		COMP_ERROR(c, "The PS VR2's display couldn't be taken (vkAcquireWinrtDisplayNV: %s). Another program may have "
		              "it: check that SteamVR is closed.",
		           vk_str_result(ret));
		return false;
	}

	cts->display = display;
	return true;
}

static bool
comp_window_direct_mswin_init(struct comp_target *ct)
{
	struct comp_window_direct_mswin *w = (struct comp_window_direct_mswin *)ct;

	if (!comp_window_direct_mswin_find(ct->c, &w->headset)) {
		return false;
	}

	if (!has_instance_extensions()) {
		COMP_ERROR(ct->c, "Windows has the PS VR2's display, but no Vulkan driver here can use a display directly "
		                  "(no " VK_EXT_DIRECT_MODE_DISPLAY_EXTENSION_NAME ").");
		return false;
	}

	comp_window_direct_mswin_choose_gpu(ct->c, &w->headset);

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

	give_back(w);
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
	w->shared.acquire = w->base.base.acquire;
	w->base.base.acquire = _acquire;
	w->shared.present = w->base.base.present;
	w->base.base.present = _present;
	w->shared.calc_frame_pacing = w->base.base.calc_frame_pacing;
	w->base.base.calc_frame_pacing = _calc_frame_pacing;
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
