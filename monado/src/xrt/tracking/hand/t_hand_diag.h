// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Hand tracking diagnostics: a rolling record of the hand pipeline, saved around tracking failures.
 *
 * Off unless PSVR2_HT_DIAG=1. Then every stage puts fixed-size records into a lock-free ring (one atomic add and a
 * copy, never a lock or a file write on a tracking thread), and a background thread keeps the last 15 s and
 * watches them. Around each failure it notices (a wrist jump or turn, a hand lost or found again) it writes the
 * 10 s before and the 5 s after to a CSV in PSVR2_HT_DIAG_DIR (default DriverKit's log folder,
 * ~/.local/share/PSVR2-DriverKit/kit/logs). Touching $XDG_RUNTIME_DIR/psvr2-ht-diag-dump saves the last 10 s
 * there and then. PSVR2_HT_DIAG_ALL=1 also streams every record to one hand-diag-<time>-all.csv (whole-session
 * measurements, e.g. a replay). The CSV header lists every column.
 *
 * Records:
 * - CAPTURE (camera thread): one camera transfer offered to hand tracking: its arrival time and the exposure time
 *   the headset stamped (raw 32-bit microseconds), taken or dropped because the worker was busy.
 * - FRAME (tracker, per hand and frame): Mercury's result before any filter: found, which views gave landmarks,
 *   MediaPipe presence per view, the fit's reprojection error, the frame's processing time, wrist and index tip in
 *   camera 0.
 * - RESULT (each new result as published, per hand): wrist and index tip in the room after filter and glide, the
 *   result's age when published, and whether the 11 ms filter gate fired, the result was older than the last one,
 *   or a lost hand was being held.
 * - EVENT: a MediaPipe view rejected as not on the track's hand, and the like.
 * - SHOWN: the pose a query returned, after filter and glide, at most every 11 ms per hand: what SteamVR draws
 *   (same fields as RESULT; frame = the result shown, aux = the query time, flags 4 = held).
 * - MARKS (tracker, per hand, camera and frame MediaPipe ran): its raw landmarks (before the mark filter) as unit
 *   directions in that camera: a = wrist, b = index tip, c = index knuckle, q[0..2] = little-finger knuckle; f0 its
 *   presence, f1 1 if the view went to the fit. Tells landmark jumps in one camera from the fit flipping.
 * - PINCH (tracker, per tracked hand and frame): thumb tip to the index, middle, ring and little fingertips divided by
 *   the palm width: f[0..3] MediaPipe's (mean over its cameras), q[0..3] how far its cameras' readings are apart,
 *   a[0..2] + b[0] the 3D hand's, b[1] its palm width (m), b[2] how many cameras MediaPipe's came from; flags 1 =
 *   MediaPipe's valid, 2 = the 3D hand's valid; c[0..2] MediaPipe's index, middle and ring reach (tip to wrist /
 *   knuckle to wrist), code the little finger's x1000. Tells a pinch MediaPipe misses from one the 3D hand doesn't
 *   close, and a fist from a pinch.
 * - RULES (SteamVR driver, per hand and gesture frame): what its pinch decisions saw: f[0..3] the rules' smoothed
 *   thumb-to-index/middle/ring/little features, q[0..3] this frame's raw ones, a[0] confidence, a[1] the finger
 *   detector's pinching finger (-1 none), a[2] trigger value; code = the active rule's index (-1 none); flags 1 rule
 *   pinch, 2 pinch blocked, 4 a finger claims the thumb, 8 fist rule, 16 the pinch state's pinch, 32 features valid.
 * @ingroup aux_tracking
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum t_hand_diag_kind
{
	T_HAND_DIAG_CAPTURE = 1,
	T_HAND_DIAG_FRAME = 2,
	T_HAND_DIAG_RESULT = 3,
	T_HAND_DIAG_EVENT = 4,
	T_HAND_DIAG_SHOWN = 5, //!< the pose a query returned (what SteamVR draws), at most every 11 ms per hand
	T_HAND_DIAG_MARKS = 6, //!< MediaPipe's raw landmarks in one camera, as directions
	T_HAND_DIAG_PINCH = 7, //!< thumb-to-fingertip distances, MediaPipe's and the 3D hand's, per hand and frame
	T_HAND_DIAG_RULES = 8, //!< what the SteamVR driver's gesture rules see and decide, per hand and frame
};

//! FRAME flags.
#define T_HAND_DIAG_FRAME_FOUND 0x1
#define T_HAND_DIAG_FRAME_VIEW0 0x2
#define T_HAND_DIAG_FRAME_VIEW1 0x4

//! RESULT flags.
#define T_HAND_DIAG_RESULT_GATED 0x1 //!< the filter's 11 ms gate returned the previous pose for this new result
#define T_HAND_DIAG_RESULT_OLDER 0x2 //!< this result is older than the one stored before it
#define T_HAND_DIAG_RESULT_HELD 0x4  //!< a lost hand stood in by the last found one

//! CAPTURE flags.
#define T_HAND_DIAG_CAPTURE_TAKEN 0x1

//! EVENT codes.
enum t_hand_diag_event
{
	T_HAND_DIAG_EV_MP_REJECT = 1, //!< MediaPipe's landmarks in a view weren't on the track's hand
};

struct t_hand_diag_rec
{
	int64_t now_ns;   //!< when recorded (CLOCK_MONOTONIC, filled in by t_hand_diag_put)
	int64_t frame_ns; //!< the frame's timestamp (CAPTURE: arrival)
	int64_t aux_ns;   //!< CAPTURE: exposure, raw 32-bit microseconds * 1000; RESULT: the query time
	uint8_t kind;     //!< enum t_hand_diag_kind
	int8_t hand;      //!< 0 left, 1 right, -1 none
	int8_t view;      //!< -1 none
	uint8_t flags;
	int32_t code;
	float a[3];       //!< FRAME: wrist in camera 0; RESULT: wrist in the room (m)
	float b[3];       //!< index tip, same frame as a
	float c[3];       //!< index knuckle (proximal), same frame: wrist-to-knuckle is a rigid length
	float q[4];       //!< RESULT: wrist orientation in the room (x, y, z, w)
	float f[4];       //!< FRAME: presence view 0, view 1, reprojection error, frame ms; RESULT: age ms, how far the filter followed it (fit trust)
};

//! Whether diagnostics are on (PSVR2_HT_DIAG=1); read once. Costs a load after that.
bool
t_hand_diag_on(void);

//! Records @p r (any thread, never blocks). Does nothing while off. Starts the writer on first use.
void
t_hand_diag_put(const struct t_hand_diag_rec *r);

//! Stops the writer and saves a pending window (at shutdown).
void
t_hand_diag_stop(void);

#ifdef __cplusplus
}
#endif
