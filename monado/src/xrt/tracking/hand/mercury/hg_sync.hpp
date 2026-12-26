// Copyright 2022, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury main header!
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Moshi Turner <moshiturner@protonmail.com>
 * @ingroup tracking
 */

#pragma once

#include "hg_interface.h"
#include "hg_display_gate.hpp"
#include "hg_track_check.hpp"
#include "hg_fine_image.hpp"
#include "hg_hand_size_learn.hpp"
#include "hg_joint_trust.hpp"
#include "hg_joint_map.hpp"
#include "hg_stereo_joints.hpp"
#include "hg_background_job.hpp"
#include "hg_mark_filter.hpp"
#include "hg_hand_size_opt.hpp"
#include "hg_debug_instrumentation.hpp"

#include "tracking/t_hand_tracking.h"
#include "tracking/t_camera_models.h"

#include "onnx/onnx_wrapper.hpp"

#include <vector>

#include "xrt/xrt_defines.h"
#include "xrt/xrt_frame.h"
#include "xrt/xrt_tracking.h"

#include "math/m_api.h"
#include "math/m_vec2.h"
#include "math/m_vec3.h"
#include "math/m_mathinclude.h"
#include "math/m_eigen_interop.hpp"

#include "util/u_frame_times_widget.h"
#include "util/u_logging.h"
#include "util/u_sink.h"
#include "util/u_template_historybuf.hpp"
#include "util/u_worker.h"
#include "util/u_trace_marker.h"
#include "util/u_debug.h"
#include "util/u_frame.h"
#include "util/u_var.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <stdint.h>

#include <opencv2/opencv.hpp>
#include <onnxruntime_c_api.h>
#include <mutex>
#include <cstdarg>

#include "kine_common.hpp"
#include "kine_lm/lm_interface.hpp"


namespace xrt::tracking::hand::mercury {

using namespace xrt::auxiliary::util;
using namespace xrt::auxiliary::math;
using namespace xrt::auxiliary::onnx;

#define HG_TRACE(hgt, ...) U_LOG_IFL_T(hgt->log_level, __VA_ARGS__)
#define HG_DEBUG(hgt, ...) U_LOG_IFL_D(hgt->log_level, __VA_ARGS__)
#define HG_INFO(hgt, ...) U_LOG_IFL_I(hgt->log_level, __VA_ARGS__)
#define HG_WARN(hgt, ...) U_LOG_IFL_W(hgt->log_level, __VA_ARGS__)
#define HG_ERROR(hgt, ...) U_LOG_IFL_E(hgt->log_level, __VA_ARGS__)

static constexpr uint16_t kDetectionInputSize = 160;
static constexpr uint16_t kKeypointInputSize = 128;

static constexpr uint16_t kKeypointOutputHeatmapSize = 22;
static constexpr uint16_t kVisSpacerSize = 8;

static const cv::Scalar RED(255, 30, 30);
static const cv::Scalar YELLOW(255, 255, 0);
static const cv::Scalar PINK(255, 0, 255);
static const cv::Scalar GREEN(0, 255, 0);

static const cv::Scalar colors[2] = {YELLOW, RED};

namespace ROIProvenance {
	enum ROIProvenance
	{
		HAND_DETECTION,
		POSE_PREDICTION
	};
}


// Forward declaration for ht_view
struct HandTracking;
struct ht_view;


struct Hand3D
{
	struct xrt_vec3 kps[21];
};

using hand21_2d = std::array<vec2_5, 21>;

struct projection_instructions
{
	Eigen::Quaternionf rot_quat = Eigen::Quaternionf::Identity();
	float stereographic_radius = 0;
	bool flip = false;
	const t_camera_model_params &dist;

	projection_instructions(const t_camera_model_params &dist) : dist(dist) {}
};

struct model_input_wrap
{
	float *data = nullptr;
	int64_t dimensions[4];
	size_t num_dimensions = 0;

	OrtValue *tensor = nullptr;
	const char *name;
};

struct onnx_state
{
	std::unique_ptr<OnnxWrapper> wrap = {};

	std::vector<model_input_wrap> wraps = {};
};

// Multipurpose.
// * Hand detector writes into center_px, size_px, found and hand_detection_confidence
// * Keypoint estimator operates on this to a direction/radius for the stereographic projection, and for the associated
// keypoints.
struct hand_region_of_interest
{
	ROIProvenance::ROIProvenance provenance;

	// Either set by the detection model or by predict_new_regions_of_interest/back_project
	xrt_vec2 center_px;
	float size_px;

	bool found;
	float hand_detection_confidence;
};



struct hand_detection_run_info
{
	ht_view *view;
	// These are not duplicates of ht_view's regions_of_interest_this_frame!
	// If some hands are already tracked, we have logic that only copies new ROIs to this frame's regions of
	// interest.
	hand_region_of_interest outputs[2];
	cv::Mat image;        //!< the view's picture: a copy in the background, else this frame's
	bool look[2];         //!< the hands to look for
	int64_t frame_ns;     //!< the picture's time
	bool background;      //!< runs alongside the tracking of later frames: touches nothing of theirs
};


struct keypoint_estimation_run_info
{
	ht_view *view;
	bool hand_idx;
};

struct ht_view
{
	//! Next zoomed-in detection tile to look at (detection_tiles_per_frame of them per frame, cycling).
	uint32_t tile_cursor = 0;
	//! Runs this view's tiles in parallel on the hand tracking pool (one detector input each, detection.wraps[1..]).
	struct u_worker_group *tile_group = nullptr;
	//! Tile cost over the last ~10 s, logged at debug level.
	struct
	{
		uint32_t frames, tiles;
		uint64_t ns, since_ns;
	} tile_stats = {};
	HandTracking *hgt;
	//! The camera's own picture in this frame (empty: none), its lens model, and which of the hands' crops use it.
	FineImage fine;
	t_camera_model_params fine_dist = {};
	//! The same for the smaller kind (set_fine_images_small), and from the view's axes to its own.
	t_camera_model_params fine_small_dist = {};
	Eigen::Quaternionf fine_small_turn = Eigen::Quaternionf::Identity();
	bool fine_is_small = false;
	FineChoice fine_choice[2];
	onnx_state detection;
	onnx_state keypoint[2];
	//! MediaPipe's landmark model per hand (hg_tuneable_values::mediapipe_keypoints), for tracked hands.
	onnx_state keypoint_mp[2];
	//! The image pinch detector per hand (psvr2_pinch.onnx; optional), run on MediaPipe's crop.
	onnx_state pinch_img[2];
	int view;

	struct t_camera_extra_info_one_view camera_info;

	t_camera_model_params hgdist_orig;
	// With fx, fy, cx, cy scaled to the current camera resolution as appropriate.
	t_camera_model_params hgdist;


	/*!
	 * The view's picture. Read it with picture(): the frame may have come without it (set_view_maker).
	 */
	cv::Mat run_model_on_this;
	struct xrt_frame *frame = nullptr; //!< this frame's, while it's processed
	void (*make)(struct xrt_frame *) = nullptr;
	std::unique_ptr<std::once_flag> made;

	//! From any thread: the jobs of both hands can want it at once.
	cv::Mat &
	picture()
	{
		if (make != nullptr) {
			std::call_once(*made, [this] { make(frame); });
		}
		return run_model_on_this;
	}

	cv::Mat debug_out_to_this;

	struct hand_region_of_interest regions_of_interest_this_frame[2]; // left, right

	struct keypoint_estimation_run_info run_info[2];
};

struct model_output_visualizers
{
	// After setup, these reference the same piece of memory.
	cv::Mat mat;
	xrt_frame *xrtframe = NULL;

	// After pushing to the debug UI, we reference the frame here so that we can copy memory out of it for next
	// frame.
	xrt_frame *old_frame = NULL;
};

/*!
 * Main class of Mercury hand tracking.
 *
 * @ingroup aux_tracking
 */
struct HandTracking
{
public:
	// Base thing, has to be first.
	t_hand_tracking_sync base = {};

	struct u_sink_debug debug_sink_ann = {};
	struct u_sink_debug debug_sink_model = {};
	struct xrt_device_masks_sink *hand_masks_sink;

	float multiply_px_coord_for_undistort;


	struct t_stereo_camera_calibration *calib;

	struct xrt_size calibration_one_view_size_px = {};

	// So that we can calibrate cameras at 1280x800 but ship images over USB at 640x400
	struct xrt_size last_frame_one_view_size_px = {};

	struct ht_view views[2] = {};

	struct model_output_visualizers visualizers;

	u_worker_thread_pool *pool = nullptr;

	u_worker_group *group = nullptr;


	float baseline = {};
	xrt_pose hand_pose_camera_offset = {};

	uint64_t current_frame_timestamp = {};

	bool debug_scribble = false;

	char models_folder[1024];

	enum u_logging_level log_level = U_LOGGING_INFO;

	lm::KinematicHandLM *kinematic_hands[2] = {nullptr};

	// These are produced by the keypoint estimator and consumed by the nonlinear optimizer
	// left hand, right hand THEN left view, right view
	struct one_frame_input keypoint_outputs[2];

	// Used to track whether this hand has *ever* been seen during this user's session, so that we can spend some
	// extra time optimizing their hand size if one of their hands isn't visible for the first bit.
	bool hand_seen_before[2] = {false, false};

	// Used to:
	// * see if a hand is currently being tracked.
	// * If so, don't replace the bounding box with that from a hand detection.
	// * Also, if both hands are being tracked, we just don't run the hand detector.
	bool last_frame_hand_detected[2] = {false, false};

	// Used to decide whether to run the keypoint estimator/nonlinear optimizer.
	bool this_frame_hand_detected[2] = {false, false};
	//! Why a hand isn't tracked this frame (diagnosis, logged at trace level per frame); NULL: no reason noted.
	const char *frame_note[2] = {NULL, NULL};
	//! The fit's reprojection error this frame (-1: no fit), for the diagnostics (t_hand_diag.h).
	float diag_reprojection[2] = {-1.0f, -1.0f};
	//! The reason a view was dropped for a hand during the previous frame's prediction or keypoints (diagnosis).
	const char *view_drop_note[2] = {NULL, NULL};

	// Used to determine pose-predicted regions of interest. Contains the last 2 hand keypoint positions, or less
	// if the hand has just started being tracked.
	HistoryBuffer<Eigen::Array<float, 3, 21>, 2> history_hands[2] = {};

	// Contains the last 2 timestamps, or less if hand tracking has just started.
	HistoryBuffer<uint64_t, 2> history_timestamps = {};

	// It'd be a staring contest between your hand and the heat death of the universe!
	DisplayGate display_gate;


	// left hand, right hand
	Eigen::Array<float, 3, 21> pose_predicted_keypoints[2];


	//! MediaPipe's landmark model outputs per [hand][view] this frame (each written by its own keypoint job).
	struct mp_view_output
	{
		bool valid = false;
		bool other_hand = false; //!< the landmarks aren't on this hand (check_tracks)
		float presence = 0;
		float handedness = 0; //!< the model's "right hand" score for the crop as seen (the right hand is mirrored)
		float landmarks[63] = {}; //!< 21 x (x, y, z) in crop pixels (z: relative depth, model units)
		float world[63] = {};     //!< 21 x (x, y, z), MediaPipe's hand-centred metric landmarks
		//! The crop they're in (never mirrored): crop pixel -> camera direction (mediapipe_crop_direction).
		Eigen::Quaternionf rot = Eigen::Quaternionf::Identity();
		float radius = 0;
		float pinch = -1.0f; //!< the image pinch detector's probability on this crop (-1: not run)
	} mp_outputs[2][2];
	//! The image pinch detector (psvr2_pinch.onnx) loaded: pinch from the crop's image, not the landmarks.
	bool pinch_image = false;
	/*!
	 * MediaPipe's own landmarks of the last frame per [hand][view], as camera directions: the next frame's crop is
	 * placed from them, as MediaPipe's tracking does (HAND_RECT_NEXT_FRAME from the landmarks), not from Mercury's hand.
	 */
	struct mp_previous
	{
		bool valid = false;
		uint64_t timestamp = 0;
		Eigen::Array<float, 3, 21> dirs;
	} mp_prev[2][2];
	//! MediaPipe's marks for the 3D fit, smoothed (MERCURY_MEDIAPIPE_SMOOTH), per [hand][view]: each job has its own.
	MarkFilter mp_filter[2][2];
	/*!
	 * With mediapipe_fit off (MediaPipe for the gestures only): the view MediaPipe runs in for each hand (one run per
	 * hand, the gestures use one view) and its job's arguments. Kept while MediaPipe sees the hand there, else the other
	 * view next frame. Starts with each hand's own side's camera.
	 */
	int mp_gesture_view[2] = {0, 1};
	struct keypoint_estimation_run_info mp_gesture_info[2] = {};
	//! The second view's gesture job per hand (both cameras for the custom gesture mapping; MERCURY_MP_BOTH_VIEWS).
	struct keypoint_estimation_run_info mp_gesture_info_other[2] = {};
	//! The custom gesture mapping's scores of the last frames per hand (averaged; restarted after a gap).
	float custom_logits[2][10][T_HAND_CUSTOM_COUNT] = {};
	int custom_count[2] = {};
	int custom_next[2] = {};
	int64_t custom_last_ns[2] = {};

	//! Gesture measurements (hg_tuneable_values::mediapipe_gestures; false when off or the models didn't load).
	bool gestures_enabled = false;
	onnx_state gesture_embedder = {};
	onnx_state gesture_classifier = {};
	struct t_hand_gestures gestures_pending[2] = {}; //!< this frame's, before the hand's outcome is known
	std::mutex gestures_mutex;                       //!< guards gestures_out (read by other threads)
	struct t_hand_gestures gestures_out[2] = {};
	//! What the detector found last, per view and hand (t_hand_tracking_sync_mercury_get_places), guarded by gestures_mutex.
	std::vector<t_hand_place> places[2][2];
	//! t_hand_tracking_sync_mercury_set_follow, guarded by gestures_mutex; and this frame's copy (tracker thread).
	bool follow_next_on = false, follow_on = false;
	struct t_hand_follow follow_next[2] = {}, follow[2] = {};
	//! t_hand_tracking_sync_mercury_turn_fine_images_small, the same way.
	bool small_turn_new = false;
	struct xrt_quat small_turn_next[2] = {};
	//! Someone else has this hand: neither searched for nor tracked here.
	bool
	followed(int hand) const
	{
		return follow_on && !follow[hand].search;
	}
	//! Looked for, and MediaPipe says whether it's still where someone else has it (read_doubted).
	bool
	doubted(int hand) const
	{
		return follow_on && follow[hand].search && follow[hand].placed && follow[hand].views != 0;
	}
	float doubted_off_mm[2] = {-1.0f, -1.0f}; //!< followed_off_mm of such a hand in this frame
	//! Look for @p hand under either name.
	bool
	any_name(int hand) const
	{
		return follow_on && follow[hand].search && follow[hand].any_name && followed(1 - hand);
	}
	//! Why each hand was or wasn't tracked (t_hand_tracking_sync_mercury_take_loss_stats); guarded by gestures_mutex.
	struct t_hand_loss_stats loss_stats[2] = {};
	//! For the counters, tracker thread only: the last frame's time, each hand's outcome then, how long it's been
	//! missing, and the detector's best score for it this frame (-1: not searched).
	int64_t loss_last_ns = 0;
	//! Whether each track is still on a hand (MERCURY_TRACK_CHECK).
	TrackCheck track_check[2];
	//! Where MediaPipe's landmarks in the two cameras meet this frame (camera 0), per [hand][joint]; not valid with one.
	Meeting stereo[2][21];
	//! Per [hand][joint]: the disputed-joint weight (weigh_joints), 1 = full; and the frame it was last updated for.
	float dispute_w[2][21] = {};
	//! Per hand and view, how many of the palm's joints (wrist, four knuckles) the prediction puts outside the picture.
	int palm_outside[2][2] = {};
	//! Per hand, view and joint: its weight while MediaPipe places it outside the picture (a guess), faded (hg_sync.cpp).
	float off_picture_w[2][2][21] = {};
	uint64_t dispute_ns[2] = {0, 0};
	//! The size of the camera's own picture the frames carry; 0: they don't.
	int fine_width = 0, fine_height = 0;
	int fine_small_width = 0, fine_small_height = 0;

	//! What a view is, for the two kinds a frame can show (t_hand_tracking_sync_mercury_set_small_view).
	struct view_kind
	{
		t_camera_model_params lens[2] = {};
		xrt_pose left_in_right = XRT_POSE_IDENTITY;
		xrt_quat to_first = XRT_QUAT_IDENTITY; //!< from its first camera's axes to those the hands are given in
		int tiles = 0;
	} view_kinds[2]; //!< the one Mercury was made with, the smaller pictures'
	bool has_small_view = false;
	int view_kind_now = 0;
	//! The user's hand size, measured beside the fits.
	HandSizeLearner size_learner{(float)STANDARD_HAND_SIZE, (float)MIN_HAND_SIZE, (float)MAX_HAND_SIZE};
	//! Per [hand][view]: whether Mercury's model made this frame's landmarks (not MediaPipe's).
	bool from_mercury[2][2] = {{false, false}, {false, false}};
	/*!
	 * The search for a missing hand while the other one is tracked (MERCURY_BACKGROUND_SEARCH). search's data is the job's
	 * until taken. The detection models and their tiles' workers are the search's alone then: the tracker waits for it
	 * (discard) before it searches itself.
	 */
	hand_detection_run_info search[2] = {};
	u_worker_thread_pool *search_pool = nullptr;
	u_worker_group *search_group = nullptr;
	BackgroundJob search_job;
	bool search_running = false; //!< started and not taken
	bool loss_was_tracked[2] = {false, false};
	int64_t loss_missing_ns[2] = {0, 0};
	float detection_score[2] = {-1.0f, -1.0f};
	//! Views MediaPipe didn't take as a hand this frame (keypoint workers count, the frame step moves them over).
	std::atomic<uint32_t> mp_rejected_views[2] = {};

	int detection_counter = 0;
	//! Finds in the two cameras that can't be one hand: which one is tried, in turn.
	unsigned split_turn[2] = {0, 0};

	/// Regularly updated from `hand_size_refinement`.
	float target_hand_size = STANDARD_HAND_SIZE;


	xrt_frame *debug_frame;


	// This should be removed.
	void (*keypoint_estimation_run_func)(void *);



	struct xrt_pose left_in_right = {};

	u_frame_times_widget ft_widget = {};

	struct hg_tuneable_values tuneable_values;

	HandSizeRefinement hand_size_refinement{};

public:
	explicit HandTracking();
	~HandTracking();

	static inline HandTracking &
	fromC(t_hand_tracking_sync *ht_sync)
	{
		return *reinterpret_cast<HandTracking *>(ht_sync);
	}

	static void
	cCallbackProcess(struct t_hand_tracking_sync *ht_sync,
	                 struct xrt_frame *left_frame,
	                 struct xrt_frame *right_frame,
	                 struct xrt_hand_joint_set *out_left_hand,
	                 struct xrt_hand_joint_set *out_right_hand,
	                 int64_t *out_timestamp_ns);

	static void
	cCallbackDestroy(t_hand_tracking_sync *ht_sync);
};


void
init_hand_detection(HandTracking *hgt, onnx_state *wrap);

void
init_keypoint_estimation(HandTracking *hgt, onnx_state *wrap);

//! MediaPipe's hand landmark model (hand_landmarks_detector.onnx).
void
init_keypoint_estimation_mediapipe(HandTracking *hgt, onnx_state *wrap);

/*!
 * The image pinch detector (psvr2_pinch.onnx in the models folder: a small CNN trained on labelled PS VR2 hand crops,
 * psvr2-test hands/pinch_image.py); throws when it isn't there or doesn't load.
 */
void
init_pinch_image_model(HandTracking *hgt, onnx_state *state);

//! MediaPipe's Gesture Recognizer models (gesture_embedder.onnx, canned_gesture_classifier.onnx); throws on failure.
void
init_gesture_models(HandTracking *hgt);

//! @p hand's gesture measurements from this frame's MediaPipe outputs (the most confident view); out->valid false
//! when no view has a hand.
void
compute_hand_gestures(HandTracking *hgt, int hand, struct t_hand_gestures *out, int only_view = -1,
                      float *embedding_out = nullptr);

/*!
 * The custom gesture mapping (hg_custom_gesture_weights.h) for @p hand this frame, from both cameras' MediaPipe
 * outputs, into @p out's custom fields.
 */
void
compute_custom_gesture(HandTracking *hgt, int hand, struct t_hand_gestures *out);

// These are passed into C callbacks, so they have to be extern "C".
extern "C" {
//! Runs hand detection, expects `ptr` to be a `hand_detection_run_info *`
void
run_hand_detection(void *ptr);

//! Runs keypoint estimation, excpets `ptr` to be a `keypoint_estimation_run_info *`
void
run_keypoint_estimation(void *ptr);

//! Runs MediaPipe's landmark model for the gestures only (mp_outputs), `ptr` a `keypoint_estimation_run_info *`.
void
run_gesture_mediapipe(void *ptr);
};

//! The camera direction (Mercury's view frame) of a MediaPipe crop pixel (u, v), the crop never mirrored.
Eigen::Vector3f
mediapipe_crop_direction(const Eigen::Quaternionf &rot, float radius, float u, float v);

//! After the keypoint jobs: keeps MediaPipe's landmarks (mp_prev) to place the next frame's crops from.
void
mediapipe_remember(HandTracking *hgt);

void
release_onnx_state(onnx_state *wrap);

/*!
 * Development: MERCURY_DETECTION_LOG=<file> gets one line per detector result ("D", frame time ns, view, source -1
 * whole view / tile index, hand, score, centre x, y, size in view pixels) and per hand outcome ("F", frame time ns,
 * hand, tracked 0/1, Mercury's note), for offline study of the detections (e.g. stereo distance). Any thread.
 */
inline void
detection_log(const char *fmt, ...) XRT_PRINTF_FORMAT(1, 2);
inline void
detection_log(const char *fmt, ...)
{
	static FILE *f = getenv("MERCURY_DETECTION_LOG") ? fopen(getenv("MERCURY_DETECTION_LOG"), "w") : nullptr;
	static std::mutex m;
	if (f == nullptr) {
		return;
	}
	std::lock_guard<std::mutex> lock(m);
	va_list args;
	va_start(args, fmt);
	vfprintf(f, fmt, args);
	va_end(args);
}


void
make_projection_instructions(t_camera_model_params &dist,
                             bool flip_after,
                             float expand_val,
                             float twist,
                             Eigen::Array<float, 3, 21> &joints,
                             projection_instructions &out_instructions,
                             hand21_2d &out_hand);


void
make_projection_instructions_angular(xrt_vec3 direction_3d,
                                     bool flip_after,
                                     float angular_radius,
                                     float expand_val,
                                     float twist,
                                     projection_instructions &out_instructions);

void
stereographic_project_image(const t_camera_model_params &dist,
                            const projection_instructions &instructions,
                            cv::Mat &input_image,
                            cv::Mat *debug_image,
                            const cv::Scalar &boundary_color,
                            cv::Mat &out);

//! The rotation looking along @p dir, turned by @p twist about the view axis (hg_image_distorter.cpp).
Eigen::Quaternionf
direction(const Eigen::Vector3f &dir, float twist);

/*!
 * Same projection as stereographic_project_image, @p size pixels square, bilinear, pixel centres at +0.5 (so a point
 * at continuous pixel u is at stereographic x = -r + 2r u / size, mirrored when instructions.flip).
 */
void
stereographic_project_image_sized(const t_camera_model_params &dist,
                                  const projection_instructions &instructions,
                                  const cv::Mat &input_image,
                                  int size,
                                  cv::Mat &out,
                                  float pixel_centre = 0.5f);



} // namespace xrt::tracking::hand::mercury
