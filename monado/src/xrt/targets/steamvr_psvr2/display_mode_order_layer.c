// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Vulkan layer for SteamVR's compositor: lists the headset's wanted display mode after its other modes of the
 *         same size, so SteamVR's mode choice keeps that mode's refresh rate (119.88 Hz paced at 90, issue #10).
 *
 * SteamVR's vrcompositor (2.19.6, its display mode choice at 0x1ed090) starts from 90 Hz and writes a mode's refresh
 * rate only when a later mode of the headset's size is closer to the wanted rate than the ones before it: the first
 * such mode gets picked ("Selected mode N") without its rate being kept. The PS VR2 lists 4000x2040 at 119.88 Hz
 * before 89.91 Hz, so asking for 119.88 Hz left SteamVR pacing frames for 90 Hz on a 120 Hz panel (double images).
 * Listed after the other modes, the wanted mode is found as the closer one and its rate is kept.
 *
 * Active only inside vrcompositor and only while the driver has written the wanted rate (SteamVR drives the display,
 * not direct mode): ~/.local/state/psvr2-driverkit/steamvr-refresh-hz. Everywhere else every call passes through.
 * The driver installs the manifest (ovrn_mode_order.hpp). PSVR2_MODE_ORDER_DISABLE=1 turns the layer off.
 *
 * On X11 it also frees the headset's display when the desktop uses it as a monitor, in the call with which SteamVR takes the
 * display (comp_x11_headset.h). Wayland has another call for that. What it did goes to the driver, which logs it.
 *
 * It also fills in SteamVR's Facet renderer's two missing event queries in vrcompositor (facet_event_query.c), so
 * SteamVR's own Room View runs in driver direct mode.
 */

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include "room_view_capture.h"
#include "facet_event_query.h"
#include "renderer_fix.h"
#include "overlay_rate.h"
#include "theater_feed.h"
#ifdef PSVR2_LAYER_X11
#include "../../compositor/main/comp_x11_headset.h"
#endif

#include <math.h>
#include <stddef.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))

//! PFN_vkAcquireXlibDisplayEXT, without X11's headers.
typedef VkResult(VKAPI_PTR *pfn_acquire_xlib_display)(VkPhysicalDevice pd, void *dpy, VkDisplayKHR display);

struct inst
{
	void *key;
	VkInstance handle;
	PFN_vkGetInstanceProcAddr gipa;
	PFN_vkDestroyInstance destroy;
	PFN_vkGetDisplayModePropertiesKHR modes;
	PFN_vkGetDisplayModeProperties2KHR modes2;
	pfn_acquire_xlib_display acquire; // NULL: the extension isn't on
};

struct dev
{
	void *key;
	PFN_vkGetDeviceProcAddr gdpa;
	PFN_vkDestroyDevice destroy;
};

#define MAX_INSTANCES 16
#define MAX_DEVICES 32
static struct inst g_inst[MAX_INSTANCES];
static struct dev g_dev[MAX_DEVICES];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_active = -1;        // -1 not decided yet
static uint32_t g_wanted_mhz = 0; // the wanted refresh rate in mHz, as VkDisplayModeParametersKHR has it
static int g_logged = 0;

static void *
key_of(const void *dispatchable)
{
	return *(void *const *)dispatchable;
}

static struct inst *
find_inst(void *key)
{
	for (int i = 0; i < MAX_INSTANCES; i++) {
		if (g_inst[i].key == key) {
			return &g_inst[i];
		}
	}
	return NULL;
}

static struct dev *
find_dev(void *key)
{
	for (int i = 0; i < MAX_DEVICES; i++) {
		if (g_dev[i].key == key) {
			return &g_dev[i];
		}
	}
	return NULL;
}

/*!
 * The wanted rate's file, as the driver writes it (ovrn_mode_order.hpp mode_order_rate_path): in the home folder, as
 * the driver runs in Steam's runtime container (its own XDG_RUNTIME_DIR) and vrcompositor on the host.
 */
static void
rate_path(char *out, size_t size)
{
	const char *home = getenv("HOME");
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (home != NULL && home[0] == '/') {
		snprintf(out, size, "%s/.local/state/psvr2-driverkit/steamvr-refresh-hz", home);
	} else if (runtime != NULL && runtime[0] != '\0') {
		snprintf(out, size, "%s/psvr2-driverkit/steamvr-refresh-hz", runtime);
	} else {
		snprintf(out, size, "/tmp/psvr2-driverkit-%u/steamvr-refresh-hz", (unsigned)getuid());
	}
}

//! Decided once per process: inside vrcompositor, not turned off, and the driver wrote a wanted rate.
static int
active(void)
{
	if (g_active >= 0) {
		return g_active;
	}
	g_active = 0;
	const char *off = getenv("PSVR2_MODE_ORDER_DISABLE");
	if (off != NULL && off[0] != '\0' && strcmp(off, "0") != 0) {
		return 0;
	}
	char comm[64] = {0};
	FILE *f = fopen("/proc/self/comm", "r");
	if (f == NULL) {
		return 0;
	}
	if (fgets(comm, sizeof(comm), f) == NULL) {
		comm[0] = '\0';
	}
	fclose(f);
	comm[strcspn(comm, "\n")] = '\0';
	if (strcmp(comm, "vrcompositor") != 0) {
		return 0;
	}
	char path[512];
	rate_path(path, sizeof(path));
	f = fopen(path, "r");
	if (f == NULL) {
		return 0;
	}
	double hz = 0.0;
	const int got = fscanf(f, "%lf", &hz);
	fclose(f);
	if (got != 1 || !(hz > 1.0 && hz < 1000.0)) {
		return 0;
	}
	g_wanted_mhz = (uint32_t)lround(hz * 1000.0);
	g_active = 1;
	return 1;
}

/*!
 * For each size in the list: moves that size's mode with the wanted rate (within 0.5 Hz) behind the other modes of the
 * same size, keeping their order. Per size, as the headset lists other sizes too (1920x1080 at 119.88 Hz before
 * 4000x2040 on the PS VR2) and SteamVR looks only at the headset's. @p stride and @p offset locate each entry's
 * VkDisplayModePropertiesKHR (the 2KHR array wraps it).
 */
static void
reorder(void *array, uint32_t count, size_t stride, size_t offset)
{
	if (count < 2 || g_wanted_mhz == 0 || stride > 256) {
		return;
	}
	unsigned char *base = (unsigned char *)array;
#define PROPS(i) ((VkDisplayModePropertiesKHR *)(base + (size_t)(i)*stride + offset))
	for (uint32_t pass = 0; pass < count; pass++) {
		// The first size (in list order) whose wanted mode still has a mode of its size after it.
		int wanted = -1, last_same = -1;
		for (uint32_t i = 0; i < count && wanted < 0; i++) {
			const VkExtent2D size = PROPS(i)->parameters.visibleRegion;
			int w = -1, last = -1;
			uint32_t best = 501;
			for (uint32_t j = 0; j < count; j++) {
				const VkExtent2D s = PROPS(j)->parameters.visibleRegion;
				if (s.width != size.width || s.height != size.height) {
					continue;
				}
				last = (int)j;
				const uint32_t r = PROPS(j)->parameters.refreshRate;
				const uint32_t d = r > g_wanted_mhz ? r - g_wanted_mhz : g_wanted_mhz - r;
				if (d < best) {
					best = d;
					w = (int)j;
				}
			}
			if (w >= 0 && last > w) {
				wanted = w;
				last_same = last;
			}
		}
		if (wanted < 0) {
			break;
		}
		unsigned char tmp[256];
		const VkDisplayModeParametersKHR moved = PROPS(wanted)->parameters;
		memcpy(tmp, base + (size_t)wanted * stride, stride);
		memmove(base + (size_t)wanted * stride, base + (size_t)(wanted + 1) * stride,
		        (size_t)(last_same - wanted) * stride);
		memcpy(base + (size_t)last_same * stride, tmp, stride);
		if (g_logged < 4) {
			g_logged++;
			fprintf(stderr,
			        "PSVR2 display mode order layer: %ux%u at %.2f Hz listed after the other modes of its size (was "
			        "%d, now %d), so SteamVR keeps its refresh rate\n",
			        moved.visibleRegion.width, moved.visibleRegion.height, moved.refreshRate / 1000.0, wanted,
			        last_same);
		}
	}
#undef PROPS
}

static VKAPI_ATTR VkResult VKAPI_CALL
layer_GetDisplayModePropertiesKHR(VkPhysicalDevice pd,
                                  VkDisplayKHR display,
                                  uint32_t *count,
                                  VkDisplayModePropertiesKHR *props)
{
	pthread_mutex_lock(&g_lock);
	struct inst *in = find_inst(key_of(pd));
	PFN_vkGetDisplayModePropertiesKHR next = in != NULL ? in->modes : NULL;
	pthread_mutex_unlock(&g_lock);
	if (next == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	const VkResult r = next(pd, display, count, props);
	if (r == VK_SUCCESS && props != NULL) {
		reorder(props, *count, sizeof(*props), 0);
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
layer_GetDisplayModeProperties2KHR(VkPhysicalDevice pd,
                                   VkDisplayKHR display,
                                   uint32_t *count,
                                   VkDisplayModeProperties2KHR *props)
{
	pthread_mutex_lock(&g_lock);
	struct inst *in = find_inst(key_of(pd));
	PFN_vkGetDisplayModeProperties2KHR next = in != NULL ? in->modes2 : NULL;
	pthread_mutex_unlock(&g_lock);
	if (next == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	const VkResult r = next(pd, display, count, props);
	if (r == VK_SUCCESS && props != NULL) {
		reorder(props, *count, sizeof(*props), offsetof(VkDisplayModeProperties2KHR, displayModeProperties));
	}
	return r;
}

//! Beside the rate's file, for the driver (ovrn_mode_order.hpp mode_order_forward_log): vrcompositor's output isn't kept.
static void
log_to_driver(const char *line)
{
	fprintf(stderr, "PSVR2 display mode order layer: %s\n", line);
	char path[512];
	rate_path(path, sizeof(path));
	char *slash = strrchr(path, '/');
	if (slash == NULL || (size_t)(slash - path) + sizeof("/display.log") > sizeof(path)) {
		return;
	}
	strcpy(slash, "/display.log");
	FILE *f = fopen(path, "a");
	if (f != NULL) {
		fprintf(f, "%s\n", line);
		fclose(f);
	}
}

#ifdef PSVR2_LAYER_X11
struct take_display
{
	pfn_acquire_xlib_display next;
	VkPhysicalDevice pd;
	void *dpy;
	VkDisplayKHR display;
};

static int
take_display(void *ptr)
{
	const struct take_display *t = (const struct take_display *)ptr;
	return (int)t->next(t->pd, t->dpy, t->display);
}

static VKAPI_ATTR VkResult VKAPI_CALL
layer_AcquireXlibDisplayEXT(VkPhysicalDevice pd, void *dpy, VkDisplayKHR display)
{
	pthread_mutex_lock(&g_lock);
	struct inst *in = find_inst(key_of(pd));
	struct take_display take = {in != NULL ? in->acquire : NULL, pd, dpy, display};
	pthread_mutex_unlock(&g_lock);
	if (take.next == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	return (VkResult)x11_headset_take(NULL, take_display, &take, log_to_driver);
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL
layer_CreateInstance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc, VkInstance *out)
{
	tf_game_unpaced(log_to_driver); // only a game in theater mode (theater_feed.h)
	VkLayerInstanceCreateInfo *chain = (VkLayerInstanceCreateInfo *)info->pNext;
	while (chain != NULL && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO &&
	                          chain->function == VK_LAYER_LINK_INFO)) {
		chain = (VkLayerInstanceCreateInfo *)chain->pNext;
	}
	if (chain == NULL || chain->u.pLayerInfo == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
	PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(VK_NULL_HANDLE, "vkCreateInstance");
	if (create == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	fq_install(); // vrcompositor only, once: before any renderer draws
	rf_install(); // the same; off unless PSVR2_RENDERER_FIX=1
	const VkResult r = create(info, alloc, out);
	if (r != VK_SUCCESS) {
		return r;
	}
	pthread_mutex_lock(&g_lock);
	struct inst *slot = find_inst(NULL);
	if (slot != NULL) {
		slot->key = key_of(*out);
		slot->handle = *out;
		slot->gipa = gipa;
		slot->destroy = (PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance");
		slot->modes = (PFN_vkGetDisplayModePropertiesKHR)gipa(*out, "vkGetDisplayModePropertiesKHR");
		slot->modes2 = (PFN_vkGetDisplayModeProperties2KHR)gipa(*out, "vkGetDisplayModeProperties2KHR");
		slot->acquire = (pfn_acquire_xlib_display)gipa(*out, "vkAcquireXlibDisplayEXT");
	}
	pthread_mutex_unlock(&g_lock);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
layer_DestroyInstance(VkInstance instance, const VkAllocationCallbacks *alloc)
{
	if (instance == VK_NULL_HANDLE) {
		return;
	}
	pthread_mutex_lock(&g_lock);
	struct inst *in = find_inst(key_of(instance));
	PFN_vkDestroyInstance destroy = in != NULL ? in->destroy : NULL;
	if (in != NULL) {
		memset(in, 0, sizeof(*in));
	}
	pthread_mutex_unlock(&g_lock);
	if (destroy != NULL) {
		destroy(instance, alloc);
	}
}

// Device calls pass straight through; only the chain is kept (the loader builds one through every layer).
static VKAPI_ATTR VkResult VKAPI_CALL
layer_CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *out)
{
	VkLayerDeviceCreateInfo *chain = (VkLayerDeviceCreateInfo *)info->pNext;
	while (chain != NULL && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
	                          chain->function == VK_LAYER_LINK_INFO)) {
		chain = (VkLayerDeviceCreateInfo *)chain->pNext;
	}
	if (chain == NULL || chain->u.pLayerInfo == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	PFN_vkGetInstanceProcAddr gipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	PFN_vkGetDeviceProcAddr gdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
	chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
	// The loader's callback for dispatchable objects the layer makes itself (the capture's command buffer).
	PFN_vkSetDeviceLoaderData set_data = NULL;
	for (VkLayerDeviceCreateInfo *c = (VkLayerDeviceCreateInfo *)info->pNext; c != NULL;
	     c = (VkLayerDeviceCreateInfo *)c->pNext) {
		if (c->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && c->function == VK_LOADER_DATA_CALLBACK) {
			set_data = c->u.pfnSetDeviceLoaderData;
		}
	}
	PFN_vkCreateDevice create = (PFN_vkCreateDevice)gipa(VK_NULL_HANDLE, "vkCreateDevice");
	if (create == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	// Theater feed (theater_feed.c, vrcompositor only, while the driver has it on): the extensions for sharing GPU buffers.
	tf_game_unpaced(log_to_driver); // again: theater mode may have opened since the instance
	VkDeviceCreateInfo with = *info;
	pthread_mutex_lock(&g_lock);
	const struct inst *pi = find_inst(key_of(pd));
	const VkInstance instance = pi != NULL ? pi->handle : VK_NULL_HANDLE;
	const PFN_vkGetInstanceProcAddr inst_gipa = pi != NULL ? pi->gipa : NULL;
	pthread_mutex_unlock(&g_lock);
	const char **names = tf_device_extensions(pd, instance, inst_gipa, &with);
	const VkResult r = create(pd, &with, alloc, out);
	free(names);
	if (r != VK_SUCCESS) {
		return r;
	}
	pthread_mutex_lock(&g_lock);
	struct dev *slot = find_dev(NULL);
	if (slot != NULL) {
		slot->key = key_of(*out);
		slot->gdpa = gdpa;
		slot->destroy = (PFN_vkDestroyDevice)gdpa(*out, "vkDestroyDevice");
	}
	pthread_mutex_unlock(&g_lock);
	// Room View capture (measurement, while the driver has it on): the device's memory types for its read-back buffer.
	VkPhysicalDeviceMemoryProperties mp;
	memset(&mp, 0, sizeof(mp));
	pthread_mutex_lock(&g_lock);
	struct inst *in = find_inst(key_of(pd));
	PFN_vkGetPhysicalDeviceMemoryProperties gmp =
	    in != NULL ? (PFN_vkGetPhysicalDeviceMemoryProperties)in->gipa(in->handle, "vkGetPhysicalDeviceMemoryProperties")
	               : NULL;
	pthread_mutex_unlock(&g_lock);
	if (gmp != NULL) {
		gmp(pd, &mp);
	}
	rvc_device_created(*out, gdpa, set_data, &mp);
	tf_device_created(*out, gdpa, set_data, &mp);
	fq_device_created(*out, gdpa);
	return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL
layer_DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
	if (device == VK_NULL_HANDLE) {
		return;
	}
	pthread_mutex_lock(&g_lock);
	struct dev *d = find_dev(key_of(device));
	PFN_vkDestroyDevice destroy = d != NULL ? d->destroy : NULL;
	if (d != NULL) {
		memset(d, 0, sizeof(*d));
	}
	pthread_mutex_unlock(&g_lock);
	rvc_device_destroyed(device);
	fq_device_destroyed(device);
	tf_device_destroyed(device);
	if (destroy != NULL) {
		destroy(device, alloc);
	}
}

/*
 * The entry points are static and returned by address: an exported function referred to by name binds to the first
 * definition in the process, which in a program linked to libvulkan (monado-service) is the loader's own
 * vkGetInstanceProcAddr. The loader then called itself until the stack ran out (2026-12-03, SIGSEGV in
 * vkCreateInstance). The exported names below only forward.
 */
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
layer_GetDeviceProcAddr(VkDevice device, const char *name)
{
	if (strcmp(name, "vkGetDeviceProcAddr") == 0) {
		return (PFN_vkVoidFunction)layer_GetDeviceProcAddr;
	}
	if (strcmp(name, "vkDestroyDevice") == 0) {
		return (PFN_vkVoidFunction)layer_DestroyDevice;
	}
	PFN_vkVoidFunction inner = rvc_device_proc(device, name);
	if (inner == NULL && device != VK_NULL_HANDLE) {
		pthread_mutex_lock(&g_lock);
		struct dev *d = find_dev(key_of(device));
		PFN_vkGetDeviceProcAddr next = d != NULL ? d->gdpa : NULL;
		pthread_mutex_unlock(&g_lock);
		inner = next != NULL ? next(device, name) : NULL;
	}
	// Facet's event queries (queue submits, only once patched), in front of the capture's and the next layer's.
	const PFN_vkVoidFunction facet = fq_device_proc(device, name, inner);
	// New pictures a second per screen (overlay_rate.c, vrcompositor only): the screens' mipmap-pass labels.
	PFN_vkVoidFunction rate = ofr_device_proc(device, name, facet != NULL ? facet : inner, log_to_driver);
	// Theater feed (theater_feed.c, vrcompositor only, while the driver has it on).
	return tf_device_proc(device, name, rate, log_to_driver);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
layer_GetInstanceProcAddr(VkInstance instance, const char *name)
{
	if (strcmp(name, "vkGetInstanceProcAddr") == 0) {
		return (PFN_vkVoidFunction)layer_GetInstanceProcAddr;
	}
	if (strcmp(name, "vkCreateInstance") == 0) {
		return (PFN_vkVoidFunction)layer_CreateInstance;
	}
	if (strcmp(name, "vkDestroyInstance") == 0) {
		return (PFN_vkVoidFunction)layer_DestroyInstance;
	}
	if (strcmp(name, "vkCreateDevice") == 0) {
		return (PFN_vkVoidFunction)layer_CreateDevice;
	}
	if (strcmp(name, "vkGetDeviceProcAddr") == 0 || strcmp(name, "vkDestroyDevice") == 0) {
		return layer_GetDeviceProcAddr(VK_NULL_HANDLE, name);
	}
	if (instance != VK_NULL_HANDLE && active()) {
		if (strcmp(name, "vkGetDisplayModePropertiesKHR") == 0) {
			return (PFN_vkVoidFunction)layer_GetDisplayModePropertiesKHR;
		}
		if (strcmp(name, "vkGetDisplayModeProperties2KHR") == 0) {
			return (PFN_vkVoidFunction)layer_GetDisplayModeProperties2KHR;
		}
#ifdef PSVR2_LAYER_X11
		if (strcmp(name, "vkAcquireXlibDisplayEXT") == 0) {
			pthread_mutex_lock(&g_lock);
			struct inst *with = find_inst(key_of(instance));
			const int on = with != NULL && with->acquire != NULL;
			pthread_mutex_unlock(&g_lock);
			return on ? (PFN_vkVoidFunction)layer_AcquireXlibDisplayEXT : NULL;
		}
#endif
	}
	if (instance == VK_NULL_HANDLE) {
		return NULL;
	}
	pthread_mutex_lock(&g_lock);
	struct inst *in = find_inst(key_of(instance));
	PFN_vkGetInstanceProcAddr next = in != NULL ? in->gipa : NULL;
	pthread_mutex_unlock(&g_lock);
	// The screens' mipmap-pass labels, also when looked up through the instance (overlay_rate.c, vrcompositor only).
	return tf_instance_proc(name, ofr_instance_proc(name, next != NULL ? next(instance, name) : NULL, log_to_driver),
	                        log_to_driver);
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char *name);
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
	return layer_GetInstanceProcAddr(instance, name);
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char *name);
EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetDeviceProcAddr(VkDevice device, const char *name)
{
	return layer_GetDeviceProcAddr(device, name);
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v);

EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v)
{
	if (v == NULL || v->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	if (v->loaderLayerInterfaceVersion > 2) {
		v->loaderLayerInterfaceVersion = 2;
	}
	v->pfnGetInstanceProcAddr = layer_GetInstanceProcAddr;
	v->pfnGetDeviceProcAddr = layer_GetDeviceProcAddr;
	v->pfnGetPhysicalDeviceProcAddr = NULL;
	return VK_SUCCESS;
}
