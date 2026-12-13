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

#pragma once

#include "tracking/t_constellation.h"

#include "pose_metrics.h"
#include "camera_model.h"


#ifdef __cplusplus
extern "C" {
#endif

#define MAX_BLOB_SEARCH_DEPTH 5

//! Lambdatwist can sometimes have spurious failures, the anchor LED must be within 2.5mm to be accepted
#define ANCHOR_LED_MAX_DISTANCE_M_SQ (0.025 * 0.025)

enum correspondence_search_flags
{
	CS_FLAG_NONE = 0x0,
	//! Do quick search @ depth 1-2 neighbour depth
	CS_FLAG_SHALLOW_SEARCH = 0x1,
	//! do deeper searches @ up to MAX_LED_SEARCH_DEPTH/MAX_BLOB_SEARCH_DEPTH
	CS_FLAG_DEEP_SEARCH = 0x2,
	//! Stop searching if a strong match is found, otherwise search all and return best match
	CS_FLAG_STOP_FOR_STRONG_MATCH = 0x4,
	//! Allow matching against all blobs, not just unlabelled ones or for the current device
	CS_FLAG_MATCH_ALL_BLOBS = 0x8,
	//! If the input obj_cam_pose contains a valid prior
	CS_FLAG_HAVE_POSE_PRIOR = 0x10,
	//! Use the provided gravity vector to check pose verticality. Depends on CS_FLAG_HAVE_POSE_PRIOR.
	CS_FLAG_MATCH_GRAVITY = 0x20,
};

struct cs_image_point
{
	struct t_blob *blob;

	double point_homog[3]; // Homogeneous version of the point
	double size[2];        // w/h of the blob, in homogeneous coordinates
	double max_dist;       // norm of (W/H) for distance checks

	/* List of the nearest blobs, filtered for the active model */
	int num_neighbours;
	struct cs_image_point *neighbours[MAX_BLOB_SEARCH_DEPTH];
};

#define CS_MAX_ROT_CANDS 16

//! A candidate pose kept for the search's last word, see cs_unique_rotation.
struct cs_rot_cand
{
	struct xrt_pose pose;
	struct pose_metrics score;
	float rot_deg; //!< Its rotation from the predicted one.
};

struct cs_model_info
{
	t_constellation_device_id_t id;

	const struct t_constellation_search_model *model;

	double best_pose_found_time; /* Time (in secs) at which the best pose was found */
	int best_pose_blob_depth;    /* Blob neighbor depth the best pose is from */
	int best_pose_led_depth;     /* LED neighbour depth the best pose is from */
	struct xrt_pose best_pose;
	enum pose_match_flags match_flags;

	struct pose_metrics best_score;

	/* Search parameters */
	double search_start_time;
	int led_depth;
	int led_index;
	int blob_index;

	enum correspondence_search_flags search_flags;
	int min_led_depth, max_led_depth;
	int max_blob_depth;

	/* Valid when CS_FLAG_HAVE_POSE_PRIOR is set */
	struct xrt_pose pose_prior;
	const struct xrt_vec3 *pos_error_thresh;
	const struct xrt_vec3 *rot_error_thresh;

	/* Used when CS_FLAG_MATCH_GRAVITY is set */
	struct xrt_vec3 gravity_vector;
	struct xrt_quat gravity_swing;
	float gravity_tolerance_rad;

	//! The device's own IMU up direction in the device frame, and the camera's up in camera (OpenCV) space.
	bool has_imu_up;
	struct xrt_vec3 imu_up_in_device;
	struct xrt_vec3 up_in_camera;
	float imu_up_tolerance_rad;

	/*
	 * Candidates off the predicted position that fit well and have the LEDs a with-prior match needs, turned down
	 * only for the without-prior count (see cs_unique_rotation): their poses and rotation from the predicted one.
	 */
	struct cs_rot_cand rot_cands[CS_MAX_ROT_CANDS];
	int num_rot_cands;

	//! The same with one LED fewer, asked only when nothing with more LEDs was there (see CS_FOUR_LIGHT_MAX_ERROR).
	struct cs_rot_cand four_cands[CS_MAX_ROT_CANDS];
	int num_four_cands;
};

/*!
 * Why one search's candidate poses were turned down, and the closest one (most LEDs matched), for the tracker's loss
 * log (Camera::lossNote): a search that finds nothing otherwise leaves no trace of what it saw. Plain counters, reset
 * by every search; costs an increment per candidate.
 */
enum cs_miss_reason
{
	CS_MISS_FEW_LEDS = 0,  //!< Fewer LEDs matched than a pose needs (3, or the model's minimum).
	CS_MISS_ERROR,         //!< Enough LEDs, but they sit too far from the blobs (error per LED).
	CS_MISS_EXTRA_BLOBS,   //!< Enough LEDs and a good fit, but too many unmatched blobs in the device's area.
	CS_MISS_OFF_PRIOR,     //!< Off the predicted pose, and too few LEDs to be taken without it.
	CS_MISS_OTHER,
	CS_MISS_COUNT,
};

struct cs_search_diag
{
	uint32_t candidate_blobs; //!< Blobs the search could use: unlabelled or this device's.
	uint32_t rej_range;       //!< Candidates nearer or further than a device can be.
	uint32_t rej_gravity;     //!< ... off the device's gravity.
	uint32_t rej_imu_up;      //!< ... whose up disagrees with the device IMU.
	uint32_t rej_no_leds;     //!< ... with no LED projecting onto the picture.
	uint32_t refine_tried;    //!< Failed candidates with enough LEDs matched to be refined and judged again.
	uint32_t refine_good;     //!< ... whose refined pose passed.
	uint32_t unique_accepted; //!< Searches answered by the one candidate agreeing with the predicted rotation.
	uint32_t unique_ambiguous; //!< ... turned down: another candidate agreed nearly as well.
	uint32_t four_accepted;    //!< Of unique_accepted, those from 4 LEDs.
	uint32_t miss[CS_MISS_COUNT];
	bool have_best_miss;
	enum cs_miss_reason best_miss_reason;
	uint32_t best_miss_matched, best_miss_visible, best_miss_unmatched;
	float best_miss_error_per_led;
};

struct correspondence_search
{
	//! Why the last search's candidates failed (see cs_search_diag).
	struct cs_search_diag diag;

	const enum u_logging_level *ct_log_level;

	//! Nearest-first device ranking for the pose metrics (see pose_metrics_match_pose_to_blobs_ranked), if valid.
	t_constellation_device_id_t device_ids_by_distance[XRT_CONSTELLATION_MAX_DEVICES];
	bool ranking_valid;

	int num_points;
	struct cs_image_point *points;
	struct t_blob *blobs; /* Original blobs structs [num_points] */

	unsigned int num_trials;
	unsigned int num_pose_checks;

	struct camera_model *calib;

	/* List of the nearest blobs for each blob */
	struct cs_image_point
	    *blob_neighbours[XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME][XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME];
};

struct correspondence_search *
correspondence_search_new(const enum u_logging_level *ct_log_level, struct camera_model *camera_calib);

void
correspondence_search_free(struct correspondence_search *cs);

void
correspondence_search_set_blobs(struct correspondence_search *cs, struct t_blob *blobs, int num_blobs);

/*!
 * Does a brute-force search for a device's pose.
 *
 * @note The `pose` and `score` parameters are only written on success.
 */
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
                                    struct pose_metrics *out_score);

#ifdef __cplusplus
}
#endif
