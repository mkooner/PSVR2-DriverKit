// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Which way the cameras' 640x640 pictures look, measured from the pictures themselves.
 *
 * Each top picture overlaps the bottom one of its side by about 20 degrees. Things seen by both bottom cameras have a known
 * distance, so where the top camera should see them is known but for the picture's turn: that is what's fitted.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PSVR2_TOP_TURN_MAX 600

//! What's been matched so far for one side (0 left, 1 right). Zero it and set the guess to start.
struct psvr2_top_turn
{
	float guess[9];                       //!< where to look: within 6 degrees of the result, row major as that
	int n;                                //!< matches, the oldest replaced once full
	uint32_t total;                       //!< matches ever
	float want[PSVR2_TOP_TURN_MAX][3];    //!< direction from the top camera, straight axes
	float seen[PSVR2_TOP_TURN_MAX][3];    //!< direction in the top picture's own axes
	uint32_t moments, tried, deep;        //!< pictures, places looked at, places with a distance
	int inliers;                          //!< of the last fit
	float halves_deg;                     //!< the last fit's two halves apart
	float turn[9];                        //!< the result: top picture's axes -> straight axes, row major
	bool done;
};

//! Roughly how the pictures look (fitted on one headset 2026-12-02, a few degrees): where the search starts.
extern const float psvr2_top_turn_guess[2][9];

/*!
 * Add one moment's pictures. @p bottom is the bottom pair without its header, @p top the first pixel of this side's top picture
 * (as many bytes a row), @p pos the four cameras' positions in
 * straight axes (m; bottom left, bottom right, top left, top right). @p look is the two bottom pictures' own turns, picture axes ->
 * straight axes (psvr2_bottom_turn_add); NULL: they are straight. True once the turn is known.
 */
bool
psvr2_top_turn_add(struct psvr2_top_turn *t, int side, const uint8_t *bottom, const uint8_t *top, const float pos[4][3], const float look[2][9]);

//! Where a direction in straight axes (x right, y down, z forward) is in a camera's full-size picture; false outside it.
typedef bool (*psvr2_turn_where)(const void *ctx, const float d[3], float *u, float *v);

/*!
 * The same for a bottom camera: its 640x640 picture @p small against its own full-size one, taken just before or after and as
 * the camera's lens has it, so no distance is needed. The headset turns these two pictures up to a degree away from straight,
 * most likely to follow the real line between the cameras. @p small_stride and @p full_stride are bytes a row, the full-size
 * picture is @p full_side pixels wide and high. t->guess isn't used. True once the turn is known.
 */
bool
psvr2_bottom_turn_add(struct psvr2_top_turn *t,
                      const uint8_t *small,
                      int small_stride,
                      const uint8_t *full,
                      int full_stride,
                      int full_side,
                      psvr2_turn_where where,
                      const void *ctx);

#ifdef __cplusplus
}
#endif
