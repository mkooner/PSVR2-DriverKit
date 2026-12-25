// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode without a headset or a graphics card: a Vulkan driver that only answers what the target asks.
 */

#pragma once

#include "main/comp_mswin_headset.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct fake_mode
{
	uint32_t width, height, refresh_mhz;
};

struct fake_driver
{
	//! VK_NV_acquire_winrt_display.
	bool has_extension;
	uint8_t luid[8];
	//! The only output it has a display for.
	uint32_t target_id;
	//! How often taking the display fails first, negative: always.
	int busy;
	//! Fails with VK_ERROR_UNKNOWN instead of VK_ERROR_INITIALIZATION_FAILED.
	bool busy_unknown;
	//! More graphics cards that Vulkan lists after the one in use, with luid[0] one higher each.
	uint32_t other_gpus;
	bool no_planes;
	bool surface_fails;

	const struct fake_mode *modes;
	uint32_t mode_count;
	//! What the headset asks for.
	double refresh_hz;

	// What happened.
	uint32_t asked_target_id;
	int acquire_calls;
	//! Index into modes, -1: no surface was made.
	int chosen_mode;
	uint32_t surface_width, surface_height;
	double frame_rate_hz;
	int surfaces_alive;
	int release_calls;
	//! The display was given back while there still was a surface on it, or a display that wasn't taken.
	bool released_wrongly;
};

//! comp_window_direct_mswin_take, true if the target has the display afterwards.
bool
fake_take(struct fake_driver *driver, const struct mswin_headset_display *headset);

//! comp_window_direct_create_surface for the PS VR2's 4000x2040.
bool
fake_create_surface(struct fake_driver *driver);

/*!
 * The whole target without looking for a display: made, init_post_vulkan, destroyed. Its headset is all zeros, so the
 * driver's luid and target_id must be too.
 *
 * @return what init_post_vulkan did.
 */
bool
fake_run_target(struct fake_driver *driver);

#ifdef __cplusplus
}
#endif
