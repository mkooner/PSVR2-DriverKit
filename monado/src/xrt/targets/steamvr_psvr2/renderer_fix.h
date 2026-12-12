// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  SteamVR's Vulkan renderer releasing panel textures twice, repaired in the running compositor
 *         (renderer_fix.c).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * In vrcompositor, only with PSVR2_RENDERER_FIX=1 (off by default: SteamVR 2.19.7 has its own fix): repairs the renderer
 * if it is the build this knows (once per process; safe to call again).
 */
void
rf_install(void);

/*!
 * The repair itself, on the compositor image loaded at @p base with its code at [@p text, @p text + @p size).
 * False with the reason in @p why when nothing was changed: another build, or its code couldn't be changed.
 */
bool
rf_install_at(uintptr_t base, uintptr_t text, size_t size, const char **why);

#ifdef __cplusplus
}
#endif
