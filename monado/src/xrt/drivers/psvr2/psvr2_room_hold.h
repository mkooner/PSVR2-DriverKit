// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: takes the slide of the headset's own tracking out of the head position, from its pictures of the room.
 *
 * The headset's tracking can creep away with the head still (2026-12-24 16:50: 41 cm in 44 s, at 2 cm/s, too slow for a
 * motion sensor to tell from standing still). Its room pictures (RelocPre, 640x640, about 10 a second) don't creep: small
 * patches of the room are found again in the later ones, and what they moved beyond the head pose's prediction is the slide.
 *
 * - Pictures of earlier in this session (views) are what a new one is compared with; the oldest that fits is preferred, so the
 *   place doesn't wander along. How far the patches are comes from the two bottom cameras (7.9 cm apart), not from the
 *   headset's position.
 * - A dark room beside a bright screen: each patch is seen by its contrast, not its brightness, and each part of the picture
 *   has one patch at most, so hands are a few of many. What's lit by itself (a screen, a lamp) isn't looked at. The patches vote; those that don't stay with the room
 *   (hands, chairs) are left out, then dropped. Without a clear majority over enough of the picture there's no
 *   answer, and the position is left as it was.
 * - Real movement moves the patches too, so nothing of it is held back.
 * - The headset's position can also jump. Then the views from about there are the wrong ones, or the patches are out of reach: the
 *   picture is compared once more from where the head was before the largest step, and no view is kept at the new place until
 *   that was tried for a while.
 *
 * How a camera is turned in the head is learned from the head's turns, starting from what's known.
 *
 * Self contained: no OpenCV, no thread of its own, for one caller at a time.
 * @ingroup drv_psvr2
 */
#pragma once

#include "xrt/xrt_defines.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PSVR2_ROOM_HOLD_SIDE 640
#define PSVR2_ROOM_HOLD_CAMERAS 4

struct psvr2_room_hold;

//! One picture of the room, with where the head was according to the position that's passed on (slide taken out so far).
struct psvr2_room_picture
{
	const uint8_t *pixels; //!< 640x640
	int camera;            //!< 0 and 1: the bottom pair
	float fx, fy, cx, cy;  //!< pinhole
	int64_t ts;            //!< when it was taken, ns
	struct xrt_pose head;
	float turn_rad_s;      //!< how fast the head turned
	struct xrt_vec3 added; //!< how much of the head's position is the correction's
};

enum psvr2_room_hold_result
{
	PSVR2_ROOM_HOLD_NONE,     //!< not used (head turning fast, unusable picture)
	PSVR2_ROOM_HOLD_NEW_VIEW, //!< nothing to compare it with yet: kept for that
	PSVR2_ROOM_HOLD_UNSURE,   //!< compared, but too few patches agree
	PSVR2_ROOM_HOLD_MEASURED,
};

//! What one picture gave, for the log and the tests.
struct psvr2_room_hold_info
{
	enum psvr2_room_hold_result result;
	struct xrt_vec3 off; //!< MEASURED: where the head really was, minus @ref psvr2_room_picture::head
	int patches;         //!< of the view it was compared with
	int found;           //!< of these, found again
	int agree;           //!< of these, that agree on the position
	float sigma_m;       //!< of the position
	int views;
};

struct psvr2_room_hold *
psvr2_room_hold_create(void);

void
psvr2_room_hold_destroy(struct psvr2_room_hold **h);

//! Where a camera is in the head: @p to_head row major, camera (x right, y down, z forward) to head axes.
void
psvr2_room_hold_set_camera(struct psvr2_room_hold *h, int camera, const float to_head[9], const struct xrt_vec3 *position);

//! The head position is a new one (a restart that wasn't carried over): starts over. What's learned of the cameras stays.
void
psvr2_room_hold_reset(struct psvr2_room_hold *h);

//! Compares one picture. Takes a few ms: not for the USB thread.
void
psvr2_room_hold_look(struct psvr2_room_hold *h, const struct psvr2_room_picture *picture, struct psvr2_room_hold_info *out);

/*
 *
 * The correction, from the measurements to every head position: continuous, never faster than a slide needs.
 *
 */

struct psvr2_room_correction
{
	struct xrt_vec3 slide, rate;  //!< estimate at @ref ts: what to add to the headset's position
	int64_t ts;                   //!< of the latest measurement (0: none)
	struct xrt_vec3 far_off;      //!< a measurement far from the estimate, waiting for others that agree
	int far_count;
	struct xrt_vec3 now;          //!< what's added at @ref now_ts
	int64_t now_ts;
	struct { int64_t ts; struct xrt_vec3 added; } past[64]; //!< what was added lately
	uint32_t past_count;
	uint32_t used, refused;
};

/*!
 * A measurement: at @p ts the head was @p off from the position passed on then. False if it wasn't used (far from the others).
 */
bool
psvr2_room_correction_measured(struct psvr2_room_correction *c, int64_t ts, const struct xrt_vec3 *off);

//! What was added to the position passed on for @p ts.
struct xrt_vec3
psvr2_room_correction_added(const struct psvr2_room_correction *c, int64_t ts);

//! What's added stays as it is until the next measurement: the head position is a new one.
void
psvr2_room_correction_forget(struct psvr2_room_correction *c);

//! What to add to the headset's position at @p ts; for every position, in order.
struct xrt_vec3
psvr2_room_correction_step(struct psvr2_room_correction *c, int64_t ts);

#ifdef __cplusplus
}
#endif
