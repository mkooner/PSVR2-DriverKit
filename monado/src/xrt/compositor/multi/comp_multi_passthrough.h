// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Which background a frame gets, and the headset button's passthrough switch (WayVR only).
 * @ingroup comp_multi
 */

#pragma once

#include "xrt/xrt_passthrough.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! What this frame's clients ask for.
struct comp_multi_passthrough_input
{
	//! A headset with cameras.
	bool have_source;
	//! WayVR's overlay is shown and asks for alpha blending (its "Enable passthrough" setting is on), or the source
	//! doesn't need it (xrt_passthrough_source::without_wayvr).
	bool wayvr;
	//! An app (not an overlay) is shown.
	bool app;
	//! The frame's environment blend mode is alpha blend.
	bool alpha_blend;
	//! There's a camera picture to show, and it's new (comp_multi_passthrough_is_fresh).
	bool have_picture;
	//! xrt_passthrough_source::get_button_presses
	uint32_t presses;
};

struct comp_multi_passthrough_output
{
	enum xrt_background background;
	//! Leave out the apps' layers, the room takes their place.
	bool hide_apps;
	//! Cameras on, though this frame doesn't show them yet.
	bool want_camera;
};

//! Less than what the main compositor takes as too old, so what's fresh here is still shown there.
#define COMP_MULTI_PASSTHROUGH_FRESH_NS (400LL * 1000 * 1000)

static inline bool
comp_multi_passthrough_is_fresh(int64_t now_ns, int64_t exposure_ns)
{
	return exposure_ns != 0 && now_ns - exposure_ns < COMP_MULTI_PASSTHROUGH_FRESH_NS;
}

//! Zero initialised is the start state.
struct comp_multi_passthrough
{
	uint32_t last_presses;
	//! With no app: the room instead of the sky. The cameras are only shown once the button was pressed.
	bool room;
	//! With an app: the room instead of it. Off again when the app goes.
	bool room_over_app;
};

static inline struct comp_multi_passthrough_output
comp_multi_passthrough_update(struct comp_multi_passthrough *p, const struct comp_multi_passthrough_input *in)
{
	struct comp_multi_passthrough_output out = {XRT_BACKGROUND_NONE, false, false};

	// Presses while WayVR isn't there don't count later.
	const uint32_t presses = in->presses - p->last_presses;
	p->last_presses = in->presses;

	if (!in->have_source) {
		return out;
	}
	if (!in->app && in->wayvr && p->room_over_app) {
		p->room = true; // the app ended under the room: still the room
	}
	if (!in->app || !in->wayvr) {
		p->room_over_app = false;
	}
	if (!in->wayvr) {
		// Any app that asks for it, without WayVR.
		out.background = in->alpha_blend ? XRT_BACKGROUND_CAMERA : XRT_BACKGROUND_NONE;
		return out;
	}

	if ((presses & 1) != 0) {
		if (in->app) {
			p->room_over_app = !p->room_over_app;
		} else {
			p->room = !p->room;
		}
	}

	if (!in->app) {
		out.background = p->room ? XRT_BACKGROUND_CAMERA_OR_SKY : XRT_BACKGROUND_SKY;
	} else if (p->room_over_app && in->have_picture) {
		out.background = XRT_BACKGROUND_CAMERA;
		out.hide_apps = true;
	} else {
		// Also until the room's first picture, and if the cameras stop: the app rather than nothing in its place.
		out.background = in->alpha_blend ? XRT_BACKGROUND_CAMERA : XRT_BACKGROUND_NONE;
		out.want_camera = p->room_over_app;
	}
	return out;
}

//! Both sticks held this long in the waiting area: re-center.
#define COMP_MULTI_RECENTER_HOLD_NS (1000LL * 1000 * 1000)

//! Zero initialised is the start state.
struct comp_multi_recenter
{
	int64_t since_ns; //!< Held since, 0: not held.
	bool done;        //!< Re-centered: only again once let go.
};

/*!
 * Whether to re-center now; set @ref comp_multi_recenter::done once that worked. @p waiting: no app is shown. Sticks that
 * were already held when the app went don't count until they were let go.
 */
static inline bool
comp_multi_recenter_update(struct comp_multi_recenter *r, bool waiting, bool held, int64_t now_ns)
{
	if (!waiting) {
		r->since_ns = 0;
		r->done = true;
		return false;
	}
	if (!held) {
		r->since_ns = 0;
		r->done = false;
		return false;
	}
	if (r->since_ns == 0) {
		r->since_ns = now_ns;
	}
	return !r->done && now_ns - r->since_ns >= COMP_MULTI_RECENTER_HOLD_NS;
}

/*!
 * Whether the hands and controllers (is_models) are shown: over WayVR and what's behind it, not in apps and not over the
 * room, where the real ones are seen. @p wayvr: its overlay is shown, whatever its passthrough setting, or the source doesn't
 * need it (xrt_passthrough_source::without_wayvr).
 */
static inline bool
comp_multi_models_shown(bool wayvr, const struct comp_multi_passthrough_input *in, enum xrt_background background)
{
	const bool room = background == XRT_BACKGROUND_CAMERA ||
	                  (background == XRT_BACKGROUND_CAMERA_OR_SKY && in->have_picture);
	return wayvr && !in->app && !room;
}

#ifdef __cplusplus
}
#endif
