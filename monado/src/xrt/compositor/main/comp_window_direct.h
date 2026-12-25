// Copyright 2019, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Common direct mode window code header.
 * @author Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup comp_main
 */

#pragma once

#include "main/comp_window.h"

#ifdef XRT_HAVE_WINRT
#include "main/comp_mswin_headset.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif


VkResult
comp_window_direct_create_surface(struct comp_target_swapchain *cts,
                                  VkDisplayKHR display,
                                  uint32_t width,
                                  uint32_t height);

#ifdef VK_USE_PLATFORM_XLIB_XRANDR_EXT

int
comp_window_direct_connect(struct comp_target_swapchain *cts, Display **dpy);

VkResult
comp_window_direct_acquire_xlib_display(struct comp_target_swapchain *cts, Display *dpy, VkDisplayKHR display);

bool
comp_window_direct_init_swapchain(
    struct comp_target_swapchain *cts, Display *dpy, VkDisplayKHR display, uint32_t width, uint32_t height);

#endif

#ifdef XRT_HAVE_WINRT

/*!
 * Looks for the PS VR2's display, with the same words in the log whichever way it is used then. Logs why if there is none.
 */
bool
comp_window_direct_mswin_find(struct comp_compositor *c, struct mswin_headset_display *out_headset);

//! Logs that the desktop has @p headset, and what can be done about it.
void
comp_window_direct_mswin_log_on_desktop(struct comp_compositor *c, const struct mswin_headset_display *headset);

//! Logs what became of the graphics card's output to the PS VR2 once this service was done with it.
void
comp_window_direct_mswin_log_output(struct comp_compositor *c, enum mswin_headset_output output);

/*!
 * Has the compositor use the graphics card that @p headset is plugged into, unless the user has chosen one. Before there
 * is Vulkan. Logs what that card's driver offers.
 */
void
comp_window_direct_mswin_choose_gpu(struct comp_compositor *c, const struct mswin_headset_display *headset);

/*!
 * Takes @p headset, found with mswin_headset_find, for this process and sets it as the target's display. Logs why if it
 * can't.
 */
bool
comp_window_direct_mswin_take(struct comp_target_swapchain *cts, const struct mswin_headset_display *headset);

/*!
 * Looks for the graphics card that @p headset is plugged into among those that Vulkan lists.
 *
 * @param[out] out_can_acquire Whether its driver can take displays (VK_NV_acquire_winrt_display).
 * @return its index, as in XRT_COMPOSITOR_FORCE_GPU_INDEX, or -1: not listed, or its driver didn't tell what it can do.
 */
int
comp_window_direct_mswin_core_find_gpu(struct vk_bundle *vk,
                                       const struct mswin_headset_display *headset,
                                       bool *out_can_acquire);

typedef int (*comp_window_direct_mswin_core_look_fn)(const struct mswin_headset_display *headset,
                                                     bool *out_can_acquire);

//! For tests: called instead of asking the real Vulkan driver before the compositor has its own. NULL: asks it again.
void
comp_window_direct_mswin_core_replace_look(comp_window_direct_mswin_core_look_fn look);

#endif


#ifdef __cplusplus
}
#endif
