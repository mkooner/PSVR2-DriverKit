// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// A program linked to libvulkan (as monado-service is) creating an instance with the layer loaded as an implicit
// layer: the first layer version crashed here (its exported vkGetInstanceProcAddr bound to the loader's, which then
// recursed until the stack ran out, 2026-12-03). Run by run.sh.
#include <vulkan/vulkan.h>
#include <stdio.h>
int
main(void)
{
	VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	VkInstance i;
	VkResult r = vkCreateInstance(&ci, NULL, &i);
	printf("vkCreateInstance %d\n", r);
	if (r == VK_SUCCESS) {
		vkDestroyInstance(i, NULL);
	}
	return r == VK_SUCCESS ? 0 : 1;
}
