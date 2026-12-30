// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief A Vulkan layer for Windows Vulkan games (pcvr.sh puts it in for each of them).
 *
 * Some programs stop with "Required feature is not supported" because they ask for the feature
 * shaderStorageImageMultisample, which MoltenVK doesn't have, although none of their shaders uses it. This layer
 * reports the feature as there and takes it out again when the device is made. The price, accepted by the owner on
 * 2026-12-29: a game that really uses the feature starts and draws wrongly, instead of refusing to start.
 */
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#define EXPORT __attribute__((visibility("default")))

static PFN_vkGetInstanceProcAddr next_gipa;
static PFN_vkGetDeviceProcAddr next_gdpa;

/*
 * A program may have more than one instance, one after the other or at once. An instance and its physical devices start
 * with the same pointer, the loader's table.
 */
#define MAX_INSTANCES 64
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static VkInstance instances[MAX_INSTANCES];

static void *
key_of(const void *handle)
{
	return *(void *const *)handle;
}

static VkInstance
instance_of(VkPhysicalDevice dev)
{
	VkInstance found = VK_NULL_HANDLE;
	pthread_mutex_lock(&lock);
	for (size_t i = 0; i < MAX_INSTANCES && !found; i++) {
		if (instances[i] && key_of(instances[i]) == key_of(dev)) {
			found = instances[i];
		}
	}
	pthread_mutex_unlock(&lock);
	return found;
}

//! Puts @p now where @p before is.
static bool
swap_instance(VkInstance before, VkInstance now)
{
	bool done = false;
	pthread_mutex_lock(&lock);
	for (size_t i = 0; i < MAX_INSTANCES && !done; i++) {
		if (instances[i] == before) {
			instances[i] = now;
			done = true;
		}
	}
	pthread_mutex_unlock(&lock);
	return done;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_instance(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc, VkInstance *out)
{
	VkLayerInstanceCreateInfo *link = (VkLayerInstanceCreateInfo *)info->pNext;
	while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO)) {
		link = (VkLayerInstanceCreateInfo *)link->pNext;
	}
	if (!link) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	link->u.pLayerInfo = link->u.pLayerInfo->pNext;
	VkResult r = ((PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance"))(info, alloc, out);
	if (r == VK_SUCCESS) {
		next_gipa = gipa;
		if (!swap_instance(VK_NULL_HANDLE, *out)) {
			((PFN_vkDestroyInstance)gipa(*out, "vkDestroyInstance"))(*out, alloc);
			*out = VK_NULL_HANDLE;
			return VK_ERROR_OUT_OF_HOST_MEMORY;
		}
	}
	return r;
}

static VKAPI_ATTR void VKAPI_CALL
destroy_instance(VkInstance inst, const VkAllocationCallbacks *alloc)
{
	if (!inst) {
		return;
	}
	PFN_vkDestroyInstance next = (PFN_vkDestroyInstance)next_gipa(inst, "vkDestroyInstance");
	swap_instance(inst, VK_NULL_HANDLE);
	next(inst, alloc);
}

static VKAPI_ATTR void VKAPI_CALL
get_features(VkPhysicalDevice dev, VkPhysicalDeviceFeatures *f)
{
	((PFN_vkGetPhysicalDeviceFeatures)next_gipa(instance_of(dev), "vkGetPhysicalDeviceFeatures"))(dev, f);
	f->shaderStorageImageMultisample = VK_TRUE;
}

static VKAPI_ATTR void VKAPI_CALL
get_features2(VkPhysicalDevice dev, VkPhysicalDeviceFeatures2 *f)
{
	VkInstance inst = instance_of(dev);
	PFN_vkGetPhysicalDeviceFeatures2 next =
	    (PFN_vkGetPhysicalDeviceFeatures2)next_gipa(inst, "vkGetPhysicalDeviceFeatures2");
	if (!next) {
		next = (PFN_vkGetPhysicalDeviceFeatures2)next_gipa(inst, "vkGetPhysicalDeviceFeatures2KHR");
	}
	next(dev, f);
	f->features.shaderStorageImageMultisample = VK_TRUE;
}

static VKAPI_ATTR VkResult VKAPI_CALL
create_device(VkPhysicalDevice dev, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *out)
{
	VkLayerDeviceCreateInfo *link = NULL;
	VkPhysicalDeviceFeatures2 *f2 = NULL;
	for (VkBaseOutStructure *s = (VkBaseOutStructure *)info->pNext; s; s = s->pNext) {
		if (s->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO &&
		    ((VkLayerDeviceCreateInfo *)s)->function == VK_LAYER_LINK_INFO && !link) {
			link = (VkLayerDeviceCreateInfo *)s;
		} else if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
			f2 = (VkPhysicalDeviceFeatures2 *)s;
		}
	}
	if (!link) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	PFN_vkGetInstanceProcAddr gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
	PFN_vkGetDeviceProcAddr gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
	link->u.pLayerInfo = link->u.pLayerInfo->pNext;

	VkDeviceCreateInfo ci = *info;
	VkPhysicalDeviceFeatures f;
	if (ci.pEnabledFeatures) {
		f = *ci.pEnabledFeatures;
		f.shaderStorageImageMultisample = VK_FALSE;
		ci.pEnabledFeatures = &f;
	}
	VkBool32 asked = VK_FALSE;
	if (f2) { // the program's own list: as it was afterwards
		asked = f2->features.shaderStorageImageMultisample;
		f2->features.shaderStorageImageMultisample = VK_FALSE;
	}
	VkResult r = ((PFN_vkCreateDevice)gipa(instance_of(dev), "vkCreateDevice"))(dev, &ci, alloc, out);
	if (f2) {
		f2->features.shaderStorageImageMultisample = asked;
	}
	if (r == VK_SUCCESS) {
		next_gdpa = gdpa;
	}
	return r;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
layer_gdpa(VkDevice dev, const char *name)
{
	if (!strcmp(name, "vkGetDeviceProcAddr")) {
		return (PFN_vkVoidFunction)layer_gdpa;
	}
	return next_gdpa ? next_gdpa(dev, name) : NULL;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
layer_gipa(VkInstance inst, const char *name)
{
	static const struct
	{
		const char *name;
		PFN_vkVoidFunction fn;
	} ours[] = {
	    {"vkGetInstanceProcAddr", (PFN_vkVoidFunction)layer_gipa},
	    {"vkGetDeviceProcAddr", (PFN_vkVoidFunction)layer_gdpa},
	    {"vkCreateInstance", (PFN_vkVoidFunction)create_instance},
	    {"vkDestroyInstance", (PFN_vkVoidFunction)destroy_instance},
	    {"vkCreateDevice", (PFN_vkVoidFunction)create_device},
	    {"vkGetPhysicalDeviceFeatures", (PFN_vkVoidFunction)get_features},
	    {"vkGetPhysicalDeviceFeatures2", (PFN_vkVoidFunction)get_features2},
	    {"vkGetPhysicalDeviceFeatures2KHR", (PFN_vkVoidFunction)get_features2},
	};
	for (size_t i = 0; i < sizeof(ours) / sizeof(ours[0]); i++) {
		if (!strcmp(name, ours[i].name)) {
			return ours[i].fn;
		}
	}
	return next_gipa ? next_gipa(inst, name) : NULL;
}

EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v)
{
	if (v->loaderLayerInterfaceVersion > 2) {
		v->loaderLayerInterfaceVersion = 2;
	}
	v->pfnGetInstanceProcAddr = layer_gipa;
	v->pfnGetDeviceProcAddr = layer_gdpa;
	v->pfnGetPhysicalDeviceProcAddr = NULL;
	return VK_SUCCESS;
}
