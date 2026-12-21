// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Theater feed: SteamVR's theater screen (a Steam overlay, e.g. valve.steam.desktopgame.<appid>) shown with
 *         our own capture of the game window at the game's rate, in vrcompositor, by the display mode order layer.
 */
#pragma once

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*tf_log_fn)(const char *line);

/*!
 * Wraps @p name's function @p inner for @p device when the theater feed needs it, else returns @p inner. Only inside
 * vrcompositor and only while ~/.local/state/psvr2-driverkit/theater-feed exists (written by the
 * driver at its start; first line: the start of the screen's overlay key).
 */
PFN_vkVoidFunction
tf_device_proc(VkDevice device, const char *name, PFN_vkVoidFunction inner, tf_log_fn log);

//! A device the compositor created: the next layer's functions for our own command buffers.
void
tf_device_created(VkDevice device,
                  PFN_vkGetDeviceProcAddr gdpa,
                  PFN_vkSetDeviceLoaderData set_data,
                  const VkPhysicalDeviceMemoryProperties *mp);

/*!
 * In a game Steam started, before its first Vulkan instance: the game isn't held to the rate of Steam's own capture.
 *
 * While Steam shows a flat game on its theater screen, its overlay (gameoverlayrenderer.so, in the game) copies the game's
 * frames at 30 a second, and by default puts the game to sleep after each copy until the next one is due: the game itself
 * then draws 30 (2026-12-20, Hades: 30 whenever Steam's capture ran, 60 whenever it didn't). The overlay has its own
 * switch for that, SteamStreamingAllowGameVsync in the game's environment, read each time a capture starts: with it, it
 * copies a frame when one is due and lets the game run. Set here, only while the driver has the feature on, and only when the
 * environment doesn't have it. Every other process: nothing.
 */
void
tf_game_unpaced(tf_log_fn log);

/*!
 * Before the compositor's device is made on @p pd: the extensions for sharing GPU buffers, added to @p info where the GPU
 * has them and the compositor didn't ask for them. Returns the list @p info then points at (free it after vkCreateDevice);
 * NULL when nothing changed (every program but vrcompositor with the feed on).
 */
const char **
tf_device_extensions(VkPhysicalDevice pd, VkInstance instance, PFN_vkGetInstanceProcAddr gipa, VkDeviceCreateInfo *info);

//! Before that device is destroyed: everything of ours on it.
void
tf_device_destroyed(VkDevice device);

//! Whether the compositor's device needs the GPU buffer import extensions (feed on, in vrcompositor).
int
tf_wants_import(void);

//! The same for functions looked up through the instance.
PFN_vkVoidFunction
tf_instance_proc(const char *name, PFN_vkVoidFunction inner, tf_log_fn log);

#ifdef __cplusplus
}
#endif
