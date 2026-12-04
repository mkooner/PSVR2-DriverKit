// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  SteamVR's Facet renderer's missing event queries, filled in from our Vulkan layer (see facet_event_query.c).
 */
#pragma once

#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

//! In vrcompositor: patches Facet's two stub slots if this SteamVR has them (once per process; safe to call again).
void
fq_install(void);

//! A device was made (the layer's vkCreateDevice): what fq needs to fence the queue.
void
fq_device_created(VkDevice device, PFN_vkGetDeviceProcAddr gdpa);

void
fq_device_destroyed(VkDevice device);

/*!
 * For the layer's vkGetDeviceProcAddr: our wrapper for @p name if fq has one (queue submits, once patched), calling
 * @p inner (what the layer would return otherwise); else NULL.
 */
PFN_vkVoidFunction
fq_device_proc(VkDevice device, const char *name, PFN_vkVoidFunction inner);

#ifdef __cplusplus
}
#endif
