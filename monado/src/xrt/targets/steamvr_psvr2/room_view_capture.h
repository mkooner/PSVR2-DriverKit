// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Room View capture (measurement only) inside the display mode order layer: see room_view_capture.c.
 */

#pragma once

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

//! Inside vrcompositor with the trigger file present (decided once per process).
int
rvc_active(void);

//! A device was created through the layer: keep the next layer's functions (@p gdpa) for the hooks.
void
rvc_device_created(VkDevice device,
                   PFN_vkGetDeviceProcAddr gdpa,
                   PFN_vkSetDeviceLoaderData set_data,
                   const VkPhysicalDeviceMemoryProperties *mp);

void
rvc_device_destroyed(VkDevice device);

//! The capture's hook for @p name, NULL when it doesn't hook it (or isn't active).
PFN_vkVoidFunction
rvc_device_proc(VkDevice device, const char *name);
