// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A render size of its own for an app, and the apps seen so far.
 * @ingroup ipc_server
 *
 * Two files in the config dir ($XDG_CONFIG_HOME/monado or ~/.config/monado), one writer each:
 *
 * - app_render_sizes.json, written by a settings program (DriverKit), read every time an app asks for its size:
 *   {"version": 1, "apps": [{"name": "The Wind Waker HD", "percent": 70}]}
 * - apps_seen.json, written by the service when an app starts a session (overlays aren't listed), so that program can
 *   offer them: {"version": 1, "apps": [{"name": "The Wind Waker HD", "last_seen": 1766190000}]}, last_seen in Unix time.
 *
 * The name is the one the app gives OpenXR, compared as it is. The percent is of the display's size, as
 * XRT_COMPOSITOR_SCALE_PERCENTAGE and xrt_multi_compositor_control::set_render_scale, and goes before both.
 */

#pragma once

#include "xrt/xrt_compositor.h"
#include "xrt/xrt_device.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IPC_APP_SIZES_FILE "app_render_sizes.json"
#define IPC_APPS_SEEN_FILE "apps_seen.json"

//! So many apps are kept in apps_seen.json, the latest ones.
#define IPC_APPS_SEEN_MAX 200

/*!
 * The render size of its own for the app named @p name, XRT_RENDER_SCALE_PERCENT_MIN to XRT_RENDER_SCALE_PERCENT_MAX.
 * False if it has none (or not one in that range).
 */
bool
ipc_app_sizes_get(const char *name, uint32_t *out_percent);

/*!
 * Puts the size of its own of the app named @p name, if it has one, in @p view_config: @p percent of @p head's display,
 * at most the config's max. True with @p out_percent if it did.
 */
bool
ipc_app_sizes_apply(const char *name,
                    const struct xrt_device *head,
                    struct xrt_view_config *view_config,
                    uint32_t *out_percent);

/*!
 * Notes the app named @p name in apps_seen.json. One at a time (the caller's lock).
 */
void
ipc_app_sizes_note_seen(const char *name, int64_t unix_time_s);

#ifdef __cplusplus
}
#endif
