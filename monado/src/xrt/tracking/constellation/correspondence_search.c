// Copyright 2020 Jan Schmidt
// Copyright 2026 Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Ab-initio blob<->LED correspondence search
 * @author Jan Schmidt <jan@centricular.com>
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup tracking
 */

#include "math/m_api.h"
#include "math/m_vec3.h"

#include "os/os_time.h"

#include "util/u_debug.h"

#include "constellation/pose_metrics.h"

#include "lambdatwist/lambdatwist_p3p.h"
#include "correspondence_search.h"
#include "led_search_model.h"
#include "image_point_sort.h"

#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <math.h>


/*
 * This file implements a brute-force correspondence search between LED models and observed IR LED blobs.
 *
 * The goal is to iterate over sets of LED and blob candidates, and test them as correspondences. Groups of 4
 * LEDs and Blobs are collected. The first 3 points are used with the Lambdatwist P3P to calculate a hypothesis
 * pose of the object. If the 4th point matches the hypothesis, it proceeds to a full pose check to evaluate
 * how many other LED/blob points match (inliers), and how closely (reprojection error).
 *
 * To speed up the search, the LED and blobs are iterated using nearest neighbour lists, as blobs that are nearby
 * are much more likely to match LEDs that are near each other.
 *
 * LED models provide a set of 3D LED points and their normals. The constellation_search_model helper takes the set
 * of LED points (constellation_led_model) and for each one calculates an search candidate list
 * of neighbour LEDs (LEDs with normals within 90° of the anchor LED) sorted by euclidean distance.
 *
 * Before each search, the caller provides the set of 2D blobs to match against, which are given similar
 * treatment - for each blob the set of neighbours is calculated, sorted by increasing distance.
 *
 * If available the vertical alignment of the device is used as a check on valid poses. Since the IMU can generally
 * extract the gravity vector of each device with some variance, poses that don't match the required gravity direction
 * are rejected, avoiding the full-pose check.
 *
 * Further, if CS_FLAGS_STOP_FOR_STRONG_MATCH is passed and a 'strong' pose match is found, the search is stopped
 * and the result returned immediately.
 * A strong match is defined in the pose-helper, as 7 or more LEDs matching observed blobs within 1.5 pixels/led
 * reprojection error.
 *
 * A full search of all possible LED and blob combinations is prohibitive, so the search is limited to matching
 * neighbours up to MAX_LED_SEARCH_DEPTH deep for LEDs - ie, for MAX_LED_SEARCH_DEPTH=6, we check each LED and
 * combinations of 3 from the 6 nearest LEDs. For blobs, we check MAX_BLOB_SEARCH_DEPTH nearest neighbours, but filter
 * the list to ignore blobs that are already assigned to another device (unless CS_FLAG_MATCH_ALL_BLOBS is set).
 *
 * In general, there are many more possible LEDs than there are visible blobs, and most of the LEDs will not be
 * visible in any given pose. blobs, on the other hand are (by definition) visible - if we find the right LEDs, they'll
 * match. As such, it's better to loop over some 1-2 depth combinations of blobs and test them against nearest LEDs,
 * before proceeding to any deeper search depths. If CS_FLAG_SHALLOW_SEARCH is provided, only depth 1/2 is checked.
 */

#define CS_TRACE(cs, ...) U_LOG_IFL_T((*((cs)->ct_log_level)), __VA_ARGS__)
#define CS_DEBUG(cs, ...) U_LOG_IFL_D((*((cs)->ct_log_level)), __VA_ARGS__)
#define CS_INFO(cs, ...) U_LOG_IFL_I((*((cs)->ct_log_level)), __VA_ARGS__)
#define CS_WARN(cs, ...) U_LOG_IFL_W((*((cs)->ct_log_level)), __VA_ARGS__)
#define CS_ERROR(cs, ...) U_LOG_IFL_E((*((cs)->ct_log_level)), __VA_ARGS__)

// @note These should never be upstreamed while set to 1, these are purely for very verbose debugging.
#define DUMP_SCENE 0
#define DUMP_BLOBS 0
#define DUMP_FULL_DEBUG 0
#define DUMP_FULL_LOG 0
#define DUMP_TIMING 0
#define CHECK_ALL_PROJECTIONS 0

#if DUMP_BLOBS
#define CS_DUMP_BLOBS(cs, ...) CS_DEBUG(cs, __VA_ARGS__)
#else
#define CS_DUMP_BLOBS(cs, ...)
#endif

#if DUMP_FULL_DEBUG
#define CS_FULL_DEBUG(cs, ...) CS_DEBUG(cs, __VA_ARGS__)
#else
#define CS_FULL_DEBUG(cs, ...)
#endif

#if DUMP_FULL_LOG
#define CS_FULL_LOG(cs, ...) CS_DEBUG(cs, __VA_ARGS__)
#else
#define CS_FULL_LOG(cs, ...)
#endif

#if DUMP_TIMING
#define CS_TIMING(cs, ...) CS_DEBUG(cs, __VA_ARGS__)
#else
#define CS_TIMING(cs, ...)
#endif

#define MAX_LED_SEARCH_DEPTH 8

#if CHECK_ALL_PROJECTIONS
static void
project_led_point(struct xrt_vec3 *led_pos,
                  struct xrt_pose *pose,
                  struct camera_model *calib,
                  struct xrt_vec2 *out_point)
{
	struct xrt_vec3 tmp;
	math_pose_transform_point(pose, led_pos, &tmp);
	t_camera_models_project(&calib->calib_pinhole, tmp.x, tmp.y, tmp.z, &out_point->x, &out_point->y);
}
#endif

static void
dump_pose(const struct correspondence_search *cs,
          const struct t_constellation_search_model *model,
          const struct xrt_pose *pose,
          const struct cs_model_info *mi)
{
#if DUMP_SCENE
	struct t_constellation_tracker_led_model *leds = model->led_model;

	CS_DEBUG(cs, "pose_points[%i] = [", mi->id);
	for (size_t i = 0; i < leds->led_count; i++) {
		struct xrt_vec3 pos, normal;

		// Project HMD LED into the image (no distortion)
		math_quat_rotate_vec3(&pose->orientation, &leds->leds[i].position, &pos);
		math_vec3_accum(&pose->position, &pos);

		// Can't be behind the camera
		if (pos.z < 0) {
			continue;
		}

		math_vec3_scalar_mul(1.0 / pos.z, &pos);

		float x = pos.x;
		float y = pos.y;

		math_vec3_normalize(&pos);

		math_quat_rotate_vec3(&pose->orientation, &leds->leds[i].normal, &normal);
		math_vec3_normalize(&normal);

		double facing_dot;
		facing_dot = m_vec3_dot(pos, normal);

		if (facing_dot < 0) {
			CS_DEBUG(cs, "  (%f,%f),", x, y);
		}
	}
	CS_DEBUG(cs, "]");
#endif
}

/*!
 * A candidate that wasn't good enough: which of pose_metrics_evaluate_pose_with_prior_ranked's conditions it failed
 * (the same order and thresholds), and keep it if it matched the most LEDs so far.
 */
static void
cs_note_miss(struct correspondence_search *cs,
             const struct t_constellation_search_model *model,
             const struct cs_model_info *mi,
             const struct pose_metrics *score)
{
	const struct t_constellation_tracker_led_model *leds = model->led_model;
	const bool with_prior = (mi->search_flags & CS_FLAG_HAVE_POSE_PRIOR) != 0;
	const bool on_prior = with_prior && POSE_HAS_FLAGS(score, POSE_MATCH_POSITION | POSE_MATCH_ORIENT);
	const uint32_t min_leds = on_prior ? leds->match_parameters.min_leds_for_correspondence_search_with_prior
	                                   : leds->match_parameters.min_leds_for_correspondence_search_without_prior;
	const float err = score->matched_blobs > 0 ? (float)(score->fit_error / score->matched_blobs) : 0.0f;
	const bool few_extra = score->unmatched_blobs * 4 <= score->matched_blobs ||
	                       2 * score->visible_leds <= 3 * score->matched_blobs;
	enum cs_miss_reason reason;
	if (score->matched_blobs < 3 || score->matched_blobs < min_leds) {
		reason = CS_MISS_FEW_LEDS;
	} else if (err >= (on_prior ? 2.0f : 3.0f)) {
		reason = CS_MISS_ERROR;
	} else if (!few_extra) {
		reason = CS_MISS_EXTRA_BLOBS;
	} else if (with_prior && !on_prior && (score->visible_leds <= 4 || score->matched_blobs <= 4)) {
		reason = CS_MISS_OFF_PRIOR;
	} else {
		reason = CS_MISS_OTHER;
	}
	struct cs_search_diag *d = &cs->diag;
	d->miss[reason]++;
	if (!d->have_best_miss || score->matched_blobs > d->best_miss_matched ||
	    (score->matched_blobs == d->best_miss_matched && err < d->best_miss_error_per_led)) {
		d->have_best_miss = true;
		d->best_miss_reason = reason;
		d->best_miss_matched = score->matched_blobs;
		d->best_miss_visible = score->visible_leds;
		d->best_miss_unmatched = score->unmatched_blobs;
		d->best_miss_error_per_led = err;
	}
}

/*
 * Candidate refinement. A candidate is a raw P3P pose from 3 LEDs: noise on those 3 blobs tilts it, so the device's
 * other LEDs land a few pixels off and a correct correspondence can fail the error limit (2026-12-06 23:43 session:
 * best rejected candidates with 7-10 LEDs, every expected one matched, at 3.6-8 px^2/LED against the 3 px^2 limit, while
 * the device was lost up to 24 s). The tracker refines every pose it accepts over all its matched LEDs (optimizePose),
 * the search scored candidates before that step. Here a candidate that matched enough LEDs to be judged is refined
 * the same way (least squares over its LED <-> blob matches, re-matched after each round) and judged again by the same
 * checks: the limits don't change, only the candidate stops carrying the 3-point noise.
 */
#define CS_REFINE_MIN_MATCHED 4
#define CS_REFINE_ROUNDS 3
#define CS_REFINE_ITERATIONS 3

//! Solve the 6x6 system A x = b (A symmetric positive definite) by Cholesky; false if it isn't.
static bool
cs_solve6(double A[6][6], const double b[6], double x[6])
{
	double L[6][6] = {{0}};
	for (int i = 0; i < 6; i++) {
		for (int j = 0; j <= i; j++) {
			double sum = A[i][j];
			for (int k = 0; k < j; k++) {
				sum -= L[i][k] * L[j][k];
			}
			if (i == j) {
				if (sum <= 1e-12) {
					return false;
				}
				L[i][i] = sqrt(sum);
			} else {
				L[i][j] = sum / L[j][j];
			}
		}
	}
	double y[6];
	for (int i = 0; i < 6; i++) {
		double sum = b[i];
		for (int k = 0; k < i; k++) {
			sum -= L[i][k] * y[k];
		}
		y[i] = sum / L[i][i];
	}
	for (int i = 5; i >= 0; i--) {
		double sum = y[i];
		for (int k = i + 1; k < 6; k++) {
			sum -= L[k][i] * x[k];
		}
		x[i] = sum / L[i][i];
	}
	return true;
}

/*!
 * Refine @p in over the LEDs it matches (undistorted pinhole pixels, the space the pose metrics use): Gauss-Newton on
 * the reprojection error, rotation as a small turn on the left; the matches are found again after each round, so LEDs
 * the refined pose now lands on join. False if fewer than CS_REFINE_MIN_MATCHED matches or the solve fails.
 */
static bool
cs_refine_pose(struct correspondence_search *cs,
               const struct t_constellation_search_model *model,
               const struct xrt_pose *in,
               struct xrt_pose *out)
{
	static __thread struct pose_metrics_blob_match_info info;
	const struct t_camera_model_params *k = &cs->calib->calib_pinhole;
	const double fx = k->fx, fy = k->fy, cx = k->cx, cy = k->cy;
	struct xrt_pose pose = *in;

	for (int round = 0; round < CS_REFINE_ROUNDS; round++) {
		memset(&info, 0, sizeof(info));
		if (!pose_metrics_match_pose_to_blobs_ranked(&pose, cs->blobs, cs->num_points, model->led_model,
		                                             model->device_id,
		                                             cs->ranking_valid ? cs->device_ids_by_distance : NULL,
		                                             cs->calib, &info)) {
			return false;
		}
		if (info.matched_blobs < CS_REFINE_MIN_MATCHED) {
			return false;
		}

		for (int it = 0; it < CS_REFINE_ITERATIONS; it++) {
			double H[6][6] = {{0}};
			double g[6] = {0};
			int n = 0;
			for (int i = 0; i < info.num_visible_leds; i++) {
				const struct pose_metrics_visible_led_info *v = &info.visible_leds[i];
				if (v->matched_blob == NULL) {
					continue;
				}
				struct xrt_vec3 q;
				math_quat_rotate_vec3(&pose.orientation, &v->led->position, &q);
				const double X = q.x + pose.position.x;
				const double Y = q.y + pose.position.y;
				const double Z = q.z + pose.position.z;
				if (Z <= 1e-3) {
					return false;
				}
				const double iz = 1.0 / Z;
				const double ru = fx * X * iz + cx - v->matched_blob->center_undistorted.x;
				const double rv = fy * Y * iz + cy - v->matched_blob->center_undistorted.y;
				// d(u,v)/dP
				const double du[3] = {fx * iz, 0.0, -fx * X * iz * iz};
				const double dv[3] = {0.0, fy * iz, -fy * Y * iz * iz};
				// dP/d(turn) = -[q]x, dP/d(position) = I
				const double S[3][3] = {{0.0, q.z, -q.y}, {-q.z, 0.0, q.x}, {q.y, -q.x, 0.0}};
				double Ju[6], Jv[6];
				for (int c = 0; c < 3; c++) {
					Ju[c] = du[0] * S[0][c] + du[1] * S[1][c] + du[2] * S[2][c];
					Jv[c] = dv[0] * S[0][c] + dv[1] * S[1][c] + dv[2] * S[2][c];
					Ju[c + 3] = du[c];
					Jv[c + 3] = dv[c];
				}
				for (int a = 0; a < 6; a++) {
					g[a] += Ju[a] * ru + Jv[a] * rv;
					for (int b = 0; b <= a; b++) {
						H[a][b] += Ju[a] * Ju[b] + Jv[a] * Jv[b];
					}
				}
				n++;
			}
			if (n < CS_REFINE_MIN_MATCHED) {
				return false;
			}
			for (int a = 0; a < 6; a++) {
				for (int b = a + 1; b < 6; b++) {
					H[a][b] = H[b][a];
				}
				g[a] = -g[a];
			}
			double d[6];
			if (!cs_solve6(H, g, d)) {
				return false;
			}
			struct xrt_vec3 turn = {(float)d[0], (float)d[1], (float)d[2]};
			struct xrt_quat dq, rot;
			math_quat_exp_so3(&turn, &dq);
			math_quat_rotate(&dq, &pose.orientation, &rot);
			math_quat_normalize(&rot);
			pose.orientation = rot;
			pose.position.x += (float)d[3];
			pose.position.y += (float)d[4];
			pose.position.z += (float)d[5];
		}
	}

	*out = pose;
	return true;
}

/*
 * Four LEDs. A controller coming back into view often shows one camera only a few LEDs, and with four it stayed lost
 * until more came out: replaying the 2026-11-19 recordings with one controller hidden for 1-6 s and then 4 of its LEDs
 * shown to one camera for 1.5 s, 107 of 181 returns took over 0.3 s (0.77 s on average; with 5 LEDs 0.15 s). Three
 * LEDs give up to four poses and the fourth picks among them, so four alone don't prove one: a candidate also has to
 * fit this closely (px^2 per LED), have the area to itself, agree with the rotation the controller's gyro carried
 * since its last pose, and have no other within CS_FOUR_LIGHT_MARGIN_DEG of that (cs_unique_rotation). With that 37 of
 * 181 returns, 0.23 s, and fewer wrong poses than before (18 against 27 of ~40000).
 *
 * Only off the predicted position: near it too, 26 of 181, but one return locked onto a pose 8 cm and 9-15 deg off.
 */
#define CS_FOUR_LIGHT_MAX_ERROR 1.0f
#define CS_FOUR_LIGHT_MARGIN_DEG 8.0f

//! Find a lost controller again on 4 LEDs. Off: it needs 5 or more, as before.
DEBUG_GET_ONCE_BOOL_OPTION(constellation_four_light_relock, "T_CONSTELLATION_FOUR_LIGHT_RELOCK", true)

/*!
 * Find a lost controller close to the cameras and at the picture's edge: the fit judged by angle (POSE_FIT_BY_ANGLE),
 * and candidates with 4 to 6 LEDs refined before they are judged, as those with more are. Off: as before.
 */
DEBUG_GET_ONCE_BOOL_OPTION(constellation_fit_by_angle, "T_CONSTELLATION_FIT_BY_ANGLE", true)

//! Candidates with few LEDs are refined only this near the predicted rotation: a little over what may be taken.
#define CS_REFINE_FEW_MAX_ROT_DEG 15.0f

//! A judged candidate's rotation from the predicted one.
static float
cs_rot_from_prior_deg(const struct pose_metrics *score)
{
	const struct xrt_vec3 *e = &score->orient_error;
	const float rot = sqrtf(e->x * e->x + e->y * e->y + e->z * e->z) * (float)(180.0 / M_PI);
	return fminf(rot, 360.0f - rot); // q and -q
}

//! Whether to refine a candidate with fewer LEDs than a pose without the prediction needs: cs_unique_rotation may take it.
static bool
cs_refine_few(const struct cs_model_info *mi,
              const struct t_constellation_tracker_led_model *leds,
              const struct pose_metrics *score)
{
	if (!debug_get_bool_option_constellation_fit_by_angle() || !(mi->search_flags & CS_FLAG_HAVE_POSE_PRIOR) ||
	    cs_rot_from_prior_deg(score) >= CS_REFINE_FEW_MAX_ROT_DEG) {
		return false;
	}
	if (score->matched_blobs >= leds->match_parameters.min_leds_for_correspondence_search_with_prior) {
		return !POSE_HAS_FLAGS(score, POSE_MATCH_GOOD);
	}
	return score->matched_blobs == 4 && debug_get_bool_option_constellation_four_light_relock() &&
	       !POSE_HAS_FLAGS(score, POSE_MATCH_POSITION) && score->fit_error >= CS_FOUR_LIGHT_MAX_ERROR * 4;
}

//! Keeps a four-LED candidate; once full, in place of the one furthest from the predicted rotation.
static void
cs_keep_four_light(struct cs_model_info *mi, const struct xrt_pose *pose, const struct pose_metrics *score)
{
	const float rot = cs_rot_from_prior_deg(score);
	int at = mi->num_four_cands;
	if (at < CS_MAX_ROT_CANDS) {
		mi->num_four_cands++;
	} else {
		at = 0;
		for (int i = 1; i < CS_MAX_ROT_CANDS; i++) {
			if (mi->four_cands[i].rot_deg > mi->four_cands[at].rot_deg) {
				at = i;
			}
		}
		if (mi->four_cands[at].rot_deg <= rot) {
			return;
		}
	}
	mi->four_cands[at] = (struct cs_rot_cand){.pose = *pose, .score = *score, .rot_deg = rot};
}


/*!
 * Judge one candidate pose. @p refined: @p pose is already a refined candidate (cs_refine_pose), don't refine again.
 */
static bool
correspondence_search_judge_pose(struct correspondence_search *cs,
                                 const struct t_constellation_search_model *model,
                                 const struct xrt_pose *pose,
                                 struct cs_model_info *mi,
                                 int depth,
                                 bool refined)
{
	// Given a pose, project each 3D LED point back to 2D and assign correspondences to blobs.
	// If enough match, print out the pose.
	struct t_constellation_tracker_led_model *leds = model->led_model;

	// Increment stats
	cs->num_pose_checks++;

	// Invalid position, out of range
	if (pose->position.z < CLOSEST_ACCEPTABLE_POSE_M || pose->position.z > FARTHEST_ACCEPTABLE_POSE_M ||
	    m_vec3_len_sqrd(pose->position) > FARTHEST_HELD_POSE_M * FARTHEST_HELD_POSE_M) {
		CS_FULL_LOG(cs, "Pose out of range - Z @ %f metres", pose->position.z);
		cs->diag.rej_range++;
		return false;
	}

	// See if we need to make a gravity vector alignment check
	if (mi->search_flags & CS_FLAG_MATCH_GRAVITY) {
		struct xrt_quat pose_gravity_swing, pose_gravity_twist;

		math_quat_decompose_swing_twist(&pose->orientation, &mi->gravity_vector, &pose_gravity_swing,
		                                &pose_gravity_twist);

		// Calculate the difference between the amount of gravity swing, ignoring axis
		float pose_angle = fabsf(acosf(pose_gravity_swing.w)) - fabsf(acosf(mi->gravity_swing.w));
		if (pose_angle > mi->gravity_tolerance_rad) {
			CS_FULL_DEBUG(
			    cs,
			    "model %d failed pose match - orientation was not within tolerance (error %f deg > %f "
			    "deg) gravity vec %f %f %f pose %f %f %f %f swing %f %f %f %f prior swing %f %f %f %f",
			    mi->id, RAD_TO_DEG(pose_angle), RAD_TO_DEG(mi->gravity_tolerance_rad), mi->gravity_vector.x,
			    mi->gravity_vector.y, mi->gravity_vector.z, pose->orientation.x, pose->orientation.y,
			    pose->orientation.z, pose->orientation.w, pose_gravity_swing.x, pose_gravity_swing.y,
			    pose_gravity_swing.z, pose_gravity_swing.w, mi->gravity_swing.x, mi->gravity_swing.y,
			    mi->gravity_swing.z, mi->gravity_swing.w);
			cs->diag.rej_gravity++;
			return false;
		}
	}

	/*
	 * IMU up check: a candidate whose up direction in the device frame differs from the device IMU's is an LED
	 * correspondence off by a step of a symmetric pattern (on PS VR2 those came out 50-70 deg off, correct ones
	 * ~5 deg). Rejecting it here keeps the search looking for the right correspondence in the same frame, instead of
	 * returning one the tracker's gates then throw away.
	 *
	 * The comparison is the acceptance gate's (passesImuChecks), in the search's variables: -(R^T @ up_in_camera)
	 * dotted with the IMU's up, the OpenCV/OpenXR axis flip F = diag(1,-1,-1) accounted for exactly once (the
	 * camera-frame form this replaces, dot(R^T @ up_in_camera, imu_up), applied the flip inconsistently - the
	 * multi-camera search's copy of it was fixed the same way; replaying 2026-12-13's 200132, it turned down the
	 * true correspondence for a pose the acceptance gate then takes at 47.9 deg, and the slow search lost the
	 * device's fixes for the rest of the exposure run). A 180-deg flip still dies, so the upside-down protection
	 * is unchanged.
	 */
	if (mi->has_imu_up) {
		struct xrt_quat inv;
		struct xrt_vec3 up_in_device;
		math_quat_invert(&pose->orientation, &inv);
		math_quat_rotate_vec3(&inv, &mi->up_in_camera, &up_in_device);
		const struct xrt_vec3 *u = &mi->imu_up_in_device;
		float cos_a = -(up_in_device.x * u->x - up_in_device.y * u->y - up_in_device.z * u->z);
		if (cos_a < cosf(mi->imu_up_tolerance_rad)) {
			CS_FULL_LOG(cs, "model %d failed pose match - up %f deg from the IMU", mi->id,
			            RAD_TO_DEG(acosf(fmaxf(-1.0f, fminf(1.0f, cos_a)))));
			cs->diag.rej_imu_up++;
			return false;
		}
	}

	struct pose_metrics score;

	bool success;
	// Check how many LEDs have matching blobs in this pose, if there's enough we have a good match
	// @todo: It would be better to be able to pass a list of undistorted blob points
	if (mi->search_flags & CS_FLAG_HAVE_POSE_PRIOR) {
		success = pose_metrics_evaluate_pose_with_prior_ranked(
		    &score, pose, false, &mi->pose_prior, mi->pos_error_thresh, mi->rot_error_thresh, cs->blobs,
		    cs->num_points, leds, model->device_id, cs->ranking_valid ? cs->device_ids_by_distance : NULL, cs->calib,
		    debug_get_bool_option_constellation_fit_by_angle() ? POSE_FIT_BY_ANGLE : POSE_FIT_BY_PIXELS, NULL);
	} else {
		success = pose_metrics_evaluate_pose_ranked(&score, pose, cs->blobs, cs->num_points, leds, model->device_id, cs->ranking_valid ? cs->device_ids_by_distance : NULL,
		                                     cs->calib, NULL);
	}

	// Evaluating pose failed
	if (!success) {
		cs->diag.rej_no_leds++;
		return false;
	}

	/*
	 * Keep a candidate off the prediction that fits well and has the LEDs a with-prior match needs, turned down only
	 * for the without-prior count: the search's end may still take it (cs_unique_rotation, cs_pick_clear_fit).
	 */
	const int off_prior_flags = debug_get_bool_option_constellation_fit_by_angle()
	                                ? (POSE_MATCH_POSITION | POSE_MATCH_ORIENT)
	                                : POSE_MATCH_POSITION;
	if ((mi->search_flags & CS_FLAG_HAVE_POSE_PRIOR) && POSE_HAS_FLAGS(&score, POSE_MATCH_GOOD) &&
	    POSE_HAS_FLAGS(&score, POSE_MATCH_DEGENERATE) && !POSE_HAS_FLAGS(&score, off_prior_flags) &&
	    score.matched_blobs >= leds->match_parameters.min_leds_for_correspondence_search_with_prior) {
		if (mi->num_rot_cands < CS_MAX_ROT_CANDS) {
			mi->rot_cands[mi->num_rot_cands++] =
			    (struct cs_rot_cand){.pose = *pose, .score = score, .rot_deg = cs_rot_from_prior_deg(&score)};
		}
	} else if (score.matched_blobs == 4 && debug_get_bool_option_constellation_four_light_relock() &&
	           (mi->search_flags & CS_FLAG_HAVE_POSE_PRIOR) &&
	           !POSE_HAS_FLAGS(&score, POSE_MATCH_POSITION) &&
	           score.fit_error < CS_FOUR_LIGHT_MAX_ERROR * 4 &&
	           (score.unmatched_blobs == 0 || 2 * score.visible_leds <= 3 * score.matched_blobs)) {
		cs_keep_four_light(mi, pose, &score);
	}

	/*
	 * If this pose is any good, test it further.
	 * Block degenerate solves from being considered since those are always "good" or "strong" by construction.
	 */
	if (POSE_HAS_FLAGS(&score, POSE_MATCH_GOOD) && !POSE_HAS_FLAGS(&score, POSE_MATCH_DEGENERATE)) {
		if (pose_metrics_score_is_better_pose(&mi->best_score, &score)) {
			mi->best_score = score;
			mi->best_pose = *pose;
#if DUMP_TIMING
			mi->best_pose_found_time = os_monotonic_get_ns();
#endif
			mi->best_pose_blob_depth = depth;
			mi->best_pose_led_depth = mi->led_depth;
			mi->match_flags = mi->best_score.match_flags;

			if (mi->match_flags & POSE_MATCH_STRONG) {
				CS_TIMING(cs,
				          "# Found a strong match for model %d - %d points out of %d with error %f "
				          "pixels^2 after %u trials and %u pose checks",
				          mi->id, mi->best_score.matched_blobs, mi->best_score.visible_leds,
				          mi->best_score.reprojection_error, cs->num_trials, cs->num_pose_checks);
				CS_TIMING(
				    cs,
				    "# Found at LED depth %d blob depth %d after %f ms. Anchor indices: LED %d blob %d",
				    mi->best_pose_led_depth, mi->best_pose_blob_depth,
				    (float)(mi->best_pose_found_time - mi->search_start_time) / 1000000.0,
				    mi->led_index, mi->blob_index);
				CS_TIMING(cs, "# pose orient %f %f %f %f pos %f %f %f", mi->best_pose.orientation.x,
				          mi->best_pose.orientation.y, mi->best_pose.orientation.z,
				          mi->best_pose.orientation.w, mi->best_pose.position.x,
				          mi->best_pose.position.y, mi->best_pose.position.z);
			}

			float error_per_led =
			    score.visible_leds > 0 ? score.reprojection_error / score.visible_leds : -1;
			(void)error_per_led; // Silence unused variable warning when not logging

			CS_FULL_LOG(cs,
			            "model %d new best pose candidate orient %f %f %f %f pos %f %f %f has %u visible "
			            "LEDs, error %f (%f / LED) after %u trials and %u pose checks",
			            mi->id, pose->orientation.x, pose->orientation.y, pose->orientation.z,
			            pose->orientation.w, pose->position.x, pose->position.y, pose->position.z,
			            score.visible_leds, score.reprojection_error, error_per_led, cs->num_trials,
			            cs->num_pose_checks);

			CS_FULL_LOG(cs, "model %d matched %u blobs of %u", mi->id, score.matched_blobs,
			            score.visible_leds);

			dump_pose(cs, model, pose, mi);

			return true;
		} else {
			float error_per_led =
			    score.visible_leds > 0 ? score.reprojection_error / score.visible_leds : -1;
			(void)error_per_led; // Silence unused variable warning when not logging

			CS_FULL_DEBUG(
			    cs,
			    "pose candidate orient %f %f %f %f pos %f %f %f has %u visible LEDs, error %f (%f / LED)",
			    pose->orientation.x, pose->orientation.y, pose->orientation.z, pose->orientation.w,
			    pose->position.x, pose->position.y, pose->position.z, score.visible_leds,
			    score.reprojection_error, error_per_led);
			CS_FULL_DEBUG(cs, "matched %u blobs of %u", score.matched_blobs, score.visible_leds);
		}

		CS_FULL_LOG(cs, "Found good pose match for device %u - %u LEDs matched %u visible ones", mi->id,
		            score.matched_blobs, score.visible_leds);

		return true;
	}

	CS_FULL_LOG(cs, "Failed pose match - only %u blobs matched %u visible LEDs. %u unmatched blobs. Error %f",
	            score.matched_blobs, score.visible_leds, score.unmatched_blobs, score.reprojection_error);

	/*
	 * Refine a candidate that matched enough LEDs and judge the refined pose by the same checks (range, gravity, IMU
	 * up, LEDs, error, prior). Degenerate solves are left out, as above, but for those cs_unique_rotation may take.
	 */
	if (!refined && score.matched_blobs >= CS_REFINE_MIN_MATCHED &&
	    (!POSE_HAS_FLAGS(&score, POSE_MATCH_DEGENERATE) || cs_refine_few(mi, leds, &score))) {
		// The counters describe the candidates as found: a refined pose that fails leaves them as they were.
		struct cs_search_diag before = cs->diag;
		struct xrt_pose better;
		cs->diag.refine_tried++;
		if (cs_refine_pose(cs, model, pose, &better) &&
		    correspondence_search_judge_pose(cs, model, &better, mi, depth, true)) {
			cs->diag.refine_good++;
			return true;
		}
		before.refine_tried++;
		cs->diag = before;
	}
	cs_note_miss(cs, model, mi, &score);

	return false;
}

static bool
correspondence_search_project_pose(struct correspondence_search *cs,
                                   const struct t_constellation_search_model *model,
                                   const struct xrt_pose *pose,
                                   struct cs_model_info *mi,
                                   int depth)
{
	return correspondence_search_judge_pose(cs, model, pose, mi, depth, false);
}

static void
quat_from_rotation_matrix(struct xrt_quat *me, double R[9])
{
	float trace = R[0] + R[3 + 1] + R[6 + 2];
	if (trace > 0) {
		float s = 0.5f / sqrtf(trace + 1.0f);
		me->w = -0.25f / s;
		me->x = -(R[6 + 1] - R[3 + 2]) * s;
		me->y = -(R[2] - R[6]) * s;
		me->z = -(R[3] - R[1]) * s;
	} else {
		if (R[0] > R[4] && R[0] > R[8]) {
			float s = 2.0f * sqrtf(1.0f + R[0] - R[3 + 1] - R[6 + 2]);
			me->w = -(R[6 + 1] - R[3 + 2]) / s;
			me->x = -0.25f * s;
			me->y = -(R[1] + R[3]) / s;
			me->z = -(R[2] + R[6]) / s;
		} else if (R[3 + 1] > R[6 + 2]) {
			float s = 2.0f * sqrtf(1.0f + R[3 + 1] - R[0] - R[6 + 2]);
			me->w = -(R[2] - R[6]) / s;
			me->x = -(R[1] + R[3]) / s;
			me->y = -0.25f * s;
			me->z = -(R[3 + 2] + R[6 + 1]) / s;
		} else {
			float s = 2.0f * sqrtf(1.0f + R[6 + 2] - R[0] - R[3 + 1]);
			me->w = -(R[3] - R[1]) / s;
			me->x = -(R[2] + R[6]) / s;
			me->y = -(R[3 + 2] + R[6 + 1]) / s;
			me->z = -0.25f * s;
		}
	}
}

static void
check_led_against_model_subset(struct correspondence_search *cs,
                               struct cs_model_info *mi,
                               struct cs_image_point **blobs,
                               struct t_constellation_tracker_led *model_leds[4],
                               int depth)
{
	const struct t_constellation_search_model *model = mi->model;
	double x[3][3];
	struct xrt_vec3 *xcheck;
	double *y1, *y2, *y3;
	double Rs[4][9], Ts[4][3];

	y1 = blobs[0]->point_homog;
	y2 = blobs[1]->point_homog;
	y3 = blobs[2]->point_homog;

	cs->num_trials++;

#if 0 // enable this code to be able to trigger a log if a checked pose contains a set of wanted LED->Blob associations.
	struct
	{
		uint32_t blob_id;
		t_constellation_led_id_it led_id;
	} matches[] = {
	    {.blob_id = 177664, .led_id = 3}, {.blob_id = 173642, .led_id = 2}, {.blob_id = 183320, .led_id = 1},
	    {.blob_id = 176870, .led_id = 0}, {.blob_id = 183198, .led_id = 6}, /* {.blob_id = 183198, .led_id = 7}, */
	};

	uint32_t matched = 0;
	for (int i = 0; i < ARRAY_SIZE(matches); i++) {
		for (int j = 0; j < 4; j++) {
			if (matches[i].blob_id == blobs[j]->blob->blob_id && matches[i].led_id == model_leds[j]->id) {
				matched++;
				break;
			}
		}
	}

	if (matched >= 4) {
		CS_FULL_DEBUG(cs, "Hit triggered!!! model %d hit check for LED %d %d %d (%d) and blob %d %d %d (%d)", mi->id,
		              model_leds[0]->id, model_leds[1]->id, model_leds[2]->id, model_leds[3]->id,
		              blobs[0]->blob->blob_id, blobs[1]->blob->blob_id, blobs[2]->blob->blob_id,
		              blobs[3]->blob->blob_id);
	}
#endif

	for (int i = 0; i < 3; i++) {
		x[i][0] = model_leds[i]->position.x;
		x[i][1] = model_leds[i]->position.y;
		x[i][2] = model_leds[i]->position.z;
	}
	xcheck = &model_leds[3]->position;

	// @todo It would be better if this spat out quaternions, then we wouldn't need to convert below
	int valid = lambdatwist_p3p(y1, y2, y3, x[0], x[1], x[2], Rs, Ts);

	if (!valid) {
		CS_FULL_DEBUG(
		    cs, "model %d failed to find a valid P3P solution for LED %d %d %d (%d) and blob %d %d %d (%d)",
		    mi->id, model_leds[0]->id, model_leds[1]->id, model_leds[2]->id, model_leds[3]->id,
		    blobs[0]->blob->blob_id, blobs[1]->blob->blob_id, blobs[2]->blob->blob_id, blobs[3]->blob->blob_id);
		return;
	}

	for (int i = 0; i < valid; i++) {
		/*
		 * The cheap checks straight from lambdatwist's row-major R and T (x_cam = R x + T), building the quaternion
		 * only for a candidate that passes them: most fail, and the quaternion conversion, normalisation and
		 * quaternion rotations per candidate were most of this function's time (27% of the tracker in a replay).
		 */
		const double *R = Rs[i];
		const double *T = Ts[i];
		if (T[2] < CLOSEST_ACCEPTABLE_POSE_M || T[2] > FARTHEST_ACCEPTABLE_POSE_M) {
			// The object is unlikely to be < 5cm or > 15m from the camera
			continue;
		}

		// Anchor LED: camera facing (at worst perpendicular) and projecting onto its blob (within 2.5mm).
		const struct xrt_vec3 *ap = &model_leds[0]->position;
		const struct xrt_vec3 *an = &model_leds[0]->normal;
		double cx = R[0] * ap->x + R[1] * ap->y + R[2] * ap->z + T[0];
		double cy = R[3] * ap->x + R[4] * ap->y + R[5] * ap->z + T[1];
		double cz = R[6] * ap->x + R[7] * ap->y + R[8] * ap->z + T[2];
		double nx = R[0] * an->x + R[1] * an->y + R[2] * an->z;
		double ny = R[3] * an->x + R[4] * an->y + R[5] * an->z;
		double nz = R[6] * an->x + R[7] * an->y + R[8] * an->z;
		if (cx * nx + cy * ny + cz * nz > 0.0) {
			continue; // LED not facing the camera -> invalid pose
		}
		if (cz <= 0.0) {
			continue;
		}
		double ex = cx / cz - y1[0] / y1[2], ey = cy / cz - y1[1] / y1[2];
		if (ex * ex + ey * ey > ANCHOR_LED_MAX_DISTANCE_M_SQ) {
			continue; // @todo: Figure out why lambdatwist gives these
		}

		// The 4th point must project within its blob.
		double qx = R[0] * xcheck->x + R[1] * xcheck->y + R[2] * xcheck->z + T[0];
		double qy = R[3] * xcheck->x + R[4] * xcheck->y + R[5] * xcheck->z + T[1];
		double qz = R[6] * xcheck->x + R[7] * xcheck->y + R[8] * xcheck->z + T[2];
		if (qz <= 0.0) {
			continue;
		}
		const double *b4 = blobs[3]->point_homog;
		double dx4 = qx / qz - b4[0] / b4[2], dy4 = qy / qz - b4[1] / b4[2];
		double distance = sqrt(dx4 * dx4 + dy4 * dy4);
		if (distance <= blobs[3]->max_dist) {
			struct xrt_pose pose;
			quat_from_rotation_matrix(&pose.orientation, (double *)R);
			math_quat_normalize(&pose.orientation);
			pose.position.x = T[0];
			pose.position.y = T[1];
			pose.position.z = T[2];

			if (correspondence_search_project_pose(cs, model, &pose, mi, depth) || 1) {
#if 0
				CS_DEBUG(cs,
				         "  P4P points %f,%f,%f -> %f %f"
				         "         %f,%f,%f -> %f %f"
				         "         %f,%f,%f -> %f %f"
				         "         %f,%f,%f -> %f %f",
				         x[0][0], x[0][1], x[0][2], y1[0], y1[1], x[1][0], x[1][1], x[1][2], y2[0],
				         y2[1], x[2][0], x[2][1], x[2][2], y3[0], y3[1], xcheck->x, xcheck->y,
				         xcheck->z, checkblob.x, checkblob.y);
#endif
			}
		} else {
			CS_FULL_DEBUG(cs,
			              "model %d failed to find a valid P3P solution for LED %d %d %d (%d) and blob %d "
			              "%d %d (%d) - 4th point projected outside blob (err %f > %f),",
			              mi->id, model_leds[0]->id, model_leds[1]->id, model_leds[2]->id,
			              model_leds[3]->id, blobs[0]->blob->blob_id, blobs[1]->blob->blob_id,
			              blobs[2]->blob->blob_id, blobs[3]->blob->blob_id, distance, blobs[3]->max_dist);
		}
	}
}

/*!
 * Select k entries from the n provided in candidate_list into
 * output_list, then call check_led_match() with the result_list
 */
static void
select_k_blobs_from_n(struct correspondence_search *cs,
                      struct cs_model_info *mi,
                      struct t_constellation_tracker_led **model_leds,
                      struct cs_image_point **result_list,
                      struct cs_image_point **output_list,
                      struct cs_image_point **candidate_list,
                      int k,
                      int n,
                      int depth)
{
	if (k == 1) {
		output_list[0] = candidate_list[0];
		check_led_against_model_subset(cs, mi, result_list, model_leds, depth);

		// Short circuit if we found a strong pose match already
		if ((mi->match_flags & POSE_MATCH_STRONG) && (mi->search_flags & CS_FLAG_STOP_FOR_STRONG_MATCH)) {
			return;
		}

		if (n > 1) {
			select_k_blobs_from_n(cs, mi, model_leds, result_list, output_list, candidate_list + 1, 1,
			                      n - 1, depth + 1);
		}

		return;
	}

	/*
	 * 2 branches here:
	 *   take the first entry, then select k-1 from n-1
	 *   don't take the first entry, select k from n-1 if n > k
	 */
	assert(k > 1);
	assert(n > 1);
	output_list[0] = candidate_list[0];
	select_k_blobs_from_n(cs, mi, model_leds, result_list, output_list + 1, candidate_list + 1, k - 1, n - 1,
	                      depth);

	// Short circuit if we found a strong pose match already
	if ((mi->match_flags & POSE_MATCH_STRONG) && (mi->search_flags & CS_FLAG_STOP_FOR_STRONG_MATCH)) {
		return;
	}

	if (n > k) {
		select_k_blobs_from_n(cs, mi, model_leds, result_list, output_list, candidate_list + 1, k, n - 1,
		                      depth + 1);
	}
}

/*
 * Generate quadruples of neighbouring blobs and pass to check_led_match().
 *
 * We want to
 *   a) preserve the first blob in the list each iteration
 *   b) Select combinations of 3 from the next 'max_search_depth' points.
 *
 * Permutation checking is done in the model LED inner loop, so this inner selection
 * only needs to try combos.
 *
 * We can work in a tmp array so as not to destroy the master list.
 *
 * The caller guarantees that the blob_list has at least max_search_depth+1
 * entries.
 */
static void
check_leds_against_anchor(struct correspondence_search *cs,
                          struct cs_model_info *mi,
                          struct t_constellation_tracker_led **model_leds,
                          struct cs_image_point *anchor)
{
	struct cs_image_point *work_list[MAX_BLOB_SEARCH_DEPTH + 1];
	int max_blob_search_depth = MIN(anchor->num_neighbours, mi->max_blob_depth);

	if (max_blob_search_depth < 3) {
		return; // Not enough blobs to compare against
	}

	work_list[0] = anchor;
	select_k_blobs_from_n(cs, mi, model_leds, work_list, work_list + 1, anchor->neighbours, 3,
	                      max_blob_search_depth, 1);
}

// Called with 4 model_leds that need checking against blob combos
static void
check_led_match(struct correspondence_search *cs,
                struct cs_model_info *mi,
                struct t_constellation_tracker_led **model_leds,
                int depth)
{
	int b;

	mi->led_depth = depth;

	for (b = 0; b < cs->num_points; b++) {
		struct cs_image_point *anchor = cs->points + b;
		mi->blob_index = b;
		check_leds_against_anchor(cs, mi, model_leds, anchor);
	}
}

/*
 * Select k constellation_led entries from the n provided in candidate_list into output_list, then call
 * check_led_match() with the result_list.
 * */
static void
select_k_leds_from_n(struct correspondence_search *cs,
                     struct cs_model_info *mi,
                     struct t_constellation_tracker_led **result_list,
                     struct t_constellation_tracker_led **output_list,
                     struct t_constellation_tracker_led **candidate_list,
                     int k,
                     int n,
                     int depth)
{
	if (k == 1) {
		struct t_constellation_tracker_led *swap_list[4];

		output_list[0] = candidate_list[0];
		check_led_match(cs, mi, result_list, depth);

		// Short circuit if we found a strong pose match already
		if ((mi->match_flags & POSE_MATCH_STRONG) && (mi->search_flags & CS_FLAG_STOP_FOR_STRONG_MATCH)) {
			return;
		}

		// Check the other orientation of blob 2/3, without affecting result_list that needs to stay intact for
		// other recursive calls
		swap_list[0] = result_list[0];
		swap_list[1] = result_list[2];
		swap_list[2] = result_list[1];
		swap_list[3] = result_list[3];

		check_led_match(cs, mi, swap_list, depth);

		// Short circuit if we found a strong pose match already
		if ((mi->match_flags & POSE_MATCH_STRONG) && (mi->search_flags & CS_FLAG_STOP_FOR_STRONG_MATCH)) {
			return;
		}

		// Skip branch: try remaining candidates so all C(n,3) combinations are covered
		if (n > 1) {
			select_k_leds_from_n(cs, mi, result_list, output_list, candidate_list + 1, 1, n - 1, depth + 1);
		}

		return;
	}

	/*
	 * 2 branches here:
	 *   take the first entry, then select k-1 from n-1
	 *   don't take the first entry, select k from n-1 if n > k
	 */
	assert(k > 1);
	assert(n > 1);
	output_list[0] = candidate_list[0];
	select_k_leds_from_n(cs, mi, result_list, output_list + 1, candidate_list + 1, k - 1, n - 1, depth);

	// Short circuit if we found a strong pose match already
	if ((mi->match_flags & POSE_MATCH_STRONG) && (mi->search_flags & CS_FLAG_STOP_FOR_STRONG_MATCH)) {
		return;
	}

	if (n > k) {
		select_k_leds_from_n(cs, mi, result_list, output_list, candidate_list + 1, k, n - 1, depth + 1);
	}
}

/*
 * Generate quadruples of neighbouring leds and pass to check_led_match().
 * We want to
 *   a) preserve the first led in the list each iteration
 *   b) Select combinations of 3 from the 'max_search_depth' neighbouring LEDs.
 *   c) Try 2 permutations, [0,1,2,3] and [0,2,1,3]. In each case index 0 is
 *   the anchor and index 3 is a disambiguation check on the P3P result
 *
 * We can work in a tmp array so as not to destroy the master list.
 *
 * The caller guarantees that the LED neighbours list has at least max_search_depth
 * entries.
 */
static void
generate_led_match_candidates(struct correspondence_search *cs,
                              struct cs_model_info *mi,
                              struct t_constellation_search_led_candidate *c)
{
	struct t_constellation_tracker_led *work_list[MAX_LED_SEARCH_DEPTH + 1];

	int max_search_depth = MIN(mi->max_led_depth, c->num_neighbours) - mi->min_led_depth + 1;
	if (max_search_depth < 3) {
		return; // Not enough LEDs to compare against
	}

	work_list[0] = c->led;
	select_k_leds_from_n(cs, mi, work_list, work_list + 1, c->neighbours + mi->min_led_depth - 1, 3,
	                     max_search_depth, mi->min_led_depth);
}

/*
 * The search's last word when it found nothing: the light count stands in for "is this answer unique?". Off the
 * predicted position a pose needs the without-prior count (7 on PS VR2), because a look-alike (the controller turned
 * by one step of its LED pattern) can fit the blobs nearly as well; the predicted rotation (the controller's own gyro
 * while it's lost) tells them apart directly. Replaying the 2026-11-19 recordings (grip emulation and plain, 389
 * candidates turned down only for the count, scored against the reference): the right ones were 4.5 deg (median), 11
 * deg (p90) from the predicted rotation, the wrong ones (look-alikes, 1.6 cm but 14.6 deg off) never nearer than 13.1
 * deg; taking the candidate nearest the predicted rotation when no clearly different one (5 deg / 5 cm) comes within
 * 5 deg of it answered 19 of 30 such searches, all right, and turned down 1 as ambiguous, for every limit tried
 * (10-20 deg, 3-8 deg). So: the nearest candidate within 12 deg, unless another distinct one is within 5 deg more.
 */
#define CS_UNIQUE_MAX_ROT_DEG 12.0f
#define CS_UNIQUE_MARGIN_DEG 5.0f
#define CS_UNIQUE_DISTINCT_DEG 5.0f
#define CS_UNIQUE_DISTINCT_M 0.05f

static bool
cs_poses_distinct(const struct xrt_pose *a, const struct xrt_pose *b)
{
	struct xrt_quat d;
	math_quat_unrotate(&a->orientation, &b->orientation, &d);
	const float ang = 2.0f * acosf(fminf(1.0f, fabsf(d.w))) * (float)(180.0 / M_PI);
	return ang > CS_UNIQUE_DISTINCT_DEG || m_vec3_len(m_vec3_sub(a->position, b->position)) > CS_UNIQUE_DISTINCT_M;
}

//! The candidate nearest the predicted rotation, or -1: none near enough, or another distinct one within @p margin_deg.
static int
cs_pick_by_rotation(struct correspondence_search *cs, const struct cs_rot_cand *cands, int num, float margin_deg)
{
	int best = 0;
	for (int i = 1; i < num; i++) {
		if (cands[i].rot_deg < cands[best].rot_deg) {
			best = i;
		}
	}
	if (num == 0 || cands[best].rot_deg > CS_UNIQUE_MAX_ROT_DEG) {
		return -1;
	}
	const struct xrt_pose *b = &cands[best].pose;
	for (int i = 0; i < num; i++) {
		if (i == best || cands[i].rot_deg - cands[best].rot_deg >= margin_deg) {
			continue;
		}
		const struct xrt_pose *o = &cands[i].pose;
		if (cs_poses_distinct(o, b)) {
			cs->diag.unique_ambiguous++;
			return -1;
		}
	}
	return best;
}

/*!
 * A candidate whose LEDs all sit almost exactly where they should, whatever the predicted rotation: in fast swings the
 * prediction was 12 to 45 deg off, and poses with 6 LEDs fitting to a fraction of a pixel were turned down for it
 * (2026-12-13). In the replays with hidden lights all 559 best refused candidates with 5 or 6 LEDs and a fit under 1.5
 * px^2/LED were right. One step around the LED ring leaves 4 mm and more.
 *
 * -1 if there is none, or another distinct one has as many LEDs and under 3x its error.
 */
#define CS_CLEAR_MIN_LEDS 6
#define CS_CLEAR_MAX_DIST_M 0.001
#define CS_CLEAR_MARGIN 3.0

static int
cs_pick_clear_fit(const struct cs_model_info *mi)
{
	int best = -1;
	for (int i = 0; i < mi->num_rot_cands; i++) {
		const struct pose_metrics *s = &mi->rot_cands[i].score;
		if (s->matched_blobs < CS_CLEAR_MIN_LEDS ||
		    s->dist_error > CS_CLEAR_MAX_DIST_M * CS_CLEAR_MAX_DIST_M * s->matched_blobs) {
			continue;
		}
		const struct pose_metrics *b = best < 0 ? NULL : &mi->rot_cands[best].score;
		if (b == NULL || s->matched_blobs > b->matched_blobs ||
		    (s->matched_blobs == b->matched_blobs && s->dist_error < b->dist_error)) {
			best = i;
		}
	}
	if (best < 0) {
		return -1;
	}
	const struct cs_rot_cand *b = &mi->rot_cands[best];
	for (int i = 0; i < mi->num_rot_cands; i++) {
		const struct cs_rot_cand *o = &mi->rot_cands[i];
		if (i != best && o->score.matched_blobs >= b->score.matched_blobs &&
		    o->score.dist_error < CS_CLEAR_MARGIN * CS_CLEAR_MARGIN * b->score.dist_error &&
		    cs_poses_distinct(&o->pose, &b->pose)) {
			return -1;
		}
	}
	return best;
}

static void
cs_unique_rotation(struct correspondence_search *cs, struct cs_model_info *mi)
{
	if (mi->match_flags & POSE_MATCH_GOOD) {
		return;
	}
	// Four LEDs only when no candidate had more.
	const bool four = mi->num_rot_cands == 0;
	const struct cs_rot_cand *cands = four ? mi->four_cands : mi->rot_cands;
	int best = cs_pick_by_rotation(cs, cands, four ? mi->num_four_cands : mi->num_rot_cands,
	                                     four ? CS_FOUR_LIGHT_MARGIN_DEG : CS_UNIQUE_MARGIN_DEG);
	if (best < 0 && !four && debug_get_bool_option_constellation_fit_by_angle()) {
		best = cs_pick_clear_fit(mi);
	}
	if (best < 0) {
		return;
	}
	mi->best_pose = cands[best].pose;
	mi->best_score = cands[best].score;
	mi->best_score.match_flags &= ~POSE_MATCH_DEGENERATE;
	mi->best_score.match_flags |= POSE_MATCH_GOOD;
	mi->match_flags = mi->best_score.match_flags;
	cs->diag.unique_accepted++;
	cs->diag.four_accepted += four ? 1 : 0;
}

static bool
search_pose_for_model(struct correspondence_search *cs, struct cs_model_info *mi)
{
	const struct t_constellation_search_model *model = mi->model;
	int b, l;

	// Clear the info for this model
	memset(&mi->best_score, 0, sizeof(struct pose_metrics));
	mi->match_flags = 0;
	mi->num_rot_cands = 0;
	mi->num_four_cands = 0;

	// Clear stats
	cs->num_trials = cs->num_pose_checks = 0;
	memset(&cs->diag, 0, sizeof(cs->diag));
	for (b = 0; b < cs->num_points; b++) {
		const struct t_blob *bl = cs->points[b].blob;
		if ((mi->search_flags & CS_FLAG_MATCH_ALL_BLOBS) || bl->matched_device_led_id == XRT_CONSTELLATION_INVALID_LED_ID ||
		    bl->matched_device_id == mi->id) {
			cs->diag.candidate_blobs++;
		}
	}

	// Configure search params from the flags
	if (mi->search_flags & CS_FLAG_SHALLOW_SEARCH) {
		mi->max_blob_depth = 4; // Only test nearest neighbours of blobs +1
		mi->max_led_depth = 4;  // Test LEDs plus 1 neighbour removed
		mi->min_led_depth = 1;  // Start with the nearest LED neighbour
	} else {
		mi->max_blob_depth = MAX_BLOB_SEARCH_DEPTH;
		mi->max_led_depth = MAX_LED_SEARCH_DEPTH;
		mi->min_led_depth = 3; // Start with next nearest LED neighbour that shallow search stopped at
	}

	if (mi->search_flags & CS_FLAG_DEEP_SEARCH) {
		mi->max_blob_depth = MAX_BLOB_SEARCH_DEPTH;
		mi->max_led_depth = MAX_LED_SEARCH_DEPTH;
	}

#if DUMP_TIMING
	// Set the search start time
	mi->search_start_time = os_monotonic_get_ns();
#endif

	// Filter the list of blobs to unknown, or belonging to this model
	for (b = 0; b < cs->num_points; b++) {
		struct cs_image_point **all_neighbours = cs->blob_neighbours[b];
		struct cs_image_point *anchor = cs->points + b;
		int out_index = 0, in_index;
		t_constellation_led_id_it led_id = anchor->blob->matched_device_led_id;
		t_constellation_device_id_t object_id = anchor->blob->matched_device_id;

		if ((mi->search_flags & CS_FLAG_MATCH_ALL_BLOBS) || led_id == XRT_CONSTELLATION_INVALID_LED_ID ||
		    object_id == mi->id) {
			for (in_index = 0; in_index < cs->num_points && out_index < MAX_BLOB_SEARCH_DEPTH; in_index++) {
				struct cs_image_point *p = all_neighbours[in_index];

				// Don't include the blob in its own neighbours
				if (anchor->blob == p->blob) {
					continue;
				}

				led_id = p->blob->matched_device_led_id;
				object_id = p->blob->matched_device_id;

				if ((mi->search_flags & CS_FLAG_MATCH_ALL_BLOBS) ||
				    led_id == XRT_CONSTELLATION_INVALID_LED_ID || object_id == mi->id) {
					anchor->neighbours[out_index++] = p;
				}
			}
		}
		anchor->num_neighbours = out_index;

		CS_FULL_LOG(cs, "Model %d, blob %d @ %f,%f neighbours %d Search list:", mi->id, b,
		            anchor->blob->center_undistorted.x, anchor->blob->center_undistorted.y,
		            anchor->num_neighbours);
		for (int i = 0; i < anchor->num_neighbours; i++) {
			struct cs_image_point *p1 = anchor->neighbours[i];
			double dist = (p1->blob->center_distorted.y - anchor->blob->center_distorted.y) *
			                  (p1->blob->center_distorted.y - anchor->blob->center_distorted.y) +
			              (p1->blob->center_distorted.x - anchor->blob->center_distorted.x) *
			                  (p1->blob->center_distorted.x - anchor->blob->center_distorted.x);
			(void)dist; // Silence unused variable warning when not logging
			CS_FULL_LOG(cs, "\tLED ID %u (%f,%f) @ %f,%f. Dist %f", p1->blob->matched_device_led_id,
			            p1->point_homog[0], p1->point_homog[1], p1->blob->center_distorted.x,
			            p1->blob->center_distorted.y, sqrt(dist));
		}
	}


	// Start correspondence search for this model.
	// At this stage, each image point has a list of the nearest neighbours filtered for this model
	for (l = 0; l < model->num_points; l++) {
		struct t_constellation_search_led_candidate *c = model->points[l];
		mi->led_index = l;

		generate_led_match_candidates(cs, mi, c);

		// Stop early with a strong match if requested
		if ((mi->match_flags & POSE_MATCH_STRONG) && (mi->search_flags & CS_FLAG_STOP_FOR_STRONG_MATCH)) {
			break;
		}
	}

	cs_unique_rotation(cs, mi);

	return (mi->match_flags & POSE_MATCH_GOOD);
}

/*
 * Exported functions
 */

struct correspondence_search *
correspondence_search_new(const enum u_logging_level *ct_log_level, struct camera_model *camera_calib)
{
	struct correspondence_search *cs = U_TYPED_CALLOC(struct correspondence_search);

	cs->ct_log_level = ct_log_level;
	cs->calib = camera_calib;

	CS_DEBUG(cs, "Created new correspondence search with camera model %dx%d", camera_calib->width_true,
	         camera_calib->height_true);

	return cs;
}

void
correspondence_search_free(struct correspondence_search *cs)
{
	CS_DEBUG(cs, "Freeing correspondence search");

	if (cs->points) {
		free(cs->points);
	}

	free(cs);
}

void
correspondence_search_set_blobs(struct correspondence_search *cs, struct t_blob *blobs, int num_blobs)
{
	struct cs_image_point *blob_list[XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME];

	// blob_list and blob_neighbours hold at most this many; an assert alone is compiled out in release builds.
	if (num_blobs > XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME) {
		num_blobs = XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME;
	}
	if (num_blobs < 0) {
		num_blobs = 0;
	}

	if (cs->points != NULL) {
		free(cs->points);
	}

	// @todo: Try to make this not allocate
	cs->points = U_TYPED_ARRAY_CALLOC(struct cs_image_point, num_blobs);
	cs->num_points = num_blobs;
	cs->blobs = blobs;

	CS_DUMP_BLOBS(cs, "Building blobs search array");
	for (int i = 0; i < num_blobs; i++) {
		struct cs_image_point *p = cs->points + i;
		struct t_blob *b = blobs + i;

		p->point_homog[0] = b->center_homogenized.x;
		p->point_homog[1] = b->center_homogenized.y;
		p->point_homog[2] = b->center_homogenized.z;

		p->size[0] = b->size.x / cs->calib->calib_pinhole.fx;
		p->size[1] = b->size.y / cs->calib->calib_pinhole.fy;
		p->max_dist = sqrt(p->size[0] * p->size[0] + p->size[1] * p->size[1]);

		p->blob = b;
		blob_list[i] = p;

		CS_DUMP_BLOBS(cs, "Blob %u = (%f,%f %fx%f) -> (%f, %f) %f x %f (homog (%f, %f) %f x %f) (LED id %d)", i,
		              b->center_undistorted.x, b->center_undistorted.y, b->size.x, b->size.y,
		              p->point_homog[0] * cs->calib->calib_pinhole.fx,
		              p->point_homog[1] * cs->calib->calib_pinhole.fy, p->size[0] * cs->calib->calib_pinhole.fx,
		              p->size[1] * cs->calib->calib_pinhole.fy, p->point_homog[0], p->point_homog[1],
		              p->size[0], p->size[1], b->matched_device_led_id);
	}

	// Now the blob_list is populated, loop over the blob list and for each,
	// and prepare a list of neighbours sorted by distance
	for (int i = 0; i < cs->num_points; i++) {
		struct cs_image_point *anchor = cs->points + i;

		// Sort the blobs by proximity to anchor blob
		sort_image_points(blob_list, cs->num_points, anchor);
		memcpy(cs->blob_neighbours[i], blob_list, cs->num_points * sizeof(struct cs_image_point *));
	}
}

bool
correspondence_search_find_one_pose(struct correspondence_search *cs,
                                    const struct t_constellation_search_model *model,
                                    enum correspondence_search_flags search_flags,
                                    struct xrt_pose *inout_pose,
                                    const struct xrt_vec3 *pos_error_thresh,
                                    const struct xrt_vec3 *rot_error_thresh,
                                    const struct xrt_vec3 *gravity_vector,
                                    float gravity_tolerance_rad,
                                    const struct xrt_vec3 *imu_up_in_device,
                                    const struct xrt_vec3 *up_in_camera,
                                    float imu_up_tolerance_rad,
                                    struct pose_metrics *out_score)
{
	assert(inout_pose != NULL);
	assert(out_score != NULL);

	// If neither deep nor shallow search was requested, do a full search
	if ((search_flags & (CS_FLAG_SHALLOW_SEARCH | CS_FLAG_DEEP_SEARCH)) == 0) {
		search_flags |= CS_FLAG_SHALLOW_SEARCH | CS_FLAG_DEEP_SEARCH;
	}

	struct cs_model_info mi = {
	    .id = model->device_id,
	    .model = model,
	    .best_pose = XRT_POSE_IDENTITY,
	    .match_flags = 0,
	    .search_flags = search_flags,
	};

	if (search_flags & CS_FLAG_HAVE_POSE_PRIOR) {
		assert(pos_error_thresh != NULL);
		assert(rot_error_thresh != NULL);

		mi.pose_prior = *inout_pose;
		mi.pos_error_thresh = pos_error_thresh;
		mi.rot_error_thresh = rot_error_thresh;
	}

	if (imu_up_in_device != NULL && up_in_camera != NULL) {
		mi.has_imu_up = true;
		mi.imu_up_in_device = *imu_up_in_device;
		mi.up_in_camera = *up_in_camera;
		mi.imu_up_tolerance_rad = imu_up_tolerance_rad;
	}

	if (search_flags & CS_FLAG_MATCH_GRAVITY) {
		struct xrt_quat pose_gravity_twist;

		// We need a pose prior to extract the gravity swing to match
		assert((search_flags & CS_FLAG_HAVE_POSE_PRIOR) != 0);
		assert(gravity_vector != NULL);

		mi.gravity_vector = *gravity_vector;
		mi.gravity_tolerance_rad = gravity_tolerance_rad;

		math_quat_decompose_swing_twist(&inout_pose->orientation, gravity_vector, &mi.gravity_swing,
		                                &pose_gravity_twist);
	}

	if (search_pose_for_model(cs, &mi) && (mi.match_flags & POSE_MATCH_GOOD)) {
		*inout_pose = mi.best_pose;
		*out_score = mi.best_score;

		CS_TIMING(cs, "# Best %s match for model %d was %d points out of %d with error %f pixels^2",
		          (search_flags & CS_FLAG_MATCH_GRAVITY) ? "aligned" : "unaligned", mi.id,
		          mi.best_score.matched_blobs, mi.best_score.visible_leds, mi.best_score.reprojection_error);
		CS_TIMING(cs, "# Found at LED depth %d blob depth %d after %f ms of %f ms", mi.best_pose_led_depth,
		          mi.best_pose_blob_depth, (float)(mi.best_pose_found_time - mi.search_start_time) / 1000000.0,
		          (float)(os_monotonic_get_ns() - mi.search_start_time) / 1000000.0);
		CS_TIMING(cs, "# pose orient %f %f %f %f pos %f %f %f", mi.best_pose.orientation.x,
		          mi.best_pose.orientation.y, mi.best_pose.orientation.z, mi.best_pose.orientation.w,
		          mi.best_pose.position.x, mi.best_pose.position.y, mi.best_pose.position.z);
		return true;
	}

	return false;
}
