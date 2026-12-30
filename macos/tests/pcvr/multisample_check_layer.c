// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief TEST ONLY: a Vulkan layer for the Windows program openxr-vulkan-example under Wine.
 *
 * That program stops with "Required feature is not supported: shaderStorageImageMultisample", which
 * MoltenVK doesn't have, although none of its shaders uses it. This layer reports the feature as
 * there and takes it out again when the device is made. A program that really uses the feature
 * would draw wrongly with it, so it must never ship.
 */
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#define EXPORT __attribute__((visibility("default")))

static PFN_vkGetInstanceProcAddr next_gipa;
static PFN_vkGetDeviceProcAddr next_gdpa;
static VkInstance the_instance;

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
		the_instance = *out;
	}
	return r;
}

static VKAPI_ATTR void VKAPI_CALL
get_features(VkPhysicalDevice dev, VkPhysicalDeviceFeatures *f)
{
	((PFN_vkGetPhysicalDeviceFeatures)next_gipa(the_instance, "vkGetPhysicalDeviceFeatures"))(dev, f);
	f->shaderStorageImageMultisample = VK_TRUE;
}

static VKAPI_ATTR void VKAPI_CALL
get_features2(VkPhysicalDevice dev, VkPhysicalDeviceFeatures2 *f)
{
	PFN_vkGetPhysicalDeviceFeatures2 next =
	    (PFN_vkGetPhysicalDeviceFeatures2)next_gipa(the_instance, "vkGetPhysicalDeviceFeatures2");
	if (!next) {
		next = (PFN_vkGetPhysicalDeviceFeatures2)next_gipa(the_instance, "vkGetPhysicalDeviceFeatures2KHR");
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
	if (f2) {
		f2->features.shaderStorageImageMultisample = VK_FALSE;
	}
	VkResult r = ((PFN_vkCreateDevice)gipa(the_instance, "vkCreateDevice"))(dev, &ci, alloc, out);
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
