// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The headset's 640x640 camera pictures (camera mode 0xa).
 *
 * Mode 0xa sends all four cameras, two to a transfer side by side after a 256 byte header, the bottom and the top pair in
 * turn (both taken at one moment). The headset has straightened them: no lens distortion, a plain pinhole picture with
 * the focal length and centre below (in every calibration block, at 0x7b8), 85 degrees wide and high. The camera's lens
 * model doesn't apply to them, and they don't look where the camera does:
 *
 * The two bottom ones look the same way, straight ahead and 15 degrees down: the block's rotations at 0x6f0 and 0x7dc
 * turn the cameras there. A picture published by the driver's author (https://aus.social/@thaytan/110741059835472777,
 * "rectilinear corrected stereo 640x640") has the same things on the same rows in both, as that needs.
 *
 * The top ones look about 60 degrees to the sides. How exactly isn't in the block: psvr2_top_turn.h measures it.
 *
 * "Straight axes" below: the bottom pictures' x right, y down, z forward.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PSVR2_SMALL_SIDE 640          //!< A picture's width and height.
#define PSVR2_SMALL_FOCAL 349.21872f  //!< Pixels.
#define PSVR2_SMALL_CENTRE 319.5f     //!< Pixels, both ways.
#define PSVR2_SMALL_DOWN_DEG 15.0f    //!< How far below the head's straight ahead the bottom pictures look.

//! Whether the transfer with this header has the top pair.
static inline bool
psvr2_small_is_top(const uint8_t *header)
{
	return (header[0x10] & 1) != 0;
}

//! Where a direction in a picture's own axes (x right, y down, z forward) is in it; false behind it.
static inline bool
psvr2_small_project(const float d[3], float *u, float *v)
{
	if (d[2] <= 0.05f) {
		return false;
	}
	*u = PSVR2_SMALL_FOCAL * d[0] / d[2] + PSVR2_SMALL_CENTRE;
	*v = PSVR2_SMALL_FOCAL * d[1] / d[2] + PSVR2_SMALL_CENTRE;
	return true;
}
