// Copyright 2022-2026, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking main file.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Moshi Turner <moshiturner@protonmail.com>
 * @author Charlton Rodda <charlton.rodda@collabora.com>
 * @ingroup tracking
 */

#include "hg_sync.hpp"
#include "hg_gesture_geometry.hpp"

#include <algorithm>
#include <thread>
#include "hg_image_math.inl"
#include "tracking/t_hand_tracking.h"
#include "util/u_box_iou.hpp"
#include "hg_detection_select.hpp"
#include "hg_detection_pair.hpp"
#include "hg_joint_flags.hpp"
#include "hg_followed_off.hpp"
#include "util/u_hand_tracking.h"
#include "math/m_vec2.h"
#include "util/u_misc.h"
#include "xrt/xrt_defines.h"
#include "xrt/xrt_frame.h"
#include "xrt/xrt_tracking.h"
#include "t_hand_diag.h"
#include "math/m_api.h"


#include <algorithm>
#include <array>
#include <numeric>


namespace xrt::tracking::hand::mercury {

DEBUG_GET_ONCE_LOG_OPTION(mercury_log, "MERCURY_LOG", U_LOGGING_WARN)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_optimize_hand_size, "MERCURY_optimize_hand_size", true)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_min_detection_confidence, "MERCURY_MIN_DETECTION_CONFIDENCE", 0.3)
//! Look for a missing hand on a thread of its own while the other one is tracked.
DEBUG_GET_ONCE_BOOL_OPTION(mercury_background_search, "MERCURY_BACKGROUND_SEARCH", true)
//! Look for missing hands in both cameras every frame, not in one and then the other.
DEBUG_GET_ONCE_BOOL_OPTION(mercury_both_views, "MERCURY_DETECTION_BOTH_VIEWS", false)
//! Drop a track MediaPipe sees no hand at (hg_track_check.hpp); 0: as before.
//! Joints the cameras disagree on, and cameras MediaPipe doubts, count less in the 3D fit (hg_joint_trust.hpp).
DEBUG_GET_ONCE_BOOL_OPTION(mercury_finger_trust, "MERCURY_FINGER_TRUST", false)
//! Frames a hand must be tracked before it is displayed (hg_display_gate.hpp). Default 10 (~167 ms at
//! 60 Hz); the rationale for 10 is undocumented — the Tier-2 harness sweeps 4/6/8/10 and a default flip
//! needs real footage.
DEBUG_GET_ONCE_NUM_OPTION(mercury_num_frames_before_display, "MERCURY_NUM_FRAMES_BEFORE_DISPLAY", 10)
//! A3/4b: set the per-joint validity from the stereo agreement (hg_joint_flags.hpp). Default off: the
//! flags stay uniform as today. The 0.5 default is a CANDIDATE (agreement 0.5 <=> miss > 12 mm); the
//! Tier-2 harness sweeps it and a flip needs real footage.
DEBUG_GET_ONCE_BOOL_OPTION(mercury_joint_flags, "MERCURY_JOINT_FLAGS", false)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_joint_flags_min, "MERCURY_JOINT_FLAGS_MIN", 0.5)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_palm_in_view, "MERCURY_PALM_IN_VIEW", true)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_off_picture, "MERCURY_OFF_PICTURE", true)
//! The hand size from many good frames (hg_hand_size_learn.hpp) instead of the first ones.
DEBUG_GET_ONCE_BOOL_OPTION(mercury_size_learn, "MERCURY_SIZE_LEARN", false)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_track_check, "MERCURY_TRACK_CHECK", true)
// Test switches: how strongly the 3D fit keeps to the last frame, and the fit error above which a hand is dropped.
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_opt_smooth_factor, "MERCURY_OPT_SMOOTH_FACTOR", 2.0)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_max_reprojection_error, "MERCURY_MAX_REPROJECTION_ERROR", 15.0)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_detection_any_view, "MERCURY_DETECTION_ANY_VIEW", false)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_detection_mirror_left, "MERCURY_DETECTION_MIRROR_LEFT", false)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_acquire_confidence, "MERCURY_ACQUIRE_CONFIDENCE", 0.92)
DEBUG_GET_ONCE_NUM_OPTION(mercury_detection_tiles, "MERCURY_DETECTION_TILES", 0)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_detection_tile_fraction, "MERCURY_DETECTION_TILE_FRACTION", 0.6)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_detection_tile_min, "MERCURY_DETECTION_TILE_MIN", 0.0)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_mp_both_views, "MERCURY_MP_BOTH_VIEWS", false)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_custom_gestures, "MERCURY_CUSTOM_GESTURES", true)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_pinch_image, "MERCURY_PINCH_IMAGE", true)
DEBUG_GET_ONCE_NUM_OPTION(mercury_detection_tiles_per_frame, "MERCURY_DETECTION_TILES_PER_FRAME", 1)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_detection_tile_mirror, "MERCURY_DETECTION_TILE_MIRROR", false)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_keypoint_hand_confidence, "MERCURY_KEYPOINT_HAND_CONFIDENCE", 0.97)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_mediapipe, "MERCURY_MEDIAPIPE", false)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_mediapipe_box, "MERCURY_MEDIAPIPE_BOX", 2.0)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_mediapipe_presence, "MERCURY_MEDIAPIPE_PRESENCE", 0.5)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_mediapipe_xy_conf, "MERCURY_MEDIAPIPE_XY_CONF", 1.0)
DEBUG_GET_ONCE_FLOAT_OPTION(mercury_mediapipe_depth_conf, "MERCURY_MEDIAPIPE_DEPTH_CONF", 0.0)
DEBUG_GET_ONCE_BOOL_OPTION(mercury_mediapipe_gestures, "MERCURY_MEDIAPIPE_GESTURES", false)
/*
 * MediaPipe's landmarks for the 3D hand too (1, default), or for the gestures only (0: Mercury's own keypoint model
 * builds the hand in both views). The PS VR2 driver sets it from its hand tracking profile.
 */
DEBUG_GET_ONCE_BOOL_OPTION(mercury_mediapipe_fit, "MERCURY_MEDIAPIPE_FIT", true)

// Flags to tell state tracker that these are indeed valid joints
static const enum xrt_space_relation_flags valid_flags_ht = (enum xrt_space_relation_flags)(
    XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
    XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);

/*!
 * Setup helper functions.
 */

static bool
getCalibration(struct HandTracking *hgt, t_stereo_camera_calibration &calibration)
{
	xrt_vec3 trans = {
	    (float)calibration.camera_translation[0],
	    (float)calibration.camera_translation[1],
	    (float)calibration.camera_translation[2],
	};

	if (hgt->log_level <= U_LOGGING_DEBUG) {
		HG_DEBUG(hgt, "Dumping full camera calibration!");
		t_stereo_camera_calibration_dump(&calibration);
	}

	hgt->baseline = m_vec3_len(trans);
	HG_DEBUG(hgt, "I think the baseline is %f meters!", hgt->baseline);

	{
		// Officially, I have no idea if this is row-major or col-major. Empirically it seems to work, and that
		// is all I will say.

		// It might be that the below is *transposing* the matrix, I never remember if OpenCV's R is "left in
		// right" or "right in left"
		//!@todo
		xrt_matrix_3x3 s;

		s.v[0] = (float)calibration.camera_rotation[0][0];
		s.v[1] = (float)calibration.camera_rotation[1][0];
		s.v[2] = (float)calibration.camera_rotation[2][0];

		s.v[3] = (float)calibration.camera_rotation[0][1];
		s.v[4] = (float)calibration.camera_rotation[1][1];
		s.v[5] = (float)calibration.camera_rotation[2][1];

		s.v[6] = (float)calibration.camera_rotation[0][2];
		s.v[7] = (float)calibration.camera_rotation[1][2];
		s.v[8] = (float)calibration.camera_rotation[2][2];

		xrt_pose left_in_right;
		left_in_right.position = trans;

		math_quat_from_matrix_3x3(&s, &left_in_right.orientation);

		//! @todo what are these magic values?
		//! they're probably turning the OpenCV formalism into OpenXR, but especially what gives with negating
		//! orientation.x?
		left_in_right.orientation.x = -left_in_right.orientation.x;
		left_in_right.position.y = -left_in_right.position.y;
		left_in_right.position.z = -left_in_right.position.z;

		hgt->left_in_right = left_in_right;

		HG_DEBUG(hgt, "left_in_right pose: %f %f %f   %f %f %f %f",                            //
		         left_in_right.position.x, left_in_right.position.y, left_in_right.position.z, //
		         left_in_right.orientation.x, left_in_right.orientation.y, left_in_right.orientation.z,
		         left_in_right.orientation.w);
	}

	for (int view_idx = 0; view_idx < 2; view_idx++) {
		ht_view &view = hgt->views[view_idx];
		t_camera_model_params_from_t_camera_calibration(&calibration.view[view_idx], &view.hgdist_orig);

		view.hgdist = view.hgdist_orig;
	}

	//!@todo Really? We can totally support cameras with varying resolutions.
	// For a later MR.
	hgt->calibration_one_view_size_px.w = calibration.view[0].image_size_pixels.w;
	hgt->calibration_one_view_size_px.h = calibration.view[0].image_size_pixels.h;

	hgt->last_frame_one_view_size_px = hgt->calibration_one_view_size_px;
	hgt->multiply_px_coord_for_undistort = 1.0f;

	hgt->hand_pose_camera_offset = XRT_POSE_IDENTITY;
	return true;
}

static inline bool
check_outside_view(struct HandTracking *hgt, struct t_camera_extra_info_one_view boundary, xrt_vec2 &keypoint)
{
	// Regular case - the keypoint is literally outside the image
	if (keypoint.y > hgt->last_frame_one_view_size_px.h || //
	    keypoint.y < 0 ||                                  //
	    keypoint.x > hgt->last_frame_one_view_size_px.w || //
	    keypoint.x < 0) {
		return true;
	}

	switch (boundary.boundary_type) {
	// No boundary, and we passed the previous check. Not outside the view.
	case HT_IMAGE_BOUNDARY_NONE: return false; break;
	case HT_IMAGE_BOUNDARY_CIRCLE: {
		//!@todo Optimize:  Most of this can be calculated once at startup
		xrt_vec2 center_px = {
		    boundary.boundary.circle.normalized_center.x * (float)hgt->last_frame_one_view_size_px.w, //
		    boundary.boundary.circle.normalized_center.y * (float)hgt->last_frame_one_view_size_px.h};
		float radius_px =
		    boundary.boundary.circle.normalized_radius * (float)hgt->last_frame_one_view_size_px.w;

		xrt_vec2 keypoint_xrt = {float(keypoint.x), float(keypoint.y)};

		xrt_vec2 diff = center_px - keypoint_xrt;
		if (m_vec2_len(diff) > radius_px) {
			return true;
		}
	} break;
	}

	return false;
}

/*!
 * Transform 3d joint keypoint positions into per-view camera coordinates
 *
 * @param[in,out] hgt Hand tracking global structure
 * @param[in] pts Keypoints (in world space relative to left camera?)
 * @param[in] hand_idx 0 is left, 1 is right
 * @param[in] also_debug_output if true, will also draw on the debug image
 * @param[out] num_outside optional count of keypoints outside of bounds per view
 */
static void
back_project(struct HandTracking *hgt,              //
             const Eigen::Array<float, 3, 21> &pts, //
             int hand_idx,                          //
             bool also_debug_output,                //
             int num_outside[2])
{

	for (int view_idx = 0; view_idx < 2; view_idx++) {
		cv::Mat debug = hgt->views[view_idx].debug_out_to_this;
		xrt_pose move_amount = {};

		if (view_idx == 0) {
			// left camera.
			move_amount = XRT_POSE_IDENTITY;
		} else {
			move_amount = hgt->left_in_right;
		}

		Eigen::Vector3f p = map_vec3(move_amount.position);
		Eigen::Quaternionf q = map_quat(move_amount.orientation);

		// 3 rows (xyz), 21 cols (on for each keypoint)
		Eigen::Array<float, 3, 21> pts_relative_to_camera = {};

		bool invalid[21] = {};

		// TODO is this sufficient?
		// Eigen::Matrix3f rot = q.matrix();
		// pts_relative_to_camera = (pts.colwise() * rot).colwise() + p;

		for (int i = 0; i < 21; i++) {
			pts_relative_to_camera.col(i) = (q * pts.col(i)) + p;

			if (pts_relative_to_camera.col(i).z() > 0) {
				invalid[i] = true;
			}
		}

		// in 2D camera space... normalized? Zeroed: a point already invalid isn't projected (and isn't boxed below).
		xrt_vec2 keypoints_global[21] = {};

		for (int i = 0; i < 21; i++) {
			invalid[i] =
			    invalid[i] || !t_camera_models_flip_and_project(&hgt->views[view_idx].hgdist,      //
			                                                    pts_relative_to_camera.col(i).x(), //
			                                                    pts_relative_to_camera.col(i).y(), //
			                                                    pts_relative_to_camera.col(i).z(), //
			                                                    &keypoints_global[i].x,            //
			                                                    &keypoints_global[i].y             //
			                  );
		}

		for (int i = 0; i < 21; i++) {
			invalid[i] = invalid[i] ||
			             check_outside_view(hgt, hgt->views[view_idx].camera_info, keypoints_global[i]);
		}

		if (num_outside != NULL) {
			num_outside[view_idx] = std::count(std::begin(invalid), std::end(invalid), true);
			hgt->palm_outside[hand_idx][view_idx] =
			    (int)invalid[0] + (int)invalid[5] + (int)invalid[9] + (int)invalid[13] + (int)invalid[17];

			/*
			 * The box around the valid points only: an invalid one (behind the camera, never projected) used to go
			 * in uninitialised (2026-12-04 audit); with too many invalid the region isn't found anyway.
			 */
			int first = 0;
			while (first < 20 && invalid[first]) {
				first++;
			}
			xrt_vec2 min = keypoints_global[first];
			xrt_vec2 max = keypoints_global[first];

			for (int i = 0; i < 21; i++) {
				if (invalid[i]) {
					continue;
				}
				xrt_vec2 &pt = keypoints_global[i];
				min.x = fmin(pt.x, min.x);
				min.y = fmin(pt.y, min.y);

				max.x = fmax(pt.x, max.x);
				max.y = fmax(pt.y, max.y);
			}
			xrt_vec2 center = m_vec2_mul_scalar(min + max, 0.5);

			float r = fmax(center.x - min.x, center.y - min.y);

			float size = r * 2;


			hgt->views[view_idx].regions_of_interest_this_frame[hand_idx].center_px = center;
			hgt->views[view_idx].regions_of_interest_this_frame[hand_idx].size_px = size;
			if (also_debug_output) {
				handSquare(debug, center, size, GREEN);
			}
		}



		if (also_debug_output) {
			for (int i = 0; i < 21; i++) {
				xrt_vec2 loc;
				loc.x = keypoints_global[i].x;
				loc.y = keypoints_global[i].y;
				handDot(debug, loc, 2, invalid[i] ? 0.0 : (float)(i) / 26.0, 1, 2);
			}
		}
	} // for view_idx
}

static void
back_project_keypoint_output(struct HandTracking *hgt, //
                             int hand_idx,             //
                             int view_idx)
{

	cv::Mat debug = hgt->views[view_idx].debug_out_to_this;
	one_frame_one_view &view = hgt->keypoint_outputs[hand_idx].views[view_idx];

	for (int i = 0; i < 21; i++) {

		//!@todo We're trivially rewriting the stereographic projection for like the 2nd or 3rd time here. We
		//! should add an Eigen template for this instead.

		xrt_vec2 dir_sg =
		    m_vec2_mul_scalar(view.keypoints_in_scaled_stereographic[i].pos_2d, view.stereographic_radius);

		float denom = (1 + dir_sg.x * dir_sg.x + dir_sg.y * dir_sg.y);
		xrt_vec3 dir = {};
		dir.x = 2 * dir_sg.x / denom;
		dir.y = 2 * dir_sg.y / denom;
		dir.z = (-1 + (dir_sg.x * dir_sg.x) + (dir_sg.y * dir_sg.y)) / denom;

		math_quat_rotate_vec3(&view.look_dir, &dir, &dir);

		xrt_vec2 loc = {};
		t_camera_models_flip_and_project(&hgt->views[view_idx].hgdist, //
		                                 dir.x,                        //
		                                 dir.y,                        //
		                                 dir.z,                        //
		                                 &loc.x,                       //
		                                 &loc.y                        //
		);

		handDot(debug, loc, 2, (float)(i) / 26.0, 1, 2);
	}
}

static bool
handle_changed_image_size(HandTracking *hgt, xrt_size &new_one_view_size)
{
	int gcd_calib = std::gcd(hgt->calibration_one_view_size_px.h, hgt->calibration_one_view_size_px.w);
	int gcd_new = std::gcd(new_one_view_size.h, new_one_view_size.w);

	int lcm_h_calib = hgt->calibration_one_view_size_px.h / gcd_calib;
	int lcm_w_calib = hgt->calibration_one_view_size_px.w / gcd_calib;

	int lcm_h_new = new_one_view_size.h / gcd_new;
	int lcm_w_new = new_one_view_size.w / gcd_new;

	bool good = (lcm_h_calib == lcm_h_new) && (lcm_w_calib == lcm_w_new);

	if (!good) {
		HG_WARN(hgt, "Can't process this frame, wrong aspect ratio. What we wanted: %dx%d, what we got: %dx%d",
		        lcm_h_calib, lcm_w_calib, lcm_h_new, lcm_w_new);
		return false;
	}

	//!@todo optimize: can't we just scale camera matrix/etc correctly?
	hgt->multiply_px_coord_for_undistort = (float)hgt->calibration_one_view_size_px.h / (float)new_one_view_size.h;
	hgt->last_frame_one_view_size_px = new_one_view_size;

	for (int view_idx = 0; view_idx < 2; view_idx++) {
		hgt->views[view_idx].hgdist.fx =
		    hgt->views[view_idx].hgdist_orig.fx / hgt->multiply_px_coord_for_undistort;
		hgt->views[view_idx].hgdist.fy =
		    hgt->views[view_idx].hgdist_orig.fy / hgt->multiply_px_coord_for_undistort;

		hgt->views[view_idx].hgdist.cx =
		    hgt->views[view_idx].hgdist_orig.cx / hgt->multiply_px_coord_for_undistort;
		hgt->views[view_idx].hgdist.cy =
		    hgt->views[view_idx].hgdist_orig.cy / hgt->multiply_px_coord_for_undistort;
	}
	return true;
}



/*!
 * The frame shows the other kind of view (t_hand_tracking_sync_mercury_set_small_view). What was tracked is in the old one's axes
 * and pixels, so is what a search that still runs will find: both are dropped, the hands are looked for in this frame.
 */
static void
show_view_kind(HandTracking *hgt, int kind)
{
	if (kind == hgt->view_kind_now) {
		return;
	}
	hgt->view_kind_now = kind;
	const HandTracking::view_kind &k = hgt->view_kinds[kind];
	if (hgt->search_group != nullptr) {
		hgt->search_job.discard();
	}
	for (int v = 0; v < 2; v++) {
		hgt->views[v].hgdist_orig = k.lens[v];
	}
	hgt->left_in_right = k.left_in_right;
	hgt->hand_pose_camera_offset = XRT_POSE_IDENTITY;
	hgt->hand_pose_camera_offset.orientation = k.to_first;
	hgt->tuneable_values.detection_tiles = k.tiles;
	xrt_size size = hgt->last_frame_one_view_size_px;
	handle_changed_image_size(hgt, size);
	{
		std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
		for (auto &view : hgt->places) {
			view[0].clear(), view[1].clear();
		}
	}
	for (int h = 0; h < 2; h++) {
		lm::optimizer_set_left_in_right(hgt->kinematic_hands[h], k.left_in_right);
		hgt->this_frame_hand_detected[h] = hgt->last_frame_hand_detected[h] = false;
		hgt->history_hands[h].clear();
		hgt->display_gate.lost(h);
		for (int v = 0; v < 2; v++) {
			hgt->views[v].regions_of_interest_this_frame[h].found = false;
			hgt->mp_prev[h][v].valid = false;
		}
	}
}

xrt_vec3
correct_direction(xrt_vec2 in)
{
	xrt_vec3 out = {in.x, -in.y, -1};
	return m_vec3_normalize(out);
}

void
check_new_user_event(struct HandTracking *hgt)
{
	if (hgt->tuneable_values.new_user_event) {
		hgt->tuneable_values.new_user_event = false;
		hgt->hand_seen_before[0] = false;
		hgt->hand_seen_before[1] = false;
		hgt->hand_size_refinement.newUserEvent();
		hgt->size_learner.reset();
	}
}


/// The area the intersection of these regions of interest, relative to the combined area (Intersection Over Union)
static float
hand_bounding_boxes_iou(const hand_region_of_interest &one, const hand_region_of_interest &two)
{
	if (!one.found || !two.found) {
		return -1;
	}
	box_iou::Box this_box(one.center_px, one.size_px);
	box_iou::Box other_box(two.center_px, two.size_px);

	return boxIOU(this_box, other_box);
}

/*!
 * A view's picture for the detector, with the hand someone else follows painted over: asked for the missing hand, the detector
 * otherwise keeps pointing at that one, the clearer of the two. The picture itself when there's nothing to cover.
 */
static cv::Mat
without_followed(struct HandTracking *hgt, int view_idx)
{
	ht_view &view = hgt->views[view_idx];
	cv::Mat out = view.picture();
	for (int h = 0; h < 2; h++) {
		if (!hgt->followed(h) || !hgt->follow[h].placed || !view.regions_of_interest_this_frame[h].found) {
			continue;
		}
		const xrt_pose move = view_idx == 0 ? xrt_pose XRT_POSE_IDENTITY : hgt->left_in_right;
		std::vector<cv::Point> px(21);
		bool seen[21];
		float far = 0;
		std::vector<cv::Point> in;
		for (int i = 0; i < 21; i++) {
			const Eigen::Vector3f p = map_quat(move.orientation) * map_vec3(hgt->follow[h].points[i]) + map_vec3(move.position);
			xrt_vec2 at = {};
			seen[i] = p.z() < -0.05f && t_camera_models_flip_and_project(&view.hgdist, p.x(), p.y(), p.z(), &at.x, &at.y) &&
			          std::fabs(at.x) < 1e4f && std::fabs(at.y) < 1e4f;
			px[i] = cv::Point((int)(at.x / hgt->multiply_px_coord_for_undistort), (int)(at.y / hgt->multiply_px_coord_for_undistort));
			far += p.norm() / 21.0f;
			if (seen[i]) {
				in.push_back(px[i]);
			}
		}
		if (in.empty()) {
			continue;
		}
		if (out.data == view.run_model_on_this.data) {
			out = out.clone();
		}
		// A finger with some room around it: 3 cm wide.
		const int wide = std::max(3, (int)(0.03f * view.hgdist.fx / hgt->multiply_px_coord_for_undistort / far));
		cv::Rect box = cv::boundingRect(in);
		box = cv::Rect(box.x - wide, box.y - wide, box.width + 2 * wide, box.height + 2 * wide) & cv::Rect(0, 0, out.cols, out.rows);
		if (box.empty()) {
			continue;
		}
		const cv::Scalar grey = cv::mean(out(box));
		std::vector<cv::Point> palm, hull;
		for (int i : {0, 1, 5, 9, 13, 17}) {
			if (seen[i]) {
				palm.push_back(px[i]);
			}
		}
		if (!palm.empty()) {
			cv::convexHull(palm, hull);
			cv::fillConvexPoly(out, hull, grey);
			cv::polylines(out, hull, true, grey, wide);
		}
		for (int finger = 0; finger < 5; finger++) {
			for (int i = 1; i < 4; i++) {
				if (seen[finger * 4 + i] && seen[finger * 4 + i + 1]) {
					cv::line(out, px[finger * 4 + i], px[finger * 4 + i + 1], grey, wide);
				}
			}
		}
	}
	for (int h = 0; h < 2; h++) {
		for (int k = 0; hgt->follow_on && hgt->follow[h].search && k < hgt->follow[h].not_here_count; k++) {
			const xrt_pose move = view_idx == 0 ? xrt_pose XRT_POSE_IDENTITY : hgt->left_in_right;
			const Eigen::Vector3f p = map_quat(move.orientation) * map_vec3(hgt->follow[h].not_here[k]) + map_vec3(move.position);
			xrt_vec2 at = {};
			if (p.z() >= -0.05f || !t_camera_models_flip_and_project(&view.hgdist, p.x(), p.y(), p.z(), &at.x, &at.y) ||
			    !(std::fabs(at.x) < 1e4f && std::fabs(at.y) < 1e4f)) {
				continue;
			}
			const cv::Point mid((int)(at.x / hgt->multiply_px_coord_for_undistort), (int)(at.y / hgt->multiply_px_coord_for_undistort));
			// A hand's length across, at an arm's reach at most: further away the distance is a wrong guess.
			const int r = std::max(3, (int)(0.09f * view.hgdist.fx / hgt->multiply_px_coord_for_undistort / std::min(p.norm(), 0.6f)));
			const cv::Rect box = cv::Rect(mid.x - r, mid.y - r, 2 * r, 2 * r) & cv::Rect(0, 0, out.cols, out.rows);
			if (box.empty()) {
				continue;
			}
			if (out.data == view.run_model_on_this.data) {
				out = out.clone();
			}
			const cv::Scalar grey = cv::mean(out(box));
			cv::circle(out, mid, r, grey, cv::FILLED);
		}
	}
	return out;
}

//! Starts hands from what the detector found in @p infos (views 0, 1).
static void
use_detections(struct HandTracking *hgt, hand_detection_run_info (&infos)[2], int num_views, bool no_hands_detected_last_frame)
{
	// Each view's detection confidence per hand (trace): what decides whether a hand is picked up at all.
	HG_TRACE(hgt, "Detection: left hand %.3f %.3f, right hand %.3f %.3f (views 0, 1; %d views run)",
	         infos[0].outputs[0].hand_detection_confidence, infos[1].outputs[0].hand_detection_confidence,
	         infos[0].outputs[1].hand_detection_confidence, infos[1].outputs[1].hand_detection_confidence, num_views);
	hand_region_of_interest det[2][2], tracked[2][2];
	bool wants[2];
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		for (int view_idx = 0; view_idx < 2; view_idx++) {
			det[view_idx][hand_idx] = infos[view_idx].outputs[hand_idx];
			tracked[view_idx][hand_idx] = hgt->views[view_idx].regions_of_interest_this_frame[hand_idx];
		}
		wants[hand_idx] = !hgt->followed(hand_idx) && (hgt->tuneable_values.always_run_detection_model ||
		                                             !hgt->last_frame_hand_detected[hand_idx]);
		hgt->detection_score[hand_idx] =
		    fmaxf(det[0][hand_idx].hand_detection_confidence, det[1][hand_idx].hand_detection_confidence);
	}
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		if (!wants[hand_idx] || !hgt->followed(1 - hand_idx)) {
			continue;
		}
		for (int view_idx = 0; view_idx < 2; view_idx++) {
			/*
			 * Not the hand that's followed already, in each camera by itself: that one in one camera and the missing one in
			 * the other would make a hand between them.
			 */
			const hand_region_of_interest &other = tracked[view_idx][1 - hand_idx];
			hand_region_of_interest best = det[view_idx][hand_idx];
			best.hand_detection_confidence = 0;
			best.found = false;
			for (int name = 0; name < 2; name++) {
				const hand_region_of_interest &d = det[view_idx][name];
				if (name != hand_idx && !hgt->any_name(hand_idx)) {
					continue;
				}
				const float dx = d.center_px.x - other.center_px.x, dy = d.center_px.y - other.center_px.y;
				const bool same = other.found && sqrtf(dx * dx + dy * dy) < 0.4f * fmaxf(d.size_px, other.size_px);
				if (!same && d.hand_detection_confidence > best.hand_detection_confidence) {
					best = d;
				}
			}
			det[view_idx][hand_idx] = best;
		}
		hgt->detection_score[hand_idx] =
		    fmaxf(det[0][hand_idx].hand_detection_confidence, det[1][hand_idx].hand_detection_confidence);
	}
	/*
	 * Overlapping double detections (both hands in the same place: hands together, no intertwined hands yet) and single
	 * ones (a hand where the other is already tracked: the detector taking a left hand for a right one) are refused.
	 * any_view: accept on the best view alone; views that aren't confident themselves get no region of interest, so a
	 * weak, possibly wrong box can't make the keypoint estimator drop the hand.
	 */
	const DetectionRules rules = {
	    hgt->tuneable_values.detection_any_view,         hgt->tuneable_values.acquire_confidence,
	    hgt->tuneable_values.mpiou_double_detection.val, hgt->tuneable_values.mpiou_single_detection.val,
	    num_views,                                       no_hands_detected_last_frame,
	};
	/*
	 * Boxes of hands held close together overlap too. With the other hand followed the finds on it are gone already.
	 */
	const bool told = hgt->followed(0) != hgt->followed(1);
	const auto overlap = [told](const hand_region_of_interest &a, const hand_region_of_interest &b) {
		const float o = hand_bounding_boxes_iou(a, b);
		return told && o > 0 ? 0.0f : o;
	};
	const DetectionOutcome outcome = select_detections(det, tracked, wants, rules, overlap);
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		if (outcome.refused[hand_idx]) {
			HG_DEBUG(hgt, "Refused a detection of hand %d: it overlaps the other hand", hand_idx);
			hgt->frame_note[hand_idx] = "refused-overlap";
		}
		if (outcome.assign[hand_idx] && det[0][hand_idx].found && det[1][hand_idx].found) {
			Eigen::Vector3f d[2];
			bool ok = true;
			for (int v = 0; v < 2; v++) {
				const xrt_vec2 c = det[v][hand_idx].center_px;
				ok = t_camera_models_unproject_and_flip(&hgt->views[v].hgdist, c.x, c.y, &d[v].x(), &d[v].y(), &d[v].z()) && ok;
			}
			// The second camera in the first one's axes.
			const Eigen::Quaternionf back = map_quat(hgt->left_in_right.orientation).conjugate();
			const Eigen::Vector3f from = -(back * Eigen::Vector3f(map_vec3(hgt->left_in_right.position)));
			if (ok && !can_be_one_hand(d[0], back * d[1], from)) {
				// Two things, one of them the hand at most: the surer first, the other one the next time.
				const int surer = det[1][hand_idx].hand_detection_confidence > det[0][hand_idx].hand_detection_confidence;
				const int pick = surer ^ (int)(hgt->split_turn[hand_idx]++ & 1);
				det[1 - pick][hand_idx].found = false;
				HG_DEBUG(hgt, "Hand %d: finds in two cameras that aren't one hand, camera %d's taken", hand_idx, pick);
			}
		}
		if (outcome.assign[hand_idx]) {
			// Note we already initialized the previous-keypoints-input to nonexistent above this.
			hgt->views[0].regions_of_interest_this_frame[hand_idx] = det[0][hand_idx];
			hgt->views[1].regions_of_interest_this_frame[hand_idx] = det[1][hand_idx];
		}
		if (outcome.detected[hand_idx]) {
			hgt->this_frame_hand_detected[hand_idx] = true;
		}
	}
}

void
dispatch_and_process_hand_detections(struct HandTracking *hgt)
{
	if (hgt->tuneable_values.always_run_detection_model) {
		// Pretend like nothing was detected last frame.
		for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
			hgt->this_frame_hand_detected[hand_idx] = false;

			hgt->history_hands[hand_idx].clear();
		}
	}

	hand_detection_run_info infos[2] = {};

	// Mega paranoia, should get optimized out.
	for (int view_idx = 0; view_idx < 2; view_idx++) {
		for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
			infos[view_idx].outputs[hand_idx].found = false;
			infos[view_idx].outputs[hand_idx].hand_detection_confidence = 0;
			infos[view_idx].outputs[hand_idx].provenance = ROIProvenance::HAND_DETECTION;
		}
	}



	infos[0].view = &hgt->views[0];
	infos[1].view = &hgt->views[1];



	const bool have[2] = {hgt->last_frame_hand_detected[0] || hgt->followed(0),
	                      hgt->last_frame_hand_detected[1] || hgt->followed(1)};
	for (auto &info : infos) {
		info.look[0] = !have[0] || hgt->any_name(1);
		info.look[1] = !have[1] || hgt->any_name(0);
		info.image = without_followed(hgt, info.view->view);
		info.frame_ns = (int64_t)hgt->current_frame_timestamp;
	}

	const cv::Mat pictures[2] = {infos[0].image, infos[1].image};
	bool no_hands_detected_last_frame = !(hgt->this_frame_hand_detected[0] || hgt->this_frame_hand_detected[1]);

	size_t active_camera = hgt->detection_counter++ % 2;

	int num_views = 0;

	/*
	 * One hand tracked, the other missing: searching and then tracking took 30 ms a frame, every other camera frame was
	 * lost, and the hand that was there moved jerkily. The search runs alongside instead; its result is used a frame or
	 * two later (the box is twice the hand's size).
	 */
	const bool one_missing = have[0] != have[1];
	// A hand just lost is looked for at once: most come back within two frames, and a frame or two late would be felt.
	const bool gone = hgt->loss_missing_ns[have[0] ? 1 : 0] >= 100 * U_TIME_1MS_IN_NS;
	if (hgt->search_group != nullptr && one_missing && gone && !hgt->tuneable_values.always_run_detection_model &&
	    !hgt->debug_scribble) {
		const int missing = have[0] ? 1 : 0;
		bool use = false;
		if (hgt->search_job.take()) { // only now is hgt->search this thread's
			hgt->search_running = false;
			const int64_t age = (int64_t)hgt->current_frame_timestamp - hgt->search[0].frame_ns;
			use = hgt->search[0].look[missing] && age >= 0 && age <= 100 * U_TIME_1MS_IN_NS;
			infos[0] = hgt->search[0];
			infos[1] = hgt->search[1];
		}
		if (!hgt->search_running) {
			for (int v = 0; v < 2; v++) {
				hgt->search[v] = {};
				hgt->search[v].view = &hgt->views[v];
				for (hand_region_of_interest &out : hgt->search[v].outputs) {
					out.provenance = ROIProvenance::HAND_DETECTION;
				}
				hgt->search[v].look[missing] = true;
				hgt->search[v].look[1 - missing] = hgt->any_name(missing);
				hgt->search[v].image = pictures[v].clone();
				hgt->search[v].frame_ns = (int64_t)hgt->current_frame_timestamp;
				hgt->search[v].background = true;
			}
			hgt->search_running = hgt->search_job.start([hgt] {
				u_worker_group_push(hgt->search_group, run_hand_detection, &hgt->search[0]);
				u_worker_group_push(hgt->search_group, run_hand_detection, &hgt->search[1]);
				u_worker_group_wait_all(hgt->search_group);
			});
		}
		if (use) {
			use_detections(hgt, infos, 2, false);
		}
		return;
	}
	if (hgt->search_group != nullptr) {
		hgt->search_job.discard(); // the models are this thread's again
		hgt->search_running = false;
	}

	if (hgt->tuneable_values.always_run_detection_model || hgt->hand_size_refinement.isOptimizing() ||
	    hgt->tuneable_values.detection_model_in_both_views || debug_get_bool_option_mercury_both_views()) {
		u_worker_group_push(hgt->group, run_hand_detection, &infos[0]);
		u_worker_group_push(hgt->group, run_hand_detection, &infos[1]);
		num_views = 2;
		u_worker_group_wait_all(hgt->group);
	} else {
		run_hand_detection(&infos[active_camera]);
		num_views = 1;
	}


	use_detections(hgt, infos, num_views, no_hands_detected_last_frame);
}

void
hand_joint_set_to_eigen_21(const xrt_hand_joint_set &set, Eigen::Array<float, 3, 21> &out)
{
	// Keypoint 0: the wrist. The finger joints follow in stereo_keypoint order — the enumeration
	// apply_joint_trust_flags reads, so the two can never drift apart.
	out.col(0) = map_vec3(set.values.hand_joint_set_default[XRT_HAND_JOINT_WRIST].relation.pose.position);
	for (int finger = 0; finger < 5; finger++) {
		for (int joint = 1; joint < 5; joint++) {
			xrt_hand_joint j = joints_5x5_to_26[finger][joint];
			const xrt_vec3 &jp = set.values.hand_joint_set_default[j].relation.pose.position;
			out.col(stereo_keypoint(finger, joint)) = map_vec3(jp);
		}
	}
}

// Most of the time, this codepath runs - we predict where the hand should be based on the last
// two frames.
void
predict_new_regions_of_interest(struct HandTracking *hgt)
{

	xrt_device_masks_sample masks{}; // Zero initialization

	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		// If we don't have the past two frames, this code doesn't do what we want.
		// If we only have *one* frame, we just reuse the same bounding box and hope the hand
		// hasn't moved too much. @todo

		auto &hh = hgt->history_hands[hand_idx];


		if (hh.size() < 2) {
			HG_TRACE(hgt, "continuing, size is %zu", hgt->history_hands[hand_idx].size());
			continue;
		}

		// We can only do this *after* we know we're predicting - this would otherwise overwrite the detection
		// model.
		hgt->this_frame_hand_detected[hand_idx] = hgt->last_frame_hand_detected[hand_idx];

		/*
		 * Where the hand will be next frame: its last step again. This runs after the frame's hand was added to the
		 * history, so age 0 is this frame; with the time since "the last frame" it was always zero and nothing was
		 * predicted (Monado MR 2957). A fast hand then left its region, which stayed on the desk behind it.
		 */
		const Eigen::Array<float, 3, 21> &previous = *hh.get_at_age(1);
		const Eigen::Array<float, 3, 21> &current = *hh.get_at_age(0);
		hgt->pose_predicted_keypoints[hand_idx] =
		    current + (current - previous) * hgt->tuneable_values.amount_to_lerp_prediction.val;


		int num_outside[2];
		back_project(hgt, hgt->pose_predicted_keypoints[hand_idx], hand_idx,
		             hgt->tuneable_values.scribble_predictions_into_next_frame && hgt->debug_scribble,
		             num_outside);

		for (int view_idx = 0; view_idx < 2; view_idx++) {
			hand_region_of_interest &hroi = hgt->views[view_idx].regions_of_interest_this_frame[hand_idx];
			auto &masks_view = masks.views[view_idx];
			auto &masks_device = masks_view.devices[hand_idx];

			/*
			 * A view stays while the palm (wrist, four knuckles) is in its picture, however many fingers stick out.
			 * Counting any 6 of 21 joints dropped a hand raised close to the face (2026-12-04 headset session: all
			 * five left-hand losses, palm near the picture's middle and MediaPipe 0.99 sure, the fingertips above the
			 * picture's top in both cameras), so the dashboard gesture's place was never tracked.
			 * MERCURY_PALM_IN_VIEW=0: the old count only.
			 */
			static const bool palm_rule = debug_get_bool_option_mercury_palm_in_view();
			const bool keep = num_outside[view_idx] < hgt->tuneable_values.max_num_outside_view ||
			                  (palm_rule && hgt->palm_outside[hand_idx][view_idx] == 0);
			if (keep) {
				hroi.provenance = ROIProvenance::POSE_PREDICTION;
				hroi.found = true;

				// Scale factor for uncertainty
				const float SCALER = 1.25f;
				float s = hroi.size_px * SCALER;
				xrt_vec2 &c = hroi.center_px;
				masks_device.rect = xrt_rect_f32{c.x - s / 2, c.y - s / 2, s, s};
				masks_device.enabled = true;
			} else {
				hroi.found = false;
				masks_device.enabled = false;
				hgt->view_drop_note[hand_idx] = "outside-view";
			}
		}
	}

	if (hgt->hand_masks_sink != NULL) {
		xrt_sink_push_device_masks(hgt->hand_masks_sink, &masks);
	}
}

//!@todo This looks like it sucks, but it doesn't given the current architecture.
// There are two distinct failure modes here:
// * One hand goes over the other hand, and we wish to discard the hand that is being obscured.
// * One hand "ate" the other hand: easiest way to see this is by putting your hands close together and shaking them
// around.
//
// If we were only concerned about the first one, we'd do some simple depth testing to figure out which one is
// closer to the hand and only discard the further-away hand. But the second one is such a common (and bad)
// failure mode that we really just need to stop tracking all hands if they start overlapping.

//!@todo I really want to try making a discrete optimizer that looks at recent info and decides whether to drop tracking
//! for a hand, switch its handedness or switch to some forthcoming overlapping-hands model. This would likely work by
//! pruning impossible combinations, calculating a loss for each remaining option and picking the least bad one.
void
stop_everything_if_hands_are_overlapping(struct HandTracking *hgt)
{
	bool ok = true;
	for (int view_idx = 0; view_idx < 2; view_idx++) {
		hand_region_of_interest left_box = hgt->views[view_idx].regions_of_interest_this_frame[0];
		hand_region_of_interest right_box = hgt->views[view_idx].regions_of_interest_this_frame[1];
		if (!left_box.found || !right_box.found) {
			continue;
		}
		box_iou::Box this_nbox(left_box.center_px, left_box.size_px);
		box_iou::Box other_nbox(right_box.center_px, right_box.size_px);
		float iou = box_iou::boxIOU(this_nbox, other_nbox);
		if (iou > hgt->tuneable_values.mpiou_any.val) {
			HG_DEBUG(hgt, "Stopped tracking because iou was %f in view %d", iou, view_idx);
			hgt->frame_note[0] = hgt->frame_note[1] = "hands-overlap";
			ok = false;
			break;
		}
	}
	if (!ok) {
		for (int view_idx = 0; view_idx < 2; view_idx++) {
			for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
				hgt->views[view_idx].regions_of_interest_this_frame[hand_idx].found = false;
			}
		}
	}
}

/*!
 * Whether MediaPipe's landmarks (@p mp, camera directions) are on the track's hand (@p track, its predicted joints in
 * the same camera): their middles are closer than the hand is wide. MediaPipe's crop follows its own landmarks, so it
 * can be on another hand than the track.
 */
static bool
same_hand(const Eigen::Array<float, 3, 21> &mp, const Eigen::Array<float, 3, 21> &track)
{
	const auto middle = [](const Eigen::Array<float, 3, 21> &a, float &radius) {
		const Eigen::Matrix<float, 3, 21> d = a.matrix().colwise().normalized();
		const Eigen::Vector3f m = d.rowwise().mean().normalized();
		radius = acosf(fminf(1.0f, fmaxf(-1.0f, (m.transpose() * d).minCoeff())));
		return m;
	};
	float r_mp = 0, r_track = 0;
	const Eigen::Vector3f a = middle(mp, r_mp), b = middle(track, r_track);
	return acosf(fminf(1.0f, fmaxf(-1.0f, a.dot(b)))) < fmaxf(r_mp, r_track);
}

//! Where the two cameras' landmarks of each hand meet (HandTracking::stereo).
static void
measure_stereo(struct HandTracking *hgt)
{
	const Eigen::Quaternionf back = Eigen::Quaternionf(map_quat(hgt->left_in_right.orientation)).conjugate();
	const Eigen::Vector3f origin = -(back * Eigen::Vector3f(map_vec3(hgt->left_in_right.position)));
	for (int hand = 0; hand < 2; hand++) {
		const HandTracking::mp_previous &p0 = hgt->mp_prev[hand][0], &p1 = hgt->mp_prev[hand][1];
		const bool both = p0.valid && p1.valid && p0.timestamp == hgt->current_frame_timestamp &&
		                  p1.timestamp == hgt->current_frame_timestamp;
		for (int i = 0; i < 21; i++) {
			hgt->stereo[hand][i] = {};
			if (!both) {
				continue;
			}
			const Eigen::Vector3f a = p0.dirs.col(i).matrix(), b = back * Eigen::Vector3f(p1.dirs.col(i).matrix());
			hgt->stereo[hand][i] =
			    meet({{0, 0, 0}, {a.x(), a.y(), a.z()}}, {{origin.x(), origin.y(), origin.z()}, {b.x(), b.y(), b.z()}});
		}
	}
}

/*!
 * A3/4b (MERCURY_JOINT_FLAGS): honest per-joint flags from the stereo agreement. Clears the two VALID
 * bits (keeping TRACKED: xrt's "was tracked, not valid now") on the thresholded joints whose meeting
 * is valid and below the threshold. The palm, the wrist, the metacarpals and the hand_pose are never
 * touched: the skeleton degrades per joint while the hand and its features stay up (ovrn_hand_gate.hpp).
 * The keypoint index is stereo_keypoint (hg_joint_flags.hpp) — the enumeration hand_joint_set_to_eigen_21
 * writes, so the hook and the fit can never drift apart.
 */
static void
apply_joint_trust_flags(struct HandTracking *hgt, int hand, struct xrt_hand_joint_set *set)
{
	if (!debug_get_bool_option_mercury_joint_flags()) {
		return;
	}
	const float min_agreement = debug_get_float_option_mercury_joint_flags_min();
	for (int f = 0; f < 5; f++) {
		for (int c = 1; c < 5; c++) {
			const int keypoint = stereo_keypoint(f, c);
			const Meeting &m = hgt->stereo[hand][keypoint];
			if (clears_flags(m.valid, m.miss, min_agreement)) {
				enum xrt_space_relation_flags &flags =
				    set->values.hand_joint_set_default[joints_5x5_to_26[f][c]].relation.relation_flags;
				flags = (enum xrt_space_relation_flags)((int)flags &
				                                        ~(XRT_SPACE_RELATION_POSITION_VALID_BIT |
				                                          XRT_SPACE_RELATION_ORIENTATION_VALID_BIT));
			}
		}
	}
}

/*!
 * Development (MERCURY_DETECTION_LOG) "K" lines, for judging the fingers: frame time, hand, views used, their presence,
 * then per joint the fitted place and where the cameras' rays meet (camera 0, mm) and how far they miss (-1: no meeting).
 */
static void
log_joints(struct HandTracking *hgt, int hand, const Eigen::Array<float, 3, 21> &fit)
{
	static const bool on = getenv("MERCURY_DETECTION_LOG") != nullptr;
	if (!on) {
		return;
	}
	char line[4096];
	int n = snprintf(line, sizeof(line), "K,%lld,%d", (long long)hgt->current_frame_timestamp, hand);
	for (int v = 0; v < 2; v++) {
		n += snprintf(line + n, sizeof(line) - n, ",%d,%.3f", hgt->keypoint_outputs[hand].views[v].active ? 1 : 0,
		              hgt->mp_outputs[hand][v].valid ? hgt->mp_outputs[hand][v].presence : -1.0f);
	}
	for (int i = 0; i < 21 && n < (int)sizeof(line) - 160; i++) {
		const Meeting &m = hgt->stereo[hand][i];
		n += snprintf(line + n, sizeof(line) - n, ",%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f", fit(0, i) * 1e3f, fit(1, i) * 1e3f,
		              fit(2, i) * 1e3f, m.p[0] * 1e3f, m.p[1] * 1e3f, m.p[2] * 1e3f, m.valid ? m.miss * 1e3f : -1.0f);
	}
	detection_log("%s\n", line);
}

/*!
 * Disputed joints (MERCURY_JOINT_DISPUTE, default on, 0: off): a joint whose two cameras' rays meet far from where
 * tracking predicted it is one the cameras don't agree on (mostly a finger hidden behind the others from one camera:
 * in the worst 10 % of frames of the 235359 replay the little finger's meeting point was 12-19 cm off, the middle
 * finger's 3-5 cm, 2026-12-04), and fitting both cameras' readings of it swung the whole hand ("steady in some spots,
 * then the whole hand shakes"). Its weight in both cameras fades toward 0.2 over ~150 ms while it stays disputed and
 * comes back the same way: never switched per frame (per-frame weights made the drawn hand twitch: robust loss,
 * MERCURY_FINGER_TRUST, a per-camera check, all 2026-12-04).
 */
static void
update_disputes(struct HandTracking *hgt, int hand)
{
	static const bool on = [] {
		const char *e = getenv("MERCURY_JOINT_DISPUTE");
		return !(e != nullptr && strcmp(e, "0") == 0);
	}();
	float *w = hgt->dispute_w[hand];
	const uint64_t now = hgt->current_frame_timestamp;
	if (!on || !hgt->last_frame_hand_detected[hand] || hgt->dispute_ns[hand] == 0 || now <= hgt->dispute_ns[hand]) {
		for (int i = 0; i < 21; i++) {
			w[i] = 1.0f;
		}
		hgt->dispute_ns[hand] = on ? now : 0;
		return;
	}
	const float dt = std::min(0.1f, (float)(now - hgt->dispute_ns[hand]) * 1e-9f);
	hgt->dispute_ns[hand] = now;
	const float a = 1.0f - std::exp(-dt / 0.15f);
	for (int i = 0; i < 21; i++) {
		const Meeting &m = hgt->stereo[hand][i];
		float target = 1.0f;
		if (m.valid) {
			const Eigen::Vector3f pred = hgt->pose_predicted_keypoints[hand].matrix().col(i);
			const float dev = (Eigen::Vector3f(m.p[0], m.p[1], m.p[2]) - pred).norm();
			if (dev > 0.04f) {
				const float x = (dev - 0.04f) / 0.04f;
				target = std::max(0.2f, 1.0f / (1.0f + x * x));
			}
		}
		w[i] += (target - w[i]) * a;
	}
}

/*!
 * Joints MediaPipe places outside a camera's picture are its guesses: a hand raised close to the face has its
 * fingertips above the picture's top (2026-12-04), and kept in the fit as measurements they would pull the hand. Their
 * weight in that camera fades to 0.15 over ~150 ms and comes back the same way (never switched per frame).
 * MERCURY_OFF_PICTURE=0: off.
 */
static void
update_off_picture(struct HandTracking *hgt, int hand, float a)
{
	static const bool on = debug_get_bool_option_mercury_off_picture();
	for (int v = 0; v < 2; v++) {
		float *w = hgt->off_picture_w[hand][v];
		const HandTracking::mp_previous &p = hgt->mp_prev[hand][v];
		const bool fresh = on && p.valid && p.timestamp == hgt->current_frame_timestamp;
		for (int i = 0; i < 21; i++) {
			float target = 1.0f;
			if (fresh) {
				xrt_vec2 px = {};
				const Eigen::Vector3f d = p.dirs.col(i).matrix();
				if (d.z() >= 0 || !t_camera_models_flip_and_project(&hgt->views[v].hgdist, d.x(), d.y(), d.z(), &px.x,
				                                                    &px.y) ||
				    check_outside_view(hgt, hgt->views[v].camera_info, px)) {
					target = 0.15f;
				}
			}
			w[i] = a < 0 ? 1.0f : w[i] + (target - w[i]) * a;
		}
	}
}

//! How much each camera's joints count this frame (hg_joint_trust.hpp).
static void
weigh_joints(struct HandTracking *hgt, int hand)
{
	one_frame_one_view(&views)[2] = hgt->keypoint_outputs[hand].views;
	const bool both = views[0].active && views[1].active;
	{
		// The fade step, from the same clock as the disputes' (before update_disputes moves it on).
		const uint64_t now = hgt->current_frame_timestamp, last = hgt->dispute_ns[hand];
		const bool going = hgt->last_frame_hand_detected[hand] && last != 0 && now > last;
		update_off_picture(hgt, hand,
		                   going ? 1.0f - std::exp(-std::min(0.1f, (float)(now - last) * 1e-9f) / 0.15f) : -1.0f);
	}
	update_disputes(hgt, hand);
	for (int v = 0; v < 2; v++) {
		const bool mercury = hgt->from_mercury[hand][v];
		float all = 1.0f;
		if (!views[v].active) {
			continue;
		}
		const bool trust = debug_get_bool_option_mercury_finger_trust();
		if (trust && both && !mercury) {
			all *= JointTrust::camera(hgt->mp_outputs[hand][v].presence);
		}
		for (int i = 0; i < 21; i++) {
			vec2_5 &kp = views[v].keypoints_in_scaled_stereographic[i];
			const Meeting &m = hgt->stereo[hand][i];
			kp.confidence_xy *= all * (trust && both && !mercury && m.valid ? JointTrust::agreement(m.miss) : 1.0f);
			kp.confidence_xy *= hgt->dispute_w[hand][i] * hgt->off_picture_w[hand][v][i];
		}
	}
}

//! Drops tracks MediaPipe sees no hand at, and puts its crop back on the track when it followed something else.
static void
check_tracks(struct HandTracking *hgt)
{
	for (int hand = 0; hand < 2; hand++) {
		TrackSeen seen = TrackSeen::Unknown;
		for (int view = 0; view < 2; view++) {
			const HandTracking::mp_view_output &o = hgt->mp_outputs[hand][view];
			HandTracking::mp_previous &p = hgt->mp_prev[hand][view];
			if (!o.valid) {
				continue;
			}
			if (seen == TrackSeen::Unknown) {
				seen = TrackSeen::NoHand;
			}
			if (!p.valid) { // presence too low (mediapipe_remember)
				continue;
			}
			Eigen::Array<float, 3, 21> track = hgt->pose_predicted_keypoints[hand];
			if (view == 1) {
				track = ((map_quat(hgt->left_in_right.orientation).toRotationMatrix() * track.matrix()).colwise() +
				         Eigen::Vector3f(map_vec3(hgt->left_in_right.position)))
				            .array();
			}
			if (same_hand(p.dirs, track)) {
				seen = TrackSeen::Hand;
			} else {
				p.valid = false;
				hgt->mp_outputs[hand][view].other_hand = true; // no gestures from it either
				hgt->mp_filter[hand][view].reset();
				// Not this hand's marks: out of this frame's fit too (until 2026-12-04 only MediaPipe's own state was
				// cleared and the other object's 21 points were still fitted, pulling the hand toward it).
				hgt->keypoint_outputs[hand].views[view].active = false;
				if (t_hand_diag_on()) {
					struct t_hand_diag_rec r = {};
					r.kind = T_HAND_DIAG_EVENT;
					r.hand = (int8_t)hand;
					r.view = (int8_t)view;
					r.code = T_HAND_DIAG_EV_MP_REJECT;
					r.frame_ns = (int64_t)hgt->current_frame_timestamp;
					t_hand_diag_put(&r);
				}
			}
		}
		float presence = 0;
		for (const auto &o : hgt->mp_outputs[hand]) {
			presence = o.valid ? fmaxf(presence, o.presence) : presence;
		}
		detection_log("S,%lld,%d,%d,%.3f\n", (long long)hgt->current_frame_timestamp, hand, (int)seen, presence);
		const bool drop = hgt->track_check[hand].update((int64_t)hgt->current_frame_timestamp,
		                                                hgt->this_frame_hand_detected[hand], seen, presence);
		if (drop) {
			HG_DEBUG(hgt, "Dropped hand %d: no hand there", hand);
			hgt->this_frame_hand_detected[hand] = false;
			hgt->frame_note[hand] = "not-a-hand";
			hgt->views[0].regions_of_interest_this_frame[hand].found = false;
			hgt->views[1].regions_of_interest_this_frame[hand].found = false;
		}
	}
}

bool
hand_too_far(struct HandTracking *hgt, xrt_hand_joint_set &set)
{
	xrt_vec3 dp = set.values.hand_joint_set_default[XRT_HAND_JOINT_PALM].relation.pose.position;
	return (m_vec3_len(dp) > hgt->tuneable_values.max_hand_dist.val);
}

void
scribble_image_boundary(struct HandTracking *hgt)
{
	for (int view_idx = 0; view_idx < 2; view_idx++) {
		struct ht_view *view = &hgt->views[view_idx];

		cv::Mat &debug_frame = view->debug_out_to_this;
		t_camera_extra_info_one_view &info = hgt->views[view_idx].camera_info;

		if (info.boundary_type == HT_IMAGE_BOUNDARY_CIRCLE) {
			int center_x = hgt->last_frame_one_view_size_px.w * info.boundary.circle.normalized_center.x;
			int center_y = hgt->last_frame_one_view_size_px.h * info.boundary.circle.normalized_center.y;
			cv::circle(debug_frame, {center_x, center_y},
			           info.boundary.circle.normalized_radius * hgt->last_frame_one_view_size_px.w,
			           hsv2rgb(270.0, 0.5, 0.5), 2);
		}
	}
}

/*
 *
 * Member functions.
 *
 */

HandTracking::HandTracking()
{
	this->base.process = &HandTracking::cCallbackProcess;
	this->base.destroy = &HandTracking::cCallbackDestroy;
	u_sink_debug_init(&this->debug_sink_ann);
	u_sink_debug_init(&this->debug_sink_model);
}

HandTracking::~HandTracking()
{
	u_sink_debug_destroy(&this->debug_sink_ann);
	u_sink_debug_destroy(&this->debug_sink_model);

	xrt_frame_reference(&this->visualizers.old_frame, NULL);

	// Stop all the workers before we release the ONNX state
	this->search_job.stop(); // first: it uses the groups and the models
	u_worker_group_reference(&this->search_group, NULL);
	u_worker_thread_pool_reference(&this->search_pool, NULL);
	u_worker_group_reference(&this->views[0].tile_group, NULL);
	u_worker_group_reference(&this->views[1].tile_group, NULL);
	u_worker_group_reference(&this->group, NULL);

	release_onnx_state(&this->views[0].keypoint[0]);
	release_onnx_state(&this->views[0].keypoint[1]);
	release_onnx_state(&this->views[0].detection);

	release_onnx_state(&this->views[1].keypoint[0]);
	release_onnx_state(&this->views[1].keypoint[1]);
	release_onnx_state(&this->views[1].detection);
	for (int v = 0; v < 2; v++) {
		for (int h = 0; h < 2; h++) {
			release_onnx_state(&this->views[v].keypoint_mp[h]);
			release_onnx_state(&this->views[v].pinch_img[h]);
		}
	}
	release_onnx_state(&this->gesture_embedder);
	release_onnx_state(&this->gesture_classifier);

	t_stereo_camera_calibration_reference(&this->calib, NULL);

	lm::optimizer_destroy(&this->kinematic_hands[0]);
	lm::optimizer_destroy(&this->kinematic_hands[1]);

	u_var_remove_root((void *)&this->base);
	u_frame_times_widget_teardown(&this->ft_widget);
}

/*!
 * Gesture measurements from MediaPipe's outputs (mp_outputs; nothing the 3D fit writes); published at the end of the
 * frame with the hand's outcome. One job for both hands: they share the gesture models' inputs.
 */
static void
run_gestures(void *ptr)
{
	HandTracking *hgt = (HandTracking *)ptr;
	if (hgt->gestures_enabled) {
		for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
			try {
				compute_hand_gestures(hgt, hand_idx, &hgt->gestures_pending[hand_idx]);
				compute_custom_gesture(hgt, hand_idx, &hgt->gestures_pending[hand_idx]);
				{
					// "J": what the pinch is decided from (frame time, hand, usable, thumb to index / palm width).
					const struct t_hand_gestures &g = hgt->gestures_pending[hand_idx];
					detection_log("J,%lld,%d,%d,%.4f\n", (long long)hgt->current_frame_timestamp, hand_idx,
					              g.valid && g.joint_features_valid ? 1 : 0, g.joint_features[gesture::F_THUMB_INDEX]);
				}
				// Development: each view's own reading (MERCURY_DETECTION_LOG "G" lines: frame time ns, hand,
				// view, valid, presence, pinch distance / palm width, category, category score, view used).
				static const bool log_views = getenv("MERCURY_DETECTION_LOG") != nullptr;
				if (log_views) {
					for (int v = 0; v < 2; v++) {
						const HandTracking::mp_view_output &o = hgt->mp_outputs[hand_idx][v];
						if (!o.valid) {
							continue;
						}
						struct t_hand_gestures g;
						compute_hand_gestures(hgt, hand_idx, &g, v);
						detection_log("G,%lld,%d,%d,%d,%.3f,%.4f,%d,%.3f,%d\n",
						              (long long)hgt->current_frame_timestamp, hand_idx, v, g.valid ? 1 : 0,
						              o.presence, g.pinch_distance_normalized, (int)g.category,
						              g.category_score, hgt->mp_gesture_view[hand_idx]);
						// "Q": the view's joint features (frame time ns, hand, view, presence, usable, gesture::Feature).
						char line[512];
						int n = snprintf(line, sizeof(line), "Q,%lld,%d,%d,%.3f,%d",
						                 (long long)hgt->current_frame_timestamp, hand_idx, v, o.presence,
						                 g.valid && g.joint_features_valid ? 1 : 0);
						for (int f = 0; f < gesture::kFeatureCount && n < (int)sizeof(line); f++) {
							n += snprintf(line + n, sizeof(line) - n, ",%.4f", g.joint_features[f]);
						}
						detection_log("%s\n", line);
					}
				}
			} catch (const std::exception &e) {
				HG_WARN(hgt, "Gesture models failed, gestures off: %s", e.what());
				hgt->gestures_enabled = false;
				hgt->gestures_pending[hand_idx] = {};
			}
		}
	}
}

/*!
 * How far MediaPipe's landmarks are from the followed hand's points in the camera it read them in (mm at the hand's distance,
 * followed_hand_off_mm), below 0 when it saw no hand. Its crop is placed on that hand: seeing one isn't yet seeing that one.
 */
static float
followed_off_mm(const struct HandTracking *hgt, int hand)
{
	float best = -1.0f, presence = 0.0f;
	for (int v = 0; v < 2; v++) {
		const HandTracking::mp_view_output &o = hgt->mp_outputs[hand][v];
		if ((hgt->follow[hand].views & (1u << v)) == 0 || !o.valid || o.presence < hgt->tuneable_values.mediapipe_presence ||
		    o.presence <= presence) {
			continue;
		}
		const xrt_pose move = v == 0 ? xrt_pose XRT_POSE_IDENTITY : hgt->left_in_right;
		std::array<Eigen::Vector3f, 21> points, dirs;
		for (int i = 0; i < 21; i++) {
			points[i] = map_quat(move.orientation) * map_vec3(hgt->follow[hand].points[i]) + map_vec3(move.position);
			dirs[i] = mediapipe_crop_direction(o.rot, o.radius, o.landmarks[i * 3], o.landmarks[i * 3 + 1]);
		}
		best = followed_hand_off_mm(points, dirs, hand == 1, o.handedness);
		presence = o.presence;
	}
	return best;
}

/*!
 * MediaPipe on the hands that are looked for while someone else still has them somewhere: is there a hand? Without it a hand once
 * in doubt stayed in doubt, also with the one who follows it right on it, until it was dropped (2026-12-25: 30 of 30 times). What
 * the search has found and MediaPipe read there stays as it is. After the frame's keypoint jobs.
 */
static void
read_doubted(struct HandTracking *hgt)
{
	hgt->doubted_off_mm[0] = hgt->doubted_off_mm[1] = -1.0f;
	if (!hgt->gestures_enabled) {
		return;
	}
	for (int h = 0; h < 2; h++) {
		if (!hgt->doubted(h)) {
			continue;
		}
		const Eigen::Array<float, 3, 21> own_points = hgt->pose_predicted_keypoints[h];
		HandTracking::mp_view_output own_outputs[2];
		HandTracking::mp_previous own_prev[2];
		for (int v = 0; v < 2; v++) {
			own_outputs[v] = hgt->mp_outputs[h][v];
			own_prev[v] = hgt->mp_prev[h][v];
			hgt->mp_outputs[h][v].valid = false;
			hgt->mp_prev[h][v].valid = false; // the crop goes where the hand is said to be
		}
		for (int i = 0; i < 21; i++) {
			hgt->pose_predicted_keypoints[h].col(i) = map_vec3(hgt->follow[h].points[i]);
		}
		for (int v = 0; v < 2; v++) {
			if ((hgt->follow[h].views & (1u << v)) != 0) {
				struct keypoint_estimation_run_info inf = {};
				inf.view = &hgt->views[v];
				inf.hand_idx = h;
				run_gesture_mediapipe(&inf);
			}
		}
		hgt->doubted_off_mm[h] = followed_off_mm(hgt, h);
		hgt->pose_predicted_keypoints[h] = own_points;
		for (int v = 0; v < 2; v++) {
			hgt->mp_outputs[h][v] = own_outputs[v];
			hgt->mp_prev[h][v] = own_prev[v];
		}
	}
}

//! One hand's 3D fit: the hands' fits share nothing that changes.
struct hand_fit_job
{
	HandTracking *hgt;
	int hand;
	xrt_hand_joint_set *out;
	float smoothing_factor;
	bool optimize_hand_size;
	float out_hand_size;
	float reprojection_error;
	bool failed;
};

//! Measures a hand's size from this frame, beside its fit.
struct hand_size_job
{
	HandTracking *hgt;
	lm::KinematicHandLM *copy;
	one_frame_input observation;
	float smoothing_factor;
	float size;
};

static void
run_hand_size(void *ptr)
{
	hand_size_job &job = *(hand_size_job *)ptr;
	try {
		job.size = lm::optimizer_measure_size(job.copy, job.observation, job.smoothing_factor, job.hgt->target_hand_size,
		                                      job.hgt->tuneable_values.amt_use_depth.val);
	} catch (const std::exception &e) {
		HG_ERROR(job.hgt, "Exception measuring the hand size: %s", e.what());
	}
}

//! Both cameras have MediaPipe's landmarks of the hand, are sure of it, and agree: what its size can be told from.
static bool
good_for_size(struct HandTracking *hgt, int hand)
{
	std::array<float, 21> miss;
	for (int i = 0; i < 21; i++) {
		if (!hgt->stereo[hand][i].valid) {
			return false;
		}
		miss[i] = hgt->stereo[hand][i].miss;
	}
	for (int v = 0; v < 2; v++) {
		if (!hgt->keypoint_outputs[hand].views[v].active || hgt->from_mercury[hand][v] ||
		    hgt->mp_outputs[hand][v].presence < 0.8f) {
			return false;
		}
	}
	std::nth_element(miss.begin(), miss.begin() + 10, miss.end());
	return miss[10] < 0.004f && hgt->last_frame_hand_detected[hand] && hgt->display_gate.frames[hand] >= 10;
}

static void
run_hand_fit(void *ptr)
{
	hand_fit_job &job = *(hand_fit_job *)ptr;
	HandTracking *hgt = job.hgt;
	try {
		lm::optimizer_run(hgt->kinematic_hands[job.hand],                    //
		                  hgt->keypoint_outputs[job.hand],                   //
		                  !hgt->last_frame_hand_detected[job.hand],          //
		                  job.smoothing_factor,                              //
		                  job.optimize_hand_size,                            //
		                  hgt->target_hand_size,                             //
		                  hgt->hand_size_refinement.getHandSizeErrorMul(),   //
		                  hgt->tuneable_values.amt_use_depth.val,            //
		                  *job.out,                                          //
		                  job.out_hand_size,                                 //
		                  job.reprojection_error);
	} catch (const std::exception &e) {
		HG_ERROR(hgt, "Exception in the 3D fit: %s", e.what());
		job.failed = true;
	}
}

static void
callback_process_unsafe(HandTracking *hgt,
                        struct xrt_frame *left_frame,
                        struct xrt_frame *right_frame,
                        struct xrt_hand_joint_set *out_left_hand,
                        struct xrt_hand_joint_set *out_right_hand,
                        int64_t *out_timestamp_ns)
{

	struct xrt_hand_joint_set *out_xrt_hands[2] = {out_left_hand, out_right_hand};
	const int64_t stage_start_ns = (int64_t)os_monotonic_get_ns();


	/*
	 * Setup views.
	 */

	assert(left_frame->width == right_frame->width);
	assert(left_frame->height == right_frame->height);

	const int full_height = left_frame->height;
	const int full_width = left_frame->width * 2;

	if ((left_frame->width != (uint32_t)hgt->last_frame_one_view_size_px.w) ||
	    (left_frame->height != (uint32_t)hgt->last_frame_one_view_size_px.h)) {
		xrt_size new_one_view_size;
		new_one_view_size.h = left_frame->height;
		new_one_view_size.w = left_frame->width;
		// Could be an assert, should never happen after first frame.
		if (!handle_changed_image_size(hgt, new_one_view_size)) {
			return;
		}
	}

	const int view_width = hgt->last_frame_one_view_size_px.w;
	const int view_height = hgt->last_frame_one_view_size_px.h;

	const cv::Size full_size = cv::Size(full_width, full_height);
	const cv::Size view_size = cv::Size(view_width, view_height);
	const cv::Point view_offsets[2] = {cv::Point(0, 0), cv::Point(view_width, 0)};

	hgt->views[0].run_model_on_this = cv::Mat(view_size, CV_8UC1, left_frame->data, left_frame->stride);
	hgt->views[1].run_model_on_this = cv::Mat(view_size, CV_8UC1, right_frame->data, right_frame->stride);

	for (int v = 0; v < 2; v++) {
		const struct xrt_frame *f = v == 0 ? left_frame : right_frame;
		hgt->views[v].frame = v == 0 ? left_frame : right_frame;
		if (hgt->views[v].make != nullptr) {
			hgt->views[v].made = std::make_unique<std::once_flag>();
		}
		hgt->views[v].fine = fine_in_frame(f->data, f->size, f->stride, f->height, hgt->fine_width, hgt->fine_height);
		hgt->views[v].fine_is_small = hgt->views[v].fine.data == nullptr;
		if (hgt->views[v].fine_is_small) {
			hgt->views[v].fine = fine_in_frame(f->data, f->size, f->stride, f->height, hgt->fine_small_width,
			                                   hgt->fine_small_height);
		}
	}
	if (hgt->has_small_view && hgt->views[0].fine.data != nullptr) {
		show_view_kind(hgt, hgt->views[0].fine_is_small ? 1 : 0);
	}

	hgt->debug_scribble =
	    u_sink_debug_is_active(&hgt->debug_sink_ann) && u_sink_debug_is_active(&hgt->debug_sink_model);

	cv::Mat debug_output = {};
	xrt_frame *debug_frame = nullptr;

	// If we're outputting to a debug image, setup the image.
	if (hgt->debug_scribble) {
		u_frame_create_one_off(XRT_FORMAT_R8G8B8, full_width, full_height, &debug_frame);
		debug_frame->timestamp = hgt->current_frame_timestamp;

		debug_output = cv::Mat(full_size, CV_8UC3, debug_frame->data, debug_frame->stride);

		cv::cvtColor(hgt->views[0].picture(), debug_output(cv::Rect(view_offsets[0], view_size)),
		             cv::COLOR_GRAY2BGR);
		cv::cvtColor(hgt->views[1].picture(), debug_output(cv::Rect(view_offsets[1], view_size)),
		             cv::COLOR_GRAY2BGR);

		hgt->views[0].debug_out_to_this = debug_output(cv::Rect(view_offsets[0], view_size));
		hgt->views[1].debug_out_to_this = debug_output(cv::Rect(view_offsets[1], view_size));
		scribble_image_boundary(hgt);

		// Let's check that the collage size is actually as big as we think it is
		static_assert(1064 == (8 + ((128 + 8) * 4) + ((320 + 8)) + ((80 + 8) * 2) + 8));
		static_assert(504 == (240 + 240 + 8 + 8 + 8));
		static_assert(552 == (8 + (128 + 8) * 4));

		const int w = 1064;
		const int h = 552;

		u_frame_create_one_off(XRT_FORMAT_L8, w, h, &hgt->visualizers.xrtframe);
		hgt->visualizers.xrtframe->timestamp = hgt->current_frame_timestamp;

		cv::Size size = cv::Size(w, h);

		hgt->visualizers.mat =
		    cv::Mat(size, CV_8U, hgt->visualizers.xrtframe->data, hgt->visualizers.xrtframe->stride);

		if (hgt->visualizers.old_frame == NULL) {
			// There wasn't a previous frame so let's setup the background
			hgt->visualizers.mat = 255;
		} else {
			// They had better be the same size.
			memcpy(hgt->visualizers.xrtframe->data, hgt->visualizers.old_frame->data,
			       hgt->visualizers.old_frame->size);
			xrt_frame_reference(&hgt->visualizers.old_frame, NULL);
		}
	}

	check_new_user_event(hgt);

	hgt->frame_note[0] = hgt->frame_note[1] = NULL;
	hgt->detection_score[0] = hgt->detection_score[1] = -1.0f; // not searched this frame

	{
		std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
		hgt->follow_on = hgt->follow_next_on;
		hgt->follow[0] = hgt->follow_next[0], hgt->follow[1] = hgt->follow_next[1];
		hgt->follow_next[0].let_go = hgt->follow_next[1].let_go = false;
		if (hgt->view_kind_now != 0) {
			// Given in the first view's axes, used in this one's.
			xrt_quat into;
			math_quat_invert(&hgt->view_kinds[hgt->view_kind_now].to_first, &into);
			for (t_hand_follow &f : hgt->follow) {
				for (xrt_vec3 &p : f.points) {
					math_quat_rotate_vec3(&into, &p, &p);
				}
				for (int k = 0; k < f.not_here_count; k++) {
					math_quat_rotate_vec3(&into, &f.not_here[k], &f.not_here[k]);
				}
			}
		}
		for (int v = 0; v < 2 && hgt->small_turn_new; v++) {
			const xrt_quat &q = hgt->small_turn_next[v];
			hgt->views[v].fine_small_turn = Eigen::Quaternionf(q.w, q.x, q.y, q.z);
		}
		hgt->small_turn_new = false;
	}
	for (int h = 0; h < 2; h++) {
		if (hgt->followed(h) || hgt->follow[h].let_go) {
			hgt->this_frame_hand_detected[h] = hgt->last_frame_hand_detected[h] = false;
			hgt->views[0].regions_of_interest_this_frame[h].found = false;
			hgt->views[1].regions_of_interest_this_frame[h].found = false;
			hgt->history_hands[h].clear();
			hgt->display_gate.lost(h);
		}
	}

	// Every now and then if we're not already tracking both hands, try to detect new hands.
	bool saw_both_hands_last_frame = (hgt->last_frame_hand_detected[0] || hgt->followed(0)) &&
	                                 (hgt->last_frame_hand_detected[1] || hgt->followed(1));
	if (!saw_both_hands_last_frame || hgt->tuneable_values.always_run_detection_model) {
		// Where the followed hands are in the views, for the detector's overlap rules only.
		for (int h = 0; h < 2; h++) {
			if (!hgt->followed(h) || !hgt->follow[h].placed) {
				continue;
			}
			Eigen::Array<float, 3, 21> at;
			for (int i = 0; i < 21; i++) {
				at.col(i) = map_vec3(hgt->follow[h].points[i]);
			}
			int outside[2];
			back_project(hgt, at, h, false, outside);
			for (int v = 0; v < 2; v++) {
				hand_region_of_interest &roi = hgt->views[v].regions_of_interest_this_frame[h];
				roi.provenance = ROIProvenance::POSE_PREDICTION;
				/*
				 * Any part of it in the picture counts. With max_num_outside_view's 5 joints a hand half out of a top
				 * picture was neither painted over nor told apart, and found again as the missing one.
				 */
				roi.found = outside[v] < 19;
			}
		}
		dispatch_and_process_hand_detections(hgt);
		for (int h = 0; h < 2; h++) {
			if (hgt->followed(h)) {
				hgt->views[0].regions_of_interest_this_frame[h].found = false;
				hgt->views[1].regions_of_interest_this_frame[h].found = false;
			}
		}
	}

	const int64_t stage_detect_ns = (int64_t)os_monotonic_get_ns();

	stop_everything_if_hands_are_overlapping(hgt);

	//!@todo does this go here?
	// If no hand regions of interest were found anywhere, there's no hand - register that in the state
	// tracker
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		if (!(hgt->views[0].regions_of_interest_this_frame[hand_idx].found ||
		      hgt->views[1].regions_of_interest_this_frame[hand_idx].found)) {
			hgt->this_frame_hand_detected[hand_idx] = false;
			if (hgt->frame_note[hand_idx] == NULL) {
				hgt->frame_note[hand_idx] = hgt->view_drop_note[hand_idx] != NULL ? hgt->view_drop_note[hand_idx]
				                            : hgt->last_frame_hand_detected[hand_idx] ? "no-region"
				                                                                      : "not-detected";
			}
		}
	}


	// Dispatch keypoint estimator neural nets
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		for (int view_idx = 0; view_idx < 2; view_idx++) {
			hgt->from_mercury[hand_idx][view_idx] = false;
		}
	}
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		hgt->mp_outputs[hand_idx][0].valid = hgt->mp_outputs[hand_idx][1].valid = false;
		hgt->mp_outputs[hand_idx][0].other_hand = hgt->mp_outputs[hand_idx][1].other_hand = false;
		hgt->mp_outputs[hand_idx][0].pinch = hgt->mp_outputs[hand_idx][1].pinch = -1.0f;
		// Only this frame's scores count (a view with no region keeps 0).
		hgt->keypoint_outputs[hand_idx].views[0].hand_score = hgt->keypoint_outputs[hand_idx].views[1].hand_score = 0;
	}
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		for (int view_idx = 0; view_idx < 2; view_idx++) {
			if (!hgt->views[view_idx].regions_of_interest_this_frame[hand_idx].found) {
				continue;
			}

			struct keypoint_estimation_run_info &inf = hgt->views[view_idx].run_info[hand_idx];
			inf.view = &hgt->views[view_idx];
			inf.hand_idx = hand_idx;
			u_worker_group_push(hgt->group, hgt->keypoint_estimation_run_func,
			                    &hgt->views[view_idx].run_info[hand_idx]);
		}
	}
	/*
	 * MediaPipe for the gestures only (mediapipe_fit off): once per tracked hand, in one view, as its own job alongside
	 * Mercury's (not before it in the same job: on 2026-11-25 that held the tracker to ~31 results a second live).
	 */
	const bool mp_gestures_only = hgt->tuneable_values.mediapipe_keypoints && !hgt->tuneable_values.mediapipe_fit &&
	                              hgt->gestures_enabled;
	if (mp_gestures_only) {
		for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
			int v = hgt->mp_gesture_view[hand_idx];
			const auto usable = [&](int view) {
				const hand_region_of_interest &roi = hgt->views[view].regions_of_interest_this_frame[hand_idx];
				return roi.found && roi.provenance != ROIProvenance::HAND_DETECTION;
			};
			if (!usable(v)) {
				v = 1 - v;
			}
			if (!usable(v)) {
				continue;
			}
			hgt->mp_gesture_view[hand_idx] = v;
			struct keypoint_estimation_run_info &inf = hgt->mp_gesture_info[hand_idx];
			inf.view = &hgt->views[v];
			inf.hand_idx = hand_idx;
			u_worker_group_push(hgt->group, run_gesture_mediapipe, &inf);
			// The other view too: the custom gesture mapping reads both cameras (MERCURY_MP_BOTH_VIEWS=1: also without it).
			const bool both_views =
			    hgt->tuneable_values.custom_gestures || debug_get_bool_option_mercury_mp_both_views();
			if (both_views && usable(1 - v)) {
				struct keypoint_estimation_run_info &o2 = hgt->mp_gesture_info_other[hand_idx];
				o2.view = &hgt->views[1 - v];
				o2.hand_idx = hand_idx;
				u_worker_group_push(hgt->group, run_gesture_mediapipe, &o2);
			}
		}
	}
	for (int h = 0; h < 2; h++) {
		if (!hgt->followed(h) || !hgt->gestures_enabled) {
			continue;
		}
		for (int i = 0; i < 21; i++) {
			hgt->pose_predicted_keypoints[h].col(i) = map_vec3(hgt->follow[h].points[i]);
		}
		for (int v = 0; v < 2; v++) {
			hgt->mp_prev[h][v].valid = false; // the crop goes where the hand is said to be
			if ((hgt->follow[h].views & (1u << v)) != 0) {
				struct keypoint_estimation_run_info &inf = v == 0 ? hgt->mp_gesture_info[h] : hgt->mp_gesture_info_other[h];
				inf.view = &hgt->views[v];
				inf.hand_idx = h;
				u_worker_group_push(hgt->group, run_gesture_mediapipe, &inf);
			}
		}
	}
	u_worker_group_wait_all(hgt->group);
	read_doubted(hgt);
	const int64_t stage_keypoints_ns = (int64_t)os_monotonic_get_ns();
	if (hgt->tuneable_values.mediapipe_keypoints) {
		mediapipe_remember(hgt);
	}
	if (hgt->tuneable_values.mediapipe_keypoints && debug_get_bool_option_mercury_track_check()) {
		check_tracks(hgt);
	}
	measure_stereo(hgt);
	if (mp_gestures_only) {
		// Keep the view while MediaPipe sees the hand there; else try the other one next frame.
		for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
			const int v = hgt->mp_gesture_view[hand_idx];
			const HandTracking::mp_view_output &o = hgt->mp_outputs[hand_idx][v];
			if (!(o.valid && o.presence >= hgt->tuneable_values.mediapipe_presence)) {
				hgt->mp_gesture_view[hand_idx] = 1 - v;
			}
		}
	}

	// The gestures and the two hands' fits run alongside each other (nothing of one is used by another): one after the other
	// they were 3 ms of a frame's 16.7.
	if (hgt->gestures_enabled) {
		u_worker_group_push(hgt->group, run_gestures, hgt);
	}

	const int64_t stage_gestures_ns = (int64_t)os_monotonic_get_ns();

	// Hand size refinement/optimization state
	bool optimize_hand_size;
	{
		constexpr size_t kLH = 0;
		constexpr size_t kRH = 1;

		// input data

		const std::array<HandSizeRefinement::ViewData, kNumViews> view_data{
		    HandSizeRefinement::ViewData{{
		        {hgt->views[0].regions_of_interest_this_frame[kLH].found},
		        {hgt->views[0].regions_of_interest_this_frame[kRH].found},
		    }},
		    HandSizeRefinement::ViewData{{
		        {hgt->views[1].regions_of_interest_this_frame[kLH].found},
		        {hgt->views[1].regions_of_interest_this_frame[kRH].found},
		    }},
		};

		const std::array<HandSizeRefinement::HandData, kNumHands> hand_data{
		    HandSizeRefinement::HandData{
		        .this_frame_hand_detected = hgt->this_frame_hand_detected[0],
		        .hand_seen_before = hgt->hand_seen_before[0],
		    },
		    HandSizeRefinement::HandData{
		        .this_frame_hand_detected = hgt->this_frame_hand_detected[1],
		        .hand_seen_before = hgt->hand_seen_before[1],
		    },
		};

		optimize_hand_size = hgt->hand_size_refinement.framePreOptimizer(view_data, hand_data);

		hgt->target_hand_size = hgt->hand_size_refinement.getTargetHandSize();

		optimize_hand_size = optimize_hand_size && hgt->tuneable_values.optimize_hand_size;
		if (debug_get_bool_option_mercury_size_learn()) {
			optimize_hand_size = false;
			hgt->target_hand_size = hgt->size_learner.size();
		}
	}

	// Dispatch the optimizers!
	hand_fit_job fits[2] = {};
	bool fitted[2] = {false, false};
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {


		int views_still_active = 0;
		for (int view_idx = 0; view_idx < 2; view_idx++) {
			if (!hgt->views[view_idx].regions_of_interest_this_frame[hand_idx].found) {
				// to the next view
				continue;
			}

			if (!hgt->keypoint_outputs[hand_idx].views[view_idx].active) {
				if (hgt->tuneable_values.detection_any_view) {
					// Drop just this view: a hand leaving one camera's image (still clearly in the other) was
					// removed whole, 4 of 5 short losses of a slowly moving hand on a PS VR2 recording.
					HG_DEBUG(hgt, "Dropping view %d of hand %d because keypoint estimator said to", view_idx,
					         hand_idx);
					hgt->view_drop_note[hand_idx] = "keypoint-dropped-view";
					hgt->views[view_idx].regions_of_interest_this_frame[hand_idx].found = false;
					continue;
				}
				HG_DEBUG(hgt, "Removing hand %d because keypoint estimator said to!", hand_idx);
				hgt->this_frame_hand_detected[hand_idx] = false;
				hgt->frame_note[hand_idx] = "keypoint-not-hand";
			} else {
				views_still_active++;
			}
		}
		if (hgt->tuneable_values.detection_any_view && views_still_active == 0) {
			hgt->this_frame_hand_detected[hand_idx] = false;
			if (hgt->frame_note[hand_idx] == NULL) {
				hgt->frame_note[hand_idx] = "keypoint-dropped-all-views";
			}
		}

		if (!hgt->this_frame_hand_detected[hand_idx]) {
			continue;
		}

		// propagate "no ROI" to "no keypoint outputs"
		// TODO seems redundant?
		for (int view = 0; view < 2; view++) {
			hand_region_of_interest &from_model = hgt->views[view].regions_of_interest_this_frame[hand_idx];
			if (!from_model.found) {
				hgt->keypoint_outputs[hand_idx].views[view].active = false;
			}
		}

		if (hgt->tuneable_values.scribble_keypoint_model_outputs && hgt->debug_scribble) {
			for (int view_idx = 0; view_idx < 2; view_idx++) {

				if (!hgt->keypoint_outputs[hand_idx].views[view_idx].active) {
					continue;
				}

				back_project_keypoint_output(hgt, hand_idx, view_idx);
			}
		}

		float smoothing_factor = hgt->tuneable_values.opt_smooth_factor.val;

		if (hgt->last_frame_hand_detected[hand_idx]) {
			if (hgt->tuneable_values.enable_framerate_based_smoothing) {
				int64_t one_before = *hgt->history_timestamps.get_at_age(0);
				int64_t now = hgt->current_frame_timestamp;

				uint64_t diff = now - one_before;
				double diff_d = time_ns_to_s(diff);
				smoothing_factor = hgt->tuneable_values.opt_smooth_factor.val * (1 / 60.0f) / diff_d;
			}
		}

		hand_fit_job &job = fits[hand_idx];
		job.hgt = hgt;
		job.hand = hand_idx;
		job.out = out_xrt_hands[hand_idx];
		job.smoothing_factor = smoothing_factor;
		job.optimize_hand_size = optimize_hand_size;
		fitted[hand_idx] = true;
	}
	{
		// Development, MERCURY_TEST_ONE_VIEW=<view>[,<every ms>,<for ms>]: the 3D fit gets only that camera where both see the
		// hand (for a while, now and then), so what it makes of one can be compared with where the two meet ("K" lines).
		static const char *const one = getenv("MERCURY_TEST_ONE_VIEW");
		int view = 0, every = 1, span = 1;
		if (one != nullptr) {
			sscanf(one, "%d,%d,%d", &view, &every, &span);
		}
		const int64_t ms = (int64_t)hgt->current_frame_timestamp / U_TIME_1MS_IN_NS;
		for (int h = 0; one != nullptr && ms % std::max(every, 1) < span && h < 2; h++) {
			const int keep = view != 0 ? 1 : 0;
			if (fitted[h] && hgt->keypoint_outputs[h].views[0].active && hgt->keypoint_outputs[h].views[1].active) {
				hgt->keypoint_outputs[h].views[1 - keep].active = false;
			}
		}
	}
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		if (fitted[hand_idx]) {
			weigh_joints(hgt, hand_idx);
		}
	}
	hand_size_job sizes[2] = {};
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		if (!debug_get_bool_option_mercury_size_learn() || !fitted[hand_idx] ||
		    !hgt->size_learner.wants(good_for_size(hgt, hand_idx))) {
			continue;
		}
		sizes[hand_idx] = {hgt, lm::optimizer_copy(hgt->kinematic_hands[hand_idx]), hgt->keypoint_outputs[hand_idx],
		                   fits[hand_idx].smoothing_factor, 0.0f};
		u_worker_group_push(hgt->group, run_hand_size, &sizes[hand_idx]);
	}
	if (fitted[0] && fitted[1]) {
		u_worker_group_push(hgt->group, run_hand_fit, &fits[0]);
		run_hand_fit(&fits[1]); // this thread needn't wait idle
	} else if (fitted[0] || fitted[1]) {
		run_hand_fit(&fits[fitted[0] ? 0 : 1]);
	}
	u_worker_group_wait_all(hgt->group);
	for (hand_size_job &job : sizes) {
		if (job.copy != nullptr) {
			hgt->size_learner.add(job.size);
			detection_log("Z,%lld,%.2f,%.2f,%zu\n", (long long)hgt->current_frame_timestamp, job.size * 1e3f,
			              hgt->size_learner.size() * 1e3f, hgt->size_learner.count());
			lm::optimizer_destroy(&job.copy);
		}
	}
	hgt->size_learner.step();

	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		if (!fitted[hand_idx]) {
			continue;
		}
		struct xrt_hand_joint_set *put_in_set = out_xrt_hands[hand_idx];
		const float reprojection_error_threshold = hgt->tuneable_values.max_reprojection_error.val;
		const float reprojection_error = fits[hand_idx].reprojection_error;
		const float out_hand_size = fits[hand_idx].out_hand_size;
		hgt->diag_reprojection[hand_idx] = fits[hand_idx].failed ? -1.0f : reprojection_error;

		if (fits[hand_idx].failed) {
			hgt->this_frame_hand_detected[hand_idx] = false;
			hgt->frame_note[hand_idx] = "other";
			continue;
		}
		if (reprojection_error > reprojection_error_threshold) {
			HG_DEBUG(hgt, "Reprojection error above threshold!");
			hgt->this_frame_hand_detected[hand_idx] = false;
			hgt->frame_note[hand_idx] = "reprojection";
			continue;
		}

		if (hand_too_far(hgt, *put_in_set)) {
			HG_DEBUG(hgt, "Hand too far away");
			hgt->this_frame_hand_detected[hand_idx] = false;
			hgt->frame_note[hand_idx] = "too-far";
			continue;
		}


		hgt->hand_size_refinement.frameHandPostOptimizer(out_hand_size, reprojection_error,
		                                                 hgt->keypoint_outputs[hand_idx]);

		u_hand_joints_apply_joint_width(put_in_set);



		put_in_set->hand_pose.pose = hgt->hand_pose_camera_offset;
		put_in_set->hand_pose.relation_flags = valid_flags_ht;
		apply_joint_trust_flags(hgt, hand_idx, put_in_set); // A3/4b: per-joint flags, MERCURY_JOINT_FLAGS

		Eigen::Array<float, 3, 21> asf = {};



		hand_joint_set_to_eigen_21(*put_in_set, asf);

		back_project(hgt,                                                                    //
		             asf,                                                                    //
		             hand_idx,                                                               //
		             hgt->tuneable_values.scribble_optimizer_outputs && hgt->debug_scribble, //
		             NULL                                                                    //
		);

		log_joints(hgt, hand_idx, asf);
		{
			// The fitted hand's own fingertip distances, with the gestures of the same frame.
			struct t_hand_gestures &g = hgt->gestures_pending[hand_idx];
			gesture::Landmarks lm;
			for (int i = 0; i < 21; i++) {
				lm.p[i] = {asf(0, i), asf(1, i), asf(2, i)};
			}
			lm.valid = true;
			g.tips_fit_valid = gesture::tipDistances(lm, g.tip_fit);
			g.fit_palm_m = gesture::palmWidth(lm).value;
		}
		hgt->history_hands[hand_idx].push_back(asf);
		hgt->display_gate.tracked(hand_idx);
	}

	const int64_t stage_fit_ns = (int64_t)os_monotonic_get_ns();

	// Push our timestamp back as well
	hgt->history_timestamps.push_back(hgt->current_frame_timestamp);

	hgt->hand_size_refinement.framePost();

	// Gestures: valid only for a hand tracked this frame (same camera frame as its joints).
	{
		std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
		for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
			struct t_hand_gestures g = hgt->gestures_enabled ? hgt->gestures_pending[hand_idx] : t_hand_gestures{};
			const bool elsewhere = hgt->followed(hand_idx) && hgt->follow[hand_idx].views != 0;
			g.follow_off_mm = elsewhere ? followed_off_mm(hgt, hand_idx) : hgt->doubted_off_mm[hand_idx];
			if (elsewhere) {
				gesture::Landmarks lm;
				for (int i = 0; i < 21; i++) {
					const xrt_vec3 &q = hgt->follow[hand_idx].points[i];
					lm.p[i] = {q.x, q.y, q.z};
				}
				lm.valid = true;
				g.tips_fit_valid = gesture::tipDistances(lm, g.tip_fit);
				g.tips_fit_led = g.tips_fit_valid;
				g.fit_features_valid = g.tips_fit_valid && gesture::jointFeatures(lm, g.fit_features);
				g.fit_palm_m = gesture::palmWidth(lm).value;
			}
			g.valid = g.valid && (hgt->this_frame_hand_detected[hand_idx] || elsewhere);
			g.timestamp_ns = (int64_t)hgt->current_frame_timestamp;
			g.fit_error = hgt->this_frame_hand_detected[hand_idx] ? hgt->diag_reprojection[hand_idx] : -1.0f;
			if (t_hand_diag_on() && hgt->this_frame_hand_detected[hand_idx] && (g.tips_valid || g.tips_fit_valid)) {
				// Thumb-to-fingertip distances, MediaPipe's and the 3D hand's (t_hand_diag.h PINCH).
				struct t_hand_diag_rec r = {};
				r.kind = T_HAND_DIAG_PINCH;
				r.hand = (int8_t)hand_idx;
				r.view = -1;
				r.frame_ns = (int64_t)hgt->current_frame_timestamp;
				r.flags = (uint8_t)((g.tips_valid ? 1 : 0) | (g.tips_fit_valid ? 2 : 0));
				for (int f = 0; f < 4; f++) {
					r.f[f] = g.tip_distance[f];
					r.q[f] = g.tip_spread[f];
				}
				r.a[0] = g.tip_fit[0], r.a[1] = g.tip_fit[1], r.a[2] = g.tip_fit[2], r.b[0] = g.tip_fit[3];
				r.b[1] = g.fit_palm_m;
				r.b[2] = (float)g.tips_cameras;
				// Finger curl (reach: tip to wrist / knuckle to wrist; curled in ~1, straight 1.7-2): index, middle,
				// ring in c, little in code (x1000).
				r.c[0] = g.tip_reach[0], r.c[1] = g.tip_reach[1], r.c[2] = g.tip_reach[2];
				r.code = (int32_t)lroundf(g.tip_reach[3] * 1000.0f);
				t_hand_diag_put(&r);
			}
			hgt->gestures_out[hand_idx] = g;
			hgt->gestures_pending[hand_idx] = {};
		}
	}

	// State tracker tweaks
	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		out_xrt_hands[hand_idx]->is_active = hgt->this_frame_hand_detected[hand_idx];
		hgt->last_frame_hand_detected[hand_idx] = hgt->this_frame_hand_detected[hand_idx];

		hgt->hand_seen_before[hand_idx] =
		    hgt->hand_seen_before[hand_idx] || hgt->this_frame_hand_detected[hand_idx];

		if (!hgt->last_frame_hand_detected[hand_idx]) {
			hgt->views[0].regions_of_interest_this_frame[hand_idx].found = false;
			hgt->views[1].regions_of_interest_this_frame[hand_idx].found = false;
			hgt->history_hands[hand_idx].clear();
			hgt->display_gate.lost(hand_idx);
		}
	}

	// estimators next frame. Also, if next frame's hand will be outside of the camera's field of view, mark it as
	// inactive this frame. This stops issues where our hand detector detects hands that are slightly too close to
	// the edge, causing flickery hands.
	if (!hgt->tuneable_values.always_run_detection_model) {
		hgt->view_drop_note[0] = hgt->view_drop_note[1] = NULL; // the prediction notes why it drops a view
		predict_new_regions_of_interest(hgt);
		bool still_found[2] = {hgt->last_frame_hand_detected[0], hgt->last_frame_hand_detected[1]};
		still_found[0] = hgt->views[0].regions_of_interest_this_frame[0].found ||
		                 hgt->views[1].regions_of_interest_this_frame[0].found;
		still_found[1] = hgt->views[0].regions_of_interest_this_frame[1].found ||
		                 hgt->views[1].regions_of_interest_this_frame[1].found;

		for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
			out_xrt_hands[hand_idx]->is_active = still_found[hand_idx];
		}
	}

	{
		// Each hand's outcome this frame (trace): tracked, acquired, or not, and why (diagnosis of losses).
		char st[2][48];
		for (int i = 0; i < 2; i++) {
			const bool now = hgt->this_frame_hand_detected[i], before = hgt->last_frame_hand_detected[i];
			snprintf(st[i], sizeof(st[i]), "%s%s", now ? (before ? "tracked" : "acquired") : (before ? "LOST:" : "none:"),
			         now ? "" : (hgt->frame_note[i] != NULL ? hgt->frame_note[i] : "other"));
		}
		HG_TRACE(hgt, "Frame %.3f: left %s, right %s", (double)hgt->current_frame_timestamp / 1e9, st[0], st[1]);

		for (int i = 0; i < 2; i++) {
			detection_log("F,%lld,%d,%d,%s\n", (long long)hgt->current_frame_timestamp, i,
			              hgt->this_frame_hand_detected[i] ? 1 : 0,
			              hgt->frame_note[i] != NULL ? hgt->frame_note[i] : "-");
			// "T": where each track is in each view (frame time ns, hand, view, centre and size in view pixels).
			for (int v = 0; v < 2; v++) {
				const hand_region_of_interest &roi = hgt->views[v].regions_of_interest_this_frame[i];
				if (hgt->this_frame_hand_detected[i] && roi.found) {
					detection_log("T,%lld,%d,%d,%.1f,%.1f,%.1f\n", (long long)hgt->current_frame_timestamp, i, v,
					              roi.center_px.x, roi.center_px.y, roi.size_px);
				}
			}
		}
		// The same outcomes, counted for the status report (t_hand_tracking_sync_mercury_take_loss_stats).
		std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
		// Time between processed frames: frames with a hand to search for take longer, so a share of frames understates
		// the time a hand is missing. Pauses (hand tracking off) don't count.
		const int64_t frame_ns = (int64_t)hgt->current_frame_timestamp;
		int64_t dt_ns = hgt->loss_last_ns != 0 ? frame_ns - hgt->loss_last_ns : 0;
		dt_ns = dt_ns > 0 && dt_ns < 500 * U_TIME_1MS_IN_NS ? dt_ns : 0;
		hgt->loss_last_ns = frame_ns;
		const xrt_vec3 palms[2] = {
		    out_left_hand->values.hand_joint_set_default[XRT_HAND_JOINT_PALM].relation.pose.position,
		    out_right_hand->values.hand_joint_set_default[XRT_HAND_JOINT_PALM].relation.pose.position,
		};
		const bool one_place = hgt->this_frame_hand_detected[0] && hgt->this_frame_hand_detected[1] &&
		                       m_vec3_len(m_vec3_sub(palms[0], palms[1])) < 0.05f;
		for (int i = 0; i < 2; i++) {
			if (hgt->followed(i)) {
				hgt->loss_missing_ns[i] = 0;
				hgt->loss_was_tracked[i] = false;
				continue; // not Mercury's to find
			}
			struct t_hand_loss_stats &ls = hgt->loss_stats[i];
			ls.frames++;
			ls.time_ns += dt_ns;
			ls.same_place += one_place ? 1 : 0;
			if (hgt->this_frame_hand_detected[i]) {
				ls.tracked_ns += dt_ns;
				if (!hgt->loss_was_tracked[i]) {
					ls.acquired++;
				}
				hgt->loss_missing_ns[i] = 0;
			} else {
				hgt->loss_missing_ns[i] += dt_ns;
				ls.longest_missing_ns = std::max(ls.longest_missing_ns, hgt->loss_missing_ns[i]);
				const float score = hgt->detection_score[i];
				ls.detector_score[score < 0.0f ? 0 : score <= 0.3f ? 1 : score < 0.55f ? 2 : 3]++;
			}
			hgt->loss_was_tracked[i] = hgt->this_frame_hand_detected[i];
			ls.mediapipe_rejected_views += hgt->mp_rejected_views[i].exchange(0);
			if (hgt->this_frame_hand_detected[i]) {
				ls.tracked++;
				continue;
			}
			const char *note = hgt->frame_note[i] != NULL ? hgt->frame_note[i] : "other";
			if (!strcmp(note, "not-detected")) {
				ls.not_detected++;
			} else if (!strcmp(note, "refused-overlap")) {
				ls.refused++;
			} else if (!strcmp(note, "not-a-hand")) {
				ls.not_a_hand++;
			} else if (!strcmp(note, "no-region")) {
				ls.no_region++;
			} else if (!strcmp(note, "outside-view")) {
				ls.outside_view++;
			} else if (!strncmp(note, "keypoint", 8)) {
				ls.keypoint++;
				float best = 0.0f;
				for (int v = 0; v < 2; v++) {
					best = std::max(best, hgt->keypoint_outputs[i].views[v].hand_score);
				}
				ls.keypoint_score[best < 0.90f ? 0 : best < 0.96f ? 1 : best < 0.98f ? 2 : 3]++;
			} else if (!strcmp(note, "reprojection")) {
				ls.reprojection++;
			} else if (!strcmp(note, "too-far")) {
				ls.too_far++;
			} else if (!strcmp(note, "hands-overlap")) {
				ls.overlap++;
			} else {
				ls.other++;
			}
		}
	}

	for (int hand_idx = 0; hand_idx < 2; hand_idx++) {
		// Don't send the hand to OpenXR until it's been tracked for num_frames_before_display frames (MERCURY_NUM_FRAMES_BEFORE_DISPLAY, default 10)
		// UmeTrack checks each hand it is given itself (set_follow): no wait then.
		if (!hgt->follow_on && !hgt->display_gate.displayable(hand_idx, hgt->tuneable_values.num_frames_before_display)) {
			out_xrt_hands[hand_idx]->is_active = false;
		}
	}

	{
		// "P": this frame's stages (frame time ns, search, keypoint models, all of it, gestures, 3D fit, in us).
		const int64_t now_ns = (int64_t)os_monotonic_get_ns();
		detection_log("P,%lld,%lld,%lld,%lld,%lld,%lld\n", (long long)hgt->current_frame_timestamp,
		              (long long)(stage_detect_ns - stage_start_ns) / 1000,
		              (long long)(stage_keypoints_ns - stage_detect_ns) / 1000, (long long)(now_ns - stage_start_ns) / 1000,
		              (long long)(stage_gestures_ns - stage_keypoints_ns) / 1000,
		              (long long)(stage_fit_ns - stage_gestures_ns) / 1000);
	}

	// If the debug UI is active, push to the frame-timing widget
	u_frame_times_widget_push_sample(&hgt->ft_widget, hgt->current_frame_timestamp);

	// If the debug UI is active, push our debug frame
	if (hgt->debug_scribble) {
		u_sink_debug_push_frame(&hgt->debug_sink_ann, debug_frame);
		xrt_frame_reference(&debug_frame, NULL);

		// We don't dereference the model inputs/outputs frame here; we make a copy of it next frame and
		// dereference it then.
		u_sink_debug_push_frame(&hgt->debug_sink_model, hgt->visualizers.xrtframe);
		xrt_frame_reference(&hgt->visualizers.old_frame, hgt->visualizers.xrtframe);
		xrt_frame_reference(&hgt->visualizers.xrtframe, NULL);
	}

	// done!
}

void
HandTracking::cCallbackProcess(struct t_hand_tracking_sync *ht_sync,
                               struct xrt_frame *left_frame,
                               struct xrt_frame *right_frame,
                               struct xrt_hand_joint_set *out_left_hand,
                               struct xrt_hand_joint_set *out_right_hand,
                               int64_t *out_timestamp_ns)
{
	XRT_TRACE_MARKER();

	HandTracking *hgt = &HandTracking::fromC(ht_sync);

	hgt->current_frame_timestamp = left_frame->timestamp;

	// No filtering, fine to do this now. Also just a reminder that this took you 2 HOURS TO DEBUG THAT ONE TIME.
	*out_timestamp_ns = hgt->current_frame_timestamp;

	const uint64_t frame_start_ns = os_monotonic_get_ns();
	hgt->diag_reprojection[0] = hgt->diag_reprojection[1] = -1.0f;
	try {
		callback_process_unsafe(hgt, left_frame, right_frame, out_left_hand, out_right_hand, out_timestamp_ns);
		HG_TRACE(hgt, "Frame time %.2f ms", (double)(os_monotonic_get_ns() - frame_start_ns) / 1e6);
		if (t_hand_diag_on()) {
			// Mercury's result before any filter of the driver's, per hand (t_hand_diag.h FRAME).
			const float frame_ms = (float)((double)(os_monotonic_get_ns() - frame_start_ns) / 1e6);
			struct xrt_hand_joint_set *sets[2] = {out_left_hand, out_right_hand};
			for (int hand = 0; hand < 2; hand++) {
				struct t_hand_diag_rec r = {};
				r.kind = T_HAND_DIAG_FRAME;
				r.hand = (int8_t)hand;
				r.view = -1;
				r.frame_ns = (int64_t)hgt->current_frame_timestamp;
				r.flags = (uint8_t)((sets[hand]->is_active ? T_HAND_DIAG_FRAME_FOUND : 0) |
				                    (hgt->keypoint_outputs[hand].views[0].active ? T_HAND_DIAG_FRAME_VIEW0 : 0) |
				                    (hgt->keypoint_outputs[hand].views[1].active ? T_HAND_DIAG_FRAME_VIEW1 : 0));
				const char *note = hgt->frame_note[hand] != NULL ? hgt->frame_note[hand] : "";
				char code[4] = {0};
				strncpy(code, note, sizeof(code));
				memcpy(&r.code, code, sizeof(code));
				for (int v = 0; v < 2; v++) {
					r.f[v] = hgt->mp_outputs[hand][v].valid ? hgt->mp_outputs[hand][v].presence : -1.0f;
				}
				r.f[2] = hgt->diag_reprojection[hand];
				r.f[3] = frame_ms;
				if (sets[hand]->is_active) {
					const struct xrt_pose *hp = &sets[hand]->hand_pose.pose;
					struct xrt_pose wrist, tip;
					math_pose_transform(
					    hp, &sets[hand]->values.hand_joint_set_default[XRT_HAND_JOINT_WRIST].relation.pose,
					    &wrist);
					math_pose_transform(
					    hp, &sets[hand]->values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_TIP].relation.pose,
					    &tip);
					r.a[0] = wrist.position.x, r.a[1] = wrist.position.y, r.a[2] = wrist.position.z;
					r.b[0] = tip.position.x, r.b[1] = tip.position.y, r.b[2] = tip.position.z;
					struct xrt_pose knuckle;
					math_pose_transform(
					    hp, &sets[hand]->values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_PROXIMAL].relation.pose,
					    &knuckle);
					r.c[0] = knuckle.position.x, r.c[1] = knuckle.position.y, r.c[2] = knuckle.position.z;
					r.q[0] = wrist.orientation.x, r.q[1] = wrist.orientation.y;
					r.q[2] = wrist.orientation.z, r.q[3] = wrist.orientation.w;
				}
				t_hand_diag_put(&r);
			}
		}
	} catch (const std::exception &e) {
		HG_ERROR(hgt, "Exception in hand tracking process callback: %s", e.what());

		// Mark the hands as not active since an exception occurred.
		out_left_hand->is_active = false;
		out_right_hand->is_active = false;
	}
}

void
HandTracking::cCallbackDestroy(t_hand_tracking_sync *ht_sync)
{
	HandTracking *ht_ptr = &HandTracking::fromC(ht_sync);

	try {
		delete ht_ptr;
	} catch (const std::exception &e) {
		HG_ERROR(ht_ptr, "Exception in hand tracking destroy callback: %s", e.what());
	}
}

} // namespace xrt::tracking::hand::mercury


using namespace xrt::tracking::hand::mercury;

/*
 *
 * 'Exported' functions.
 *
 */

extern "C" t_hand_tracking_sync *
t_hand_tracking_sync_mercury_create(struct t_stereo_camera_calibration *calib,
                                    struct t_hand_tracking_create_info create_info,
                                    const char *models_folder)
{
	XRT_TRACE_MARKER();

	xrt::tracking::hand::mercury::HandTracking *hgt = new xrt::tracking::hand::mercury::HandTracking();

	// Setup logging first. We like logging.
	hgt->log_level = xrt::tracking::hand::mercury::debug_get_log_option_mercury_log();

	/*
	 * Get configuration
	 */

	assert(calib != NULL);
	hgt->calib = NULL;
	// We have to reference it, getCalibration points at it.
	t_stereo_camera_calibration_reference(&hgt->calib, calib);
	getCalibration(hgt, *calib);
	strncpy(hgt->models_folder, models_folder, ARRAY_SIZE(hgt->models_folder) - 1);


	hgt->views[0].hgt = hgt;
	hgt->views[1].hgt = hgt; // :)

	hgt->hand_masks_sink = create_info.masks_sink;

	struct t_camera_extra_info &extra_camera_info = create_info.cams_info;
	hgt->views[0].camera_info = extra_camera_info.views[0];
	hgt->views[1].camera_info = extra_camera_info.views[1];

	// Chosen before the models are loaded (it decides which keypoint model file).
	hgt->tuneable_values.mediapipe_keypoints = debug_get_bool_option_mercury_mediapipe();
	hgt->tuneable_values.mediapipe_gestures =
	    hgt->tuneable_values.mediapipe_keypoints && debug_get_bool_option_mercury_mediapipe_gestures();
	hgt->tuneable_values.custom_gestures =
	    hgt->tuneable_values.mediapipe_gestures && debug_get_bool_option_mercury_custom_gestures();
	hgt->tuneable_values.mediapipe_fit =
	    hgt->tuneable_values.mediapipe_keypoints && debug_get_bool_option_mercury_mediapipe_fit();
	if (hgt->tuneable_values.mediapipe_fit) {
		HG_INFO(hgt, "Finger keypoints: MediaPipe's hand landmark model (hand_landmarks_detector.onnx)");
	} else if (hgt->tuneable_values.mediapipe_keypoints) {
		HG_INFO(hgt, "Finger keypoints: Mercury's own model in both views; MediaPipe's landmarks for the gestures only");
	}

	try {
		init_hand_detection(hgt, &hgt->views[0].detection);
		init_hand_detection(hgt, &hgt->views[1].detection);

		init_keypoint_estimation(hgt, &hgt->views[0].keypoint[0]);
		init_keypoint_estimation(hgt, &hgt->views[0].keypoint[1]);

		init_keypoint_estimation(hgt, &hgt->views[1].keypoint[0]);
		init_keypoint_estimation(hgt, &hgt->views[1].keypoint[1]);

		if (hgt->tuneable_values.mediapipe_keypoints) {
			for (int v = 0; v < 2; v++) {
				for (int h = 0; h < 2; h++) {
					init_keypoint_estimation_mediapipe(hgt, &hgt->views[v].keypoint_mp[h]);
				}
			}
		}
		// Gestures are optional: without their models, tracking runs as before.
		if (hgt->tuneable_values.mediapipe_gestures) {
			try {
				init_gesture_models(hgt);
				hgt->gestures_enabled = true;
				HG_INFO(hgt, "Hand gestures: MediaPipe's Gesture Recognizer models loaded");
			} catch (const std::exception &e) {
				HG_WARN(hgt, "Hand gestures off: MediaPipe's gesture models didn't load (%s)", e.what());
			}
			// The image pinch detector, when installed (MERCURY_PINCH_IMAGE=0: not used).
			if (hgt->gestures_enabled && debug_get_bool_option_mercury_pinch_image()) {
				try {
					for (int v = 0; v < 2; v++) {
						for (int h = 0; h < 2; h++) {
							init_pinch_image_model(hgt, &hgt->views[v].pinch_img[h]);
						}
					}
					hgt->pinch_image = true;
					HG_INFO(hgt, "Pinch: the image pinch detector (psvr2_pinch.onnx) on MediaPipe's crops");
				} catch (const std::exception &e) {
					HG_INFO(hgt, "Pinch: no image pinch detector (%s); pinch from the gesture mapping", e.what());
				}
			}
		}
	} catch (const std::exception &e) {
		HG_ERROR(hgt, "Failed to initialize ONNX runtime: %s", e.what());
		delete hgt;
		return NULL;
	}
	hgt->keypoint_estimation_run_func = xrt::tracking::hand::mercury::run_keypoint_estimation;

	hgt->views[0].view = 0;
	hgt->views[1].view = 1;

	/*
	 * Three, for the tracking and for the search each. With up to 12 each, and two of these trackers, their threads took the
	 * cores from UmeTrack and from each other: one look of the detector cost 3.5 ms of processor time instead of 2.5, and with
	 * a game running (6 or 4 threads left) hands were gone for longer (the user's recording of 2026-12-23).
	 */
	const int num_threads = 3;
	hgt->pool = u_worker_thread_pool_create(num_threads - 1, num_threads, "Hand Tracking");
	hgt->group = u_worker_group_create(hgt->pool);
	hgt->views[0].tile_group = u_worker_group_create(hgt->pool);
	hgt->views[1].tile_group = u_worker_group_create(hgt->pool);
	if (debug_get_bool_option_mercury_background_search()) {
		// Workers of its own, so the tracking never waits behind the search's tiles.
		hgt->search_pool = u_worker_thread_pool_create(num_threads - 1, num_threads, "Hand Search");
		hgt->search_group = u_worker_group_create(hgt->search_pool);
		for (auto &view : hgt->views) {
			u_worker_group_reference(&view.tile_group, NULL);
			view.tile_group = u_worker_group_create(hgt->search_pool);
		}
	}
	HG_INFO(hgt, "Hand tracking worker threads: %d", num_threads);

	lm::optimizer_create(hgt->left_in_right, false, hgt->log_level, &hgt->kinematic_hands[0]);
	lm::optimizer_create(hgt->left_in_right, true, hgt->log_level, &hgt->kinematic_hands[1]);

	u_frame_times_widget_init(&hgt->ft_widget, 10.0f, 10.0f);

	u_var_add_root(hgt, "Camera-based Hand Tracker", true);


	u_var_add_ro_f32(hgt, &hgt->ft_widget.fps, "FPS!");
	u_var_add_f32_timing(hgt, hgt->ft_widget.debug_var, "Frame timing!");

	u_var_add_ro_f32(hgt, &hgt->target_hand_size, "Hand size (Meters between wrist and middle-proximal joint)");


	float *hand_size_refinement_schedule_x = nullptr;
	float *hand_size_refinement_schedule_y = nullptr;
	hgt->hand_size_refinement.get_refinement_schedule_ptrs(hand_size_refinement_schedule_x,
	                                                       hand_size_refinement_schedule_y);

	u_var_add_ro_f32(hgt, hand_size_refinement_schedule_x, "Schedule (X value)");
	u_var_add_ro_f32(hgt, hand_size_refinement_schedule_y, "Schedule (Y value)");


	u_var_add_bool(hgt, &hgt->tuneable_values.new_user_event, "Estimate hand sizes");

	hgt->tuneable_values.optimize_hand_size = debug_get_bool_option_mercury_optimize_hand_size();

	hgt->tuneable_values.dyn_radii_fac.max = 4.0f;
	hgt->tuneable_values.dyn_radii_fac.min = 0.3f;
	hgt->tuneable_values.dyn_radii_fac.step = 0.02f;
	hgt->tuneable_values.dyn_radii_fac.val = 1.7f;


	hgt->tuneable_values.after_detection_fac.max = 1.0f;
	hgt->tuneable_values.after_detection_fac.min = 0.1f;
	hgt->tuneable_values.after_detection_fac.step = 0.01f;
	// note that sqrt2/2 is what should make sense, but I tuned it down to this. Detection model needs work.
	hgt->tuneable_values.after_detection_fac.val = 0.65f; // but 0.5 is closer to what we actually want

	hgt->tuneable_values.dyn_joint_y_angle_error.max = 40.0f;
	hgt->tuneable_values.dyn_joint_y_angle_error.min = 0.0f;
	hgt->tuneable_values.dyn_joint_y_angle_error.step = 0.1f;
	hgt->tuneable_values.dyn_joint_y_angle_error.val = 10.0f;

	// Number of times this has been changed without rigorously testing: 1
	hgt->tuneable_values.amount_to_lerp_prediction.max = 1.5f;
	hgt->tuneable_values.amount_to_lerp_prediction.min = -1.5f;
	hgt->tuneable_values.amount_to_lerp_prediction.step = 0.01f;
	hgt->tuneable_values.amount_to_lerp_prediction.val = 1.0f;

	hgt->tuneable_values.amt_use_depth.max = 1.0f;
	hgt->tuneable_values.amt_use_depth.min = 0.0f;
	hgt->tuneable_values.amt_use_depth.step = 0.01f;
	hgt->tuneable_values.amt_use_depth.val = 0.01f;

	hgt->tuneable_values.mpiou_any.max = 1.0f;
	hgt->tuneable_values.mpiou_any.min = 0.0f;
	hgt->tuneable_values.mpiou_any.step = 0.01f;
	hgt->tuneable_values.mpiou_any.val = 0.7f;

	hgt->tuneable_values.mpiou_double_detection.max = 1.0f;
	hgt->tuneable_values.mpiou_double_detection.min = 0.0f;
	hgt->tuneable_values.mpiou_double_detection.step = 0.01f;
	hgt->tuneable_values.mpiou_double_detection.val = 0.4f;

	hgt->tuneable_values.mpiou_single_detection.max = 1.0f;
	hgt->tuneable_values.mpiou_single_detection.min = 0.0f;
	hgt->tuneable_values.mpiou_single_detection.step = 0.01f;
	hgt->tuneable_values.mpiou_single_detection.val = 0.2f;

	hgt->tuneable_values.max_reprojection_error.max = 600.0f;
	hgt->tuneable_values.max_reprojection_error.min = 0.0f;
	hgt->tuneable_values.max_reprojection_error.step = 0.001f;
	hgt->tuneable_values.max_reprojection_error.val = debug_get_float_option_mercury_max_reprojection_error();

	hgt->tuneable_values.opt_smooth_factor.max = 30.0f;
	hgt->tuneable_values.opt_smooth_factor.min = 0.0f;
	hgt->tuneable_values.opt_smooth_factor.step = 0.01f;
	hgt->tuneable_values.opt_smooth_factor.val = debug_get_float_option_mercury_opt_smooth_factor();

	if (hgt->tuneable_values.opt_smooth_factor.val != 2.0f ||
	    hgt->tuneable_values.max_reprojection_error.val != 15.0f) {
		U_LOG_I("Mercury test: smoothing factor %.2f (default 2), max reprojection error %.2f (default 15)",
		        hgt->tuneable_values.opt_smooth_factor.val, hgt->tuneable_values.max_reprojection_error.val);
	}

	hgt->tuneable_values.max_hand_dist.max = 1000000.0f;
	hgt->tuneable_values.max_hand_dist.min = 0.0f;
	hgt->tuneable_values.max_hand_dist.step = 0.05f;
	hgt->tuneable_values.max_hand_dist.val = 1.7f;

	hgt->tuneable_values.min_detection_confidence.max = 1.0f;
	hgt->tuneable_values.min_detection_confidence.min = 0.0f;
	hgt->tuneable_values.min_detection_confidence.step = 0.01f;
	hgt->tuneable_values.detection_any_view = debug_get_bool_option_mercury_detection_any_view();
	hgt->tuneable_values.detection_mirror_left = debug_get_bool_option_mercury_detection_mirror_left();
	hgt->tuneable_values.acquire_confidence = debug_get_float_option_mercury_acquire_confidence();
	hgt->tuneable_values.detection_tiles = (int)debug_get_num_option_mercury_detection_tiles();
	hgt->tuneable_values.detection_tile_fraction = debug_get_float_option_mercury_detection_tile_fraction();
	hgt->tuneable_values.detection_tile_min_confidence = debug_get_float_option_mercury_detection_tile_min();
	hgt->tuneable_values.detection_tiles_per_frame = (int)debug_get_num_option_mercury_detection_tiles_per_frame();
	hgt->tuneable_values.detection_tile_mirror = debug_get_bool_option_mercury_detection_tile_mirror();
	hgt->tuneable_values.keypoint_hand_confidence = debug_get_float_option_mercury_keypoint_hand_confidence();
	hgt->tuneable_values.mediapipe_box_fac = debug_get_float_option_mercury_mediapipe_box();
	hgt->tuneable_values.mediapipe_presence = debug_get_float_option_mercury_mediapipe_presence();
	hgt->tuneable_values.mediapipe_xy_conf = debug_get_float_option_mercury_mediapipe_xy_conf();
	hgt->tuneable_values.mediapipe_depth_conf = debug_get_float_option_mercury_mediapipe_depth_conf();
	hgt->tuneable_values.num_frames_before_display = (size_t)debug_get_num_option_mercury_num_frames_before_display();
	hgt->tuneable_values.min_detection_confidence.val = debug_get_float_option_mercury_min_detection_confidence();

	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.amt_use_depth, "Amount to use depth prediction");


	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.dyn_radii_fac, "radius factor (predict)");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.after_detection_fac, "radius factor (after hand detection)");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.dyn_joint_y_angle_error, "max error hand joint");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.amount_to_lerp_prediction, "Amount to lerp pose-prediction");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.mpiou_any, "Max permissible IOU (Any)");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.mpiou_double_detection,
	                        "Max permissible IOU (For suppressing double detections)");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.mpiou_single_detection,
	                        "Max permissible IOU (For suppressing single detections)");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.max_reprojection_error, "Max reprojection error");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.opt_smooth_factor, "Optimizer smoothing factor");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.max_hand_dist, "Max hand distance");
	u_var_add_draggable_f32(hgt, &hgt->tuneable_values.min_detection_confidence, "Min detection confidence");

	u_var_add_i32(hgt, &hgt->tuneable_values.max_num_outside_view,
	              "max allowed number of hand joints outside view");
#ifdef XRT_OS_OSX // size_t is a type of its own there, of the same size
	u_var_add_u64(hgt, reinterpret_cast<uint64_t *>(&hgt->tuneable_values.num_frames_before_display),
	              "Number of frames before we show hands to OpenXR");
#else
	u_var_add_u64(hgt, &hgt->tuneable_values.num_frames_before_display,
	              "Number of frames before we show hands to OpenXR");
#endif


	u_var_add_bool(hgt, &hgt->tuneable_values.scribble_predictions_into_next_frame,
	               "Scribble pose-predictions into next frame");
	u_var_add_bool(hgt, &hgt->tuneable_values.scribble_keypoint_model_outputs, "Scribble keypoint model output");
	u_var_add_bool(hgt, &hgt->tuneable_values.scribble_optimizer_outputs, "Scribble kinematic optimizer output");
	u_var_add_bool(hgt, &hgt->tuneable_values.always_run_detection_model,
	               "Use detection model instead of pose-predicting into next frame");
	u_var_add_bool(hgt, &hgt->tuneable_values.optimize_hand_size, "Optimize hand size");
	u_var_add_bool(hgt, &hgt->tuneable_values.enable_pose_predicted_input,
	               "Enable pose-predicted input to keypoint model");
	u_var_add_bool(hgt, &hgt->tuneable_values.enable_framerate_based_smoothing,
	               "Enable framerate-based smoothing (Don't use; surprisingly seems to make things worse)");
	u_var_add_bool(hgt, &hgt->tuneable_values.detection_model_in_both_views, "Run detection model in both views ");
	u_var_add_bool(hgt, &hgt->tuneable_values.detection_any_view, "Start hands from one confident view");



	u_var_add_sink_debug(hgt, &hgt->debug_sink_ann, "Annotated camera feeds");
	u_var_add_sink_debug(hgt, &hgt->debug_sink_model, "Model inputs and outputs");

	HG_DEBUG(hgt, "Hand Tracker initialized!");

	return &hgt->base;
}

extern "C" void
t_hand_tracking_sync_mercury_set_view_maker(struct t_hand_tracking_sync *ht_sync, void (*make)(struct xrt_frame *frame))
{
	xrt::tracking::hand::mercury::HandTracking *hgt = &xrt::tracking::hand::mercury::HandTracking::fromC(ht_sync);
	for (int v = 0; v < 2; v++) {
		hgt->views[v].make = make;
	}
}

void
t_hand_tracking_sync_mercury_set_fine_images(struct t_hand_tracking_sync *ht_sync,
                                             const struct t_camera_calibration cams[2],
                                             int width,
                                             int height)
{
	xrt::tracking::hand::mercury::HandTracking *hgt =
	    &xrt::tracking::hand::mercury::HandTracking::fromC(ht_sync);
	for (int v = 0; v < 2; v++) {
		t_camera_model_params_from_t_camera_calibration(&cams[v], &hgt->views[v].fine_dist);
	}
	hgt->fine_width = width;
	hgt->fine_height = height;
}

void
t_hand_tracking_sync_mercury_set_fine_images_small(struct t_hand_tracking_sync *ht_sync,
                                                   const struct t_camera_calibration cams[2],
                                                   const struct xrt_quat turn[2],
                                                   int width,
                                                   int height)
{
	xrt::tracking::hand::mercury::HandTracking *hgt =
	    &xrt::tracking::hand::mercury::HandTracking::fromC(ht_sync);
	for (int v = 0; v < 2; v++) {
		t_camera_model_params_from_t_camera_calibration(&cams[v], &hgt->views[v].fine_small_dist);
		hgt->views[v].fine_small_turn = Eigen::Quaternionf(turn[v].w, turn[v].x, turn[v].y, turn[v].z);
	}
	hgt->fine_small_width = width;
	hgt->fine_small_height = height;
}

void
t_hand_tracking_sync_mercury_set_small_view(struct t_hand_tracking_sync *ht_sync,
                                            const struct t_camera_calibration cams[2],
                                            const struct xrt_quat turn[2],
                                            int tiles)
{
	using namespace xrt::tracking::hand::mercury;
	HandTracking *hgt = &HandTracking::fromC(ht_sync);
	HandTracking::view_kind &first = hgt->view_kinds[0], &small = hgt->view_kinds[1];
	for (int v = 0; v < 2; v++) {
		first.lens[v] = hgt->views[v].hgdist_orig;
		t_camera_model_params_from_t_camera_calibration(&cams[v], &small.lens[v]);
	}
	first.left_in_right = hgt->left_in_right;
	first.tiles = hgt->tuneable_values.detection_tiles;
	small.tiles = tiles > 0 ? tiles : first.tiles;
	math_quat_invert(&turn[0], &small.to_first);
	// A point: from the small view's first camera to the first view's, to its second camera, to the small view's second one.
	xrt_quat second;
	math_quat_rotate(&first.left_in_right.orientation, &small.to_first, &second);
	math_quat_rotate(&turn[1], &second, &small.left_in_right.orientation);
	math_quat_rotate_vec3(&turn[1], &first.left_in_right.position, &small.left_in_right.position);
	hgt->has_small_view = true;
}

void
t_hand_tracking_sync_mercury_turn_fine_images_small(struct t_hand_tracking_sync *ht_sync, const struct xrt_quat turn[2])
{
	xrt::tracking::hand::mercury::HandTracking *hgt =
	    &xrt::tracking::hand::mercury::HandTracking::fromC(ht_sync);
	std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
	hgt->small_turn_next[0] = turn[0], hgt->small_turn_next[1] = turn[1];
	hgt->small_turn_new = true;
}

extern "C" bool
t_hand_tracking_sync_mercury_take_loss_stats(struct t_hand_tracking_sync *ht_sync,
                                             int hand,
                                             struct t_hand_loss_stats *out)
{
	*out = {};
	auto *hgt = reinterpret_cast<xrt::tracking::hand::mercury::HandTracking *>(ht_sync);
	if (hgt == nullptr || hand < 0 || hand > 1) {
		return false;
	}
	std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
	*out = hgt->loss_stats[hand];
	hgt->loss_stats[hand] = {};
	return true;
}

extern "C" bool
t_hand_tracking_sync_mercury_get_gestures(struct t_hand_tracking_sync *ht_sync, int hand, struct t_hand_gestures *out)
{
	*out = {};
	auto *hgt = reinterpret_cast<xrt::tracking::hand::mercury::HandTracking *>(ht_sync);
	if (hgt == nullptr || hand < 0 || hand > 1 || !hgt->gestures_enabled) {
		return false;
	}
	std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
	*out = hgt->gestures_out[hand];
	return true;
}

extern "C" int
t_hand_tracking_sync_mercury_get_places(struct t_hand_tracking_sync *ht_sync, int hand, struct t_hand_place out[2 * T_HAND_PLACES])
{
	auto *hgt = reinterpret_cast<xrt::tracking::hand::mercury::HandTracking *>(ht_sync);
	if (hgt == nullptr || hand < 0 || hand > 1) {
		return 0;
	}
	int n = 0;
	std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
	for (const auto &view : hgt->places) {
		for (const t_hand_place &p : view[hand]) {
			out[n++] = p;
		}
	}
	return n;
}

extern "C" void
t_hand_tracking_sync_mercury_set_follow(struct t_hand_tracking_sync *ht_sync, const struct t_hand_follow follow[2])
{
	auto *hgt = reinterpret_cast<xrt::tracking::hand::mercury::HandTracking *>(ht_sync);
	std::lock_guard<std::mutex> lock(hgt->gestures_mutex);
	hgt->follow_next_on = follow != nullptr;
	for (int h = 0; h < 2; h++) {
		// Still to be done if no frame has started since.
		const bool let_go = hgt->follow_next[h].let_go;
		hgt->follow_next[h] = follow != nullptr ? follow[h] : t_hand_follow{};
		hgt->follow_next[h].let_go = hgt->follow_next[h].let_go || let_go;
	}
}
