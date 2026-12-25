// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode on Windows for graphics cards whose Vulkan driver can't take a display (AMD, Intel): the PS VR2's
 *         own display, taken from Windows and shown on through Windows.
 *
 * The other one is comp_window_direct_mswin.c, which has VK_NV_acquire_winrt_display and comes first. This one renders
 * with Vulkan as well, but its images are Direct3D textures that Windows' own calls put on the display
 * (comp_mswin_scanout.cpp). Here is what to do when; there is what has to call Windows.
 *
 * @ingroup comp_main
 */

#include "math/m_api.h"

#include "os/os_time.h"

#include "util/u_misc.h"
#include "util/u_pacing.h"
#include "util/u_time.h"

#include "vk/vk_cmd.h"
#include "vk/vk_cmd_pool.h"
#include "vk/vk_pretty_print.h"

#include "main/comp_mswin_headset.h"
#include "main/comp_mswin_scanout.h"
#include "main/comp_window_direct.h"

#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

//! How often the display is taken anew because Windows' displays changed in between.
#define MAX_CHANGES 5

//! Longer than any refresh.
#define SHOWN_TIMEOUT_NS (1000 * (int64_t)U_TIME_1MS_IN_NS)

//! How often one picture is waited for that long, while nothing else is wrong. After this the display is given up.
#define MAX_TIMEOUTS 3

//! How often a display that was in use is taken anew, with so many pictures in between it starts from zero.
#define MAX_RETAKES 5
#define PICTURES_FOR_GOOD 500

//! Between two of them: Windows needs a moment for a display that comes and goes.
#define RETAKE_PAUSE_NS (200 * (int64_t)U_TIME_1MS_IN_NS)

//! How often in a row the renderer may fail to finish a picture. After this the display is given up.
#define MAX_FAILED_DRAWS 10

//! How many copies one line in the log is about, a few seconds.
#define COPIES_PER_LOG 500


/*
 *
 * Private structs.
 *
 */

/*!
 * Direct mode "window" into the PS VR2, on Windows without a Vulkan extension for it.
 *
 * @implements comp_target
 */
struct comp_window_direct_mswin_core
{
	struct comp_target base;

	struct mswin_headset_display headset;

	//! Set from init_pre_vulkan on.
	struct mswin_scanout *scanout;

	//! Set from when the mode is known.
	struct u_pacing_compositor *upc;

	struct comp_target_image images[MSWIN_SCANOUT_IMAGES];
	VkDeviceMemory memories[MSWIN_SCANOUT_IMAGES];

	//! Gives an image from Vulkan to Direct3D, recorded once per image.
	struct vk_cmd_pool pool;
	VkCommandBuffer handovers[MSWIN_SCANOUT_IMAGES];

	//! The fence for "the image is finished", VK_NULL_HANDLE: the driver can't share one, so the CPU waits.
	VkSemaphore rendered;
	uint64_t rendered_value;

	//! The one to render into next.
	uint32_t next;

	//! What is on the display, to get the same again.
	enum mswin_scanout_format scanout_format;
	struct mswin_scanout_mode mode;

	//! The display is gone for good. Only changed on the thread that renders, in flush, acquire and present.
	bool lost;

	//! The renderer is told so, by check_ready. Can be a little later, see core_flush.
	bool stopped;

	//! The renderer has an image that it hasn't presented yet.
	bool has_image;

	//! Pictures that the renderer has begun since the last one that it presented.
	uint32_t draws;

	//! The display has to be taken anew, as soon as the graphics card is done with the images.
	bool retake;
	uint32_t retakes;
	//! Shown since the last of them.
	uint32_t pictures;

	//! The headset has turned its display off, and that was said.
	bool powered_off;

	//! Taken and not yet given back, for the log.
	bool has_display;
	//! It was lost to the desktop, whose picture isn't switched off.
	bool on_desktop;

	//! For the log: all pictures, and whether it was said that the first one is on the display.
	uint64_t shown;
	bool said_shown;
	struct
	{
		uint32_t count;
		int64_t sum_ns, max_ns;
	} copies, all_copies;
};


/*
 *
 * Helpers.
 *
 */

static inline struct comp_window_direct_mswin_core *
get_core(struct comp_target *ct)
{
	return (struct comp_window_direct_mswin_core *)ct;
}

static inline struct vk_bundle *
get_vk(struct comp_target *ct)
{
	return &ct->c->base.vk;
}

static double
mode_hz(const struct mswin_scanout_mode *mode)
{
	return (double)mode->rate_numerator / (double)mode->rate_denominator;
}

static const char *
format_name(VkFormat format)
{
	const char *name = vk_str_format_or_null(format);
	return name != NULL ? name : "an unknown format";
}

//! As comp_compositor.c says it where no display was found.
static void
log_no_picture(struct comp_compositor *c)
{
	COMP_ERROR(c, "No picture in the PS VR2 itself. Possible without it: XRT_COMPOSITOR_FORCE_MSWIN=true shows the "
	              "picture in a window on the monitor while the headset stays dark, XRT_COMPOSITOR_NULL=true runs "
	              "everything without a picture.");
}

//! Why there is no picture, with what can be done about it.
static void
log_why(struct comp_window_direct_mswin_core *w, enum mswin_scanout_result result)
{
	struct comp_compositor *c = w->base.c;
	const char *detail = w->scanout->detail[0] != '\0' ? w->scanout->detail : "no more is known";

	switch (result) {
	case MSWIN_SCANOUT_OK: break;
	case MSWIN_SCANOUT_OLD_WINDOWS:
		COMP_ERROR(c, "Showing pictures in the PS VR2 with this graphics card needs Windows 11: older ones don't have "
		              "the functions for it (%s).",
		           detail);
		break;
	case MSWIN_SCANOUT_REMOTE:
		COMP_ERROR(c, "Windows doesn't give the PS VR2's display to a program in a Remote Desktop session. Start "
		              "monado-service at the PC itself.");
		break;
	case MSWIN_SCANOUT_GONE:
		COMP_ERROR(c, "The PS VR2's display is gone (%s). Check that the headset is on and its cable is plugged in, "
		              "then start monado-service again.",
		           detail);
		break;
	case MSWIN_SCANOUT_ON_DESKTOP: comp_window_direct_mswin_log_on_desktop(c, &w->headset); break;
	case MSWIN_SCANOUT_DENIED:
		COMP_ERROR(c, "Windows doesn't give the PS VR2's display (%s). Another program may have it: check that SteamVR "
		              "is closed.",
		           detail);
		break;
	case MSWIN_SCANOUT_NO_MODE:
		COMP_ERROR(c, "The PS VR2's display has no mode that fits: full size, in a format that this graphics card can "
		              "both render and show. The log says what it has.");
		break;
	case MSWIN_SCANOUT_CHANGED:
		COMP_ERROR(c, "Windows' displays keep changing, so the PS VR2's can't be used (%s). Start monado-service "
		              "again.",
		           detail);
		break;
	case MSWIN_SCANOUT_POWERED_OFF: COMP_ERROR(c, "The PS VR2's display is off."); break;
	case MSWIN_SCANOUT_TIMEOUT:
		COMP_ERROR(c, "The PS VR2's display stopped showing pictures (%s). Turn the headset off and on, then start "
		              "monado-service again.",
		           detail);
		break;
	case MSWIN_SCANOUT_DEVICE_LOST:
		COMP_ERROR(c, "The graphics card or its driver was reset (%s). Start monado-service again.", detail);
		break;
	case MSWIN_SCANOUT_FAILED:
		COMP_ERROR(c, "The PS VR2's display can't be used through Windows (%s).", detail);
		break;
	}
}

//! Whether the display can show what the compositor would render, and how both name it.
static bool
map_format(VkFormat format, enum mswin_scanout_format *out_format)
{
	switch (format) {
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32: *out_format = MSWIN_SCANOUT_FORMAT_R10G10B10A2; return true;
	case VK_FORMAT_B8G8R8A8_UNORM: *out_format = MSWIN_SCANOUT_FORMAT_B8G8R8A8; return true;
	case VK_FORMAT_R8G8B8A8_UNORM: *out_format = MSWIN_SCANOUT_FORMAT_R8G8B8A8; return true;
	case VK_FORMAT_B8G8R8A8_SRGB: *out_format = MSWIN_SCANOUT_FORMAT_B8G8R8A8_SRGB; return true;
	case VK_FORMAT_R8G8B8A8_SRGB: *out_format = MSWIN_SCANOUT_FORMAT_R8G8B8A8_SRGB; return true;
	default: return false;
	}
}


/*
 *
 * Which graphics card.
 *
 */

int
comp_window_direct_mswin_core_find_gpu(struct vk_bundle *vk,
                                       const struct mswin_headset_display *headset,
                                       bool *out_can_acquire)
{
	VkPhysicalDevice *gpus = NULL;
	uint32_t count = 0;
	int index = -1;
	*out_can_acquire = false;

	if (vk_enumerate_physical_devices(vk, &count, &gpus) != VK_SUCCESS) {
		return -1;
	}
	for (uint32_t i = 0; i < count && index < 0; i++) {
		VkPhysicalDeviceIDProperties id = {
		    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES,
		};
		VkPhysicalDeviceProperties2 props = {
		    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
		    .pNext = &id,
		};
		vk->vkGetPhysicalDeviceProperties2(gpus[i], &props);
		if (id.deviceLUIDValid == VK_TRUE &&
		    memcmp(id.deviceLUID, headset->adapter_luid, sizeof(headset->adapter_luid)) == 0) {
			index = (int)i;
		}
	}

	if (index >= 0) {
		VkExtensionProperties *props = NULL;
		uint32_t prop_count = 0;
		if (vk_enumerate_physical_device_extension_properties(vk, gpus[index], NULL, &prop_count, &props) ==
		    VK_SUCCESS) {
			for (uint32_t i = 0; i < prop_count; i++) {
				if (strcmp(props[i].extensionName, VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME) == 0) {
					*out_can_acquire = true;
				}
			}
			free(props);
		} else {
			// Not "can't": that would send an NVIDIA card the wrong way.
			index = -1;
		}
	}

	free(gpus);
	return index;
}

static comp_window_direct_mswin_core_look_fn replaced_look = NULL;

void
comp_window_direct_mswin_core_replace_look(comp_window_direct_mswin_core_look_fn look)
{
	replaced_look = look;
}

static const char *
yes_no(const VkExtensionProperties *props, uint32_t count, const char *name)
{
	for (uint32_t i = 0; i < count; i++) {
		if (strcmp(props[i].extensionName, name) == 0) {
			return "yes";
		}
	}
	return "no";
}

//! What showing a picture can need, of all drivers together and of the headset's card. For the log.
static void
log_extensions(struct comp_compositor *c, struct vk_bundle *vk, uint32_t index)
{
	VkExtensionProperties *props = NULL;
	uint32_t count = 0;
	VkResult ret = vk_enumerate_instance_extensions_properties(vk, NULL, &count, &props);
	if (ret == VK_SUCCESS) {
		COMP_INFO(c, "Vulkan on this PC: " VK_KHR_DISPLAY_EXTENSION_NAME " %s, " VK_EXT_DIRECT_MODE_DISPLAY_EXTENSION_NAME " %s",
		          yes_no(props, count, VK_KHR_DISPLAY_EXTENSION_NAME),
		          yes_no(props, count, VK_EXT_DIRECT_MODE_DISPLAY_EXTENSION_NAME));
		free(props);
	}

	VkPhysicalDevice *gpus = NULL;
	uint32_t gpu_count = 0;
	if (vk_enumerate_physical_devices(vk, &gpu_count, &gpus) != VK_SUCCESS) {
		return;
	}
	props = NULL;
	count = 0;
	ret = index < gpu_count ? vk_enumerate_physical_device_extension_properties(vk, gpus[index], NULL, &count, &props)
	                        : VK_ERROR_UNKNOWN;
	free(gpus);
	if (ret != VK_SUCCESS) {
		return;
	}
	COMP_INFO(c,
	          "Vulkan on the headset's graphics card: " VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME
	          " %s, " VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME " %s, " VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME
	          " %s, " VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME " %s",
	          yes_no(props, count, VK_NV_ACQUIRE_WINRT_DISPLAY_EXTENSION_NAME),
	          yes_no(props, count, VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME),
	          yes_no(props, count, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME),
	          yes_no(props, count, VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME));
	free(props);
}

/*!
 * The same before the compositor has its Vulkan, with an instance only for this question.
 *
 * @param c Whose log gets what the drivers offer, or NULL.
 */
static int
find_gpu_before_vulkan(struct comp_compositor *c, const struct mswin_headset_display *headset, bool *out_can_acquire)
{
	*out_can_acquire = false;
	if (replaced_look != NULL) {
		return replaced_look(headset, out_can_acquire);
	}

	// Not worth a line in the log here: without Vulkan the compositor says so itself.
	struct vk_bundle vk = {.log_level = U_LOGGING_ERROR};
	if (vk_get_loader_functions(&vk, vkGetInstanceProcAddr) != VK_SUCCESS || vk.vkCreateInstance == NULL) {
		return -1;
	}

	// The compositor needs both as well.
	const char *extensions[] = {
	    VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
	    VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,
	};
	const VkApplicationInfo app = {
	    .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
	    .apiVersion = VK_API_VERSION_1_1,
	};
	const VkInstanceCreateInfo info = {
	    .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
	    .pApplicationInfo = &app,
	    .enabledExtensionCount = ARRAY_SIZE(extensions),
	    .ppEnabledExtensionNames = extensions,
	};
	if (vk.vkCreateInstance(&info, NULL, &vk.instance) != VK_SUCCESS) {
		return -1;
	}

	// Only these: the rest of the bundle's functions belong to extensions that aren't on here.
	vk.vkDestroyInstance = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(vk.instance, "vkDestroyInstance");
	vk.vkEnumeratePhysicalDevices =
	    (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(vk.instance, "vkEnumeratePhysicalDevices");
	vk.vkEnumerateDeviceExtensionProperties = (PFN_vkEnumerateDeviceExtensionProperties)vkGetInstanceProcAddr(
	    vk.instance, "vkEnumerateDeviceExtensionProperties");
	vk.vkGetPhysicalDeviceProperties2 = (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(
	    vk.instance, "vkGetPhysicalDeviceProperties2KHR");

	int index = -1;
	if (vk.vkEnumeratePhysicalDevices != NULL && vk.vkEnumerateDeviceExtensionProperties != NULL &&
	    vk.vkGetPhysicalDeviceProperties2 != NULL) {
		index = comp_window_direct_mswin_core_find_gpu(&vk, headset, out_can_acquire);
		if (index >= 0 && c != NULL) {
			log_extensions(c, &vk, (uint32_t)index);
		}
	}
	if (vk.vkDestroyInstance != NULL) {
		vk.vkDestroyInstance(vk.instance, NULL);
	}
	return index;
}

void
comp_window_direct_mswin_choose_gpu(struct comp_compositor *c, const struct mswin_headset_display *headset)
{
	bool can_acquire = false;
	const int index = find_gpu_before_vulkan(c, headset, &can_acquire);
	const int wanted = c->settings.selected_gpu_index;

	if (index < 0) {
		COMP_WARN(c, "Vulkan doesn't list the graphics card that the PS VR2 is plugged into, or its driver doesn't tell "
		             "what it can do");
	} else if (wanted >= 0) {
		COMP_INFO(c, "The PS VR2 is plugged into graphics card %d, XRT_COMPOSITOR_FORCE_GPU_INDEX asks for %d", index,
		          wanted);
	} else {
		COMP_INFO(c, "The PS VR2 is plugged into graphics card %d, using that one", index);
		c->settings.selected_gpu_index = index;
	}
}

//! The textures can only be shared on one and the same graphics card.
static bool
check_gpu(struct comp_window_direct_mswin_core *w)
{
	struct comp_compositor *c = w->base.c;
	struct vk_bundle *vk = get_vk(&w->base);

	VkPhysicalDeviceIDProperties id = {
	    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES,
	};
	VkPhysicalDeviceProperties2 props = {
	    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
	    .pNext = &id,
	};
	vk->vkGetPhysicalDeviceProperties2(vk->physical_device, &props);
	if (id.deviceLUIDValid == VK_TRUE &&
	    memcmp(id.deviceLUID, w->headset.adapter_luid, sizeof(w->headset.adapter_luid)) == 0) {
		return true;
	}

	bool can_acquire = false;
	const int index = comp_window_direct_mswin_core_find_gpu(vk, &w->headset, &can_acquire);
	if (index >= 0) {
		COMP_ERROR(c, "The PS VR2 is plugged into another graphics card than the one this service uses. "
		              "XRT_COMPOSITOR_FORCE_GPU_INDEX=%d chooses the right one.",
		           index);
	} else {
		COMP_ERROR(c, "The PS VR2 is plugged into another graphics card than the one this service uses, and Vulkan "
		              "doesn't list that card. Install the newest driver for it from the card's maker, or plug the "
		              "headset into the other card.");
	}
	return false;
}


/*
 *
 * Display mode.
 *
 */

/*!
 * The full size at the rate that the headset asks for (within 1 Hz), otherwise at the fastest. As
 * choose_best_vk_mode_auto in comp_window_direct.c, but never another size, also not with XRT_COMPOSITOR_DESIRED_MODE:
 * there is nothing that would scale.
 *
 * @return the index, or -1.
 */
static int
choose_mode(
    struct comp_compositor *c, const struct mswin_scanout_mode *modes, uint32_t count, uint32_t width, uint32_t height)
{
	const int desired = c->settings.desired_mode;
	if (desired >= (int)count) {
		COMP_ERROR(c, "The display mode %d that was asked for can't be used, there are %u. Choosing one.", desired,
		           count);
	} else if (desired >= 0 && (modes[desired].interlaced || modes[desired].width != width ||
	                            modes[desired].height != height)) {
		COMP_ERROR(c, "The display mode %d that was asked for can't be used, only %ux%u without interlacing can. "
		              "Choosing one.",
		           desired, width, height);
	} else if (desired >= 0) {
		COMP_DEBUG(c, "Using manually chosen mode %d", desired);
		return desired;
	}

	double want_hz = 0;
	if (c->xdev->hmd != NULL && c->xdev->hmd->screens[0].nominal_frame_interval_ns > 0) {
		want_hz = 1e9 / (double)c->xdev->hmd->screens[0].nominal_frame_interval_ns;
	}

	int fastest = -1;
	int match = -1;
	double match_error = 1.0;
	for (uint32_t i = 0; i < count; i++) {
		if (modes[i].interlaced || modes[i].width != width || modes[i].height != height) {
			continue;
		}
		const double hz = mode_hz(&modes[i]);
		if (fastest < 0 || hz > mode_hz(&modes[fastest])) {
			fastest = (int)i;
		}
		if (want_hz > 0 && fabs(hz - want_hz) < match_error) {
			match = (int)i;
			match_error = fabs(hz - want_hz);
		}
	}

	if (match < 0 && fastest >= 0 && want_hz > 0) {
		COMP_INFO(c, "No full-size display mode at the device's %.2f Hz, using the fastest", want_hz);
	}
	return match >= 0 ? match : fastest;
}

static void
print_modes(struct comp_compositor *c, VkFormat format, const struct mswin_scanout_mode *modes, uint32_t count)
{
	// Always: a few lines, and nobody here has seen what other graphics cards give.
	COMP_INFO(c, "The PS VR2's display modes for %s: %u", format_name(format), count);
	for (uint32_t i = 0; i < count; i++) {
		COMP_INFO(c, "| %2u | %ux%u@%.2f%s", i, modes[i].width, modes[i].height, mode_hz(&modes[i]),
		          modes[i].interlaced ? " interlaced" : "");
	}
}


/*
 *
 * Images.
 *
 */

static void
free_images(struct comp_window_direct_mswin_core *w)
{
	struct vk_bundle *vk = get_vk(&w->base);

	if (w->pool.pool != VK_NULL_HANDLE) {
		// Takes the command buffers with it.
		vk_cmd_pool_destroy(vk, &w->pool);
	}
	U_ZERO_ARRAY(w->handovers);
	if (w->rendered != VK_NULL_HANDLE) {
		vk->vkDestroySemaphore(vk->device, w->rendered, NULL);
		w->rendered = VK_NULL_HANDLE;
	}
	for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
		if (w->images[i].view != VK_NULL_HANDLE) {
			vk->vkDestroyImageView(vk->device, w->images[i].view, NULL);
		}
		if (w->images[i].handle != VK_NULL_HANDLE) {
			vk->vkDestroyImage(vk->device, w->images[i].handle, NULL);
		}
		if (w->memories[i] != VK_NULL_HANDLE) {
			vk->vkFreeMemory(vk->device, w->memories[i], NULL);
		}
		w->images[i].view = VK_NULL_HANDLE;
		w->images[i].handle = VK_NULL_HANDLE;
		w->memories[i] = VK_NULL_HANDLE;
	}
	w->base.images = NULL;
	w->base.image_count = 0;
}

//! What Vulkan does after rendering, so that Direct3D may read the image.
static VkResult
record_handover(struct comp_window_direct_mswin_core *w, uint32_t index)
{
	struct vk_bundle *vk = get_vk(&w->base);

	// An image can be handed over again before the last time is seen to be done.
	VkResult ret = vk_cmd_pool_create_and_begin_cmd_buffer_locked(
	    vk, &w->pool, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT, &w->handovers[index]);
	if (ret != VK_SUCCESS) {
		return ret;
	}

	/*
	 * Not taken back anywhere: the compositor starts each picture from VK_IMAGE_LAYOUT_UNDEFINED, and doesn't need what
	 * was in the image before.
	 */
	const VkImageMemoryBarrier barrier = {
	    .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
	    .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
	    .dstAccessMask = 0,
	    .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
	    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
	    .srcQueueFamilyIndex = vk->main_queue->family_index,
	    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL,
	    .image = w->images[index].handle,
	    .subresourceRange =
	        {
	            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
	            .levelCount = 1,
	            .layerCount = 1,
	        },
	};
	vk->vkCmdPipelineBarrier(w->handovers[index], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
	                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);

	return vk->vkEndCommandBuffer(w->handovers[index]);
}

//! Whether Vulkan can signal Direct3D's fence. vk_bundle::external also asks for the other direction, which isn't needed here.
static bool
can_import_fence(struct vk_bundle *vk)
{
	if (!vk->features.timeline_semaphore || vk->vkGetPhysicalDeviceExternalSemaphorePropertiesKHR == NULL) {
		return false;
	}
	const VkSemaphoreTypeCreateInfo type = {
	    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
	    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
	};
	const VkPhysicalDeviceExternalSemaphoreInfo info = {
	    .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
	    .pNext = &type,
	    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT,
	};
	VkExternalSemaphoreProperties props = {
	    .sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES,
	};
	vk->vkGetPhysicalDeviceExternalSemaphorePropertiesKHR(vk->physical_device, &info, &props);
	return (props.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT) != 0;
}

//! Not vk_create_timeline_semaphore_from_native: that takes another type of handle where the driver has one it prefers.
static VkResult
import_fence(struct vk_bundle *vk, void *fence, VkSemaphore *out_semaphore)
{
	const VkSemaphoreTypeCreateInfo type = {
	    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
	    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
	};
	const VkSemaphoreCreateInfo info = {
	    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
	    .pNext = &type,
	};
	VkSemaphore semaphore = VK_NULL_HANDLE;
	VkResult ret = vk->vkCreateSemaphore(vk->device, &info, NULL, &semaphore);
	if (ret != VK_SUCCESS) {
		return ret;
	}
	// The handle stays the scanout's: Vulkan doesn't take this type over.
	const VkImportSemaphoreWin32HandleInfoKHR import = {
	    .sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR,
	    .semaphore = semaphore,
	    .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT,
	    .handle = fence,
	};
	ret = vk->vkImportSemaphoreWin32HandleKHR(vk->device, &import);
	if (ret != VK_SUCCESS) {
		vk->vkDestroySemaphore(vk->device, semaphore, NULL);
		return ret;
	}
	*out_semaphore = semaphore;
	return VK_SUCCESS;
}

static VkResult
import_images(struct comp_window_direct_mswin_core *w,
              const struct mswin_scanout_images *shared,
              VkFormat format,
              uint32_t width,
              uint32_t height)
{
	struct comp_compositor *c = w->base.c;
	struct vk_bundle *vk = get_vk(&w->base);

	enum xrt_swapchain_usage_bits bits =
	    c->settings.use_compute ? XRT_SWAPCHAIN_USAGE_UNORDERED_ACCESS : XRT_SWAPCHAIN_USAGE_COLOR;
#ifdef XRT_FEATURE_WINDOW_PEEK
	bits |= XRT_SWAPCHAIN_USAGE_TRANSFER_SRC;
#endif
	const struct xrt_swapchain_create_info info = {
	    .bits = bits,
	    .format = format,
	    .sample_count = 1,
	    .width = width,
	    .height = height,
	    .face_count = 1,
	    .array_size = 1,
	    .mip_count = 1,
	};
	const VkImageSubresourceRange range = {
	    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
	    .levelCount = 1,
	    .layerCount = 1,
	};

	VkResult ret = vk_cmd_pool_init_for_queue(vk, &w->pool, 0, vk->main_queue);
	if (ret != VK_SUCCESS) {
		return ret;
	}
	for (uint32_t i = 0; i < MSWIN_SCANOUT_IMAGES; i++) {
		struct xrt_image_native native = {
		    .handle = (xrt_graphics_buffer_handle_t)shared->textures[i],
		    .is_dxgi_handle = true,
		};
		ret = vk_create_image_from_native(vk, &info, &native, &w->images[i].handle, &w->memories[i]);
		if (ret != VK_SUCCESS) {
			return ret;
		}
		ret = vk_create_view(vk, w->images[i].handle, VK_IMAGE_VIEW_TYPE_2D, format, range, &w->images[i].view);
		if (ret != VK_SUCCESS) {
			return ret;
		}
		ret = record_handover(w, i);
		if (ret != VK_SUCCESS) {
			return ret;
		}
	}

	w->rendered = VK_NULL_HANDLE;
	const bool can_import = can_import_fence(vk);
	if (can_import) {
		ret = import_fence(vk, shared->rendered_fence, &w->rendered);
	}
	if (w->rendered == VK_NULL_HANDLE) {
		COMP_WARN(c, "This Vulkan driver can't share a Direct3D fence (timeline semaphores %s, for Direct3D %s, %s): each "
		             "picture is waited for, which takes longer",
		          vk->features.timeline_semaphore ? "yes" : "no", can_import ? "yes" : "no", vk_str_result(ret));
	} else {
		COMP_INFO(c, "Vulkan shares the textures and the fence with Direct3D");
	}
	return VK_SUCCESS;
}


/*
 *
 * Taking the display.
 *
 */

//! For the log also what came of it. Keeps Windows' words for the result before.
static void
release_display(struct comp_window_direct_mswin_core *w)
{
	char detail[sizeof(w->scanout->detail)];
	memcpy(detail, w->scanout->detail, sizeof(detail));

	enum mswin_headset_output output = MSWIN_HEADSET_OUTPUT_UNKNOWN;
	const bool switch_off = w->has_display && !w->on_desktop;
	if (switch_off) {
		output = w->scanout->switch_off(w->scanout);
		if (output != MSWIN_HEADSET_OUTPUT_UNKNOWN) {
			comp_window_direct_mswin_log_output(w->base.c, output);
		}
	}

	const bool ok = w->scanout->release(w->scanout);
	if (w->has_display && ok) {
		COMP_INFO(w->base.c, "Gave the PS VR2's display back");
	} else if (!ok) {
		COMP_WARN(w->base.c, "Giving the PS VR2's display back failed (%s)", w->scanout->detail);
	}
	if (switch_off && output == MSWIN_HEADSET_OUTPUT_UNKNOWN) {
		// It wasn't taken any more, or Windows' displays have changed since: a new start, with the displays as they are now.
		comp_window_direct_mswin_log_output(w->base.c, mswin_headset_switch_off(&w->headset));
	}
	w->has_display = false;

	memcpy(w->scanout->detail, detail, sizeof(detail));
}

//! One try with one format. The display itself is only touched once everything else is ready.
static enum mswin_scanout_result
try_format(struct comp_window_direct_mswin_core *w, VkFormat format, uint32_t width, uint32_t height)
{
	struct comp_compositor *c = w->base.c;
	struct mswin_scanout *s = w->scanout;

	enum mswin_scanout_format scanout_format = MSWIN_SCANOUT_FORMAT_R10G10B10A2;
	if (!map_format(format, &scanout_format)) {
		return MSWIN_SCANOUT_NO_MODE;
	}

	enum mswin_scanout_result result = s->take(s, &w->headset);
	if (result != MSWIN_SCANOUT_OK) {
		return result;
	}
	w->has_display = true;
	COMP_INFO(c, "Windows gave the PS VR2's display, next: its modes");

	const struct mswin_scanout_mode *modes = NULL;
	uint32_t mode_count = 0;
	result = s->get_modes(s, scanout_format, &modes, &mode_count);
	if (result != MSWIN_SCANOUT_OK) {
		return result;
	}
	print_modes(c, format, modes, mode_count);
	const int index = choose_mode(c, modes, mode_count, width, height);
	if (index < 0) {
		COMP_INFO(c, "No full-size display mode for %s", format_name(format));
		return MSWIN_SCANOUT_NO_MODE;
	}
	const struct mswin_scanout_mode mode = modes[index];

	struct mswin_scanout_images shared = {0};
	result = s->create_images(s, &w->headset, scanout_format, mode.width, mode.height, c->settings.use_compute, &shared);
	if (result == MSWIN_SCANOUT_FAILED) {
		COMP_WARN(c, "No shared textures in %s (%s)", format_name(format), s->detail);
		return MSWIN_SCANOUT_NO_MODE;
	}
	if (result != MSWIN_SCANOUT_OK) {
		return result;
	}
	const VkResult ret = import_images(w, &shared, format, mode.width, mode.height);
	if (ret != VK_SUCCESS) {
		COMP_WARN(c, "Vulkan can't use shared textures in %s: %s", format_name(format), vk_str_result(ret));
		return MSWIN_SCANOUT_NO_MODE;
	}

	result = s->set_mode(s, (uint32_t)index);
	if (result != MSWIN_SCANOUT_OK) {
		COMP_WARN(c, "Setting mode %d in %s didn't work (%s)", index, format_name(format), s->detail);
		return result;
	}

	w->scanout_format = scanout_format;
	w->mode = mode;
	w->base.format = format;
	w->base.width = mode.width;
	w->base.height = mode.height;
	w->base.images = w->images;
	w->base.image_count = MSWIN_SCANOUT_IMAGES;
	// What the images are left in for Direct3D: VK_IMAGE_LAYOUT_PRESENT_SRC_KHR is for Vulkan's own swapchains.
	w->base.final_layout = VK_IMAGE_LAYOUT_GENERAL;
	c->frame_interval_ns = (int64_t)(1e9 / mode_hz(&mode));

	COMP_INFO(c, "Took the PS VR2's display through Windows: %ux%u@%.2f, %s", mode.width, mode.height, mode_hz(&mode),
	          format_name(format));
	return MSWIN_SCANOUT_OK;
}

static enum mswin_scanout_result
open_display(struct comp_window_direct_mswin_core *w, uint32_t width, uint32_t height)
{
	const struct comp_settings *settings = &w->base.c->settings;
	enum mswin_scanout_result result = MSWIN_SCANOUT_NO_MODE;
	uint32_t changes = 0;
	uint32_t i = 0;

	while (i < settings->format_count) {
		result = try_format(w, settings->formats[i], width, height);
		if (result == MSWIN_SCANOUT_OK) {
			return result;
		}

		// Vulkan lets go of the textures before the next try frees them.
		free_images(w);
		release_display(w);

		if (result == MSWIN_SCANOUT_CHANGED && ++changes < MAX_CHANGES) {
			// Microsoft's advice: from the start, with the displays as they are now.
			os_nanosleep(50 * U_TIME_1MS_IN_NS);
			continue;
		}
		if (result != MSWIN_SCANOUT_NO_MODE) {
			return result;
		}
		i++;
	}
	return result;
}

static void
log_summary(struct comp_window_direct_mswin_core *w)
{
	const uint32_t count = w->all_copies.count;
	COMP_INFO(w->base.c,
	          "Windows took %" PRIu64 " pictures for the PS VR2. Copying one on the graphics card: %.3f ms on average, "
	          "%.3f ms at most, %u measured",
	          w->shown, count > 0 ? time_ns_to_ms_f(w->all_copies.sum_ns / count) : 0.0,
	          time_ns_to_ms_f(w->all_copies.max_ns), count);
}

//! For good, after a message why. The images stay for what still uses them.
static void
give_up(struct comp_window_direct_mswin_core *w)
{
	w->lost = true;
	w->stopped = true;
	release_display(w);
	log_summary(w);
}

static void
lose_display(struct comp_window_direct_mswin_core *w, enum mswin_scanout_result result)
{
	if (w->lost) {
		return;
	}
	log_why(w, result);
	// Then the picture on it is Windows' own.
	w->on_desktop = result == MSWIN_SCANOUT_ON_DESKTOP;
	give_up(w);
}

//! The same mode as before: the images and the renderer are made for its size and format.
static enum mswin_scanout_result
retake_once(struct comp_window_direct_mswin_core *w)
{
	struct mswin_scanout *s = w->scanout;

	// With all the checks of the first time.
	enum mswin_scanout_result result = s->take(s, &w->headset);
	if (result != MSWIN_SCANOUT_OK) {
		return result;
	}
	const struct mswin_scanout_mode *modes = NULL;
	uint32_t count = 0;
	result = s->get_modes(s, w->scanout_format, &modes, &count);
	if (result != MSWIN_SCANOUT_OK) {
		return result;
	}
	for (uint32_t i = 0; i < count; i++) {
		if (!modes[i].interlaced && modes[i].width == w->mode.width && modes[i].height == w->mode.height &&
		    fabs(mode_hz(&modes[i]) - mode_hz(&w->mode)) < 0.5) {
			return s->set_mode(s, i);
		}
	}
	return MSWIN_SCANOUT_NO_MODE;
}

/*!
 * Microsoft's advice when Windows doesn't take pictures any more because its displays changed. Only once the graphics card
 * is done with the images.
 */
static enum mswin_scanout_result
retake_display(struct comp_window_direct_mswin_core *w)
{
	enum mswin_scanout_result result = MSWIN_SCANOUT_CHANGED;

	w->retake = false;
	w->pictures = 0;
	while (w->retakes < MAX_RETAKES) {
		w->retakes++;
		w->scanout->release(w->scanout);
		result = retake_once(w);
		if (result == MSWIN_SCANOUT_OK) {
			COMP_INFO(w->base.c, "Took the PS VR2's display again");
			return result;
		}
		// Not in the list can also mean: not yet back in it.
		if (result != MSWIN_SCANOUT_CHANGED && result != MSWIN_SCANOUT_GONE) {
			return result;
		}
		if (w->retakes < MAX_RETAKES) {
			os_nanosleep(RETAKE_PAUSE_NS);
		}
	}
	return result;
}

static void
note_change(struct comp_window_direct_mswin_core *w)
{
	COMP_WARN(w->base.c, "Windows doesn't take pictures for the PS VR2's display any more (%s), taking it again",
	          w->scanout->detail);
}

//! Waits until an image is free: while the display and the graphics card are there, one missed second isn't the end.
static enum mswin_scanout_result
wait_for_display(struct comp_window_direct_mswin_core *w, bool *out_waited)
{
	enum mswin_scanout_result result = MSWIN_SCANOUT_TIMEOUT;
	for (uint32_t i = 0; i < MAX_TIMEOUTS && result == MSWIN_SCANOUT_TIMEOUT; i++) {
		result = w->scanout->wait_shown(w->scanout, SHOWN_TIMEOUT_NS, out_waited);
		if (result == MSWIN_SCANOUT_TIMEOUT) {
			COMP_WARN(w->base.c, "Waited a second for the PS VR2's display (%s)", w->scanout->detail);
		}
	}
	return result;
}

static void
note_power(struct comp_window_direct_mswin_core *w, bool off)
{
	if (w->powered_off == off) {
		return;
	}
	w->powered_off = off;
	COMP_INFO(w->base.c, "%s",
	          off ? "The PS VR2's display is off, waiting for it to come back"
	              : "The PS VR2's display is on again");
}

static void
log_copy_time(struct comp_window_direct_mswin_core *w)
{
	int64_t copy_ns = 0;
	while (w->scanout->get_copy_time(w->scanout, &copy_ns)) {
		w->copies.count++;
		w->copies.sum_ns += copy_ns;
		w->copies.max_ns = MAX(w->copies.max_ns, copy_ns);
		w->all_copies.count++;
		w->all_copies.sum_ns += copy_ns;
		w->all_copies.max_ns = MAX(w->all_copies.max_ns, copy_ns);
		if (w->copies.count < COPIES_PER_LOG) {
			continue;
		}
		COMP_DEBUG(w->base.c, "Copying to the PS VR2's display, on the graphics card: %.3f ms on average, %.3f ms at most",
		           time_ns_to_ms_f(w->copies.sum_ns / w->copies.count), time_ns_to_ms_f(w->copies.max_ns));
		U_ZERO(&w->copies);
	}
}


/*
 *
 * Target members.
 *
 */

static bool
core_init_pre_vulkan(struct comp_target *ct)
{
	struct comp_window_direct_mswin_core *w = get_core(ct);
	struct comp_compositor *c = ct->c;

	if (!comp_window_direct_mswin_find(c, &w->headset)) {
		log_no_picture(c);
		return false;
	}
	COMP_INFO(c, "Using the PS VR2's display through Windows' own display functions, not through Vulkan");

	w->scanout = mswin_scanout_create();
	if (w->scanout == NULL) {
		COMP_ERROR(c, "Windows' display functions couldn't be started.");
		log_no_picture(c);
		return false;
	}
	const enum mswin_scanout_result result = w->scanout->check(w->scanout);
	if (result != MSWIN_SCANOUT_OK) {
		log_why(w, result);
		log_no_picture(c);
		return false;
	}

	comp_window_direct_mswin_choose_gpu(c, &w->headset);
	return true;
}

static bool
core_init_post_vulkan(struct comp_target *ct, uint32_t preferred_width, uint32_t preferred_height)
{
	struct comp_window_direct_mswin_core *w = get_core(ct);

	if (!check_gpu(w)) {
		log_no_picture(ct->c);
		return false;
	}
	const enum mswin_scanout_result result = open_display(w, preferred_width, preferred_height);
	if (result != MSWIN_SCANOUT_OK) {
		log_why(w, result);
		log_no_picture(ct->c);
		return false;
	}

	// As the other direct mode: the pacer without timing from Vulkan, but this one is told when pictures appeared.
	if (u_pc_fake_create(ct->c->frame_interval_ns, os_monotonic_get_ns(), &w->upc) != XRT_SUCCESS) {
		COMP_ERROR(ct->c, "Failed to create the frame pacing");
		return false;
	}
	return true;
}

static bool
core_check_ready(struct comp_target *ct)
{
	return !get_core(ct)->stopped;
}

static void
core_create_images(struct comp_target *ct,
                   const struct comp_target_create_images_info *create_info,
                   struct vk_bundle_queue *present_queue)
{
	// They came with the display, where not getting them could still be said. Their size can't change.
	(void)create_info;
	(void)present_queue;
	assert(ct->images != NULL);
}

static bool
core_has_images(struct comp_target *ct)
{
	return ct->images != NULL;
}

static VkResult
core_acquire(struct comp_target *ct, uint32_t *out_index)
{
	struct comp_window_direct_mswin_core *w = get_core(ct);

	// Always one that exists: the renderer goes on with it, also after an error.
	*out_index = w->next;
	w->has_image = true;
	if (w->lost) {
		w->stopped = true;
		return VK_ERROR_SURFACE_LOST_KHR;
	}

	bool waited = false;
	enum mswin_scanout_result result = wait_for_display(w, &waited);
	const int64_t now_ns = os_monotonic_get_ns();

	if (result == MSWIN_SCANOUT_CHANGED) {
		note_change(w);
		w->retake = true;
	}
	if (w->retake && (result == MSWIN_SCANOUT_OK || result == MSWIN_SCANOUT_POWERED_OFF ||
	                  result == MSWIN_SCANOUT_CHANGED)) {
		waited = false;
		result = retake_display(w);
	}

	switch (result) {
	case MSWIN_SCANOUT_OK:
		// The display's own timing. When a late picture appeared isn't known: then the last known refresh stands.
		if (waited) {
			u_pc_update_vblank_from_display_control(w->upc, now_ns);
		}
		log_copy_time(w);
		if (w->shown > 0 && !w->said_shown) {
			w->said_shown = true;
			COMP_INFO(w->base.c, "The first picture is on the PS VR2's display");
		}
		return VK_SUCCESS;
	case MSWIN_SCANOUT_POWERED_OFF: note_power(w, true); return VK_SUCCESS;
	default: lose_display(w, result); return VK_ERROR_SURFACE_LOST_KHR;
	}
}

static VkResult
core_present(struct comp_target *ct,
             struct vk_bundle_queue *present_queue,
             uint32_t index,
             uint64_t timeline_semaphore_value,
             int64_t desired_present_time_ns,
             int64_t present_slop_ns)
{
	struct comp_window_direct_mswin_core *w = get_core(ct);
	struct vk_bundle *vk = get_vk(ct);

	(void)timeline_semaphore_value;
	(void)desired_present_time_ns;
	(void)present_slop_ns;

	assert(index < MSWIN_SCANOUT_IMAGES);
	w->has_image = false;
	w->draws = 0;

	// Said when it happened.
	if (w->lost) {
		return VK_SUCCESS;
	}

	const uint64_t value = w->rendered_value + 1;
	const bool has_fence = w->rendered != VK_NULL_HANDLE;
	const VkTimelineSemaphoreSubmitInfo timeline = {
	    .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
	    .signalSemaphoreValueCount = 1,
	    .pSignalSemaphoreValues = &value,
	};
	const VkSubmitInfo submit = {
	    .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
	    .pNext = has_fence ? &timeline : NULL,
	    .commandBufferCount = 1,
	    .pCommandBuffers = &w->handovers[index],
	    .signalSemaphoreCount = has_fence ? 1 : 0,
	    .pSignalSemaphores = &w->rendered,
	};
	VkResult ret = vk_cmd_submit_locked(vk, present_queue, 1, &submit, VK_NULL_HANDLE);
	if (ret == VK_SUCCESS && !has_fence) {
		vk_queue_lock(present_queue);
		ret = vk->vkQueueWaitIdle(present_queue->queue);
		vk_queue_unlock(present_queue);
	}
	if (ret != VK_SUCCESS) {
		snprintf(w->scanout->detail, sizeof(w->scanout->detail), "Vulkan: %s", vk_str_result(ret));
		lose_display(w, ret == VK_ERROR_DEVICE_LOST ? MSWIN_SCANOUT_DEVICE_LOST : MSWIN_SCANOUT_FAILED);
		return ret;
	}
	w->rendered_value = value;
	w->next = (index + 1) % MSWIN_SCANOUT_IMAGES;

	const enum mswin_scanout_result result = w->scanout->present(w->scanout, index, has_fence ? value : 0);
	switch (result) {
	case MSWIN_SCANOUT_OK:
		note_power(w, false);
		w->shown++;
		if (++w->pictures >= PICTURES_FOR_GOOD) {
			w->retakes = 0;
		}
		return VK_SUCCESS;
	case MSWIN_SCANOUT_POWERED_OFF: note_power(w, true); return VK_SUCCESS;
	case MSWIN_SCANOUT_CHANGED:
		// The graphics card still copies this picture. The next acquire waits for that first.
		note_change(w);
		w->retake = true;
		return VK_SUCCESS;
	default: lose_display(w, result); return VK_ERROR_SURFACE_LOST_KHR;
	}
}

static VkResult
core_wait_for_present(struct comp_target *ct, time_duration_ns timeout_ns)
{
	(void)ct;
	(void)timeout_ns;
	return VK_ERROR_EXTENSION_NOT_PRESENT;
}

/*!
 * The renderer calls this at the start of each picture. When the graphics card or its driver was reset, its own submit
 * fails from then on, and neither present nor acquire are called again: only here the display can still be given back.
 */
static void
core_flush(struct comp_target *ct)
{
	struct comp_window_direct_mswin_core *w = get_core(ct);
	if (w->lost) {
		return;
	}

	const enum mswin_scanout_result result = w->scanout->check_alive(w->scanout);
	if (result != MSWIN_SCANOUT_OK) {
		lose_display(w, result);
	} else if (++w->draws > MAX_FAILED_DRAWS) {
		// Vulkan can have lost the graphics card without Direct3D noticing, but that isn't known here.
		COMP_ERROR(w->base.c, "The last %u pictures for the PS VR2 couldn't be finished, the log above says what failed. "
		                      "Start monado-service again.",
		           (unsigned)MAX_FAILED_DRAWS);
		give_up(w);
	}
	if (w->lost) {
		// Goes on with this picture. Without an image it would draw into none if check_ready kept it from getting one.
		w->stopped = w->has_image;
	}
}

static void
core_calc_frame_pacing(struct comp_target *ct,
                       int64_t *out_frame_id,
                       int64_t *out_wake_up_time_ns,
                       int64_t *out_desired_present_time_ns,
                       int64_t *out_present_slop_ns,
                       int64_t *out_predicted_display_time_ns)
{
	int64_t predicted_display_period_ns = 0;
	int64_t min_display_period_ns = 0;

	u_pc_predict(get_core(ct)->upc,             //
	             os_monotonic_get_ns(),         //
	             out_frame_id,                  //
	             out_wake_up_time_ns,           //
	             out_desired_present_time_ns,   //
	             out_present_slop_ns,           //
	             out_predicted_display_time_ns, //
	             &predicted_display_period_ns,  //
	             &min_display_period_ns);       //
}

static void
core_mark_timing_point(struct comp_target *ct, enum comp_target_timing_point point, int64_t frame_id, int64_t when_ns)
{
	struct u_pacing_compositor *upc = get_core(ct)->upc;

	switch (point) {
	case COMP_TARGET_TIMING_POINT_WAKE_UP: u_pc_mark_point(upc, U_TIMING_POINT_WAKE_UP, frame_id, when_ns); break;
	case COMP_TARGET_TIMING_POINT_BEGIN: u_pc_mark_point(upc, U_TIMING_POINT_BEGIN, frame_id, when_ns); break;
	case COMP_TARGET_TIMING_POINT_SUBMIT_BEGIN:
		u_pc_mark_point(upc, U_TIMING_POINT_SUBMIT_BEGIN, frame_id, when_ns);
		break;
	case COMP_TARGET_TIMING_POINT_SUBMIT_END:
		u_pc_mark_point(upc, U_TIMING_POINT_SUBMIT_END, frame_id, when_ns);
		break;
	default: assert(false);
	}
}

static VkResult
core_update_timings(struct comp_target *ct)
{
	(void)ct;
	return VK_SUCCESS;
}

static void
core_info_gpu(struct comp_target *ct, int64_t frame_id, int64_t gpu_start_ns, int64_t gpu_end_ns, int64_t when_ns)
{
	u_pc_info_gpu(get_core(ct)->upc, frame_id, gpu_start_ns, gpu_end_ns, when_ns);
}

static void
core_set_title(struct comp_target *ct, const char *title)
{
	(void)ct;
	(void)title;
}

static VkResult
core_queue_supports_present(struct comp_target *ct, struct vk_bundle_queue *queue, VkBool32 *out_supported)
{
	// Vulkan doesn't present here, but the images are handed over from the main queue's family.
	*out_supported = queue->family_index == get_vk(ct)->main_queue->family_index ? VK_TRUE : VK_FALSE;
	return VK_SUCCESS;
}

static bool
core_is_shared_presentable_image(struct comp_target *ct)
{
	(void)ct;
	return false;
}

static void
core_destroy(struct comp_target *ct)
{
	struct comp_window_direct_mswin_core *w = get_core(ct);
	struct vk_bundle *vk = get_vk(ct);

	if (w->base.images != NULL) {
		// Otherwise the display would wait for pictures that are still being made.
		vk_queue_lock(vk->main_queue);
		vk->vkQueueWaitIdle(vk->main_queue->queue);
		vk_queue_unlock(vk->main_queue);

		if (!w->lost) {
			release_display(w);
			log_summary(w);
		}
		// Before the textures: this kind of handle doesn't keep them.
		free_images(w);
	}
	if (w->scanout != NULL) {
		w->scanout->destroy(w->scanout);
	}
	if (w->upc != NULL) {
		u_pc_destroy(&w->upc);
	}

	free(w);
}

struct comp_target *
comp_window_direct_mswin_core_create(struct comp_compositor *c)
{
	struct comp_window_direct_mswin_core *w = U_TYPED_CALLOC(struct comp_window_direct_mswin_core);

	w->base.name = "direct_core";
	w->base.init_pre_vulkan = core_init_pre_vulkan;
	w->base.init_post_vulkan = core_init_post_vulkan;
	w->base.check_ready = core_check_ready;
	w->base.create_images = core_create_images;
	w->base.has_images = core_has_images;
	w->base.acquire = core_acquire;
	w->base.present = core_present;
	w->base.wait_for_present = core_wait_for_present;
	w->base.flush = core_flush;
	w->base.calc_frame_pacing = core_calc_frame_pacing;
	w->base.mark_timing_point = core_mark_timing_point;
	w->base.update_timings = core_update_timings;
	w->base.info_gpu = core_info_gpu;
	w->base.set_title = core_set_title;
	w->base.queue_supports_present = core_queue_supports_present;
	w->base.is_shared_presentable_image = core_is_shared_presentable_image;
	w->base.destroy = core_destroy;
	// Then the renderer calls acquire right after present, which is where the wait for the display belongs.
	w->base.wait_for_present_supported = false;
	// As the swapchain does it: rendering covers every pixel, but the last picture must never show through.
	w->base.present_load_op = VK_ATTACHMENT_LOAD_OP_CLEAR;
	w->base.c = c;

	return &w->base;
}


/*
 *
 * Factory
 *
 */

/*!
 * Only where the other direct mode has no chance: a PS VR2 that Windows lists, on a graphics card whose Vulkan driver
 * can't take displays. Everything else goes on as before, with the messages of comp_window_direct_mswin.c.
 */
static bool
detect(const struct comp_target_factory *ctf, struct comp_compositor *c)
{
	(void)ctf;

	struct mswin_headset_display headset = {0};
	if (c->xdev->name != XRT_DEVICE_PSVR2 || mswin_headset_find(&headset) != MSWIN_HEADSET_FOUND) {
		return false;
	}
	bool can_acquire = false;
	return find_gpu_before_vulkan(NULL, &headset, &can_acquire) >= 0 && !can_acquire;
}

static bool
create_target(const struct comp_target_factory *ctf, struct comp_compositor *c, struct comp_target **out_ct)
{
	(void)ctf;

	if (c->xdev->name != XRT_DEVICE_PSVR2) {
		COMP_ERROR(c, "This display output is only for the PS VR2.");
		return false;
	}
	*out_ct = comp_window_direct_mswin_core_create(c);
	return true;
}

const struct comp_target_factory comp_target_factory_direct_mswin_core = {
    .name = "Windows Direct-Mode through Windows' display functions",
    .identifier = "direct_mswin_core",
    .requires_vulkan_for_create = false,
    .is_deferred = false,
    .required_instance_version = 0,
    .required_instance_extensions = NULL,
    .required_instance_extension_count = 0,
    .optional_device_extensions = NULL,
    .optional_device_extension_count = 0,
    .detect = detect,
    .create_target = create_target,
};
