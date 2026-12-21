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
 * In a game that's in theater mode: it isn't held to the rate of Steam's own capture. Every game is left as it is unless
 * Steam's theater screen is open for that very game (its app ID): a VR game never gets anything.
 *
 * While Steam shows a flat game on its theater screen, its overlay (gameoverlayrenderer.so, in the game) copies the game's
 * frames at 30 a second, and by default puts the game to sleep after each copy until the next one is due: the game itself
 * then draws 30 (2026-12-20, Hades: 30 whenever Steam's capture ran, 60 whenever it didn't). The overlay has its own
 * switch for that, SteamStreamingAllowGameVsync in the game's environment, read each time a capture starts: with it, it
 * copies a frame when one is due and lets the game run.
 *
 * Called for each Vulkan instance and device a program makes. Steam opens the screen first: with Hades (Proton) 6 of 6 times
 * 1 to 5 s before the game's own instance, on a window of Proton's (2026-12-20 and 21).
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
