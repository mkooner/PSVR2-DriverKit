// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Direct mode for AMD and Intel without a headset or such a graphics card: stand-ins for Windows' display calls
 *         and for the Vulkan driver, which only answer what the target asks and note what it did.
 */

#pragma once

#include "main/comp_mswin_headset.h"
#include "main/comp_mswin_scanout.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct core_fake
{
	/*
	 * What the stand-ins are like. All zeros: no modes, everything else works.
	 */

	enum mswin_headset_result found;

	//! The graphics card in use has the headset's number, unless this is set.
	bool other_gpu_used;
	//! More graphics cards that Vulkan lists after the one in use, one of them the headset's with other_gpu_used.
	uint32_t other_gpus;
	//! VK_NV_acquire_winrt_display on all of them.
	bool can_acquire;
	//! The driver doesn't tell its extensions.
	bool no_extension_list;
	//! XRT_COMPOSITOR_FORCE_GPU_INDEX isn't set: the target chooses the graphics card.
	bool choose_gpu;
	//! The headset says by its EDID that it is one.
	uint8_t mark;
	//! Windows answers with an error when the display is given back.
	bool release_fails;
	//! What Windows has on the display once it was to be switched off: while it is taken, and after it was given back.
	enum mswin_headset_output output, output_afterwards;
	//! The compositor's headset isn't a PS VR2.
	bool other_headset;

	enum mswin_scanout_result check, take, set_mode, present, wait, alive;
	//! The display changes this often while it is taken, negative: always.
	int changes;
	//! The next take doesn't find the display, this often.
	int gone;
	//! Windows doesn't take a picture any more until the display is taken again, this often, negative: always. Seen by
	//! present or by the wait.
	int changes_at_present, changes_at_wait;
	//! The wait ends without the picture this often, while nothing else is wrong.
	int timeouts;

	//! The renderer's own work fails before it presents.
	bool draw_fails;
	//! Vulkan doesn't take the target's work.
	bool submit_fails;

	const struct mswin_scanout_mode *modes;
	uint32_t mode_count;
	//! What the display, Direct3D or Vulkan can't do in 10 bits.
	bool no_10_bit_mode, no_10_bit_texture, no_10_bit_vulkan, no_10_bit_apply;
	//! Vulkan can't share a Direct3D fence.
	bool no_fence;

	//! What the headset asks for.
	double refresh_hz;
	//! XRT_COMPOSITOR_DESIRED_MODE, counted from 1. 0: not set.
	int desired_mode;
	//! Renders as a colour attachment instead of with a compute shader.
	bool graphics;
	//! XRT_COMPOSITOR_LOG=debug.
	bool debug;

	//! How long the display takes to show a picture, 0: it was shown before anybody waited.
	int64_t wait_ns;
	int64_t copy_ns;

	/*
	 * What happened.
	 */

	//! One word per call, in order.
	char events[8192];

	uint32_t width, height;
	double frame_rate_hz;
	//! VkFormat.
	int format;
	uint32_t chosen_mode;
	enum mswin_scanout_format chosen_format;
	bool storage;
	//! The graphics card that the compositor was told to use, -1: none.
	int gpu;
	//! When the last wait ended.
	int64_t shown_at_ns;

	int vulkan_objects_alive;
	bool display_taken;
	/*!
	 * The textures were freed while Vulkan still used them, the renderer got one that the graphics card still copies, one
	 * was shown that wasn't handed over, or anything else was used that wasn't there.
	 */
	bool wrong;
};

//! Creates the target and starts it, as the compositor does. Then core_fake_close must follow, whatever it returns.
bool
core_fake_open(struct core_fake *fake);

//! One picture, with the calls that comp_renderer_draw makes. False if the target wasn't ready for one.
bool
core_fake_draw(struct core_fake *fake);

//! When the target wants the next picture to be presented.
int64_t
core_fake_predict(void);

void
core_fake_close(struct core_fake *fake);

//! comp_window_direct_mswin_core_find_gpu, for the headset of core_fake_open.
int
core_fake_find_gpu(struct core_fake *fake, bool *out_can_acquire);

//! comp_window_direct_mswin_choose_gpu, for the headset of core_fake_open. The other direct mode's part of it.
void
core_fake_choose_gpu(struct core_fake *fake);

//! Whether this way is chosen without a setting: the factory's detect, with these graphics cards.
bool
core_fake_detect(struct core_fake *fake);

#ifdef __cplusplus
}
#endif
