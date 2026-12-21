// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  How many new pictures a second each screen in SteamVR gets (flat games, the dashboard), counted in
 *         vrcompositor by the display mode order layer.
 */
#pragma once

#include <vulkan/vulkan.h>

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Where the counts go (one line every few seconds); the layer's log for the driver.
typedef void (*ofr_log_fn)(const char *line);

/*!
 * Wraps @p name's function @p inner for @p device when it's one the counter needs (the debug labels SteamVR's
 * compositor puts on each screen's mipmap pass), else returns @p inner. Only inside vrcompositor; elsewhere always
 * @p inner.
 */
PFN_vkVoidFunction
ofr_device_proc(VkDevice device, const char *name, PFN_vkVoidFunction inner, ofr_log_fn log);

//! The same for the label calls when the compositor gets them through vkGetInstanceProcAddr.
PFN_vkVoidFunction
ofr_instance_proc(const char *name, PFN_vkVoidFunction inner, ofr_log_fn log);

//! The counter's state for tests: forget everything, and decide again whether this is vrcompositor.
void
ofr_reset_for_tests(void);

//! Tests: the clock the counter reads (0: the real one).
void
ofr_set_time_for_tests(int64_t now_ns);

#ifdef __cplusplus
}
#endif
