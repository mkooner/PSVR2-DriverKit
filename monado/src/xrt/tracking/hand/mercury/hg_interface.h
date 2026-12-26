// Copyright 2022, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Public interface of Mercury hand tracking.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Moshi Turner <moshiturner@protonmail.com>
 * @ingroup aux_tracking
 */
#pragma once
#include "xrt/xrt_defines.h"
#include "tracking/t_tracking.h"
#include "tracking/t_hand_tracking.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * Create a Mercury hand tracking pipeline.
 *
 * @ingroup aux_tracking
 */
struct t_hand_tracking_sync *
t_hand_tracking_sync_mercury_create(struct t_stereo_camera_calibration *calib,
                                    struct t_hand_tracking_create_info create_info,
                                    const char *models_folder);

/*!
 * The latest gesture measurements of @p hand (0 left, 1 right) from MediaPipe's models (MERCURY_MEDIAPIPE_GESTURES),
 * any thread. Returns false when gestures are off or their models didn't load; @p out is then cleared.
 */
bool
t_hand_tracking_sync_mercury_get_gestures(struct t_hand_tracking_sync *ht_sync, int hand, struct t_hand_gestures *out);

/*!
 * Takes @p hand's loss counters (struct t_hand_loss_stats) since the last call, any thread, and clears them.
 */
bool
t_hand_tracking_sync_mercury_take_loss_stats(struct t_hand_tracking_sync *ht_sync,
                                             int hand,
                                             struct t_hand_loss_stats *out);

/*!
 * Every frame carries, after the view's rows (stride * height), the camera's own picture, @p width x @p height, and the 256
 * byte tone curve the view was made with: MediaPipe's crops of hands further away are cut from it. @p cams are the
 * cameras' own lens models, the view's axes are theirs. Before the first frame.
 */
void
t_hand_tracking_sync_mercury_set_fine_images(struct t_hand_tracking_sync *ht_sync,
                                             const struct t_camera_calibration cams[2],
                                             int width,
                                             int height);

/*!
 * Frames may carry a second, smaller kind of camera picture instead (told apart by the size). @p turn: from the view's axes
 * to that picture's (OpenXR camera axes). Before the first such frame.
 */
void
t_hand_tracking_sync_mercury_set_fine_images_small(struct t_hand_tracking_sync *ht_sync,
                                                   const struct t_camera_calibration cams[2],
                                                   const struct xrt_quat turn[2],
                                                   int width,
                                                   int height);

/*!
 * The small pictures' turns once they are known better, while Mercury runs: from its next frame on.
 */
void
t_hand_tracking_sync_mercury_turn_fine_images_small(struct t_hand_tracking_sync *ht_sync, const struct xrt_quat turn[2]);

/*!
 * Frames that carry the smaller kind of camera picture show another view: one that looks elsewhere or is less wide than the one
 * Mercury was made with. Which one a frame shows is told by its picture, so both kinds can come in any order. @p cams: that
 * view's lenses. @p turn: from the first view's axes to its own (OpenXR camera axes). @p tiles: how many zoomed-in pieces a side
 * the detector looks at in it (0: as many as in the first view). Hands and @ref t_hand_follow stay in the first view's axes.
 * After set_fine_images_small, before the first such frame.
 */
void
t_hand_tracking_sync_mercury_set_small_view(struct t_hand_tracking_sync *ht_sync,
                                            const struct t_camera_calibration cams[2],
                                            const struct xrt_quat turn[2],
                                            int tiles);

#define T_HAND_FOLLOW_NOT_HERE 4

/*!
 * Frames may come without their view: @p make puts it into the frame's rows, and is called at most once a frame, only when
 * something reads the view (the detector, a crop of a hand up close). From any thread, while the frame is being processed.
 * Before the first frame. NULL, as at the start: frames have their view.
 */
void
t_hand_tracking_sync_mercury_set_view_maker(struct t_hand_tracking_sync *ht_sync, void (*make)(struct xrt_frame *frame));

//! What Mercury does about one hand in the coming frames (t_hand_tracking_sync_mercury_set_follow).
struct t_hand_follow
{
	bool search;               //!< look for it, and track it as usual once found
	/*!
	 * With @ref search and the other hand followed: a hand the detector takes for the other one will do, as long as it isn't
	 * where that one is. The detector often names one hand alone, or one at the side, the wrong way round.
	 */
	bool any_name;
	/*!
	 * Else, bit v: MediaPipe's gestures in view v, at the points below. With @ref search and @ref placed MediaPipe is asked there too,
	 * for t_hand_gestures::follow_off_mm only: whoever follows the hand has doubts, and that is what can end them.
	 */
	uint32_t views;
	bool placed;               //!< the points below are set: the detector doesn't take that hand for the other one
	bool let_go;               //!< drop what is tracked as it, once, before the next frame's search. Never lost to a skipped frame.
	struct xrt_vec3 points[21]; //!< MediaPipe's order, in the first camera's space (OpenXR axes, m)
	/*!
	 * With @ref search: places without a hand that the detector took for one, painted over for it. It gives one place per hand, the
	 * most hand-like, so such a thing hides the hand itself. The same space as the points; the middle of each.
	 */
	struct xrt_vec3 not_here[T_HAND_FOLLOW_NOT_HERE];
	int not_here_count;
};

//! A place the detector took for a hand (t_hand_tracking_sync_mercury_get_places).
struct t_hand_place
{
	struct xrt_vec3 from; //!< the camera that sees it, in the first camera's space (OpenXR axes, m)
	struct xrt_vec3 dir;  //!< from there to its middle, length 1
	float confidence;
	int view;
	int64_t ns; //!< the picture's time
};
#define T_HAND_PLACES 8 //!< per camera and hand

/*!
 * Every place the detector took for hand @p hand in the last pictures it searched, the surest first in each camera. Tracking starts from
 * the surest alone, and that can be a thing in the room with the hand itself in view, only less sure.
 * @return how many of @p out were filled, at most 2 * T_HAND_PLACES.
 */
int
t_hand_tracking_sync_mercury_get_places(struct t_hand_tracking_sync *ht_sync, int hand, struct t_hand_place out[2 * T_HAND_PLACES]);

/*!
 * Another tracker follows the hands: Mercury only searches for the ones it is asked to and reads the gestures of the
 * others where they are, without a detector, keypoint model or 3D fit for them. @p follow NULL: everything itself again.
 */
void
t_hand_tracking_sync_mercury_set_follow(struct t_hand_tracking_sync *ht_sync, const struct t_hand_follow follow[2]);

#ifdef __cplusplus
} // extern "C"
#endif
