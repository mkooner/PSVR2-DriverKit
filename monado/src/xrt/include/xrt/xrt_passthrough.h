// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A headset's cameras as the background of a frame (environment blend mode alpha blend).
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt/xrt_defines.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xrt_space_overseer;

//! What the main compositor draws below all layers.
enum xrt_background
{
	XRT_BACKGROUND_NONE = 0,
	//! The headset's cameras; black until there's a picture.
	XRT_BACKGROUND_CAMERA,
	//! The headset's cameras; the sky until there's a picture.
	XRT_BACKGROUND_CAMERA_OR_SKY,
	//! The sky and the terrace.
	XRT_BACKGROUND_SKY,
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	//! The headset's cameras behind an app that asked for them, in colour if there is one.
	XRT_BACKGROUND_CAMERA_MIXED,
#endif
};

/*!
 * One picture pair, each eye's an equirectangular image around its camera's direction. Only valid during the sink's
 * call.
 */
struct xrt_passthrough_frame
{
	//! Grey, linear light, 16 bit, both eyes side by side (2 * width pixels per row), no padding. With recolor NULL
	//! when @ref xrt_passthrough_source::raw_only was set.
	const uint16_t *pixels;
	//! One eye's image.
	uint32_t width, height;
	//! Angles the image covers, centred on the camera's direction, radians.
	float horizontal_angle, vertical_angle;
	//! The cameras at the exposure, in the headset's tracking origin, OpenXR axes: left, right.
	struct xrt_pose poses[2];
	int64_t exposure_ns;

	/*!
	 * The cameras' own pictures, where there are any (NULL: not): grey, 8 bit, raw_stride pixels per row, raw_size rows of
	 * raw_size pixels. And where in them the image's directions are: lens_size x lens_size pixel positions (x, y), from
	 * the image's first edge to its last; below -1000: not in the picture. They stay where they are, lens doesn't change.
	 */
	const uint8_t *raw[2];
	const float *lens[2];
	uint32_t raw_stride, raw_size, lens_size;
};

typedef void (*xrt_passthrough_sink_t)(void *user, const struct xrt_passthrough_frame *frame);

/*!
 * @interface xrt_passthrough_source
 *
 * On the headset's @ref xrt_hmd_parts, only in the process that owns the headset (never with a client).
 */
struct xrt_passthrough_source
{
	//! Where the floor is asked for, NULL: not known. Set when the system is put together.
	struct xrt_space_overseer *xso;

	/*!
	 * Without WayVR too: the sky whenever no app is shown (frames are then drawn with no client at all), and the button
	 * as with WayVR. Set before the compositor is made; only monado-service on Windows does, where there's no WayVR.
	 */
	bool without_wayvr;

	//! Exposure of the newest picture that can be shown, 0: none yet. Atomic, set by who shows them.
	int64_t shown_exposure_ns;

#ifdef XRT_FEATURE_RECOLOR_CAMERA
	//! Atomic, set by who shows them: the next picture needn't be straightened, only raw and lens are used.
	bool raw_only;
#endif

	/*!
	 * Where pictures go (on a thread of the source's), NULL for nowhere. When this returns no call with the
	 * previous sink is under way.
	 */
	void (*set_sink)(struct xrt_passthrough_source *src, xrt_passthrough_sink_t sink, void *user);

	//! Pictures are wanted: call for every frame that shows them. The cameras stop a while after the last call.
	void (*keep_alive)(struct xrt_passthrough_source *src);

	//! How many times the headset's passthrough button was pressed so far (wraps).
	uint32_t (*get_button_presses)(struct xrt_passthrough_source *src);

	//! Both controllers' sticks are pressed in right now. NULL: not known.
	bool (*get_sticks_held)(struct xrt_passthrough_source *src);

	//! Atomic: the user re-centered, so the middle and forward are theirs.
	bool recentered;
};

#ifdef __cplusplus
}
#endif
