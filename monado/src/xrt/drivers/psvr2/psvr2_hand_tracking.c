// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Optical hand tracking from the PS VR2 bottom camera pair, see psvr2_hand_tracking.h.
 * @ingroup drv_psvr2
 */

#include "psvr2_hand_tracking.h"
#include "psvr2_hand_fresh.h"
#include "psvr2_hand_depth.h"
#include "psvr2_hand_glide.h"
#include "psvr2_hand_cameras.h"
#include "psvr2_hand_predict.h"
#include "psvr2_ht_fit_trust.h"
#include "psvr2_ht_hold.h"
#include "psvr2_ht_umetrack.h"
#include "psvr2_ht_ut_joints.h"
#include "psvr2_interface.h"
#include "psvr2_protocol.h"

#include "xrt/xrt_frame.h"
#include "os/os_threading.h"
#include "os/os_time.h"
#include "math/m_api.h"
#include "math/m_mathinclude.h"
#include "math/m_vec3.h"
#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_file.h"
#include "util/u_frame.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_sink.h"
#include "util/u_time.h"
#include "util/u_trace_marker.h"
#include "tracking/t_camera_models.h"
#include "tracking/t_hand_tracking.h"
#include "hand/mercury/hg_interface.h"
#include "hand/t_hand_diag.h"

// The implementation (u_sink_converter.c) is built with the precise BC4 decoder, so declare the same signature.
#define BCDEC_BC4BC5_PRECISE
#include "bcdec.h"

#include "psvr2_decode_share.h"
#include "psvr2_small_pair.h"
#include "psvr2_top_turn.h"
#include "psvr2_camera_views.h"
#include "psvr2_hand_size.h"

#ifdef _WIN32
	// This MinGW toolchain has no POSIX <endian.h>, and Windows provides no *toh byte-order
	// helpers. The only use is le32toh on the camera header's u32 exposure stamp; the guarded
	// definitions below reproduce POSIX semantics exactly (identity on little-endian, byte
	// swap on big-endian) without the header. Windows x64/ARM64 are little-endian.
	#include <stdint.h>
	#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		#define le32toh(x) __builtin_bswap32(x)
	#else
		#define le32toh(x) (x)
	#endif
#elif defined(__APPLE__)
	#include <libkern/OSByteOrder.h>
	#define le32toh(x) OSSwapLittleToHostInt32(x)
#else
	#include <endian.h>
#endif
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
	#include <errno.h>
	// The Windows CRT has no POSIX setenv. This file-local one keeps the same signature and
	// semantics for all 20 call sites (select_profile + the CEMU pinch tuning):
	// overwrite=0 ("don't clobber an explicit MERCURY_* setting" — see the comment above
	// select_profile) checks getenv first; overwrite!=0 (MERCURY_MEDIAPIPE_FIT) overwrites.
	// The write MUST go through _putenv_s (<stdlib.h> via sec_api/stdlib_s.h), NOT
	// SetEnvironmentVariableA: the Win32 call updates only the process environment block and
	// is invisible to the CRT's own environment copy that getenv/getenv_s read — every reader
	// here (u_debug.c's XRT_OS_WINDOWS path, the direct getenv re-reads in select_profile)
	// reads the CRT copy. _putenv_s updates BOTH stores (review CRITICAL-1, probe-verified
	// under Wine). Two POSIX divergences, both unreachable at these sites (all values are
	// non-empty literals or ternaries over fully designated-initialized profile strings) and
	// out of contract in the reference too (glibc marks setenv's value __nonnull and segfaults
	// on NULL): an EMPTY value deletes the variable on Windows instead of setting it empty,
	// and a NULL value is undefined on both platforms.
	static int
	setenv(const char *name, const char *value, int overwrite)
	{
		if (overwrite == 0 && getenv(name) != NULL) {
			return 0;
		}
		if (_putenv_s(name, value) == 0) {
			return 0;
		}
		errno = ENOMEM; // POSIX setenv signals failure with ENOMEM; all 20 sites ignore the rc
		return -1;
	}
#endif

DEBUG_GET_ONCE_LOG_OPTION(psvr2_ht_log, "PSVR2_HT_LOG", U_LOGGING_INFO)
/*
 * Experiment (off by default): give Mercury the cameras' own fisheye images with their lens calibration instead of
 * the unwarped pinhole views, as Monado's Valve Index setup (target_builder_lighthouse.c) and psvr2ht do: Mercury then
 * undistorts each hand around itself (hg_image_distorter), where one 120 deg pinhole view stretches hands away from
 * the centre (1.7x at 60 deg). PSVR2_HT_RAW_RADIUS: the round image boundary, a fraction of the width (the Index's
 * 0.55).
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_ht_raw, "PSVR2_HT_RAW", false)
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_ht_raw_radius, "PSVR2_HT_RAW_RADIUS", 0.55f)
/*
 *
 * Profiles: every setting that was tuned for the model that builds the 3D hand, per model, so each can be calibrated
 * on its own (2026-11-25). Until then both hold the values tuned before MediaPipe (all on Mercury's model, 2026-11-20
 * to 11-24), as both modes used them. PSVR2_HT_PROFILE=mediapipe|mercury picks one (development); without
 * MediaPipe's model installed it's always Mercury. Each setting's environment variable (PSVR2_HT_*, MERCURY_*)
 * still overrides the profile's value, for development.
 *
 */

struct ht_profile
{
	const char *name;
	//! Whether MediaPipe's landmarks build the 3D hand (MERCURY_MEDIAPIPE_FIT); else Mercury's own keypoint model.
	bool mediapipe_fit;

	// The images both models get.
	/*!
	 * Field of view of the unwarped pinhole views (deg, PSVR2_HT_FOV). 120: on the 2026-11-20 recording (hands over a
	 * desk, Sony's shorter LED exposure) the left hand was found 17% of the time and the right 49%, against 3% and 30%
	 * at 80 (best of 60-120 on the 2026-11-16 recordings) and 5% / 49% at 100: hands take less of the picture, which
	 * Mercury's detector copes with better here.
	 */
	float fov;
	//! Brightening, out = 255 * (in/255)^gamma (PSVR2_HT_GAMMA). 0.5 was best of 0.35-1 (frames average ~25/255).
	float gamma;
	/*!
	 * Auto levels per camera before the brightening (PSVR2_HT_LEVELS, _LO, _HI): each view's tones between the LO and
	 * HI percentiles (smoothed over ~0.3 s) are stretched to the full range, so a bright monitor or lamp in view no
	 * longer squeezes the hands into a narrow band of grey. A dark room lit by a monitor (2026-11-23 recording, the
	 * user's second headset): hands were faint grey on grey, the left camera's darker than the right's.
	 */
	bool levels;
	float levels_lo, levels_hi;

	// Mercury's detector and keypoint model (MERCURY_*; the detector finds new hands in both modes).
	/*!
	 * MERCURY_DETECTION_ANY_VIEW: start hands from one confident camera. With the mean of both views (Mercury's
	 * default), the left camera's near-zero scores cancelled the right camera's 0.99 detections and the right hand was
	 * found in 2-10% of its frames on the recordings, 81% with this.
	 */
	const char *detection_any_view;
	/*!
	 * MERCURY_DETECTION_MIRROR_LEFT: Mercury's detector finds right hands far more readily, so also detect on the
	 * mirrored image (its right hand is our left). On the recordings: left hand found 62% -> 73% of the hands-in-view
	 * time (live run) and 0% -> 9% (earlier run), right hand 85% -> 97%; no detections away from hands. Costs one more
	 * detector run per view (Mercury ~4.9 -> 6.7 ms per frame).
	 */
	const char *detection_mirror_left;
	/*!
	 * MERCURY_ACQUIRE_CONFIDENCE, 0.55 since 2026-11-23 (with the auto levels): small hands far out in front, side by
	 * side near a bright monitor were seen but scored below 0.7, so the left hand was rarely picked up. Replays: left
	 * 57% -> 85% and 19% -> 78% on the two new recordings, right unchanged (70-87%); no false hands in any empty
	 * stretch. 0.4 started a phantom left hand (6%) on the old desk recording.
	 */
	const char *acquire_confidence;
	/*!
	 * MERCURY_KEYPOINT_HAND_CONFIDENCE: keep a view only while Mercury's keypoint model is 98% sure it's a hand
	 * (Mercury: 97%). A right hand raised quickly out of the top of the view left its joints on dark furniture for half
	 * a second at 0.93-0.98 (real hands: median 0.9992, 95% above 0.986); 0.98 dropped it at once. (2026-11-20, scored
	 * against hand-labelled frames: 0.92 tracked exactly the same.)
	 */
	const char *keypoint_hand_confidence;
	/*!
	 * MERCURY_DETECTION_TILES, _PER_FRAME: while a hand isn't found, the detector also looks at a 3x3 grid of
	 * overlapping crops, all nine every frame, in parallel. On the 2026-11-20 recording (driver_ht_replay): off left
	 * 22% right 63%, one tile a frame 52% / 65%, all nine in parallel 77% / 68%, no false hands; 3.7 ms per searching
	 * frame, CPU 0.55 -> 1.0 cores.
	 */
	const char *detection_tiles, *detection_tiles_per_frame;
	//! MERCURY_DETECTION_TILE_FRACTION: each tile's side as a fraction of the view (smaller: more zoomed in).
	const char *detection_tile_fraction;
	//! MERCURY_DETECTION_TILE_MIN: the score a tile's detection needs to count (0: the detector's own minimum).
	const char *detection_tile_min;

	// MediaPipe's crops (MERCURY_MEDIAPIPE_*), used whenever MediaPipe runs: for the 3D hand and for the gestures.
	const char *mediapipe_box, *mediapipe_presence, *mediapipe_xy_conf, *mediapipe_depth_conf;

	// After the 3D hand.
	/*!
	 * Hold a hand's last pose this long (ms, PSVR2_HT_HOLD_MS) when it's lost, so brief dropouts don't flash the hand
	 * away. On the 2026-11-23 recordings the right hand's losses were mostly 0.1-0.25 s gaps (10 in 32 s); a 0.3 s
	 * hold took it 82% -> 89% and the left 63% -> 71%. 0: off.
	 */
	int hold_ms;
	/*!
	 * Smoothing (One Euro filter, Casiez et al. 2012; PSVR2_HT_FILTER, _MIN_CUTOFF, _BETA_POS, _BETA_ROT). Measured
	 * on the 2026-11-23 recordings (Mercury's model): on still hands the palm's orientation wobbled 1-2 deg RMS and the
	 * index fingertip 2.2-3.0 mm (median), 6-10 mm (p95). Simulated with these values: fingertip 0.8-1.2 mm (median),
	 * 2.6-3.4 mm (p95), ~18 ms behind while moving. It runs on the palm's pose in the room and on every joint relative
	 * to the palm. MIN_CUTOFF: Hz when still; BETA: how fast the cutoff rises with speed (per m/s for positions, per
	 * rad/s for rotations); the fingers use twice MIN_CUTOFF.
	 */
	bool filter;
	float filter_min_cutoff, filter_beta_pos, filter_beta_rot;
};

//! Mercury's own keypoint model builds the 3D hand (MediaPipe, when installed, only for the gestures).
static const struct ht_profile k_profile_mercury = {
    .name = "mercury",
    .mediapipe_fit = false,
    .fov = 120.0f,
    .gamma = 0.5f,
    .levels = true,
    .levels_lo = 0.01f,
    .levels_hi = 0.95f,
    .detection_any_view = "1",
    .detection_mirror_left = "1",
    .acquire_confidence = "0.55",
    .keypoint_hand_confidence = "0.98",
    /*
     * 3x3 tiles of 0.6 of the view, all 9 every frame while a hand is lost. 4x4 tiles of 0.4 were tried in the
     * headset on 2026-11-25 (left hand tracked 70% / 59% of the time in use) and found more feet, shoes and floor
     * objects as hands (benchmark replay: 40 of 59 tile pickups dropped within a second; a 0.70 tile score minimum
     * removed 33 of them but kept only 7 of the 11 real pickups). Back on 3x3: left 88%, right 96% (16:01 session).
     * MERCURY_DETECTION_TILE_MIN stays available (0: the detector's own minimum).
     */
    .detection_tiles = "3",
    .detection_tiles_per_frame = "9",
    .detection_tile_fraction = "0.6",
    .detection_tile_min = "0",
    .mediapipe_box = "2.0",
    .mediapipe_presence = "0.5",
    .mediapipe_xy_conf = "1.0",
    .mediapipe_depth_conf = "0.0",
    .hold_ms = 300,
    .filter = true,
    .filter_min_cutoff = 1.5f,
    .filter_beta_pos = 2.0f,
    .filter_beta_rot = 1.0f,
};

//! MediaPipe's landmarks build the 3D hand (Mercury's model only for hands just found or that MediaPipe doubts).
static const struct ht_profile k_profile_mediapipe = {
    .name = "mediapipe",
    .mediapipe_fit = true,
    .fov = 120.0f,
    .gamma = 0.5f,
    .levels = true,
    .levels_lo = 0.01f,
    .levels_hi = 0.95f,
    .detection_any_view = "1",
    .detection_mirror_left = "1",
    .acquire_confidence = "0.55",
    .keypoint_hand_confidence = "0.98",
    .detection_tiles = "3",
    .detection_tiles_per_frame = "9",
    .detection_tile_fraction = "0.6",
    .detection_tile_min = "0",
    .mediapipe_box = "2.0",
    .mediapipe_presence = "0.5",
    .mediapipe_xy_conf = "1.0",
    .mediapipe_depth_conf = "0.0",
    .hold_ms = 300,
    .filter = true,
    .filter_min_cutoff = 1.5f,
    .filter_beta_pos = 2.0f,
    .filter_beta_rot = 1.0f,
};

static float
env_float(const char *name, float profile_value)
{
	const char *v = getenv(name);
	return v != NULL && v[0] != '\0' ? (float)atof(v) : profile_value;
}

static bool
env_bool(const char *name, bool profile_value)
{
	const char *v = getenv(name);
	if (v == NULL || v[0] == '\0') {
		return profile_value;
	}
	return v[0] == '1' || v[0] == 'y' || v[0] == 'Y' || v[0] == 't' || v[0] == 'T' || v[0] == 'o' || v[0] == 'O';
}

//! MediaPipe profile: the palm's distance from the head is filtered with this share of the normal cutoff (0: as the rest).
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_ht_depth_filter, "PSVR2_HT_DEPTH_FILTER", 0.4f)
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_ht_fit_trust, "PSVR2_HT_FIT_TRUST", true)
//! Show the hand evenly between the tracker's results, a little in the past (psvr2_hand_glide.h).
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_ht_glide, "PSVR2_HT_GLIDE", true)
//! With it: this much (ms) further ahead than that, carrying the last movement on.
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_ht_lead_ms, "PSVR2_HT_LEAD_MS", 0.0f)
//! Unwarped image size (square).
DEBUG_GET_ONCE_NUM_OPTION(psvr2_ht_size, "PSVR2_HT_SIZE", 640)
//! Offline diagnosis: a folder to save every 30th pair of images Mercury gets (raw and unwarped, PGM). Off when unset.
DEBUG_GET_ONCE_OPTION(psvr2_ht_dump, "PSVR2_HT_DUMP", NULL)
//! A file for one line a camera and moment: what came from it and how far that got in UmeTrack (ut_record).
DEBUG_GET_ONCE_OPTION(psvr2_ht_frames, "PSVR2_RECORD_HT_FRAMES", NULL)
/*
 * MediaPipe's crops of hands further away from the camera's own picture: the view above keeps 185 of its 382 pixels per
 * radian in the middle (hg_fine_image.hpp). PSVR2_HT_FINE=0: all from the view, as before 2026-11-29.
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_ht_fine, "PSVR2_HT_FINE", true)
/*
 * Training data for the gesture classifier (offline): a folder to write, for every camera frame, a CROP_SIZE x
 * CROP_SIZE grayscale crop around each tracked hand in each unwarped view (crops.bin; records of CropRecord then the
 * pixels). The hand is placed from its latest joints (Mercury's, as the SteamVR plugin gets them) projected into the
 * view. Off when unset.
 */
DEBUG_GET_ONCE_OPTION(psvr2_ht_crops, "PSVR2_HT_CROPS", NULL)
/*
 * PSVR2_HT_CROPS_UPRIGHT=1: the crop is turned so the wrist-to-middle-finger direction points up and sized from that
 * length (MediaPipe's hand landmark model expects hands so: its palm-to-hand box, 2.6x the palm), PSVR2_HT_CROP_SIZE
 * pixels square (default CROP_SIZE); every PSVR2_HT_CROP_EVERY-th frame.
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_ht_crops_upright, "PSVR2_HT_CROPS_UPRIGHT", false)
DEBUG_GET_ONCE_NUM_OPTION(psvr2_ht_crop_size, "PSVR2_HT_CROP_SIZE", 48)
DEBUG_GET_ONCE_NUM_OPTION(psvr2_ht_crop_every, "PSVR2_HT_CROP_EVERY", 1)

/*
 *
 * UmeTrack: follows the hands with all four cameras, with Mercury finding them and MediaPipe reading the gestures. On by
 * default when its models are installed; without them, or with PSVR2_UMETRACK=0, Mercury does it all with the bottom
 * pair. PSVR2_UMETRACK_SHADOW=1 only computes and logs UmeTrack's hands.
 */
//! Opt-in: true only when @p name is set to something other than empty/0/n/f.
static bool
env_on(const char *name)
{
	const char *v = getenv(name);
	return v != NULL && v[0] != '\0' && v[0] != '0' && v[0] != 'n' && v[0] != 'N' && v[0] != 'f' && v[0] != 'F';
}
//! True by default; false only when @p name is explicitly set to empty/0/n/f.
static bool
env_on_default(const char *name, bool def)
{
	const char *v = getenv(name);
	if (v == NULL || v[0] == '\0') {
		return def;
	}
	return !(v[0] == '0' || v[0] == 'n' || v[0] == 'N' || v[0] == 'f' || v[0] == 'F');
}

#define HT_TRACE(h, ...) U_LOG_IFL_T(h->log_level, __VA_ARGS__)
#define HT_DEBUG(h, ...) U_LOG_IFL_D(h->log_level, __VA_ARGS__)
#define HT_INFO(h, ...) U_LOG_IFL_I(h->log_level, __VA_ARGS__)
#define HT_WARN(h, ...) U_LOG_IFL_W(h->log_level, __VA_ARGS__)
#define HT_ERROR(h, ...) U_LOG_IFL_E(h->log_level, __VA_ARGS__)

// Camera mode 0x10 transfer: 256 byte header, then two BC4 images of 1024 (stride) x 1016 rows, back to back:
// (1040640 - 256) / 2 = 520192 = 1024 * 1016 / 2. 1016x1016 is the calibrated image size.
#define CAM_HEADER 256
#define CAM_W 1016
#define CAM_H 1016
#define CAM_STRIDE 1024
#define CAM_IMAGE_BYTES (CAM_STRIDE * CAM_H / 2)
#define CAM_TRANSFER_BYTES (CAM_HEADER + 2 * CAM_IMAGE_BYTES)

/*
 *
 * Smoothing (One Euro filter).
 *
 */

//! One value's filter state: the filtered value and its filtered speed.
struct ht_oe
{
	bool init;
	struct xrt_vec3 pos;
	struct xrt_quat rot;
	struct xrt_vec3 vel_pos, vel_rot; //!< filtered velocities, m/s and rad/s
	float speed_pos;                  //!< vel_pos' length
};

struct ht_hand_filter
{
	int64_t last_ns; //!< timestamp of the last filtered result (0: no state)
	float trust;     //!< how far the last result was followed (fit_trust), for diagnostics
	struct ht_oe palm;
	struct ht_oe joint[XRT_HAND_JOINT_COUNT];
};

//! The smoothing factor for cutoff @p cutoff (Hz) over @p dt (s).
static inline float
ht_oe_alpha(float cutoff, float dt)
{
	const float r = 2.0f * (float)M_PI * cutoff * dt;
	return r / (r + 1.0f);
}

//! The speed's own filter has a fixed 1 Hz cutoff, as in the paper.
static void
ht_oe_step(struct ht_oe *f, const struct xrt_pose *in, float dt, float min_cutoff, float beta_pos, float beta_rot,
           float trust)
{
	if (!f->init) {
		f->init = true;
		f->pos = in->position;
		f->rot = in->orientation;
		f->vel_pos = f->vel_rot = (struct xrt_vec3)XRT_VEC3_ZERO;
		f->speed_pos = 0.0f;
		return;
	}
	// Position.
	struct xrt_vec3 d = m_vec3_sub(in->position, f->pos);
	// Rotation: the angle between the filtered and the new orientation.
	struct xrt_quat q = in->orientation;
	float dot = f->rot.x * q.x + f->rot.y * q.y + f->rot.z * q.z + f->rot.w * q.w;
	if (dot < 0.0f) {
		q.x = -q.x, q.y = -q.y, q.z = -q.z, q.w = -q.w;
		dot = -dot;
	}
	const float angle = 2.0f * acosf(fminf(1.0f, dot));
	struct xrt_quat inv, turn;
	math_quat_invert(&f->rot, &inv);
	math_quat_rotate(&q, &inv, &turn);
	const float sine = sqrtf(turn.x * turn.x + turn.y * turn.y + turn.z * turn.z);
	const float k = sine > 1e-6f ? (turn.w < 0.0f ? -1.0f : 1.0f) * angle / (sine * dt) : 0.0f;
	/*
	 * Position and rotation are filtered separately, each with its own speed and beta. The speeds have a direction: a hand
	 * shaking back and forth isn't a fast one. By their size alone it was, which opened the filter for the shake.
	 */
	const float a_speed = ht_oe_alpha(1.0f, dt);
	const struct xrt_vec3 lin = m_vec3_mul_scalar(d, 1.0f / dt);
	const struct xrt_vec3 ang = {turn.x * k, turn.y * k, turn.z * k};
	// @p trust (0..1] scales every step: a doubtful result moves the hand, and the speed that opens the filter, less.
	f->vel_pos = m_vec3_add(f->vel_pos, m_vec3_mul_scalar(m_vec3_sub(lin, f->vel_pos), a_speed * trust));
	f->vel_rot = m_vec3_add(f->vel_rot, m_vec3_mul_scalar(m_vec3_sub(ang, f->vel_rot), a_speed * trust));
	f->speed_pos = m_vec3_len(f->vel_pos);
	const float speed_rot = m_vec3_len(f->vel_rot);
	const float a_pos = ht_oe_alpha(min_cutoff + beta_pos * f->speed_pos, dt) * trust;
	const float a_rot = ht_oe_alpha(min_cutoff + beta_rot * speed_rot, dt) * trust;
	f->pos = m_vec3_add(f->pos, m_vec3_mul_scalar(d, a_pos));
	struct xrt_quat out;
	math_quat_slerp(&f->rot, &q, a_rot, &out);
	math_quat_normalize(&out);
	f->rot = out;
}

//! Side of a gesture crop (pixels).
#define CROP_SIZE 48

//! One gesture crop in crops.bin (PSVR2_HT_CROPS), followed by CROP_SIZE * CROP_SIZE bytes.
#ifdef _MSC_VER
#pragma pack(push, 1)
#endif
struct crop_record
{
	int64_t frame_ns;  //!< the camera frame's timestamp
	int64_t joints_ns; //!< the joints' timestamp the crop was placed with
	uint8_t hand;      //!< 0 left, 1 right
	uint8_t view;      //!< 0, 1: the camera
	uint16_t box;      //!< the square box's side in the unwarped view (pixels), before the resize
	int16_t x0, y0;    //!< its top left corner (upright crops: its centre)
	uint16_t size;     //!< the crop's side (pixels)
	float angle;       //!< upright crops: the turn applied (radians), else 0
#ifdef _MSC_VER
};
#pragma pack(pop)
static_assert(sizeof(struct crop_record) == 30, "bad size");
#else
} __attribute__((packed));
#endif

/*!
 * Mode 0xa: 640x640 pictures of all four cameras, two to a transfer side by side after the 256 byte header, the bottom
 * and the top pair in turn (120 transfers a second). The headset has straightened them: plain pinhole pictures that look
 * another way than the camera (psvr2_small_pair.h).
 */
#define UT_HEADER 256
#define UT_PIC PSVR2_SMALL_SIDE
//! Bottom and top pictures this far apart are still one moment (both are taken at once and have one time stamp).
#define UT_PAIR_GAP_NS (12 * U_TIME_1MS_IN_NS)
//! UmeTrack's own uncertainty (mean over the hand): 99% of real hands were below 0.012, 99% of places without one above 0.023.
#define UT_MAX_UNCERTAINTY 0.017f
//! A left hand taken for a right one (or the other way round) is above this in 95% of pictures, the right one below it.
#define UT_CLEAR_UNCERTAINTY 0.012f
//! MediaPipe hasn't seen a hand where one is followed for so long: it may be something else.
#define UT_DOUBT_NS (300 * (int64_t)U_TIME_1MS_IN_NS)
/*!
 * Asked for so long and MediaPipe seeing no hand there: there is none. (The user's own recording, 6 runs through this driver,
 * 2026-12-22: a hand followed rightly had at most 0.98 s of that, one that had left its hand none in 98% of its pictures.)
 */
#define UT_NOBODY_NS (1100 * (int64_t)U_TIME_1MS_IN_NS)
/*!
 * MediaPipe's hand is the followed one when its landmarks are so close to UmeTrack's (mm). Same recording: 98.3% of 24209 pictures of
 * hands followed rightly are below, the median is 10; of one 60 cm off its hand all were above. The hand MediaPipe sees near
 * a wrong place kept that for 13 s and more.
 */
#define UT_ON_HAND_MM 40.0f
//! One such picture makes up for so long without: on a wrong place there's one now and then (2 to 10%), on the hand they never stop.
#define UT_SEEN_WORTH_NS (100 * (int64_t)U_TIME_1MS_IN_NS)
/*!
 * A hand just found may be this uncertain, if it's clearly the one and not the other: UmeTrack knows it by its memory of the pictures
 * before, and a dark or cut-off one is twice as uncertain without. It isn't shown before MediaPipe has seen it there too.
 */
#define UT_NEW_UNCERTAINTY 0.026f
#define UT_NEW_NS (250 * (int64_t)U_TIME_1MS_IN_NS)
/*!
 * A hand just picked up is shown after so many of MediaPipe's pictures on it: on a wrong place there's one now and then, and one was
 * enough (headset run 2026-12-22 23:38: a left "hand" 87 cm away shown for a second each time).
 */
#define UT_SEEN_NEEDED 3
//! After fewer than so many it's dropped for no hand there after UT_NEW_NOBODY_NS, not UT_NOBODY_NS.
#define UT_WELL_SEEN 30
#define UT_NEW_NOBODY_NS (400 * (int64_t)U_TIME_1MS_IN_NS)
/*!
 * A wrist further than this from its own shoulder (mm) isn't the wearer's: 59 cm was the furthest right one in 75 s of the user's own
 * recording (2026-12-22), the false ones began at 75. One camera hardly knows how far a hand is: a left hand at the edge of the
 * bottom left picture was put 76 cm away, where the bottom right one showed the floor, and followed there.
 */
#define UT_REACH_MM 720.0f
/*!
 * With the head turned from the body, or across it, the shoulder is up to 20 cm from where it's taken to be: between the two a hand is
 * one as long as MediaPipe sees it there (asked for UT_REACH_NS at a pick-up), further never.
 */
#define UT_REACH_MOST_MM 900.0f
#define UT_REACH_NS (250 * (int64_t)U_TIME_1MS_IN_NS)
//! Where a hand found beyond that is looked for instead, this far from the camera on the same line (mm): hands are 43 to 47 from the head.
#define UT_USUAL_MM 420.0f
//! Looks at which hand it is after a pick-up, three pictures apart.
#define UT_NAME_LOOKS 5

//! Two cameras' pictures side by side, as they are.
/*!
 * What came from the headset in one go, copied once from the driver's USB buffer: UmeTrack's thread and the worker read the same
 * one, and the last to let go of it makes it free again. Nobody writes to it in between.
 */
struct ut_shot
{
	struct xrt_reference users; //!< 0: free
	uint8_t data[CAM_TRANSFER_BYTES];
};

//! As many as can be in use at once (the newest of each pair, the worker's, two pairs waiting and two being looked at) and one.
#define UT_SHOTS 8

struct ut_pair
{
	const uint8_t *pixels; //!< in shot or full
	struct ut_shot *shot;  //!< the 640x640 ones: as they came from the headset
	uint8_t *full;         //!< CAM_W * 2 * CAM_H bytes for the full-size ones, which are decoded first
	int side;        //!< each picture's width and height: UT_PIC or CAM_W
	int64_t ns;      //!< exposure
	bool fresh;
};

/*!
 * For each pixel of one of Mercury's views (n x n), where it is in the camera's picture. The frames hold on to the one they were
 * made for: they get their view later, if at all (view_make).
 */
struct view_map
{
	struct xrt_reference reference;
	int n;
	float *x, *y; //!< -1: outside
};

//! A frame for Mercury: the view's rows, then the camera's picture and the 256 byte tone curve the view is made with.
struct view_frame
{
	struct xrt_frame base;
	struct view_map *map;
	int side; //!< the camera's picture's
};

//! A kind of picture from one camera: which way it looks and where in it a direction is.
struct ut_lens
{
	struct xrt_pose pose; //!< in the head, OpenXR camera axes
	bool pinhole;         //!< one of the headset's straightened pictures (psvr2_small_pair.h), else mp
	bool unknown;         //!< which way it looks isn't measured yet: nothing is in it
	bool measured;        //!< a small bottom picture's turn is in the pose
	struct t_camera_model_params mp;
	int side;
};

//! A hand as UmeTrack follows it.
struct ut_hand
{
	bool tracked;
	float lm[21][3]; //!< room, mm
	int64_t ns;
	struct xrt_pose head; //!< at ns, as it was known then (room_moved)
	uint32_t apart; //!< pictures in a row in which the detector had this hand somewhere else
	int64_t start_ns; //!< picked up
	int64_t fresh_ns; //!< UmeTrack's memory of it began: picked up, back or moved
	int64_t mp_ns;    //!< the last of MediaPipe's pictures on it since then, 0: none
	bool at_wrong;     //!< picked up where there was no hand a moment ago (struct ut_wrong)
	uint32_t seen;     //!< MediaPipe's pictures on it since it was picked up or moved
	int64_t silent_ns; //!< MediaPipe asked for it and seeing none there for so long (UT_SEEN_WORTH_NS)
	float known_lm[21][3]; //!< where it was last with MediaPipe seeing it there
	int64_t known_ns;      //!< then; 0: not known
	int64_t known_start_ns; //!< that hand's start_ns
	uint32_t known_seen;
	float sure_lm[21][3]; //!< where two cameras or MediaPipe had it last (UT_ALONE_NS)
	int64_t sure_at_ns;    //!< then; 0: not since it was picked up, so there's nowhere to hold it
	int64_t sure_mp_ns;    //!< the last of MediaPipe's pictures that counted for it
	int64_t alone_ns;      //!< looked at for so long since then
	int64_t unseen_ns;     //!< looked at for so long since MediaPipe, or two cameras where it can't tell, had it at all
	int sure_n;            //!< MediaPipe's pictures on it while it's held
	bool by_known;         //!< the next find is tried at the last known distance first
	int name_wait, name_n; //!< pictures to the next look at which hand it is, and looks so far
	float name[2];         //!< how uncertain UmeTrack was in those as the left and as the right hand, summed
	bool partly;          //!< two cameras have some of it and none the whole hand: MediaPipe can't tell whether it's there
	int64_t own_since_ns; //!< UmeTrack has been certain of it since then without a break, 0: it isn't (UT_OWN_UNCERTAINTY)
};

//! A find UmeTrack wasn't sure enough of, and where it made the hand out: the next picture goes on from there.
struct ut_near
{
	float lm[21][3]; //!< room, mm
	int64_t ns;      //!< 0: none
	int steps;
};

/*!
 * Where MediaPipe saw no hand in what the detector and UmeTrack took for one: painted over for the detector, which else gives that place
 * again and again instead of the hand's. Every UT_WRONG_LOOK_NS it's looked at once more, as the hand can go there.
 */
struct ut_wrong
{
	float lm[21][3]; //!< room, mm
	int64_t ns;      //!< last dropped there; 0: none
	/*!
	 * Not -1: only refused by UmeTrack, this pair's finds, 8 in a row. Only painted over, in that pair, and for UT_REFUSED_NS: one
	 * camera's distance is a guess, and MediaPipe wasn't asked. Headset run 2026-12-23: the detector gave the same thing 26 degrees
	 * to the left for 4 s while the right hand was missing.
	 */
	int pair;
};
#define UT_REFUSED_NS (400 * (int64_t)U_TIME_1MS_IN_NS)
//! Two finds from one place are in the same direction to this (cosine: 8 degrees), whatever their distances.
#define UT_SAME_DIR 0.990f
//! Not painted over this close to where the hand was last (cosine: 20 degrees): it's more likely the hand.
#define UT_KNOWN_DIR 0.940f
//! Where the hand was last counts for so long.
#define UT_KNOWN_NS (3 * (int64_t)U_TIME_1S_IN_NS)
//! Looked for nearer than an arm's reach no more often: each time is two looks, and a picture that took 0.1 s dropped the other hand.
#define UT_NEARER_NS (250 * (int64_t)U_TIME_1MS_IN_NS)
//! Found again this soon and this close (mm) to where it was, a hand MediaPipe had confirmed stays confirmed.
#define UT_BACK_NS (500 * (int64_t)U_TIME_1MS_IN_NS)
#define UT_BACK_MM 100.0f
/*!
 * UmeTrack vouches for a hand itself when it has been this certain of it for so long. MediaPipe wants most of a hand: at the picture's
 * edge it sees none in a thumb and a finger that UmeTrack follows well (the user's recording of 2026-12-23: 284 of 345 finds
 * that it didn't confirm were on the hand). 99 of 100 readings of confirmed hands are below this, 7 of 100 of finds elsewhere.
 * Only with two cameras: from one it was as certain of a bare wall that a fast hand had left behind.
 */
#define UT_OWN_UNCERTAINTY 0.0139f
#define UT_OWN_NS (200 * (int64_t)U_TIME_1MS_IN_NS)
/*!
 * And only while no camera has the whole hand, so many of its 21 points: with one that has, MediaPipe can tell, and its no counts.
 * UmeTrack starts from where it had the hand itself, and is at its most certain when it follows nothing but that: on 2026-12-23
 * a left hand ran off over the wall, in the middle of the picture, with an uncertainty of 0.006. Its
 * word was needed 49 times in two runs over the user's recording of that day: in 45 of them no camera had 19 points.
 */
#define UT_WHOLE_POINTS 19
/*!
 * MediaPipe hasn't seen the hand where UmeTrack has it for so long: it stays where MediaPipe last did, for UT_NOBODY_NS at most.
 * UmeTrack is at its most certain when it follows nothing but its own guess, from one camera and from two: in the headset runs of
 * 2026-12-25 hands went on for 10 to 45 cm that way, most of them with both cameras agreeing, and were shown there. The hands were
 * found again 12 to 19 cm from where they had last been seen, and 29 to 48 cm from where they were shown. Two cameras count only
 * while neither has the whole hand (UT_WHOLE_POINTS): there MediaPipe can't tell.
 * UmeTrack itself goes on: the hand may be back in the picture where it looks. A single picture of MediaPipe's, now and then, keeps
 * the hand but doesn't end that (UT_SEEN_NEEDED), or it would be pulled to and fro. Time without pictures doesn't count.
 */
#define UT_ALONE_NS (150 * (int64_t)U_TIME_1MS_IN_NS)
/*!
 * And for so long with two cameras on it and UmeTrack certain (UT_OWN_UNCERTAINTY): MediaPipe misses a hand that's there for half a
 * second too. Headset run 2026-12-26: a hand reaching out to 56 cm and back stood still on the way, followed all the time. One that
 * runs off all the same is shown for that much longer; most did when a dark or too narrow cut-out misled UmeTrack.
 */
#define UT_ALONE_SURE_NS (600 * (int64_t)U_TIME_1MS_IN_NS)
//! In a doubt its own word keeps the hand, but only this much longer once that no longer counts.
#define UT_OWN_LEFT_NS (300 * (int64_t)U_TIME_1MS_IN_NS)
#define UT_WRONGS T_HAND_FOLLOW_NOT_HERE
#define UT_WRONG_MM 90.0f
#define UT_WRONG_KEPT_NS (4 * (int64_t)U_TIME_1S_IN_NS)
#define UT_WRONG_LOOK_NS (500 * (int64_t)U_TIME_1MS_IN_NS)
//! Picked up at such a place it's dropped sooner.
#define UT_WRONG_NOBODY_NS (200 * (int64_t)U_TIME_1MS_IN_NS)

/*!
 * A direction the detector found a missing hand in and UmeTrack looked at: the next look there is at another distance, and after the
 * directions not looked at yet. The detector's surest find can be a glass or a coat with the hand in plain view, only less sure
 * (headset run 2026-12-23: the left hand gone for 22 s, 81 finds refused, 2 of them where it usually was).
 */
struct ut_tried
{
	float dir[3]; //!< in the room, from the head
	int64_t ns;   //!< 0: none
	int looks;
};
#define UT_TRIED 16
//! Forgotten after so long without a look.
#define UT_TRIED_NS (700 * (int64_t)U_TIME_1MS_IN_NS)
//! What one look without a hand takes off the detector's confidence (0 to 1).
#define UT_TRIED_COST 0.3f
/*!
 * So far from the camera a look starts, one after the other (mm). Near first: with the whole hand in the cut-out UmeTrack finds the
 * distance by itself, from too far it sees a part. Of 40 real hands (the author's recording, looked for from nothing) it took all 40
 * from 26 cm, 35 from 50 and 13 from 62; of 20 places without one none.
 */
static const float ut_look_mm[3] = {280.0f, 400.0f, 220.0f};
//! Looks at the detector's other finds, per picture.
#define UT_PLACE_LOOKS 1

//! The detector's last find for a hand that UmeTrack didn't take, for the finger log.
struct ut_no
{
	int64_t ns;
	float at[3];      //!< in the head, mm: right, up, back
	float reach, unc; //!< from the shoulder (mm); how uncertain
};

#define UT_BENDS 9
//! The finger log's lines are so far apart, per hand.
#define UT_FINGER_LOG_NS (200 * (int64_t)U_TIME_1MS_IN_NS)
//! UmeTrack and MediaPipe agree about a joint within so many degrees.
#define UT_SAME_BEND 25.0f

//! What MediaPipe saw of a followed hand since UmeTrack's last picture, under ut_lock.
struct ut_seen
{
	bool asked; //!< it reads the hand in a camera now
	int64_t ns; //!< the last reading counted
	int on;     //!< readings on the hand
	int64_t read_ns; //!< the last reading of any hand there, for the finger log:
	float off_mm;    //!< how far from UmeTrack's
	float bend[UT_BENDS]; //!< MediaPipe's
};

//! Degrees each joint is bent: the thumb's end joint, then every finger's middle and end joint.
static void
ut_bends(const float features[22], float out[UT_BENDS])
{
	out[0] = 180.0f - features[16];
	for (int i = 0; i < 8; i++) {
		out[1 + i] = 180.0f - features[i];
	}
}

struct ut_result
{
	bool tracked;
	bool waiting;     //!< not found in the last pictures but still looked for where it was (ns)
	int64_t start_ns; //!< picked up; shown once MediaPipe has seen a hand there since (ut_confirmed_ns)
	float lm[21][3]; //!< room, mm
	bool held;            //!< shown at held_lm: only UmeTrack says where it is now (UT_ALONE_NS)
	float held_lm[21][3]; //!< room, mm
	unsigned cameras;     //!< it's from (bits)
	int64_t ns;
	struct xrt_pose head; //!< as ut_hand's
};

struct ut_stats
{
	int64_t since_ns, busy_ns, busy_max_ns;
	int64_t followed_ns;       //!< of busy_ns: until the followed hands were handed over
	uint32_t runs, four;       //!< pictures looked at, and those with all four cameras
	uint32_t tracked[2];       //!< with the hand found
	uint32_t seen_by[2][4];    //!< the cameras used for it
	uint32_t used[2][5];       //!< by how many cameras' pictures were fused for it
	uint32_t in_view[4];       //!< a camera's pictures with a hand in them that were looked at for it
	uint32_t in_result[4];     //!< of these, the ones that went into a hand's place
	uint32_t started[2];       //!< picked up from the detector
	uint32_t renamed;          //!< of these, the detector had taken for the other hand
	uint32_t refused;          //!< places of the detector's where UmeTrack saw no hand
	uint32_t beyond[2], nearer[2]; //!< per hand: further than an arm reaches; of the detector's finds there, taken nearer on the same line
	uint32_t unsure[2];        //!< pictures in which its own uncertainty says it's no hand
	uint32_t between[2];       //!< pictures in which no camera had enough of the hand
	uint32_t moved[2];         //!< started again where the detector had it
	uint32_t unconfirmed[2];   //!< dropped: MediaPipe saw no hand there
	uint32_t own[2];           //!< shown on UmeTrack's own word, before MediaPipe saw it
	uint32_t looked_past;      //!< refused again and again, painted over for a moment
	uint32_t others[2], other_found[2]; //!< looks at the detector's other finds, hands picked up there
	uint32_t late[2], back[2]; //!< kept through a picture that took long; back where it was and still confirmed
	uint32_t by_known[2];      //!< picked up at the last known distance, not the detector's
	uint32_t skipped_wrong;    //!< finds not taken: no hand there a moment ago
	uint32_t wrongs, cleared;  //!< such places noted; forgotten as the hand came there
	uint32_t nobody[2];        //!< dropped later: MediaPipe saw none there any more
	uint32_t twice;            //!< both on one hand: one dropped
	float by_sum[2];                  //!< what the distances were corrected by
	uint32_t by_n[2], by_read[2];     //!< in so many results, and read from the pictures in so many of them
};

//! Which camera MediaPipe reads a followed hand's gestures in (worker thread).
struct ut_watch
{
	int cam;             //!< -1: none
	int64_t since_ns;    //!< in that camera since
	int64_t sure_ns;     //!< MediaPipe last saw the hand
	int64_t start_ns;    //!< the pick-up it counts for
	int agreed;          //!< its pictures on the hand since then
	int64_t avoid_ns[4]; //!< not this camera before then: MediaPipe saw no hand there
};

//! What the detector and MediaPipe had to do in the last 5 s, under ut_lock.
struct ut_work
{
	uint32_t searched[2]; //!< pictures of the bottom / top pair searched for a hand
	uint32_t gestures[4]; //!< hands' gestures read per camera
	uint32_t skipped[2];  //!< pictures of a pair nothing was needed from
	uint32_t compared[2];     //!< readings with both UmeTrack's and MediaPipe's bends, per hand
	uint32_t same[2][5];      //!< of these, with every joint of that finger as MediaPipe has it (UT_SAME_BEND)
};

//! One moment's pictures on their way through UmeTrack: a followed hand comes out of them before the others are looked for.
struct ut_moment
{
	int64_t ns;  //!< the bottom pair's
	int n_pairs; //!< pairs of pictures there
	struct psvr2_ht_ut_view views[4];
	struct xrt_pose head_now;
	// Where the detector sees hands. Which hand is there is for UmeTrack to say: with crossed arms the detector mixes them up.
	float seen_by[2][2][21][3];
	int64_t seen_ns[2][2], sure_ns[2];
	bool found[2][2], astray_now[2], doubt[2];
	struct psvr2_ht_ut_hand_in in[2];
	struct psvr2_ht_ut_hand_out out[2];
	bool done[2]; //!< in, out and the next three are there
	bool ran[2];
	bool wait[2]; //!< followed, and in no camera's picture or unsure now: that can be one picture
	float unc[2];
	/*!
	 * Looks for a missing hand left in this picture, each as long as following both hands. While one is followed there's one: until
	 * 2026-12-25 all that could be done was, up to 80 ms, and the pictures the followed hand moved in meanwhile were lost to it.
	 */
	int looks;
};

struct psvr2_hand_tracking
{
	struct xrt_device base;
	struct xrt_device *head;
	enum u_logging_level log_level;

	struct os_thread_helper worker;

	// Under the worker lock.
	bool have_transfer;
	int64_t transfer_ns;
	struct ut_shot *transfer; //!< NULL: none
	struct ut_shot *shots;    //!< all UT_SHOTS
	//! Mode 0xa's top pair: USB_CAM_MODE1_XFER_SIZE bytes.
	bool have_top;
	int64_t top_ns;
	struct ut_shot *top;
	bool cameras_pending;
	struct t_camera_calibration pending_cams[2];
	struct xrt_pose pending_poses[2];
	uint64_t offered, taken;

	// Worker thread only, until running is set.
	struct xrt_frame_context xfctx;
	struct t_hand_tracking_async *async; // NULL until Mercury is running
	int out_size;
	//! Per kind of picture ([0] mode 0xa's, [1] full size) and camera (worker thread).
	struct view_map *map[2][4];
	//! Which way Mercury's views look, in the head: the bottom ones as the cameras do, the top ones as mode 0xa's pictures.
	struct xrt_pose view_pose[4];
	//! The active profile with any environment overrides applied (set by select_profile before Mercury starts).
	struct ht_profile prof;
	uint8_t lut[256];           // the fixed brightening curve (also the first frame's, before auto levels)
	// Per-view curves, one per camera.
	uint8_t view_lut[4][256];   // each view's curve: auto levels then the brightening
	uint32_t view_hist[4][256]; // each view's tones in the current frame (every 4th pixel), for the next frame's levels
	float level_lo[4], level_hi[4];
	bool levels_init[4];
	float gamma;
	uint8_t *decoded[2];        // CAM_W x CAM_H each
	uint8_t *shared[2];         // CAM_STRIDE x CAM_H each: as passthrough decodes them, while it does
	bool fine;                  // the frames carry the camera's picture (PSVR2_HT_FINE)
	uint64_t processed;
	//! Worker thread: brightness of the images Mercury gets (unwarped view 0, before the brightening), per 5 s.
	uint32_t bright_hist[256];
	uint64_t bright_frames;
	int64_t bright_since_ns;
	int64_t last_report_ns;

	// Status report every 5 s from get_hand_tracking (under pose_lock): how often each hand is found and where.
	int64_t stats_since_ns;
	uint32_t stats_queries[2], stats_active[2], stats_held[2];
	//! Same report: the age of each new result when first asked for (camera exposure to the driver).
	int64_t age_seen_ns[2], age_sum_ns[2], age_max_ns[2];
	uint32_t age_count[2];
	//! Under pose_lock: each hand's last found joints (room space) and when, for the short hold (PSVR2_HT_HOLD_MS).
	struct xrt_hand_joint_set last_found[2];
	//! Under pose_lock: each hand's last results, shown evenly between them (PSVR2_HT_GLIDE).
	struct psvr2_ht_glide glide[2];
	int64_t last_found_ns[2];
	struct t_hand_gestures gest_read[2]; //!< the last reading of MediaPipe's, under ut_lock
	struct t_hand_gestures gest_out[2];  //!< what was given out last, under ut_lock
	bool diag_holding[2]; //!< a held hand was recorded for the diagnostics (t_hand_diag.h)
	int64_t diag_shown_ns[2]; //!< the last SHOWN record's query time
	/*!
	 * Under pose_lock: the head at last_found_ns as it was known then. The headset corrects where it is and was; a hand kept
	 * from before (the hold, the glide, the filter) moves along with the room (room_follow).
	 */
	struct xrt_pose found_head[2];
	int64_t room_checked_ns[2];
	//! Gestures (psvr2_hand_tracking_get_gestures): Mercury (NULL until running) and the newest camera frame's timestamp
	//! given to it (both under pose_lock).
	struct t_hand_tracking_sync *sync;
	int64_t newest_frame_ns;
	struct xrt_vec3 stats_wrist_head[2], stats_wrist_world[2]; // last seen
	//! Under pose_lock: each hand's smoothing state (PSVR2_HT_FILTER).
	struct ht_hand_filter filter[2];
	//! Under pose_lock: UmeTrack's hand carried on to now, in place of the filter and the glide; whether last_found is from it.
	struct psvr2_ht_predict predict[2];
	bool predicted[2];

	// Read by get_hand_tracking.
	struct os_mutex pose_lock;
	struct xrt_pose cam0_in_head;
	struct xrt_pose cam1_in_head;
	volatile bool running;
	//! Worker thread: PSVR2_HT_CROPS output (NULL: off).
	FILE *crops;
	/*!
	 * Whether hands are wanted now (psvr2_hand_tracking_set_active): only then are the four cameras asked for and
	 * their frames processed. Under the worker's lock.
	 */
	bool active;

	/*
	 *
	 * The four cameras: all of them whenever hands are wanted, with UmeTrack (the 3D hand) or, without it, Mercury alone.
	 */
	bool stopped;                     //!< the threads have ended (psvr2_hand_tracking_stop)
	bool four_tried;                  //!< four_start has run; the cameras below stay as they are from then on (worker's lock)
	bool ut_enabled;                  //!< UmeTrack's models are there and PSVR2_UMETRACK isn't 0; never changes
	bool ut_shadow;                   //!< compute + log UmeTrack, keep delivering the profile's pose
	bool ut_others_next;              //!< the next look for a missing hand is in the detector's other places
	int ut_intra_op;                  //!< onnxruntime threads for the UmeTrack sessions
	//! The four cameras' calibration + head-frame poses (set_all_cameras), under the worker's lock until four_start.
	bool ut_cams_valid;
	struct t_camera_calibration ut_cal[4];
	struct xrt_pose ut_pose[4];
	struct xrt_quat ut_straight;      //!< which way mode 0xa's bottom pictures look
	struct psvr2_ht_ut *ut;           //!< the backend (NULL until started / when unavailable)
	struct os_thread_helper ut_thread;
	bool ut_thread_made;
	//! The newest pictures not looked at yet, under ut_thread's lock: [0] the bottom pair, [1] the top pair.
	struct ut_pair ut_in[2];
	uint32_t ut_got[2];               //!< pairs that came in the last 5 s, under ut_thread's lock
	bool mercury_alone;               //!< UmeTrack doesn't follow the hands: all four cameras (cam_lock)
	bool two_cameras;                 //!< PSVR2_HAND_CAMERAS=2: the headset only sends the bottom pair, as while passthrough shows the room
	int ut_step;                      //!< camera pictures from one look of UmeTrack's to the next: 1, or 2 with PSVR2_HAND_RATE=30
	int ut_alone;                     //!< bottom pairs in a row that no top pair came with, under ut_thread's lock
	struct ut_pair ut_now[2];         //!< UmeTrack's thread: the pictures it works on
	struct ut_moment ut_moment;       //!< UmeTrack's thread: how far it is with them
	struct ut_lens ut_lens[2][4];     //!< [0] mode 0xa's pictures, [1] the full-size bottom pair (mode 0x10)
	struct ut_hand ut_hand[2];        //!< UmeTrack's thread
	struct ut_stats ut_stats;         //!< UmeTrack's thread
	FILE *ut_frames;                  //!< UmeTrack's thread: PSVR2_RECORD_HT_FRAMES (NULL: off)
	//! What get_hand_tracking reads, under ut_lock.
	struct os_mutex ut_lock;
	//! Held from changing active to asking the headset for the cameras that go with it.
	struct os_mutex cam_lock;
	bool ut_live;                     //!< UmeTrack runs and its hands are the ones shown
	struct ut_result ut_result[2];
	int64_t ut_ran_ns;                //!< the last pictures UmeTrack finished (their time)
	int64_t ut_offered_ns;            //!< the last pictures it was handed (their time)
	struct ut_work ut_work;
	//! Mercury for the top pair: finds hands and reads gestures there (NULL: not running). top_sync under pose_lock.
	struct t_hand_tracking_async *top_async;
	struct t_hand_tracking_sync *top_sync;
	struct ut_watch ut_watch[2];      //!< worker thread
	int alone_pair[2];                //!< Mercury alone: the pair each hand is followed in, -1 none (ut_lock)
	/*
	 * Which way the pictures look is measured from them (psvr2_top_turn.h), on a thread of its own, and kept for the next
	 * session (psvr2_camera_views.h): the top cameras are used from the first pictures on once that has been done.
	 */
	uint64_t views_key;               //!< this headset's
	bool top_saved;                   //!< the top ones came from the last session; the thread only checks them
	bool turn_done;                   //!< under ut_thread's lock: no more pictures needed for the top ones
	struct os_thread_helper turn_thread;
	bool turn_fresh;                  //!< turn_pics is the thread's, under its lock
	uint8_t *turn_pics[2];            //!< the bottom and the top pair of one moment, 1280x640 each
	int64_t turn_ns;                  //!< UmeTrack's thread: that moment
	bool turn_thread_made;            //!< under ut_thread's lock, as the next three
	int top_known;                    //!< how many of the two are measured
	bool top_swapped;                 //!< the top pair's pictures come right one first
	struct xrt_quat top_look[2]; // from ut_straight; all 0: not measured
	struct xrt_quat bottom_look[2]; //!< the bottom pictures' small turn from ut_straight; none until measured
	bool bottom_known[2];
	struct xrt_quat aimed[4];     //!< worker thread: the way of looking Mercury's views of the small pictures were made with
	/*
	 * One full-size pair and the 640x640 one right after it, for the bottom turns (under turn_thread's lock).
	 */
	uint8_t *bot_full, *bot_small;
	int64_t bot_full_ns;
	struct xrt_pose bot_head;     //!< UmeTrack's thread: the head at bot_full_ns
	struct xrt_quat bot_moved;    //!< from the head at the small pair to the head at the full-size one
	bool bot_fresh;
	int64_t turn_gap_ns;              //!< between the moments measured
	bool worker_swapped;              //!< worker thread: top_swapped
	bool top_failed;                  //!< worker thread: Mercury didn't start for the top pair
	struct ut_lens ut_look_lens[4];   //!< UmeTrack's thread: [2..3] the top pictures', as far as measured
	bool ut_swapped;                  //!< UmeTrack's thread: top_swapped
	/*
	 * UmeTrack has the bottom pair at full size (mode 0x10), and all four cameras (0xa) while a hand is up and to the side
	 * (psvr2_hand_cameras.h). Under cam_lock:
	 */
	struct psvr2_hand_cameras choice;
	// UmeTrack's thread, per hand: how fast it goes (room, mm/s), from where it was at ns.
	struct
	{
		int64_t ns, start_ns;
		float at[3], speed[3];
	} ut_going[2];
	bool ut_full;                     //!< the last pictures were those
	int64_t ut_switched_ns;           //!< the first picture after the last change
	int64_t ut_confirmed_ns[2];       //!< MediaPipe last saw this hand where UmeTrack has it, under ut_lock
	struct ut_seen ut_seen[2];
	struct ut_no ut_last_no[2]; //!< UmeTrack's thread
	struct ut_tried ut_tried[2][UT_TRIED]; //!< UmeTrack's thread, per hand
	struct ut_wrong ut_wrong[UT_WRONGS]; //!< written by UmeTrack's thread, under ut_lock
	int64_t ut_finger_ns[2];          //!< UmeTrack's thread: the last line of the finger log, per hand
	float ut_size_kept;               //!< the hands' size in the file, 0: none (UmeTrack's thread)
	bool ut_doubt[2];                 //!< MediaPipe doesn't see the followed hand there: the detector looks for it as well, under ut_lock
	//! Under ut_lock: since when a camera has the whole hand in its picture, so that MediaPipe should see it; -1: none has yet, 0: not known.
	int64_t ut_chance_ns[2];
	int64_t ut_nearer_ns[2];          //!< UmeTrack's thread: last looked nearer than the detector's place, per hand
	int64_t ut_tried_ns[2][2];        //!< UmeTrack's thread: the detector's place refused last, per [pair][hand]
	struct ut_near ut_near[2][2];     //!< UmeTrack's thread, per [pair][hand]
	int ut_no[2][2];                  //!< UmeTrack's thread: finds in a row of Mercury's that were no hand, by pair and name
	bool ut_drop[2][2];               //!< Mercury has to let go of that one and search again (ut_lock)
	uint32_t ut_headers;              //!< picture headers logged, under the worker's lock
	size_t transfer_len;              //!< the current transfer's length (mode 0x10's or 0xa's)
};

static inline struct psvr2_hand_tracking *
psvr2_ht(struct xrt_device *xdev)
{
	return (struct psvr2_hand_tracking *)xdev;
}


/*
 *
 * Worker.
 *
 */

//! Lets go of a shot.
static void
shot_drop(struct ut_shot **shot)
{
	if (*shot != NULL) {
		(void)xrt_reference_dec_and_is_zero(&(*shot)->users);
		*shot = NULL;
	}
}

//! A free one, now the caller's (under the worker's lock: only there one is taken).
static struct ut_shot *
shot_take(struct psvr2_hand_tracking *h)
{
	for (int i = 0; i < UT_SHOTS; i++) {
		if (xrt_atomic_s32_load(&h->shots[i].users.count) == 0) {
			xrt_reference_inc(&h->shots[i].users);
			return &h->shots[i];
		}
	}
	return NULL;
}

static bool
ut_project(const void *lens, float x, float y, float z, float *u, float *v)
{
	const struct ut_lens *l = (const struct ut_lens *)lens;
	if (l->unknown) {
		return false;
	}
	if (l->pinhole) {
		if (!psvr2_small_project((const float[3]){x, y, z}, u, v)) {
			return false;
		}
	} else if (z <= 0.02f * sqrtf(x * x + y * y) || !t_camera_models_project(&l->mp, x, y, z, u, v)) {
		return false;
	}
	return *u >= 0 && *v >= 0 && *u < l->side - 1 && *v < l->side - 1;
}

//! From one orientation's axes to another's.
static struct xrt_quat
turn_between(const struct xrt_quat *from, const struct xrt_quat *to)
{
	struct xrt_quat inv, r;
	math_quat_invert(to, &inv);
	math_quat_rotate(&inv, from, &r);
	return r;
}

static struct view_map *
view_map_create(int n)
{
	struct view_map *m = U_TYPED_CALLOC(struct view_map);
	m->reference.count = 1;
	m->n = n;
	m->x = U_TYPED_ARRAY_CALLOC(float, (size_t)n * n);
	m->y = U_TYPED_ARRAY_CALLOC(float, (size_t)n * n);
	return m;
}

static void
view_map_drop(struct view_map **map)
{
	struct view_map *m = *map;
	*map = NULL;
	if (m != NULL && xrt_reference_dec_and_is_zero(&m->reference)) {
		free(m->x);
		free(m->y);
		free(m);
	}
}

static void
view_frame_destroy(struct xrt_frame *xf)
{
	struct view_frame *f = (struct view_frame *)xf;
	view_map_drop(&f->map);
	free(f->base.data);
	free(f);
}

/*!
 * A frame for the view @p map with the camera's picture @p pic (@p stride bytes a row, @p side pixels each way) and the tones
 * @p lut in it. The view isn't made yet.
 */
static struct xrt_frame *
view_frame_create(struct view_map *map, const uint8_t *pic, int stride, int side, const uint8_t lut[256], int64_t ts)
{
	struct view_frame *f = U_TYPED_CALLOC(struct view_frame);
	const size_t n = (size_t)map->n, own = (size_t)side * side;
	struct xrt_frame *xf = NULL;
	xrt_reference_inc(&map->reference);
	f->map = map;
	f->side = side;
	f->base.format = XRT_FORMAT_L8;
	f->base.width = f->base.height = map->n;
	f->base.stride = n;
	f->base.size = n * n + own + 256;
	f->base.data = (uint8_t *)malloc(f->base.size);
	f->base.timestamp = ts;
	f->base.destroy = view_frame_destroy;
	uint8_t *to = f->base.data + n * n;
	for (int y = 0; y < side; y++) {
		memcpy(to + (size_t)y * side, pic + (size_t)y * stride, side);
	}
	memcpy(to + own, lut, 256);
	xrt_frame_reference(&xf, &f->base);
	return xf;
}

//! The tone of view pixel @p i in the camera's picture @p pic, before the curve.
static inline uint8_t
view_tone(const struct view_map *m, size_t i, const uint8_t *pic, int stride)
{
	const int x0 = (int)m->x[i], y0 = (int)m->y[i];
	const float fx = m->x[i] - x0, fy = m->y[i] - y0;
	const uint8_t *p = pic + (size_t)y0 * stride + x0;
	const float top = p[0] + (p[1] - p[0]) * fx;
	const float bot = p[stride] + (p[stride + 1] - p[stride]) * fx;
	return (uint8_t)(top + (bot - top) * fy + 0.5f);
}

//! Makes a frame's view from the camera's picture in it (Mercury calls it when something reads the view).
static void
view_make(struct xrt_frame *xf)
{
	const struct view_frame *f = (const struct view_frame *)xf;
	const struct view_map *m = f->map;
	const size_t all = (size_t)m->n * m->n;
	const uint8_t *pic = xf->data + all, *lut = pic + (size_t)f->side * f->side;
	for (size_t i = 0; i < all; i++) {
		xf->data[i] = lut[m->x[i] >= 0 ? view_tone(m, i, pic, f->side) : 0];
	}
}

//! For each pixel of a view (a pinhole picture @p fov_deg wide that looks as @p look does), where it is in a camera's picture.
static void
build_unwarp(const struct ut_lens *l, const struct xrt_quat *look, float fov_deg, int n, struct view_map **out)
{
	struct view_map *map = view_map_create(n);
	float *mx = map->x, *my = map->y;
	const float f = (n / 2.0f) / tanf(fov_deg * (float)M_PI / 360.0f);
	const struct xrt_quat turn = turn_between(look, &l->pose.orientation);
	for (int y = 0; y < n; y++) {
		for (int x = 0; x < n; x++) {
			const size_t i = (size_t)y * n + x;
			// OpenXR camera axes (y up, z back) for the turn, OpenCV's (y down, z forward) for the lens.
			const struct xrt_vec3 ray = {(x - n / 2.0f) / f, -(y - n / 2.0f) / f, -1.0f};
			struct xrt_vec3 d;
			math_quat_rotate_vec3(&turn, &ray, &d);
			if (!ut_project(l, d.x, -d.y, -d.z, &mx[i], &my[i])) {
				mx[i] = my[i] = -1;
			}
		}
	}
	view_map_drop(out);
	*out = map;
}

//! Zoomed-in pieces a side that the detector looks at in the four cameras' pictures. With their views as wide as they are, 2x2
//! find what 3x3 did in a view of 120 degrees, for half the work (188 marked hands).
#define SMALL_VIEW_TILES 2

/*!
 * How wide Mercury's views of a pair are (degrees). Those of the four cameras' pictures (@p small) show these and nothing around
 * them: in the wide view that the bottom cameras' full pictures need, a hand is half the size, and one look in two misses it.
 */
static float
view_fov(const struct psvr2_hand_tracking *h, int pair, bool small)
{
	return pair == 1 || (small && h->fine) ? 86.0f : h->prof.fov;
}

/*!
 * Which way Mercury's view of a camera looks, in the head: as the camera does, or where the headset has turned the four cameras'
 * pictures to. Mercury tells them apart by the picture a frame carries (h->fine), without it there's one view for both.
 */
static struct xrt_quat
view_look(const struct psvr2_hand_tracking *h, int cam, bool small)
{
	return cam < 2 && small && h->fine ? h->ut_straight : h->view_pose[cam].orientation;
}

//! A straightened picture's lens as a calibration, for Mercury.
static struct t_camera_calibration
small_calibration(void)
{
	struct t_camera_calibration c = {0};
	c.image_size_pixels.w = c.image_size_pixels.h = PSVR2_SMALL_SIDE;
	c.distortion_model = T_DISTORTION_OPENCV_RADTAN_8;
	c.intrinsics[0][0] = c.intrinsics[1][1] = PSVR2_SMALL_FOCAL;
	c.intrinsics[0][2] = c.intrinsics[1][2] = PSVR2_SMALL_CENTRE;
	c.intrinsics[2][2] = 1;
	return c;
}

//! Mercury's view of a pair's straightened pictures: straight ahead and as wide as they are.
static void
set_small_view(struct psvr2_hand_tracking *h, struct t_hand_tracking_sync *sync, int pair)
{
	struct t_camera_calibration view = small_calibration();
	const int n = h->out_size;
	view.image_size_pixels.w = view.image_size_pixels.h = n;
	view.intrinsics[0][0] = view.intrinsics[1][1] = (n / 2.0f) / tanf(view_fov(h, pair, true) * (float)M_PI / 360.0f);
	view.intrinsics[0][2] = view.intrinsics[1][2] = n / 2.0;
	struct xrt_quat turns[2];
	for (int v = 0; v < 2; v++) {
		const struct xrt_quat look = view_look(h, pair * 2 + v, true);
		turns[v] = turn_between(&h->view_pose[pair * 2 + v].orientation, &look);
	}
	t_hand_tracking_sync_mercury_set_small_view(sync, (const struct t_camera_calibration[2]){view, view}, turns, SMALL_VIEW_TILES);
}

/*!
 * Picks the profile for the model that builds the 3D hand, applies environment overrides, and hands Mercury its
 * settings (setenv without overwriting: an explicit MERCURY_* setting wins). MediaPipe runs (its gestures, and its
 * landmarks in the MediaPipe profile) when hand_landmarks_detector.onnx is installed next to Mercury's models and
 * MERCURY_MEDIAPIPE isn't 0: on the 2026-11-24 headset sessions pinch went from almost never registering to 3-4 of 6
 * prompts per hand, fist to 2 of 2. Default profile: MediaPipe's landmarks for the 3D hand too (the user's pick of
 * 2026-11-29, with the smoothing and gliding; PSVR2_HT_PROFILE=mercury: Mercury's model for it, as before).
 */
static void
select_profile(struct psvr2_hand_tracking *h, const char *models)
{
	char mp[1100];
	snprintf(mp, sizeof(mp), "%s/hand_landmarks_detector.onnx", models);
	FILE *probe = fopen(mp, "rb");
	const bool have_mp = probe != NULL;
	if (probe != NULL) {
		fclose(probe);
	}
	const char *want_mp = getenv("MERCURY_MEDIAPIPE");
	const bool mediapipe = have_mp && (want_mp == NULL || atoi(want_mp) != 0);
	const char *pick = getenv("PSVR2_HT_PROFILE");
	const bool mp_profile = mediapipe && (pick == NULL || strcmp(pick, "mercury") != 0);
	struct ht_profile p = mp_profile ? k_profile_mediapipe : k_profile_mercury;

	if (h->ut_enabled) {
		p.mediapipe_fit = false; // UmeTrack is the hand; MediaPipe's landmarks are for the gestures
		// It shakes half as much as Mercury's model (1.4 against 3.1 mm on nearly still hands, Meta's test footage): the
		// stronger smoothing took no more off that and put moving hands behind (worst 5%: 22.7 mm off instead of 18.6).
		p.filter_min_cutoff = 3.0f;
		p.filter_beta_pos = 20.0f;
		p.filter_beta_rot = 8.0f;
	}
	p.fov = env_float("PSVR2_HT_FOV", p.fov);
	p.gamma = env_float("PSVR2_HT_GAMMA", p.gamma);
	p.levels = env_bool("PSVR2_HT_LEVELS", p.levels);
	p.levels_lo = env_float("PSVR2_HT_LEVELS_LO", p.levels_lo);
	p.levels_hi = env_float("PSVR2_HT_LEVELS_HI", p.levels_hi);
	p.hold_ms = (int)env_float("PSVR2_HT_HOLD_MS", (float)p.hold_ms);
	p.filter = env_bool("PSVR2_HT_FILTER", p.filter);
	p.filter_min_cutoff = env_float("PSVR2_HT_FILTER_MIN_CUTOFF", p.filter_min_cutoff);
	p.filter_beta_pos = env_float("PSVR2_HT_FILTER_BETA_POS", p.filter_beta_pos);
	p.filter_beta_rot = env_float("PSVR2_HT_FILTER_BETA_ROT", p.filter_beta_rot);

	if (debug_get_bool_option_psvr2_ht_glide()) {
		// The results as measured, with their own times: the async helper otherwise gives the wrist at "now - 40 ms",
		// carried on from a noisy speed when results come later than that, and that time as the result's.
		setenv("HTA_PREDICTION_DISABLE", "1", 0);
	}
	setenv("MERCURY_DETECTION_ANY_VIEW", p.detection_any_view, 0);
	setenv("MERCURY_DETECTION_MIRROR_LEFT", p.detection_mirror_left, 0);
	setenv("MERCURY_ACQUIRE_CONFIDENCE", p.acquire_confidence, 0);
	setenv("MERCURY_KEYPOINT_HAND_CONFIDENCE", p.keypoint_hand_confidence, 0);
	// 2026-11-29, replays of two recordings: found again sooner, the left hand above all.
	setenv("MERCURY_DETECTION_BOTH_VIEWS", "1", 0);
	setenv("MERCURY_DETECTION_TILE_MIRROR", "1", 0);
	setenv("MERCURY_DETECTION_TILES", p.detection_tiles, 0);
	setenv("MERCURY_DETECTION_TILES_PER_FRAME", p.detection_tiles_per_frame, 0);
	setenv("MERCURY_DETECTION_TILE_FRACTION", p.detection_tile_fraction, 0);
	setenv("MERCURY_DETECTION_TILE_MIN", p.detection_tile_min, 0);
	if (mediapipe) {
		setenv("MERCURY_MEDIAPIPE", "1", 0);
		setenv("MERCURY_MEDIAPIPE_GESTURES", "1", 0);
		setenv("MERCURY_MEDIAPIPE_FIT", p.mediapipe_fit ? "1" : "0", 1);
		setenv("MERCURY_MEDIAPIPE_BOX", p.mediapipe_box, 0);
		setenv("MERCURY_MEDIAPIPE_PRESENCE", p.mediapipe_presence, 0);
		setenv("MERCURY_MEDIAPIPE_XY_CONF", p.mediapipe_xy_conf, 0);
		setenv("MERCURY_MEDIAPIPE_DEPTH_CONF", p.mediapipe_depth_conf, 0);
	} else if (!have_mp) {
		HT_INFO(h, "MediaPipe's hand landmark model isn't installed (%s): Mercury's own model, no MediaPipe gestures",
		        mp);
	}
	h->prof = p;
	HT_INFO(h,
	        "Hand tracking profile '%s': 3D hand from %s%s; view %.0f deg, gamma %.2f, levels %s %.2f-%.2f; acquire "
	        "%s, keypoint hand %s; detection tiles %sx%s of %s of the view (score >= %s); hold %d ms; filter %s %.2f/%.2f/%.2f",
	        p.name, p.mediapipe_fit ? "MediaPipe's landmarks" : "Mercury's keypoint model",
	        mediapipe ? (p.mediapipe_fit ? ", gestures from MediaPipe" : ", gestures from MediaPipe's landmarks")
	                  : ", no MediaPipe",
	        p.fov, p.gamma, p.levels ? "on" : "off", p.levels_lo, p.levels_hi, getenv("MERCURY_ACQUIRE_CONFIDENCE"),
	        getenv("MERCURY_KEYPOINT_HAND_CONFIDENCE"), getenv("MERCURY_DETECTION_TILES"),
	        getenv("MERCURY_DETECTION_TILES"), getenv("MERCURY_DETECTION_TILE_FRACTION"), getenv("MERCURY_DETECTION_TILE_MIN"), p.hold_ms, p.filter ? "on" : "off", p.filter_min_cutoff,
	        p.filter_beta_pos, p.filter_beta_rot);
}

//! Start Mercury for a pair of cameras, 0 the bottom one, 1 the top one (worker thread: loading the models takes a while).
static void
start_mercury(struct psvr2_hand_tracking *h, int pair, const struct t_camera_calibration cams[2], const struct xrt_pose poses[2])
{
	if (pair == 0) {
		char models_dir[1024] = {0};
		u_file_get_hand_tracking_models_dir(models_dir, sizeof(models_dir));
		select_profile(h, models_dir);
	}
	const float fov = view_fov(h, pair, false);
	float gamma = h->prof.gamma;
	const bool raw = pair == 0 && debug_get_bool_option_psvr2_ht_raw();
	int n = raw ? CAM_W : (int)debug_get_num_option_psvr2_ht_size();
	h->out_size = n;
	h->gamma = gamma;
	for (int i = 0; i < 256; i++) {
		h->lut[i] = (uint8_t)lroundf(255.0f * powf(i / 255.0f, gamma));
	}
	for (int v = pair * 2; v < pair * 2 + 2; v++) {
		memcpy(h->view_lut[v], h->lut, sizeof(h->lut));
	}
	for (int v = 0; v < 2; v++) {
		h->view_pose[pair * 2 + v] = poses[v];
		if (pair == 1) {
			// Only mode 0xa has the top cameras.
			build_unwarp(&h->ut_lens[0][2 + v], &poses[v].orientation, fov, n, &h->map[0][2 + v]);
			continue;
		}
		struct ut_lens *full = &h->ut_lens[1][v];
		t_camera_model_params_from_t_camera_calibration(&cams[v], &full->mp);
		full->pose = poses[v];
		full->side = CAM_W;
		if (raw) {
			// One to one: the camera's own pixels (the last row and column stay out, the sampling reads x+1, y+1).
			h->map[1][v] = view_map_create(n);
			for (int y = 0; y < n; y++) {
				for (int x = 0; x < n; x++) {
					const bool in = x < CAM_W - 1 && y < CAM_H - 1;
					h->map[1][v]->x[(size_t)y * n + x] = in ? (float)x : -1.0f;
					h->map[1][v]->y[(size_t)y * n + x] = in ? (float)y : -1.0f;
				}
			}
		} else {
			build_unwarp(full, &poses[v].orientation, fov, n, &h->map[1][v]);
		}
		h->decoded[v] = U_TYPED_ARRAY_CALLOC(uint8_t, (size_t)CAM_W * CAM_H);
		h->shared[v] = U_TYPED_ARRAY_CALLOC(uint8_t, (size_t)CAM_STRIDE * CAM_H);
	}


	// Mercury sees two distortion-free pinhole cameras (RT8 with zero coefficients) with the physical cameras' axes,
	// so the stereo extrinsics are the physical ones: x_cam1 = R x_cam0 + T in OpenCV camera axes.
	struct t_stereo_camera_calibration *stereo = NULL;
	t_stereo_camera_calibration_alloc(&stereo, raw ? cams[0].distortion_model : T_DISTORTION_OPENCV_RADTAN_8);
	float f = (n / 2.0f) / tanf(fov * (float)M_PI / 360.0f);
	for (int v = 0; v < 2; v++) {
		struct t_camera_calibration *cc = &stereo->view[v];
		if (raw) {
			*cc = cams[v]; // the camera's own intrinsics and lens model, on its own 1016x1016 image
			continue;
		}
		cc->image_size_pixels.w = (uint32_t)n;
		cc->image_size_pixels.h = (uint32_t)n;
		cc->distortion_model = T_DISTORTION_OPENCV_RADTAN_8;
		memset(cc->distortion_parameters_as_array, 0, sizeof(cc->distortion_parameters_as_array));
		memset(cc->intrinsics, 0, sizeof(cc->intrinsics));
		cc->intrinsics[0][0] = cc->intrinsics[1][1] = f;
		cc->intrinsics[0][2] = cc->intrinsics[1][2] = n / 2.0;
		cc->intrinsics[2][2] = 1;
	}
	// cam1_from_cam0 in OpenXR axes, then into OpenCV axes on both sides (F = diag(1, -1, -1)).
	struct xrt_pose inv1, c1_c0;
	math_pose_invert(&poses[1], &inv1);
	math_pose_transform(&inv1, &poses[0], &c1_c0);
	struct xrt_matrix_3x3 r;
	math_matrix_3x3_from_quat(&c1_c0.orientation, &r);
	const double F[3] = {1, -1, -1};
	for (int a = 0; a < 3; a++) {
		for (int b = 0; b < 3; b++) {
			stereo->camera_rotation[a][b] = F[a] * r.v[a * 3 + b] * F[b];
		}
	}
	stereo->camera_translation[0] = F[0] * c1_c0.position.x;
	stereo->camera_translation[1] = F[1] * c1_c0.position.y;
	stereo->camera_translation[2] = F[2] * c1_c0.position.z;
	HT_INFO(h, "Hand tracking cameras: baseline %.1f mm; unwarped %dx%d, %.0f deg, gamma %.2f",
	        m_vec3_len(c1_c0.position) * 1000.0f, n, n, fov, gamma);
	HT_INFO(h, "Hand tracking stereo (OpenCV axes, x_cam1 = R x_cam0 + T): R [%.5f %.5f %.5f; %.5f %.5f %.5f; %.5f %.5f %.5f] "
	        "T [%.4f %.4f %.4f] m",
	        stereo->camera_rotation[0][0], stereo->camera_rotation[0][1], stereo->camera_rotation[0][2],
	        stereo->camera_rotation[1][0], stereo->camera_rotation[1][1], stereo->camera_rotation[1][2],
	        stereo->camera_rotation[2][0], stereo->camera_rotation[2][1], stereo->camera_rotation[2][2],
	        stereo->camera_translation[0], stereo->camera_translation[1], stereo->camera_translation[2]);

	char models[1024] = {0};
	if (u_file_get_hand_tracking_models_dir(models, sizeof(models)) < 0) {
		HT_ERROR(h, "No hand tracking models directory (scripts/get-ht-models.sh); hand tracking off");
		t_stereo_camera_calibration_reference(&stereo, NULL);
		return;
	}

	struct t_hand_tracking_create_info info = {0};
	for (int v = 0; v < 2; v++) {
		info.cams_info.views[v].boundary_type = HT_IMAGE_BOUNDARY_NONE; // unwarped views are filled edge to edge
		info.cams_info.views[v].camera_orientation = CAMERA_ORIENTATION_0;
		if (raw) {
			info.cams_info.views[v].boundary_type = HT_IMAGE_BOUNDARY_CIRCLE;
			info.cams_info.views[v].boundary.circle.normalized_center.x = 0.5f;
			info.cams_info.views[v].boundary.circle.normalized_center.y = 0.5f;
			info.cams_info.views[v].boundary.circle.normalized_radius = debug_get_float_option_psvr2_ht_raw_radius();
		}
	}
	if (raw) {
		HT_INFO(h, "Hand tracking: the cameras' own fisheye images (PSVR2_HT_RAW), boundary radius %.2f",
		        debug_get_float_option_psvr2_ht_raw_radius());
	}
	struct t_hand_tracking_sync *sync = t_hand_tracking_sync_mercury_create(stereo, info, models);
	t_stereo_camera_calibration_reference(&stereo, NULL);
	if (pair == 0) {
		h->fine = sync != NULL && !raw && debug_get_bool_option_psvr2_ht_fine();
	}
	if (sync != NULL) {
		t_hand_tracking_sync_mercury_set_view_maker(sync, view_make);
	}
	if (sync != NULL && h->fine) {
		if (pair == 0) {
			t_hand_tracking_sync_mercury_set_fine_images(sync, cams, CAM_W, CAM_H);
		} else {
			t_hand_tracking_sync_mercury_set_fine_images_small(
			    sync, cams, (const struct xrt_quat[2]){XRT_QUAT_IDENTITY, XRT_QUAT_IDENTITY}, UT_PIC, UT_PIC);
			set_small_view(h, sync, 1);
		}
		HT_INFO(h, "Hand tracking: far hands from the cameras' own pictures (PSVR2_HT_FINE)");
	}
	if (sync == NULL) {
		HT_ERROR(h, "Mercury failed to start; %s", pair == 0 ? "hand tracking off" : "hands are found with the bottom cameras only");
		return;
	}
	if (pair == 1) {
		os_mutex_lock(&h->ut_lock); // UmeTrack's thread reads it
		h->top_async = t_hand_tracking_async_default_create(&h->xfctx, sync);
		os_mutex_unlock(&h->ut_lock);
		os_mutex_lock(&h->pose_lock);
		h->top_sync = sync;
		os_mutex_unlock(&h->pose_lock);
		HT_INFO(h, "Hands are found and gestures read with the top cameras too");
		return;
	}
	h->async = t_hand_tracking_async_default_create(&h->xfctx, sync);
	os_mutex_lock(&h->pose_lock);
	h->sync = sync;
	os_mutex_unlock(&h->pose_lock);

	os_mutex_lock(&h->pose_lock);
	h->cam0_in_head = poses[0];
	h->cam1_in_head = poses[1];
	os_mutex_unlock(&h->pose_lock);
	const char *crops = debug_get_option_psvr2_ht_crops();
	if (crops != NULL && !raw) {
		char path[1024];
		snprintf(path, sizeof(path), "%s/crops.bin", crops);
		h->crops = fopen(path, "wb");
		HT_INFO(h, "Gesture crops (%dx%d per hand and view) to %s%s", CROP_SIZE, CROP_SIZE, path,
		        h->crops != NULL ? "" : ": can't write");
	}
	h->running = true;
	HT_INFO(h, "Hand tracking running");
}

/*!
 * Every 5 s: how bright the camera images are that Mercury looks for hands in, before and after the brightening
 * (mean, median, 95th and 99th percentile of the unwarped view 0, 0-255). A dark picture is the first suspect when
 * hands aren't found (the cameras expose for the controllers' LEDs).
 */
static void
log_brightness(struct psvr2_hand_tracking *h, int64_t ts)
{
	h->bright_frames++;
	if (h->bright_since_ns == 0) {
		h->bright_since_ns = ts;
		return;
	}
	if (ts - h->bright_since_ns < 5 * U_TIME_1S_IN_NS) {
		return;
	}
	uint64_t total = 0, sum = 0, sum_out = 0;
	for (int i = 0; i < 256; i++) {
		total += h->bright_hist[i];
		sum += (uint64_t)i * h->bright_hist[i];
		sum_out += (uint64_t)h->view_lut[0][i] * h->bright_hist[i];
	}
	int pct[3] = {0, 0, 0};
	const double want[3] = {0.5, 0.95, 0.99};
	uint64_t run = 0;
	int k = 0;
	for (int i = 0; i < 256 && k < 3; i++) {
		run += h->bright_hist[i];
		while (k < 3 && total > 0 && (double)run >= want[k] * (double)total) {
			pct[k++] = i;
		}
	}
	if (total > 0) {
		HT_INFO(h,
		        "Camera brightness (5 s, %llu frames): mean %.1f, median %d, 95%% %d, 99%% %d of 255; after the "
		        "brightening mean %.1f, 95%% %d, 99%% %d",
		        (unsigned long long)h->bright_frames, (double)sum / (double)total, pct[0], pct[1], pct[2],
		        (double)sum_out / (double)total, h->view_lut[0][pct[1]], h->view_lut[0][pct[2]]);
	}
	memset(h->bright_hist, 0, sizeof(h->bright_hist));
	h->bright_frames = 0;
	h->bright_since_ns = ts;
}

/*!
 * The next frame's curve for view @p v from this frame's tones: the LEVELS_LO..LEVELS_HI percentile range (smoothed,
 * at least 24 levels wide) stretched to 0..255, then the brightening (gamma).
 */
static void
update_levels(struct psvr2_hand_tracking *h, int v)
{
	uint32_t *hist = h->view_hist[v];
	uint64_t total = 0;
	for (int i = 0; i < 256; i++) {
		total += hist[i];
	}
	if (total < 1000 || !h->prof.levels) {
		memset(hist, 0, sizeof(h->view_hist[v]));
		return;
	}
	const double want_lo = h->prof.levels_lo * (double)total;
	const double want_hi = h->prof.levels_hi * (double)total;
	int lo = 0, hi = 255;
	uint64_t run = 0;
	bool have_lo = false;
	for (int i = 0; i < 256; i++) {
		run += hist[i];
		if (!have_lo && (double)run >= want_lo) {
			lo = i;
			have_lo = true;
		}
		if ((double)run >= want_hi) {
			hi = i;
			break;
		}
	}
	memset(hist, 0, sizeof(h->view_hist[v]));
	// ~0.3 s smoothing at 60 frames a second, so the picture doesn't pump when a hand or the monitor moves in view.
	const float a = 0.05f;
	if (!h->levels_init[v]) {
		h->level_lo[v] = (float)lo;
		h->level_hi[v] = (float)hi;
		h->levels_init[v] = true;
	} else {
		h->level_lo[v] += a * ((float)lo - h->level_lo[v]);
		h->level_hi[v] += a * ((float)hi - h->level_hi[v]);
	}
	float l = h->level_lo[v], top = h->level_hi[v];
	if (top - l < 24.0f) {
		top = l + 24.0f;
	}
	for (int i = 0; i < 256; i++) {
		float t = ((float)i - l) / (top - l);
		t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
		h->view_lut[v][i] = (uint8_t)lroundf(255.0f * powf(t, h->gamma));
	}
}

/*!
 * PSVR2_HT_CROPS: a crop around each tracked hand in each unwarped view (worker thread). The hand is placed from its
 * latest joints (room space, as get_hand_tracking hands them out), brought into each camera with the head pose at
 * their time and projected with the views' pinhole model; the square box around the joints grows by a third and is
 * resized to CROP_SIZE.
 */
static void
write_crops(struct psvr2_hand_tracking *h, struct xrt_frame *const views[2], bool small, int64_t frame_ns)
{
	if (h->crops == NULL || (h->processed % (uint64_t)debug_get_num_option_psvr2_ht_crop_every()) != 0) {
		return;
	}
	for (int hand = 0; hand < 2; hand++) {
		struct xrt_hand_joint_set set;
		int64_t joints_ns;
		struct xrt_pose cam_in_head[2];
		os_mutex_lock(&h->pose_lock);
		set = h->last_found[hand];
		joints_ns = h->last_found_ns[hand];
		cam_in_head[0] = h->cam0_in_head;
		cam_in_head[1] = h->cam1_in_head;
		cam_in_head[0].orientation = view_look(h, 0, small);
		cam_in_head[1].orientation = view_look(h, 1, small);
		os_mutex_unlock(&h->pose_lock);
		// Only joints from within ~2 frames of this one (a found hand, not a stale or held one).
		if (joints_ns == 0 || !set.is_active || llabs(frame_ns - joints_ns) > 40 * U_TIME_1MS_IN_NS) {
			continue;
		}
		struct xrt_space_relation head = XRT_SPACE_RELATION_ZERO;
		if (xrt_device_get_tracked_pose(h->head, XRT_INPUT_GENERIC_HEAD_POSE, joints_ns, &head) != XRT_SUCCESS) {
			continue;
		}
		struct xrt_pose head_inv;
		math_pose_invert(&head.pose, &head_inv);
		for (int v = 0; v < 2; v++) {
			struct xrt_frame *img = views[v];
			view_make(img);
			const int n = (int)img->width;
			const float view_f = (n / 2.0f) / tanf(view_fov(h, 0, small) * (float)M_PI / 360.0f);
			struct xrt_pose cam_inv;
			math_pose_invert(&cam_in_head[v], &cam_inv);
			float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
			float proj[XRT_HAND_JOINT_COUNT][2] = {{0}};
			int behind = 0;
			for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
				struct xrt_pose room, in_head, in_cam;
				math_pose_transform(&set.hand_pose.pose, &set.values.hand_joint_set_default[j].relation.pose, &room);
				math_pose_transform(&head_inv, &room, &in_head);
				math_pose_transform(&cam_inv, &in_head, &in_cam);
				const struct xrt_vec3 p = in_cam.position; // OpenXR camera axes: x right, y up, -z forward
				if (p.z > -0.05f) {
					behind++;
					continue;
				}
				const float u = n / 2.0f + view_f * p.x / -p.z;
				const float w = n / 2.0f + view_f * p.y / p.z;
				minx = fminf(minx, u), maxx = fmaxf(maxx, u), miny = fminf(miny, w), maxy = fmaxf(maxy, w);
				proj[j][0] = u, proj[j][1] = w;
			}
			if (behind > 0) {
				continue;
			}
			const int size = (int)debug_get_num_option_psvr2_ht_crop_size();
			const bool upright = debug_get_bool_option_psvr2_ht_crops_upright();
			float cx = (minx + maxx) / 2.0f, cy = (miny + maxy) / 2.0f;
			float side = fmaxf(maxx - minx, maxy - miny) * 1.33f;
			float angle = 0.0f;
			if (upright) {
				// wrist (1) to the middle finger's proximal joint (12): up in the crop; box 2.6x that length (MediaPipe).
				const float dx = proj[12][0] - proj[1][0], dy = proj[12][1] - proj[1][1];
				const float len = sqrtf(dx * dx + dy * dy);
				angle = atan2f(dx, -dy); // 0 when the hand points up in the view
				side = len * 2.6f;
				cx = (proj[1][0] + proj[12][0]) / 2.0f - 0.25f * dx; // MediaPipe shifts the box toward the fingers
				cy = (proj[1][1] + proj[12][1]) / 2.0f - 0.25f * dy;
				cx += 0.5f * dx, cy += 0.5f * dy;
			}
			const int box = (int)lroundf(side);
			if (box < 16 || cx - side / 2 < 0 || cy - side / 2 < 0 || cx + side / 2 >= n - 1 || cy + side / 2 >= n - 1) {
				continue; // too small or partly out of the view
			}
			uint8_t *pix = (uint8_t *)malloc((size_t)size * size);
			const float ca = cosf(angle), sa = sinf(angle);
			for (int y = 0; y < size; y++) {
				for (int x = 0; x < size; x++) {
					const float u = ((x + 0.5f) / size - 0.5f) * side, w = ((y + 0.5f) / size - 0.5f) * side;
					const float sx = cx + ca * u - sa * w, sy = cy + sa * u + ca * w;
					const int ix = (int)sx, iy = (int)sy;
					const float fx = sx - ix, fy = sy - iy;
					const uint8_t *r0 = img->data + (size_t)iy * img->stride + ix;
					const uint8_t *r1 = r0 + img->stride;
					const float top = r0[0] + (r0[1] - r0[0]) * fx, bot = r1[0] + (r1[1] - r1[0]) * fx;
					pix[y * size + x] = (uint8_t)(top + (bot - top) * fy + 0.5f);
				}
			}
			struct crop_record rec = {frame_ns, joints_ns, (uint8_t)hand, (uint8_t)v, (uint16_t)box,
			                          (int16_t)lroundf(upright ? cx : cx - side / 2), (int16_t)lroundf(upright ? cy : cy - side / 2),
			                          (uint16_t)size, angle};
			fwrite(&rec, sizeof(rec), 1, h->crops);
			fwrite(pix, 1, (size_t)size * size, h->crops);
			free(pix);
		}
	}
}

/*
 *
 * UmeTrack: hand and pose tracking from all four cameras, on its own thread. Mercury's detector finds a missing hand, in all
 * four cameras; from there UmeTrack follows it by itself, and MediaPipe reads its gestures in the camera that sees it best.
 * Without UmeTrack (its models aren't there, PSVR2_UMETRACK=0) Mercury follows the hands, in all four cameras all the time.
 *
 */

static bool
ut_head_at(struct psvr2_hand_tracking *h, int64_t ns, struct xrt_pose *out)
{
	struct xrt_space_relation head = XRT_SPACE_RELATION_ZERO;
	if (xrt_device_get_tracked_pose(h->head, XRT_INPUT_GENERIC_HEAD_POSE, ns, &head) != XRT_SUCCESS ||
	    (head.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) == 0) {
		return false;
	}
	*out = head.pose;
	return true;
}

//! Older than this, the head's poses aren't kept for certain (the pose filter's history is 0.5 s).
#define ROOM_MEMORY_NS (400LL * U_TIME_1MS_IN_NS)

/*!
 * The headset corrects where it is, and with that where it has been: a hand placed with the head's pose of @p ns as it was known
 * then (@p was) isn't in the same place of the room any more. In a recording that was up to 56 mm from one picture to the next
 * and 23 mm in a hundredth of the 300 ms holds; in the 2026-12-22 session the room slid by 4 to 20 cm at a time. False:
 * nothing to do. Else @p out_move takes it along (old room -> new room), and @p was is the pose as it's known now.
 */
static bool
room_moved(struct psvr2_hand_tracking *h, int64_t ns, int64_t now, struct xrt_pose *was, struct xrt_pose *out_move)
{
	struct xrt_pose again, inv;
	if (ns == 0 || now - ns > ROOM_MEMORY_NS || !ut_head_at(h, ns, &again) || memcmp(&again, was, sizeof(again)) == 0) {
		return false;
	}
	math_pose_invert(was, &inv);
	math_pose_transform(&again, &inv, out_move);
	math_quat_normalize(&out_move->orientation);
	*was = again;
	return true;
}

//! A hand's points (room, mm) taken along.
static void
room_move_points(const struct xrt_pose *move, float lm[21][3])
{
	for (int i = 0; i < 21; i++) {
		const struct xrt_vec3 p = {lm[i][0] * 0.001f, lm[i][1] * 0.001f, lm[i][2] * 0.001f};
		struct xrt_vec3 q;
		math_pose_transform_point(move, &p, &q);
		lm[i][0] = q.x * 1000.0f, lm[i][1] = q.y * 1000.0f, lm[i][2] = q.z * 1000.0f;
	}
}

//! The hand kept from the last results (hold, glide, filter), taken along when the room moved (no lock held).
static void
room_follow(struct psvr2_hand_tracking *h, int hand)
{
	const int64_t now = os_monotonic_get_ns();
	os_mutex_lock(&h->pose_lock);
	const int64_t ns = h->last_found_ns[hand];
	struct xrt_pose was = h->found_head[hand], move;
	const bool due = ns != 0 && now - h->room_checked_ns[hand] > 5 * U_TIME_1MS_IN_NS; // asked every 1 ms
	h->room_checked_ns[hand] = due ? now : h->room_checked_ns[hand];
	os_mutex_unlock(&h->pose_lock);
	if (!due || !room_moved(h, ns, now, &was, &move)) {
		return;
	}
	os_mutex_lock(&h->pose_lock);
	if (h->last_found_ns[hand] == ns) {
		h->found_head[hand] = was;
		struct xrt_pose *p = &h->last_found[hand].hand_pose.pose;
		math_pose_transform(&move, p, p);
		struct psvr2_ht_glide *g = &h->glide[hand];
		for (int i = 0; i < g->count; i++) {
			p = &g->set[i].hand_pose.pose;
			math_pose_transform(&move, p, p);
		}
		struct ht_oe *f = &h->filter[hand].palm;
		if (f->init) {
			struct xrt_pose at = {f->rot, f->pos};
			math_pose_transform(&move, &at, &at);
			f->rot = at.orientation;
			f->pos = at.position;
		}
		psvr2_ht_predict_move(&h->predict[hand], &move);
	}
	os_mutex_unlock(&h->pose_lock);
}

//! Where Mercury has a hand (room, mm) in @p pair, at most 100 ms old; @p out_ns the picture it's from.
static bool
ut_detected(struct psvr2_hand_tracking *h, int pair, int hand, int64_t ts, float out[21][3], int64_t *out_ns)
{
	struct t_hand_tracking_async *async = h->async;
	if (pair == 1) {
		os_mutex_lock(&h->ut_lock);
		async = h->top_async;
		os_mutex_unlock(&h->ut_lock);
	}
	if (async == NULL) {
		return false;
	}
	struct xrt_hand_joint_set js;
	int64_t js_ts = 0;
	async->get_hand(async, hand == 1 ? XRT_INPUT_HT_UNOBSTRUCTED_RIGHT : XRT_INPUT_HT_UNOBSTRUCTED_LEFT, ts, &js, &js_ts);
	struct xrt_pose head, cam, base;
	if (!js.is_active || js_ts == 0 || ts - js_ts > 100 * U_TIME_1MS_IN_NS || !ut_head_at(h, js_ts, &head)) {
		return false;
	}
	math_pose_transform(&head, &h->view_pose[pair * 2], &cam);
	math_pose_transform(&cam, &js.hand_pose.pose, &base);
	for (int i = 0; i < 21; i++) {
		struct xrt_pose p;
		math_pose_transform(
		    &base, &js.values.hand_joint_set_default[psvr2_ht_ut_lm_to_xr(i)].relation.pose, &p);
		out[i][0] = p.position.x * 1000.0f;
		out[i][1] = p.position.y * 1000.0f;
		out[i][2] = p.position.z * 1000.0f;
	}
	*out_ns = js_ts;
	return true;
}

//! How far apart two hands are, joint by joint (mm, mean).
static float
ut_apart(const float a[21][3], const float b[21][3])
{
	float sum = 0;
	for (int i = 0; i < 21; i++) {
		sum += sqrtf((a[i][0] - b[i][0]) * (a[i][0] - b[i][0]) + (a[i][1] - b[i][1]) * (a[i][1] - b[i][1]) +
		             (a[i][2] - b[i][2]) * (a[i][2] - b[i][2]));
	}
	return sum / 21.0f;
}

//! The place without a hand that @p lm is at, NULL: none (UmeTrack's thread).
static struct ut_wrong *
ut_wrong_at(struct psvr2_hand_tracking *h, const float lm[21][3], int64_t ts)
{
	for (int i = 0; i < UT_WRONGS; i++) {
		struct ut_wrong *w = &h->ut_wrong[i];
		if (w->ns != 0 && w->pair < 0 && ts - w->ns < UT_WRONG_KEPT_NS && ut_apart(w->lm, lm) < UT_WRONG_MM) {
			return w;
		}
	}
	return NULL;
}

//! No hand at @p lm: MediaPipe saw none (UmeTrack's thread, without ut_lock).
static void
ut_note_wrong(struct psvr2_hand_tracking *h, const float lm[21][3], int64_t ts)
{
	struct ut_wrong *w = ut_wrong_at(h, lm, ts);
	if (w == NULL) {
		w = &h->ut_wrong[0]; // the oldest
		for (int i = 1; i < UT_WRONGS; i++) {
			w = h->ut_wrong[i].ns < w->ns ? &h->ut_wrong[i] : w;
		}
		h->ut_stats.wrongs++;
	}
	os_mutex_lock(&h->ut_lock);
	memcpy(w->lm, lm, sizeof(w->lm));
	w->ns = ts;
	w->pair = -1;
	os_mutex_unlock(&h->ut_lock);
}

//! How much two hands are in the same direction from the head (cosine).
static float
ut_same_dir(const struct xrt_pose *head, const float a[21][3], const float b[21][3])
{
	const float o[3] = {head->position.x * 1000.0f, head->position.y * 1000.0f, head->position.z * 1000.0f};
	float x[3] = {0, 0, 0}, y[3] = {0, 0, 0}, xy = 0, xx = 0, yy = 0;
	for (int k = 0; k < 3; k++) {
		for (int i = 0; i < 21; i++) {
			x[k] += a[i][k] - o[k], y[k] += b[i][k] - o[k];
		}
		xy += x[k] * y[k], xx += x[k] * x[k], yy += y[k] * y[k];
	}
	return xx > 0 && yy > 0 ? xy / sqrtf(xx * yy) : -1.0f;
}

/*!
 * UmeTrack refused @p pair's finds of the missing hand @p place again and again, the last at @p lm: the detector looks past it for a
 * moment. Not where the hand was a moment ago (UmeTrack's thread, without ut_lock).
 */
static void
ut_note_refused(struct psvr2_hand_tracking *h, const struct xrt_pose *head, int pair, int place, const float lm[21][3], int64_t ts)
{
	const struct ut_hand *u = &h->ut_hand[place];
	if (h->ut_shadow || (u->known_ns != 0 && ts - u->known_ns < UT_KNOWN_NS && ut_same_dir(head, u->known_lm, lm) > UT_KNOWN_DIR)) {
		return;
	}
	struct ut_wrong *w = NULL, *old = &h->ut_wrong[0];
	for (int i = 0; i < UT_WRONGS; i++) {
		struct ut_wrong *o = &h->ut_wrong[i];
		if (o->ns != 0 && o->pair == pair && ut_same_dir(head, o->lm, lm) > UT_SAME_DIR) {
			w = o;
		}
		old = o->ns < old->ns ? o : old;
	}
	w = w != NULL ? w : old;
	h->ut_stats.looked_past++;
	os_mutex_lock(&h->ut_lock);
	memcpy(w->lm, lm, sizeof(w->lm));
	w->ns = ts;
	w->pair = pair;
	os_mutex_unlock(&h->ut_lock);
}

//! How far hand @p hand's wrist is from its shoulder with the head at @p head (mm): the shoulder turns with the head, not tilting.
static float
ut_reach(const struct xrt_pose *head, int hand, const float lm[21][3])
{
	const struct xrt_vec3 ahead = {0, 0, -1}, up = {0, 1, 0};
	struct xrt_vec3 f, u;
	math_quat_rotate_vec3(&head->orientation, &ahead, &f);
	math_quat_rotate_vec3(&head->orientation, &up, &u);
	if (fabsf(f.y) > 0.8f) { // looking down (or up) the top of the head says which way the body faces
		const float way = f.y < 0 ? 1.0f : -1.0f;
		f.x = u.x * way;
		f.z = u.z * way;
	}
	const float n = hypotf(f.x, f.z);
	if (n < 0.01f) {
		return 0.0f;
	}
	f.x /= n;
	f.z /= n;
	const float side = hand == 1 ? 0.18f : -0.18f, back = 0.10f, below = 0.25f;
	const float x = head->position.x - f.z * side - f.x * back, y = head->position.y - below,
	            z = head->position.z + f.x * side - f.z * back;
	const float dx = lm[5][0] - x * 1000.0f, dy = lm[5][1] - y * 1000.0f, dz = lm[5][2] - z * 1000.0f;
	return sqrtf(dx * dx + dy * dy + dz * dz);
}

//! The palm's middle in the head (mm): right, up, back.
static void
ut_in_head(const struct xrt_pose *head, const float lm[21][3], float out[3])
{
	struct xrt_pose inv;
	const struct xrt_vec3 p = {lm[20][0] / 1000.0f, lm[20][1] / 1000.0f, lm[20][2] / 1000.0f};
	struct xrt_vec3 o;
	math_pose_invert(head, &inv);
	math_pose_transform_point(&inv, &p, &o);
	out[0] = o.x * 1000.0f, out[1] = o.y * 1000.0f, out[2] = o.z * 1000.0f;
}

//! @p lm put @p mm from the camera of @p view, on the same line of sight.
static void
ut_put_at(const struct psvr2_ht_ut_view *view, const float lm[21][3], float mm, float out[21][3])
{
	const float cam[3] = {view->c2w[3], view->c2w[7], view->c2w[11]};
	float mid[3] = {0, 0, 0};
	for (int i = 0; i < 21; i++) {
		for (int a = 0; a < 3; a++) {
			mid[a] += lm[i][a] / 21.0f;
		}
	}
	const float d[3] = {mid[0] - cam[0], mid[1] - cam[1], mid[2] - cam[2]};
	const float far = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	const float k = far > 1.0f ? mm / far - 1.0f : 0.0f;
	for (int i = 0; i < 21; i++) {
		for (int a = 0; a < 3; a++) {
			out[i][a] = lm[i][a] + d[a] * k;
		}
	}
}

//! How far the middle of a hand is from the camera of @p view (mm).
static float
ut_from_camera(const struct psvr2_ht_ut_view *view, const float lm[21][3])
{
	const float cam[3] = {view->c2w[3], view->c2w[7], view->c2w[11]};
	float sum = 0;
	for (int a = 0; a < 3; a++) {
		float mid = 0;
		for (int i = 0; i < 21; i++) {
			mid += lm[i][a] / 21.0f;
		}
		sum += (mid - cam[a]) * (mid - cam[a]);
	}
	return sqrtf(sum);
}

/*!
 * Whether a top camera has the hand at @p a and the one at @p b in the same place: one camera hardly knows how far a hand is, so
 * the same one can be found well in front of or behind where it's followed.
 */
static bool
ut_same_way(const struct psvr2_ht_ut_view *views, int n_pairs, const float a[21][3], const float b[21][3])
{
	for (int c = 2; c < n_pairs * 2; c++) {
		float p[3] = {0}, q[3] = {0}, pp = 0, qq = 0, pq = 0, ahead = 0;
		for (int k = 0; k < 3; k++) {
			for (int i = 0; i < 21; i++) {
				p[k] += a[i][k] / 21.0f;
				q[k] += b[i][k] / 21.0f;
			}
			p[k] -= views[c].c2w[k * 4 + 3];
			q[k] -= views[c].c2w[k * 4 + 3];
			pp += p[k] * p[k];
			qq += q[k] * q[k];
			pq += p[k] * q[k];
			ahead += p[k] * views[c].c2w[k * 4 + 2];
		}
		if (ahead > 0.6f * sqrtf(pp) && pq > 0.94f * sqrtf(pp * qq)) { // in its view, and 20 degrees apart at most
			return true;
		}
	}
	return false;
}

static float
ut_uncertainty(const struct psvr2_ht_ut_hand_out *o)
{
	float sum = o->tracked ? 0.0f : 21.0f;
	for (int i = 0; o->tracked && i < 21; i++) {
		sum += o->unc[i];
	}
	return sum / 21.0f;
}

/*!
 * The finger log: how every finger is bent, five times a second, so that a finger that was wrong in a session can be told from its log.
 * Per joint UmeTrack's bend / MediaPipe's in degrees, the middle and the end joint of each finger.
 */
static void
ut_log_fingers(struct psvr2_hand_tracking *h, int hd, int64_t ts, const struct psvr2_ht_ut_hand_out *o, bool found, bool waiting, float unc)
{
	if (ts - h->ut_finger_ns[hd] < UT_FINGER_LOG_NS) {
		return;
	}
	h->ut_finger_ns[hd] = ts;
	const char *name = hd ? "right" : "left";
	if (!found) {
		const struct ut_no *no = &h->ut_last_no[hd];
		char why[128] = "";
		if (ts - no->ns < UT_FINGER_LOG_NS) {
			snprintf(why, sizeof(why), "; the detector's at %.0f %.0f %.0f cm, %.0f from the shoulder: refused, uncertainty %.4f",
			         no->at[0] / 10, no->at[1] / 10, no->at[2] / 10, no->reach / 10, no->unc);
		}
		HT_INFO(h, "Fingers %s %.2f: %s%s", name, ts / 1e9, waiting ? "unsure, looked for where it was" : "no hand", why);
		return;
	}
	struct t_hand_gestures g = {0};
	if (!psvr2_ht_ut_gestures(o->landmarks, &g)) {
		return;
	}
	float b[UT_BENDS];
	ut_bends(g.fit_features, b);
	os_mutex_lock(&h->ut_lock);
	const struct ut_seen seen = h->ut_seen[hd];
	const bool shown = h->ut_confirmed_ns[hd] >= h->ut_hand[hd].start_ns, held = h->ut_result[hd].held;
	os_mutex_unlock(&h->ut_lock);
	char mp[96] = "sees none";
	const bool read = ts - seen.read_ns < 100 * U_TIME_1MS_IN_NS;
	if (read) {
		const float *m = seen.bend;
		snprintf(mp, sizeof(mp), "%.0f mm off: %.0f | %.0f %.0f | %.0f %.0f | %.0f %.0f | %.0f %.0f", seen.off_mm, m[0], m[1], m[2], m[3],
		         m[4], m[5], m[6], m[7], m[8]);
	}
	char cams[5] = "";
	int n = 0;
	for (int i = 0; i < 4; i++) {
		if (o->views[i] >= 0 && o->views[i] < 4) {
			cams[n++] = "LRlr"[o->views[i]]; // bottom left, bottom right, top left, top right
		}
	}
	float in_head[3];
	ut_in_head(&h->ut_hand[hd].head, o->landmarks, in_head);
	HT_INFO(h, "Fingers %s %.2f: %s, at %.0f %.0f %.0f cm, %.0f from the shoulder, cameras %s, uncertainty %.4f; thumb | index | middle | ring | little: %.0f | %.0f %.0f | %.0f %.0f | "
	        "%.0f %.0f | %.0f %.0f; MediaPipe %s", name, ts / 1e9, !shown ? "not confirmed yet" : held ? "shown where it was last sure" : "shown", in_head[0] / 10,
	        in_head[1] / 10, in_head[2] / 10, ut_reach(&h->ut_hand[hd].head, hd, o->landmarks) / 10, cams, unc, b[0], b[1], b[2], b[3],
	        b[4], b[5], b[6], b[7], b[8], mp);
}

static void
ut_report(struct psvr2_hand_tracking *h, int64_t now)
{
	struct ut_stats *s = &h->ut_stats;
	if (s->since_ns == 0) {
		s->since_ns = now;
	}
	if (now - s->since_ns < 5 * U_TIME_1S_IN_NS) {
		return;
	}
	const float size = psvr2_ht_ut_scale(h->ut);
	if (psvr2_ht_ut_scale_settled(h->ut) && fabsf(size - h->ut_size_kept) > 0.003f) {
		if (!psvr2_hand_size_save(size) && h->ut_size_kept == 0.0f) {
			HT_WARN(h, "The hands' size couldn't be saved: it's learned anew at the next start");
		}
		h->ut_size_kept = size;
	}
	os_thread_helper_lock(&h->ut_thread);
	const uint32_t bottom = h->ut_got[0], top = h->ut_got[1];
	h->ut_got[0] = h->ut_got[1] = 0;
	os_thread_helper_unlock(&h->ut_thread);
	const double k = s->runs > 0 ? 100.0 / s->runs : 0.0;
	HT_INFO(h,
	        "UmeTrack (%.1f s%s): camera pairs in: bottom %u, top %u; ran %u times, %u with all four cameras, %.1f ms each "
	        "(max %.1f); left hand found %.0f%%, right %.0f%%; both on one hand %u times; the detector's places: %u refused, %u had the "
	        "hands mixed up; places without a hand: %u noted, %u finds there passed over, %u had the hand later; "
	        "%u refused again and again and looked past; the detector's other places: %u looks for the left hand, there in %u, %u for the "
	        "right, there in %u; hand size %.3f; distance corrected by left %.3f (read %.0f%%), right %.3f (%.0f%%); "
	        "followed hands ready after %.1f ms",
	        (now - s->since_ns) / 1e9, h->ut_shadow ? ", not shown" : "", bottom, top, s->runs, s->four,
	        s->runs > 0 ? s->busy_ns / 1e6 / s->runs : 0.0, s->busy_max_ns / 1e6, s->tracked[0] * k, s->tracked[1] * k,
	        s->twice, s->refused, s->renamed, s->wrongs, s->skipped_wrong, s->cleared, s->looked_past, s->others[0],
	        s->other_found[0], s->others[1], s->other_found[1], psvr2_ht_ut_scale(h->ut),
	        s->by_n[0] > 0 ? s->by_sum[0] / s->by_n[0] : 1.0, s->by_n[0] > 0 ? 100.0 * s->by_read[0] / s->by_n[0] : 0.0,
	        s->by_n[1] > 0 ? s->by_sum[1] / s->by_n[1] : 1.0, s->by_n[1] > 0 ? 100.0 * s->by_read[1] / s->by_n[1] : 0.0,
	        s->runs > 0 ? s->followed_ns / 1e6 / s->runs : 0.0);
	for (int hd = 0; hd < 2; hd++) {
		HT_INFO(h,
		        "UmeTrack %s: picked up %u times, unsure in %u pictures, between the cameras in %u, never confirmed by MediaPipe %u, shown on its own word %u, dropped with no hand seen there %u, moved to the detector's place %u, further than an arm reaches %u (found nearer on that line %u), kept through a slow picture %u, back "
		        "where it was %u, found at its last distance %u; seen by "
		        "bottom left %u, bottom right %u, top left %u, top right %u",
		        hd ? "right" : "left", s->started[hd], s->unsure[hd], s->between[hd], s->unconfirmed[hd], s->own[hd], s->nobody[hd], s->moved[hd], s->beyond[hd], s->nearer[hd], s->late[hd], s->back[hd], s->by_known[hd], s->seen_by[hd][0], s->seen_by[hd][1],
		        s->seen_by[hd][2], s->seen_by[hd][3]);
	}
	HT_INFO(h,
	        "UmeTrack's cameras, a hand in the picture and looked at / part of its place: bottom left %u/%u, bottom right %u/%u, top left %u/%u, "
	        "top right %u/%u; cameras fused for the left hand: one %u times, two %u, three %u, four %u; for the right: %u, %u, %u, %u",
	        s->in_view[0], s->in_result[0], s->in_view[1], s->in_result[1], s->in_view[2], s->in_result[2], s->in_view[3],
	        s->in_result[3], s->used[0][1], s->used[0][2], s->used[0][3], s->used[0][4], s->used[1][1], s->used[1][2],
	        s->used[1][3], s->used[1][4]);
	if (h->ut_frames != NULL) {
		fflush(h->ut_frames);
	}
	os_mutex_lock(&h->ut_lock);
	const struct ut_work w = h->ut_work;
	memset(&h->ut_work, 0, sizeof(h->ut_work));
	os_mutex_unlock(&h->ut_lock);
	HT_INFO(h,
	        "UmeTrack's helpers: searched for a hand in %u bottom and %u top pairs; gestures read in bottom left %u, bottom right "
	        "%u, top left %u, top right %u; nothing needed from %u bottom and %u top pairs",
	        w.searched[0], w.searched[1], w.gestures[0], w.gestures[1], w.gestures[2], w.gestures[3], w.skipped[0],
	        w.skipped[1]);
	for (int hd = 0; hd < 2; hd++) {
		const double p = w.compared[hd] > 0 ? 100.0 / w.compared[hd] : 0.0;
		HT_INFO(h,
		        "Fingers %s (5 s): hand found in %.0f%% of the pictures; bent as MediaPipe has them (within %.0f degrees, %u readings): thumb "
		        "%.0f%%, index %.0f%%, middle %.0f%%, ring %.0f%%, little %.0f%%",
		        hd ? "right" : "left", s->tracked[hd] * k, UT_SAME_BEND, w.compared[hd], w.same[hd][0] * p, w.same[hd][1] * p,
		        w.same[hd][2] * p, w.same[hd][3] * p, w.same[hd][4] * p);
	}
	memset(s, 0, sizeof(*s));
	s->since_ns = now;
}

//! Has Mercury drop what it follows as hand @p place in @p pair, @p now or not yet.
static void
ut_let_go(struct psvr2_hand_tracking *h, int pair, int place, bool now)
{
	if (!now) {
		return;
	}
	h->ut_no[pair][place] = 0;
	os_mutex_lock(&h->ut_lock);
	h->ut_drop[pair][place] = true;
	os_mutex_unlock(&h->ut_lock);
}

/*!
 * How far a camera's picture (@p pose: which way it looks, in the head) is from level, degrees: the reference's camera_angle,
 * which turns a hand's cut-out upright. The bottom ones are level; the top ones, looking up and to the sides, are 19 to 24
 * degrees off. Only the cut-out turns, and the network is told: the hand's place stays what it is. On Meta's footage seen
 * from this headset's cameras the hands only a top camera has came out 17 mm off instead of 24 (left hand, top left), 20
 * instead of 26 (left hand, top right), 23 instead of 24 and 16 instead of 18 (the right hand).
 */
static float
ut_camera_angle(const struct xrt_pose *pose)
{
	const struct xrt_vec3 down = {0, -1, 0};
	struct xrt_quat inv;
	struct xrt_vec3 d;
	math_quat_invert(&pose->orientation, &inv);
	math_quat_rotate_vec3(&inv, &down, &d); // in the camera's axes: x right, y up
	return hypotf(d.x, d.y) < 0.2f ? 0.0f : atan2f(-d.x, -d.y) * 180.0f / (float)M_PI; // looking straight down there's no upright
}

//! One line a camera for PSVR2_RECORD_HT_FRAMES: what this moment's picture was and how far it got.
static void
ut_record(struct psvr2_hand_tracking *h, int n_pairs, const struct psvr2_ht_ut_view views[4], bool found[2][2],
          const struct psvr2_ht_ut_hand_in in[2], const struct psvr2_ht_ut_hand_out ran[2], const bool shown[2])
{
	static const char *const names[4] = {"bottom_left", "bottom_right", "top_left", "top_right"};
	for (int c = 0; c < 4; c++) {
		const int p = c >> 1;
		const bool here = p < n_pairs;
		const struct ut_pair *pic = &h->ut_now[p];
		// moment, camera, picture there, its time, size, direction known, the cut-outs' turn, the detector's left and right hand
		fprintf(h->ut_frames, "%lld,%s,%d,%lld,%d,%d,%.1f,%d,%d", (long long)h->ut_now[0].ns, names[c], here,
		        here ? (long long)pic->ns : 0ll, here ? pic->side : 0,
		        here && !((const struct ut_lens *)views[c].lens)->unknown, views[c].angle, found[p][0], found[p][1]);
		for (int hd = 0; hd < 2; hd++) {
			int at = -1, n = 0;
			for (int i = 0; i < 4; i++) {
				at = ran[hd].views[i] == c ? i : at;
				n += ran[hd].views[i] >= 0;
			}
			const float *crop = at >= 0 ? ran[hd].crop[at] : (const float[3]){-1, -1, -1};
			// each hand: looked for, its points in this picture, cut-out x y half width, cameras fused with this one, in the result
			fprintf(h->ut_frames, ",%d,%d,%.0f,%.0f,%.0f,%d,%d", in[hd].has_seed, here ? ran[hd].points[c] : 0, crop[0], crop[1],
			        crop[2], at >= 0 ? n : 0, at >= 0 && shown[hd]);
		}
		fputc('\n', h->ut_frames);
	}
}

//! Follows hand @p hd from @p lm on.
static void
ut_pick_up(struct psvr2_hand_tracking *h, const struct xrt_pose *head, int hd, const float lm[21][3], int64_t ts)
{
	struct ut_hand *u = &h->ut_hand[hd];
	const bool was = u->tracked;
	// Put right, a hand stays shown: the detector and UmeTrack both see it there, and at a picture's edge MediaPipe may not for seconds.
	const bool back = !was && u->known_ns != 0 && u->known_start_ns != 0 && ts - u->known_ns < UT_BACK_NS &&
	                  ut_apart(u->known_lm, lm) < UT_BACK_MM;
	h->ut_stats.started[hd]++;
	h->ut_stats.back[hd] += back;
	if (!was) {
		u->start_ns = back ? u->known_start_ns : ts;
	}
	/*
	 * MediaPipe's silence was about the place it left, unless it has seen no hand there since the last move either: a hand moved from
	 * one wrong place to the next never got to the time it's dropped after.
	 */
	const bool unseen = was && u->seen == 0;
	u->silent_ns = unseen ? u->silent_ns : 0;
	u->unseen_ns = unseen ? u->unseen_ns : 0;
	u->tracked = true;
	u->seen = back ? u->known_seen : 0;
	u->fresh_ns = ts;
	u->mp_ns = 0;
	u->own_since_ns = 0;
	u->partly = false;
	u->ns = ts;
	u->head = *head;
	u->name_wait = u->name_n = 0;
	u->name[0] = u->name[1] = 0;
	memcpy(u->lm, lm, sizeof(u->lm));
	memcpy(u->sure_lm, lm, sizeof(u->sure_lm));
	u->sure_at_ns = was || back ? ts : 0; // the detector sees it there too
	u->alone_ns = 0;
	u->sure_n = 0;
	psvr2_ht_ut_reset_hand(h->ut, hd);
}

//! How far the middle of @p lm is from the line from @p from along @p dir (mm).
static float
ut_off_line(const float lm[21][3], const float from[3], const float dir[3])
{
	float to[3], along = 0, all = 0;
	for (int a = 0; a < 3; a++) {
		to[a] = lm[20][a] - from[a];
		along += to[a] * dir[a];
		all += to[a] * to[a];
	}
	return along <= 0 ? INFINITY : sqrtf(fmaxf(all - along * along, 0.0f));
}

/*!
 * Looks for the missing hand @p hd in every place the detector took for one, not only the surest, and from UmeTrack's own distances:
 * the detector's is often twice the real one, and from there UmeTrack refuses the hand itself.
 */
static void
ut_other_places(struct psvr2_hand_tracking *h, const struct psvr2_ht_ut_view views[4], int n_pairs, const struct xrt_pose *head_now, int hd, int64_t ts, int *looks)
{
	struct place
	{
		float from[3], dir[3], score;
		struct ut_tried *tried;
	} places[4 * T_HAND_PLACES];
	int n = 0;
	os_mutex_lock(&h->pose_lock);
	struct t_hand_tracking_sync *syncs[2] = {h->sync, h->top_sync};
	os_mutex_unlock(&h->pose_lock);
	for (int pair = 0; pair < n_pairs; pair++) {
		struct t_hand_place got[2 * T_HAND_PLACES];
		const int n_got = syncs[pair] != NULL ? t_hand_tracking_sync_mercury_get_places(syncs[pair], hd, got) : 0;
		for (int i = 0; i < n_got; i++) {
			struct xrt_pose head, cam;
			if (ts - got[i].ns > 100 * U_TIME_1MS_IN_NS || !ut_head_at(h, got[i].ns, &head)) {
				continue;
			}
			math_pose_transform(&head, &h->view_pose[pair * 2], &cam);
			struct xrt_vec3 from, dir;
			math_pose_transform_point(&cam, &got[i].from, &from);
			math_quat_rotate_vec3(&cam.orientation, &got[i].dir, &dir);
			struct place *p = &places[n];
			p->from[0] = from.x * 1000.0f, p->from[1] = from.y * 1000.0f, p->from[2] = from.z * 1000.0f;
			p->dir[0] = dir.x, p->dir[1] = dir.y, p->dir[2] = dir.z;
			p->tried = NULL;
			p->score = got[i].confidence;
			const struct ut_hand *o = &h->ut_hand[1 - hd];
			if (o->tracked && ut_off_line(o->lm, p->from, p->dir) < 70.0f) {
				continue; // the other hand
			}
			for (int k = 0; k < UT_TRIED; k++) {
				struct ut_tried *t = &h->ut_tried[hd][k];
				if (t->ns != 0 && ts - t->ns < UT_TRIED_NS &&
				    t->dir[0] * dir.x + t->dir[1] * dir.y + t->dir[2] * dir.z > UT_SAME_DIR) {
					p->tried = t;
					p->score -= UT_TRIED_COST * t->looks;
				}
			}
			n++;
		}
	}
	for (int look = 0; look < UT_PLACE_LOOKS && n > 0 && *looks > 0; look++) {
		(*looks)--;
		int best = 0;
		for (int i = 1; i < n; i++) {
			best = places[i].score > places[best].score ? i : best;
		}
		struct place p = places[best];
		places[best] = places[--n];
		struct ut_tried *t = p.tried;
		if (t == NULL) {
			t = &h->ut_tried[hd][0];
			for (int k = 1; k < UT_TRIED; k++) {
				t = h->ut_tried[hd][k].ns < t->ns ? &h->ut_tried[hd][k] : t;
			}
			t->looks = 0;
		}
		const float far = ut_look_mm[t->looks % 3];
		memcpy(t->dir, p.dir, sizeof(t->dir));
		t->ns = ts;
		t->looks++;
		h->ut_stats.others[hd]++;

		// Fingers up and ahead, as hands are mostly held.
		const struct xrt_vec3 ahead = {0, 0.7071f, -0.7071f}, up = {0, 0.7071f, 0.7071f};
		struct xrt_vec3 f, y;
		math_quat_rotate_vec3(&head_now->orientation, &ahead, &f);
		math_quat_rotate_vec3(&head_now->orientation, &up, &y);
		const float mid[3] = {p.from[0] + p.dir[0] * far, p.from[1] + p.dir[1] * far, p.from[2] + p.dir[2] * far};
		float seed[21][3];
		psvr2_ht_ut_hand_at(hd == 1, mid, &f.x, &y.x, seed);
		struct psvr2_ht_ut_hand_out which[2];
		psvr2_ht_ut_which(h->ut, views, n_pairs * 2, seed, which);
		float unc[2] = {ut_uncertainty(&which[0]), ut_uncertainty(&which[1])};
		// One camera hardly knows how far a hand is: once more from where UmeTrack makes it out.
		if (*looks > 0 && unc[hd] > UT_MAX_UNCERTAINTY && unc[hd] <= 2 * UT_MAX_UNCERTAINTY) {
			(*looks)--;
			memcpy(seed, which[hd].landmarks, sizeof(seed));
			psvr2_ht_ut_which(h->ut, views, n_pairs * 2, seed, which);
			unc[0] = ut_uncertainty(&which[0]);
			unc[1] = ut_uncertainty(&which[1]);
		}
		// It has to be this hand: the detector mixes them up, and UmeTrack is less certain of the wrong one.
		const bool clearly = unc[hd] <= UT_NEW_UNCERTAINTY && unc[hd] < 0.75f * unc[1 - hd];
		if ((!(unc[hd] <= UT_MAX_UNCERTAINTY) && !clearly) || unc[1 - hd] < unc[hd] ||
		    ut_reach(head_now, hd, which[hd].landmarks) > UT_REACH_MM) {
			continue;
		}
		const struct ut_hand *o = &h->ut_hand[1 - hd];
		const struct ut_wrong *none_there = ut_wrong_at(h, which[hd].landmarks, ts);
		if ((o->tracked && ut_apart(o->lm, which[hd].landmarks) < 80.0f) ||
		    (none_there != NULL && ts - none_there->ns < UT_WRONG_LOOK_NS)) {
			continue;
		}
		HT_DEBUG(h, "UmeTrack: %s hand picked up at another of the detector's places, look %d there, %.4f", hd ? "right" : "left",
		         t->looks, unc[hd]);
		h->ut_hand[hd].at_wrong = none_there != NULL;
		h->ut_stats.other_found[hd]++;
		ut_pick_up(h, head_now, hd, which[hd].landmarks, ts);
		return;
	}
}

//! UmeTrack has been certain of this hand for long enough at @p ts to vouch for it without MediaPipe.
static bool
ut_vouched(const struct ut_hand *u, int64_t ts)
{
	return u->own_since_ns != 0 && ts - u->own_since_ns >= UT_OWN_NS;
}

/*!
 * The views of a moment's pictures (ut_now). Everything is in the room (the head's pose at each pair's own time), so neither a
 * turning head nor the 8 ms between the pairs moves a still hand. False: no head pose for them.
 */
static bool
ut_views(struct psvr2_hand_tracking *h, struct ut_moment *m, int n_pairs)
{
	for (int p = 0; p < n_pairs; p++) {
		const struct ut_pair *in = &h->ut_now[p];
		struct xrt_pose head;
		if (!ut_head_at(h, in->ns, &head)) {
			return false;
		}
		if (p == 0) {
			m->head_now = head;
		}
		for (int c = p * 2; c < p * 2 + 2; c++) {
			struct xrt_pose cam;
			struct xrt_matrix_3x3 r;
			const struct ut_lens *l = in->side == UT_PIC ? &h->ut_look_lens[c] : &h->ut_lens[1][c];
			math_pose_transform(&head, &l->pose, &cam);
			math_matrix_3x3_from_quat(&cam.orientation, &r);
			const float F[3] = {1, -1, -1}; // OpenXR camera axes -> OpenCV's
			float *to = m->views[c].c2w;
			for (int a = 0; a < 3; a++) {
				for (int b = 0; b < 3; b++) {
					to[a * 4 + b] = r.v[a * 3 + b] * F[b];
				}
			}
			to[3] = cam.position.x * 1000.0f;
			to[7] = cam.position.y * 1000.0f;
			to[11] = cam.position.z * 1000.0f;
			to[15] = 1.0f;
			m->views[c].img = in->pixels + (size_t)((c & 1) ^ (c > 1 && h->ut_swapped)) * in->side;
			m->views[c].n = m->views[c].w = m->views[c].h = in->side;
			m->views[c].stride = in->side * 2;
			// One of the headset's straightened pictures is a plain pinhole's: no lens to ask about every pixel.
			m->views[c].project = l->pinhole && !l->unknown ? NULL : ut_project;
			m->views[c].fx = m->views[c].fy = PSVR2_SMALL_FOCAL;
			m->views[c].cx = m->views[c].cy = PSVR2_SMALL_CENTRE;
			m->views[c].lens = l;
			m->views[c].angle = ut_camera_angle(&l->pose);
		}
	}
	m->n_pairs = n_pairs;
	return true;
}

//! The followed hands' places, before they're looked at in pictures of @p ts: moved with the room, let go when too old.
static void
ut_places(struct psvr2_hand_tracking *h, int64_t ts)
{
	struct ut_stats *s = &h->ut_stats;
	for (int hd = 0; hd < 2; hd++) {
		struct ut_hand *u = &h->ut_hand[hd];
		// After a switch of pictures, 0.25 to 0.5 s without any, the hand is looked for where it was.
		const bool switched = ts - h->ut_switched_ns < 500 * U_TIME_1MS_IN_NS;
		// It was in the last picture looked at: this one is late, the hand isn't lost.
		const bool late = u->tracked && u->ns != 0 && u->ns >= h->ut_ran_ns && ts - u->ns > 100 * U_TIME_1MS_IN_NS;
		s->late[hd] += late && ts - u->ns <= 300 * U_TIME_1MS_IN_NS;
		u->tracked = u->tracked && ts - u->ns <= (switched ? 700 : late ? 300 : 100) * U_TIME_1MS_IN_NS;
		struct xrt_pose move;
		if (u->tracked && room_moved(h, u->ns, os_monotonic_get_ns(), &u->head, &move)) {
			room_move_points(&move, u->lm);
			room_move_points(&move, u->sure_lm);
			struct xrt_matrix_3x3 r;
			math_matrix_3x3_from_quat(&move.orientation, &r);
			const float m[16] = {r.v[0], r.v[1], r.v[2], move.position.x * 1000.0f,
			                     r.v[3], r.v[4], r.v[5], move.position.y * 1000.0f,
			                     r.v[6], r.v[7], r.v[8], move.position.z * 1000.0f,
			                     0,      0,      0,      1};
			psvr2_ht_ut_move_room(h->ut, hd, m);
		}
	}
}

//! What the detector and MediaPipe say about the followed hands and the missing ones, once a moment.
static void
ut_hear(struct psvr2_hand_tracking *h, struct ut_moment *m)
{
	const int64_t ts = m->ns;
	struct ut_stats *s = &h->ut_stats;
	bool confirmed_once[2];
	struct ut_seen mp[2];
	os_mutex_lock(&h->ut_lock);
	for (int hd = 0; hd < 2; hd++) {
		const int64_t confirmed = h->ut_confirmed_ns[hd], start = h->ut_hand[hd].start_ns;
		m->sure_ns[hd] = confirmed > start ? confirmed : start;
		confirmed_once[hd] = confirmed >= start;
		mp[hd] = h->ut_seen[hd];
		h->ut_seen[hd].on = 0;
	}
	os_mutex_unlock(&h->ut_lock);
	for (int place = 0; place < 2; place++) {
		struct ut_hand *u = &h->ut_hand[place];
		bool any = false, near_it = false;
		for (int pair = 0; pair < 2; pair++) {
			m->found[pair][place] = ut_detected(h, pair, place, ts, m->seen_by[pair][place], &m->seen_ns[pair][place]);
			any = any || m->found[pair][place];
			near_it = near_it || (m->found[pair][place] && u->tracked && ut_apart(u->lm, m->seen_by[pair][place]) <= 120.0f);
		}
		// Following something else than what the detector sees as this hand, for 10 pictures: maybe it's over there.
		u->apart = u->tracked && any && !near_it ? u->apart + h->ut_step : 0;
		/*
		 * With MediaPipe seeing no hand there either, once is enough: the detector only looks a fifth of the time then, and 10
		 * pictures in a row never came. On 2026-12-22 the left hand's went to two fingertips at the picture's edge and from there
		 * to a cup on the desk, for 10 s and more, with the hand in full view.
		 */
		if (!u->tracked) {
			u->silent_ns = 0;
		} else if (mp[place].asked && (!u->partly || confirmed_once[place] || mp[place].on > 0)) {
			/*
			 * Not for a hand it can't tell and hasn't seen yet: UmeTrack gets the second to become certain. On 2026-12-23 a right hand
			 * at the picture's edge was found in its place 9 times in 7 s, each time surer, and dropped after 0.2 s of MediaPipe's silence.
			 */
			const int64_t since = ts - h->ut_ran_ns;
			u->silent_ns += since < 50 * U_TIME_1MS_IN_NS ? since : 50 * U_TIME_1MS_IN_NS;
			u->silent_ns -= mp[place].on * UT_SEEN_WORTH_NS;
			u->silent_ns = u->silent_ns > 0 ? u->silent_ns : 0;
		}
		u->seen += (uint32_t)mp[place].on;
		u->mp_ns = mp[place].on > 0 ? ts : u->mp_ns;
		if (u->tracked && mp[place].on > 0 && u->seen >= UT_SEEN_NEEDED) {
			memcpy(u->known_lm, u->lm, sizeof(u->known_lm));
			u->known_ns = ts;
			u->known_start_ns = u->start_ns;
			u->known_seen = u->seen;
		}
		m->doubt[place] = u->tracked && (ts - m->sure_ns[place] > UT_DOUBT_NS || u->silent_ns > UT_DOUBT_NS);
		m->astray_now[place] = u->apart >= 10 || (m->doubt[place] && u->apart > 0);
		// The detector's finds elsewhere don't count for it: half of them are the other hand or 20 cm off.
		if (u->tracked && u->seen >= UT_SEEN_NEEDED && mp[place].on > 0) {
			struct ut_wrong *w = ut_wrong_at(h, u->lm, ts);
			if (w != NULL) { // the hand itself is there now
				os_mutex_lock(&h->ut_lock);
				w->ns = 0;
				os_mutex_unlock(&h->ut_lock);
				s->cleared++;
			}
		}
		const int64_t nobody = u->seen >= UT_WELL_SEEN                      ? UT_NOBODY_NS
		                       : u->at_wrong && u->seen < UT_SEEN_NEEDED ? UT_WRONG_NOBODY_NS
		                                                                 : UT_NEW_NOBODY_NS;
		/*
		 * Its own word keeps the hand, and the doubt stays: with that gone the detector stopped looking for it elsewhere. Once its
		 * word doesn't count any more there's little time left.
		 */
		if (u->tracked && ut_vouched(u, h->ut_ran_ns)) {
			const int64_t most = nobody - UT_OWN_LEFT_NS > UT_DOUBT_NS ? nobody - UT_OWN_LEFT_NS : UT_DOUBT_NS + 1;
			u->silent_ns = u->silent_ns < most ? u->silent_ns : most;
		}
		if (u->silent_ns > nobody && !h->ut_shadow) {
			HT_DEBUG(h, "UmeTrack: %s hand dropped, MediaPipe sees none there", place ? "right" : "left");
			// One MediaPipe saw well is one it lost (against a bright screen it can for a second), not a wrong place.
			if (u->seen < UT_WELL_SEEN) {
				ut_note_wrong(h, u->lm, ts);
			}
			u->tracked = false;
			u->silent_ns = 0;
			u->known_start_ns = 0; // MediaPipe has to confirm it anew
			s->nobody[place]++;
		}
	}
}

//! Works the hands @p now out from the moment's pictures and hands them over.
static void
ut_follow(struct psvr2_hand_tracking *h, struct ut_moment *m, const bool now[2])
{
	const int64_t ts = m->ns;
	struct ut_stats *s = &h->ut_stats;
	if (!now[0] && !now[1]) {
		return;
	}
	for (int hd = 0; hd < 2; hd++) {
		m->in[hd].other_time = !now[hd];
		if (now[hd]) {
			m->in[hd].is_right = hd == 1;
			m->in[hd].has_seed = h->ut_hand[hd].tracked;
			memcpy(m->in[hd].seed, h->ut_hand[hd].lm, sizeof(m->in[hd].seed));
		}
	}
	psvr2_ht_ut_process(h->ut, m->views, m->n_pairs * 2, m->in, 2, m->out);
	for (int hd = 0; hd < 2; hd++) {
		m->ran[hd] = now[hd] ? m->out[hd].tracked : m->ran[hd];
	}

	for (int hd = 0; hd < 2; hd++) {
		if (!now[hd]) {
			continue;
		}
		m->wait[hd] = m->in[hd].has_seed && !m->out[hd].tracked;
		s->between[hd] += m->wait[hd];
		m->unc[hd] = ut_uncertainty(&m->out[hd]);
		/*
		 * From when its memory of the hand began, not from the pick-up: a hand back after a short loss was let go at once for being as
		 * uncertain as it was taken. With MediaPipe on it there's a hand, however uncertain its shape.
		 */
		const struct ut_hand *had = &h->ut_hand[hd];
		const bool lately = ts - had->fresh_ns < UT_NEW_NS || (had->mp_ns != 0 && ts - had->mp_ns < UT_SEEN_WORTH_NS);
		const float most = lately ? UT_NEW_UNCERTAINTY : UT_MAX_UNCERTAINTY;
		if (m->out[hd].tracked && !(m->unc[hd] <= most)) {
			m->out[hd].tracked = false;
			m->wait[hd] = true;
			s->unsure[hd]++;
		}
		const float reach = m->out[hd].tracked ? ut_reach(&m->head_now, hd, m->out[hd].landmarks) : 0.0f;
		if (!h->ut_shadow && (reach > UT_REACH_MOST_MM || (reach > UT_REACH_MM && ts - m->sure_ns[hd] > UT_REACH_NS))) {
			HT_DEBUG(h, "UmeTrack: %s hand dropped, %.0f mm from the shoulder", hd ? "right" : "left", reach);
			m->out[hd].tracked = false; // and not looked for there again
			m->wait[hd] = false;
			s->beyond[hd]++;
		}
		// Further than an arm reaches it takes both.
		struct ut_hand *u = &h->ut_hand[hd];
		bool whole = false;
		for (int c = 0; c < 4; c++) {
			whole = whole || m->out[hd].points[c] >= UT_WHOLE_POINTS;
		}
		u->partly = m->out[hd].tracked ? m->out[hd].views[1] >= 0 && !whole : u->partly;
		if (!m->out[hd].tracked || m->unc[hd] > UT_OWN_UNCERTAINTY || reach > UT_REACH_MM || m->out[hd].views[1] < 0 || whole) {
			u->own_since_ns = 0;
		} else if (u->own_since_ns == 0) {
			u->own_since_ns = ts;
		}
	}
	// Both on one hand: the wrong one of them is less certain, and hardly ever this certain.
	const int worse = m->unc[0] > m->unc[1] ? 0 : 1;
	if ((m->done[0] || now[0]) && (m->done[1] || now[1]) && m->out[0].tracked && m->out[1].tracked && m->unc[worse] > UT_CLEAR_UNCERTAINTY &&
	    ut_apart(m->out[0].landmarks, m->out[1].landmarks) < 70.0f) {
		m->out[worse].tracked = false;
		s->twice++;
		if (!now[worse]) { // handed over a moment ago
			h->ut_hand[worse].tracked = false;
			os_mutex_lock(&h->ut_lock);
			h->ut_result[worse].tracked = h->ut_result[worse].waiting = false;
			os_mutex_unlock(&h->ut_lock);
		}
	}
	bool never[2] = {false, false};
	os_mutex_lock(&h->ut_lock);
	for (int hd = 0; hd < 2; hd++) {
		if (!now[hd]) {
			continue;
		}
		struct ut_hand *u = &h->ut_hand[hd];
		/*
		 * UmeTrack alone can be sure of a hand where there's none; MediaPipe has to have seen it once since the pick-up. The
		 * half second counts from when a camera has the whole hand: between two cameras' pictures, or at the edge of the only
		 * one that has it, MediaPipe often sees nothing, and the hand was dropped and picked up again without end. There it's twice
		 * as long, and not shown until then.
		 */
		if (m->out[hd].tracked && ut_vouched(u, ts)) {
			s->own[hd] += h->ut_confirmed_ns[hd] < u->start_ns;
			h->ut_confirmed_ns[hd] = ts;
			u->at_wrong = false;
		}
		const int64_t chance = h->ut_chance_ns[hd] > u->start_ns ? h->ut_chance_ns[hd] : u->start_ns;
		if (m->out[hd].tracked && !h->ut_shadow && h->ut_confirmed_ns[hd] < u->start_ns && h->ut_chance_ns[hd] != 0 &&
		    ts - chance > (h->ut_chance_ns[hd] > 0 && !u->partly ? 500 : 1000) * U_TIME_1MS_IN_NS) {
			never[hd] = true;
			u->known_start_ns = 0;
			HT_DEBUG(h, "UmeTrack: %s hand dropped, never seen by MediaPipe", hd ? "right" : "left");
			m->out[hd].tracked = false;
			s->unconfirmed[hd]++;
		}
		const int64_t confirmed = h->ut_confirmed_ns[hd];
		bool held = false;
		if (m->out[hd].tracked && !h->ut_shadow) {
			const bool two = m->out[hd].views[1] >= 0 && u->partly, says = confirmed >= u->start_ns && confirmed > u->sure_mp_ns;
			const int64_t more = ts - u->ns < 50 * U_TIME_1MS_IN_NS ? ts - u->ns : 50 * U_TIME_1MS_IN_NS;
			const bool certain = m->out[hd].views[1] >= 0 && m->unc[hd] <= UT_OWN_UNCERTAINTY;
			const int64_t alone = certain ? UT_ALONE_SURE_NS : UT_ALONE_NS;
			u->sure_mp_ns = says ? confirmed : u->sure_mp_ns;
			u->unseen_ns = two || says ? 0 : u->unseen_ns + more;
			u->sure_n += says;
			if (two || (says && (u->sure_at_ns == 0 || u->alone_ns <= alone || u->sure_n >= UT_SEEN_NEEDED))) {
				memcpy(u->sure_lm, m->out[hd].landmarks, sizeof(u->sure_lm));
				u->sure_at_ns = ts;
				u->alone_ns = 0;
			} else {
				u->alone_ns += more;
			}
			held = u->sure_at_ns != 0 && u->alone_ns > alone;
			u->sure_n = held ? u->sure_n : 0;
		}
		if (held && u->unseen_ns > UT_NOBODY_NS) {
			// Also where MediaPipe isn't asked, as no camera has enough of the hand.
			HT_DEBUG(h, "UmeTrack: %s hand dropped, nothing but UmeTrack had it", hd ? "right" : "left");
			m->out[hd].tracked = m->wait[hd] = false;
			u->known_start_ns = 0;
			s->nobody[hd]++;
		}
		h->ut_result[hd].held = held;
		h->ut_result[hd].start_ns = u->start_ns;
		// Looked for there again until that's too old (above).
		u->tracked = m->out[hd].tracked || m->wait[hd];
		h->ut_result[hd].tracked = m->out[hd].tracked;
		h->ut_result[hd].waiting = !m->out[hd].tracked && m->wait[hd];
		if (!m->out[hd].tracked) {
			continue;
		}
		memcpy(u->lm, m->out[hd].landmarks, sizeof(u->lm));
		memcpy(h->ut_result[hd].lm, m->out[hd].landmarks, sizeof(u->lm));
		memcpy(h->ut_result[hd].held_lm, u->sure_lm, sizeof(u->sure_lm));
		u->ns = h->ut_result[hd].ns = ts;
		u->head = h->ut_result[hd].head = m->head_now;
		s->tracked[hd]++;
		s->by_sum[hd] += m->out[hd].by;
		s->by_n[hd]++;
		s->by_read[hd] += m->out[hd].read;
		int n = 0;
		h->ut_result[hd].cameras = 0;
		for (int i = 0; i < 4; i++) {
			if (m->out[hd].views[i] >= 0) {
				h->ut_result[hd].cameras |= 1u << m->out[hd].views[i];
				s->seen_by[hd][m->out[hd].views[i]]++;
				s->in_result[m->out[hd].views[i]]++;
				n++;
			}
		}
		s->used[hd][n]++;
	}
	h->ut_doubt[0] = m->doubt[0], h->ut_doubt[1] = m->doubt[1];
	h->ut_ran_ns = ts;
	os_mutex_unlock(&h->ut_lock);
	for (int hd = 0; hd < 2; hd++) {
		if (!now[hd]) {
			continue;
		}
		if (never[hd]) {
			ut_note_wrong(h, m->out[hd].landmarks, ts);
		}
	}
	for (int hd = 0; hd < 2; hd++) {
		if (!now[hd]) {
			continue;
		}
		for (int i = 0; m->ran[hd] && i < 4; i++) {
			if (m->out[hd].views[i] >= 0) {
				s->in_view[m->out[hd].views[i]]++;
			}
		}
	}
	for (int hd = 0; hd < 2; hd++) {
		if (!now[hd]) {
			continue;
		}
		ut_log_fingers(h, hd, ts, &m->out[hd], m->out[hd].tracked, m->wait[hd], m->unc[hd]);
	}
	m->done[0] = m->done[0] || now[0];
	m->done[1] = m->done[1] || now[1];
}

static void
ut_search_others(struct psvr2_hand_tracking *h, struct ut_moment *m)
{
	for (int hd = 0; hd < 2; hd++) {
		if (!h->ut_hand[hd].tracked) {
			ut_other_places(h, m->views, m->n_pairs, &m->head_now, hd, m->ns, &m->looks);
		}
	}
}

//! Looks for the missing hands, and whether a followed one is where and what it's taken for.
static void
ut_search(struct psvr2_hand_tracking *h, struct ut_moment *m)
{
	const int64_t ts = m->ns;
	struct ut_stats *s = &h->ut_stats;
	// With one look a picture the detector's surest find and its other places take turns.
	const bool others = h->ut_others_next;
	if (others) {
		ut_search_others(h, m);
	}
	for (int k = 0; k < 4; k++) {
		const int pair = k >> 1, place = k & 1;
		float(*seen)[3] = m->seen_by[pair][place];
		struct ut_hand *u = &h->ut_hand[place];
		const bool astray = m->astray_now[place];
		if (!m->found[pair][place] || (h->ut_hand[0].tracked && h->ut_hand[1].tracked && !astray) ||
		    m->seen_ns[pair][place] == h->ut_tried_ns[pair][place]) {
			continue;
		}
		bool taken = false;
		for (int hd = 0; hd < 2; hd++) {
			taken = taken || (h->ut_hand[hd].tracked && (ut_apart(h->ut_hand[hd].lm, seen) < 60.0f ||
			                                             (pair == 1 && ut_same_way(m->views, m->n_pairs, h->ut_hand[hd].lm, seen))));
		}
		if (taken) {
			// The one Mercury should be looking for isn't there: on this hand it would never find it.
			ut_let_go(h, pair, place, !u->tracked);
			continue;
		}
		const struct ut_wrong *none_there = ut_wrong_at(h, seen, ts);
		if (none_there != NULL && ts - none_there->ns < UT_WRONG_LOOK_NS) {
			h->ut_tried_ns[pair][place] = m->seen_ns[pair][place];
			ut_let_go(h, pair, place, !u->tracked);
			s->skipped_wrong++;
			continue;
		}
		if (m->looks <= 0) {
			continue; // in the next picture
		}
		if (astray) {
			u->apart = 0; // looks again in 10 pictures
		}
		struct psvr2_ht_ut_hand_out which[2];
		/*
		 * One camera's find can be 20 cm too near or too far: UmeTrack gets closer to the hand with each step, not always sure of it
		 * after two. Starting at the detector's place each time it never got there.
		 */
		struct ut_near *near = &h->ut_near[pair][place];
		if (near->ns == 0 || ts - near->ns > 100 * U_TIME_1MS_IN_NS) {
			near->steps = 0;
		}
		/*
		 * At the edge of one camera the detector's distance is a guess (28 to 154 cm for one hand, 2026-12-23): how far the hand
		 * was a moment ago is the better one, in turn with the detector's own.
		 */
		float from[21][3];
		memcpy(from, near->steps > 0 ? near->lm : seen, sizeof(from));
		bool by_known = false;
		if (near->steps == 0 && !u->tracked && u->known_ns != 0 && ts - u->known_ns < UT_KNOWN_NS) {
			const struct psvr2_ht_ut_view *v = &m->views[pair * 2 + place];
			const float was_mm = ut_from_camera(v, u->known_lm), is_mm = ut_from_camera(v, seen);
			if (is_mm < 0.8f * was_mm || is_mm > 1.25f * was_mm) {
				by_known = u->by_known = !u->by_known;
			}
			if (by_known) {
				ut_put_at(v, seen, was_mm, from);
			}
		}
		m->looks--;
		psvr2_ht_ut_which(h->ut, m->views, m->n_pairs * 2, from, which);
		float l = ut_uncertainty(&which[0]), r = ut_uncertainty(&which[1]);
		// One camera hardly knows how far a hand is: once more from where UmeTrack makes it out.
		if (m->looks > 0 && fminf(l, r) > UT_MAX_UNCERTAINTY && fminf(l, r) <= 2 * UT_MAX_UNCERTAINTY) {
			m->looks--;
			float again[21][3];
			memcpy(again, which[r < l ? 1 : 0].landmarks, sizeof(again));
			psvr2_ht_ut_which(h->ut, m->views, m->n_pairs * 2, again, which);
			l = ut_uncertainty(&which[0]);
			r = ut_uncertainty(&which[1]);
		}
		if (ut_reach(&m->head_now, r < l, which[r < l].landmarks) > UT_REACH_MM) {
			// No arm is that long. The hand may still be on that line, nearer: once from each camera of the pair.
			s->beyond[place]++;
			struct psvr2_ht_ut_hand_out far_out[2];
			memcpy(far_out, which, sizeof(far_out));
			const float far_l = l, far_r = r;
			l = r = INFINITY;
			const bool look = ts - h->ut_nearer_ns[place] >= UT_NEARER_NS;
			h->ut_nearer_ns[place] = look ? ts : h->ut_nearer_ns[place];
			for (int c = pair * 2; c < pair * 2 + 2 && look; c++) {
				struct psvr2_ht_ut_hand_out at[2];
				float near_lm[21][3];
				ut_put_at(&m->views[c], seen, UT_USUAL_MM, near_lm);
				psvr2_ht_ut_which(h->ut, m->views, m->n_pairs * 2, near_lm, at);
				float u2[2];
				for (int i = 0; i < 2; i++) {
					u2[i] = ut_reach(&m->head_now, i, at[i].landmarks) > UT_REACH_MM ? INFINITY : ut_uncertainty(&at[i]);
				}
				if (fminf(u2[0], u2[1]) < fminf(l, r)) {
					l = u2[0], r = u2[1];
					memcpy(which, at, sizeof(at));
				}
			}
			near->ns = 0; // not on from the far place
			s->nearer[place] += fminf(l, r) <= UT_MAX_UNCERTAINTY;
			// Not nearer: MediaPipe has to say, for a hand that's missing. One that's followed doesn't go there.
			if (!(fminf(l, r) <= UT_MAX_UNCERTAINTY) && !u->tracked && fminf(far_l, far_r) <= UT_MAX_UNCERTAINTY &&
			    ut_reach(&m->head_now, far_r < far_l, far_out[far_r < far_l].landmarks) <= UT_REACH_MOST_MM) {
				l = far_l, r = far_r;
				memcpy(which, far_out, sizeof(far_out));
			}
		}
		const int hd = r < l ? 1 : 0;
		HT_DEBUG(h, "UmeTrack: %s pair's %s hand at %.0f %.0f %.0f mm: left %.4f, right %.4f", pair ? "top" : "bottom",
		         place ? "right" : "left", seen[5][0], seen[5][1], seen[5][2], l, r);
		const bool clearly = fminf(l, r) <= UT_NEW_UNCERTAINTY && fminf(l, r) < 0.75f * fmaxf(l, r);
		if (!((hd == 1 ? r : l) <= UT_MAX_UNCERTAINTY) && !clearly) {
			s->refused++;
			h->ut_last_no[place].ns = ts;
			ut_in_head(&m->head_now, seen, h->ut_last_no[place].at);
			h->ut_last_no[place].reach = ut_reach(&m->head_now, place, seen);
			h->ut_last_no[place].unc = fminf(l, r);
			h->ut_tried_ns[pair][place] = m->seen_ns[pair][place]; // the same find isn't tried again
			const bool enough = ++h->ut_no[pair][place] >= 8;
			if (enough && !u->tracked) {
				ut_note_refused(h, &m->head_now, pair, place, seen, ts);
			}
			const bool on = fminf(l, r) <= 2 * UT_MAX_UNCERTAINTY && near->steps < 5 &&
			                ut_reach(&m->head_now, hd, which[hd].landmarks) <= UT_REACH_MM;
			near->ns = on ? ts : 0;
			near->steps += on;
			// Mercury searches again at once: while it follows this it finds nothing else.
			os_mutex_lock(&h->ut_lock);
			h->ut_drop[pair][place] = true;
			os_mutex_unlock(&h->ut_lock);
			h->ut_no[pair][place] = enough ? 0 : h->ut_no[pair][place];
			if (on) {
				memcpy(near->lm, which[hd].landmarks, sizeof(near->lm));
			}
			continue;
		}
		near->ns = 0;
		if (astray && hd == place && ut_apart(u->lm, which[hd].landmarks) < 60.0f) {
			h->ut_tried_ns[pair][place] = m->seen_ns[pair][place]; // it was on the hand
			continue;
		}
		if (h->ut_hand[hd].tracked && !(astray && hd == place)) {
			h->ut_tried_ns[pair][place] = m->seen_ns[pair][place];
			ut_let_go(h, pair, place, !u->tracked && (ut_apart(h->ut_hand[hd].lm, which[hd].landmarks) < 80.0f ||
			                                          ++h->ut_no[pair][place] >= 8));
			continue;
		}
		// UmeTrack can go there from a find beside it.
		none_there = ut_wrong_at(h, which[hd].landmarks, ts);
		if (none_there != NULL && ts - none_there->ns < UT_WRONG_LOOK_NS) {
			h->ut_tried_ns[pair][place] = m->seen_ns[pair][place];
			ut_let_go(h, pair, place, !u->tracked);
			s->skipped_wrong++;
			continue;
		}
		h->ut_hand[hd].at_wrong = none_there != NULL;
		h->ut_no[pair][place] = 0;
		const bool was = h->ut_hand[hd].tracked;
		HT_DEBUG(h, "UmeTrack: %s hand %s", hd ? "right" : "left", was ? "moved there" : "picked up there");
		s->moved[hd] += was;
		s->renamed += hd != place;
		s->by_known[hd] += by_known;
		ut_pick_up(h, &m->head_now, hd, which[hd].landmarks, ts);
	}
	h->ut_others_next = m->looks <= 0 && !others;
	if (!others) {
		ut_search_others(h, m);
	}
	// One picture can take a hand for the other one, and following it as that never shows it: a few more looks after the pick-up.
	for (int hd = 0; hd < 2; hd++) {
		struct ut_hand *u = &h->ut_hand[hd], *o = &h->ut_hand[1 - hd];
		if (!u->tracked || u->name_n >= UT_NAME_LOOKS || (u->name_wait += h->ut_step) < 3 || m->looks <= 0) {
			continue;
		}
		m->looks--;
		struct psvr2_ht_ut_hand_out which[2];
		psvr2_ht_ut_which(h->ut, m->views, m->n_pairs * 2, u->lm, which);
		u->name_wait = 0;
		u->name_n++;
		for (int i = 0; i < 2; i++) {
			u->name[i] += fminf(ut_uncertainty(&which[i]), 2 * UT_MAX_UNCERTAINTY);
		}
		HT_DEBUG(h, "UmeTrack: %s hand, look %d: as left %.4f, as right %.4f", hd ? "right" : "left", u->name_n,
		         ut_uncertainty(&which[0]), ut_uncertainty(&which[1]));
		if (u->name_n < 3 || u->name[1 - hd] > 0.85f * u->name[hd]) {
			continue;
		}
		s->renamed++;
		if (!o->tracked && ut_uncertainty(&which[1 - hd]) <= UT_MAX_UNCERTAINTY) {
			*o = *u;
			memcpy(o->lm, which[1 - hd].landmarks, sizeof(o->lm));
			o->start_ns = o->fresh_ns = ts;
			o->mp_ns = 0;
			o->seen = 0;
			o->silent_ns = 0;
			o->at_wrong = false;
			o->apart = 0;
			o->name_n = UT_NAME_LOOKS;
			o->sure_at_ns = 0; // that place was the other hand's
			o->alone_ns = o->unseen_ns = 0;
			o->sure_n = 0;
			psvr2_ht_ut_reset_hand(h->ut, 1 - hd);
		}
		u->tracked = false;
	}
}

/*!
 * One moment's pictures (ut_now): the bottom pair, with the top pair when @p n_pairs is 2. The hands being followed come first and
 * are handed over at once; what's missing is looked for after that. A look takes as long as following both hands, and the hand
 * that was there used to wait for it.
 */
static void
ut_look(struct psvr2_hand_tracking *h, int n_pairs)
{
	const int64_t begin = os_monotonic_get_ns();
	struct ut_moment *m = &h->ut_moment;
	struct ut_stats *s = &h->ut_stats;
	m->ns = h->ut_now[0].ns;
	m->done[0] = m->done[1] = false;
	if (!ut_views(h, m, n_pairs)) {
		return;
	}
	ut_places(h, m->ns);
	ut_hear(h, m);
	bool now[2] = {h->ut_hand[0].tracked, h->ut_hand[1].tracked};
	ut_follow(h, m, now);
	s->followed_ns += os_monotonic_get_ns() - begin;
	m->looks = h->ut_hand[0].tracked || h->ut_hand[1].tracked ? 1 : 100;
	ut_search(h, m);
	for (int hd = 0; hd < 2; hd++) {
		now[hd] = !m->done[hd]; // found just now, or still missing
		if (m->done[hd] && !h->ut_hand[hd].tracked) { // it was the other hand
			os_mutex_lock(&h->ut_lock);
			h->ut_result[hd].tracked = h->ut_result[hd].waiting = false;
			os_mutex_unlock(&h->ut_lock);
		}
	}
	ut_follow(h, m, now);
	if (h->ut_frames != NULL) {
		ut_record(h, n_pairs, m->views, m->found, m->in, m->out, (const bool[2]){m->out[0].tracked, m->out[1].tracked});
	}
	const int64_t took = os_monotonic_get_ns() - begin;
	s->busy_ns += took;
	s->busy_max_ns = took > s->busy_max_ns ? took : s->busy_max_ns;
	s->runs++;
	s->four += n_pairs == 2;
}

static void
turn_quat(const float m[9], struct xrt_quat *q);

//! Which way a top picture looks in the head (ut_thread's lock).
static struct xrt_quat
top_orientation(const struct psvr2_hand_tracking *h, int s)
{
	struct xrt_quat q;
	math_quat_rotate(&h->ut_straight, &h->top_look[s], &q);
	return q;
}

//! Whether one of the cameras @p from .. @p to - 1 has a whole hand (21 points in the room, mm, all moved by @p by) in its picture.
static bool
ut_whole_in(const struct ut_lens *lenses, int from, int to, const struct xrt_pose *head, const float lm[21][3], const float by[3])
{
	for (int c = from; c < to; c++) {
		const float margin = 0.02f * (float)lenses[c].side;
		struct xrt_pose at, inv;
		math_pose_transform(head, &lenses[c].pose, &at);
		math_pose_invert(&at, &inv);
		int in = 0;
		for (int i = 0; i < 21; i++) {
			const struct xrt_vec3 p = {(lm[i][0] + by[0]) / 1000.0f, (lm[i][1] + by[1]) / 1000.0f, (lm[i][2] + by[2]) / 1000.0f};
			struct xrt_vec3 d;
			float u, v;
			math_pose_transform_point(&inv, &p, &d);
			in += ut_project(&lenses[c], d.x, -d.y, -d.z, &u, &v) && u >= margin && v >= margin &&
			      u <= lenses[c].side - 1 - margin && v <= lenses[c].side - 1 - margin;
		}
		if (in >= UT_WHOLE_POINTS) {
			return true;
		}
	}
	return false;
}

//! At eye level or higher and 40 degrees or more to the side (@p mid in the head, x right, z back).
static bool
ut_up_side(const struct xrt_vec3 *mid)
{
	return mid->y >= 0.0f && fabsf(mid->x) >= 0.84f * -mid->z;
}

//! A hand as the choice of cameras needs it, @p four: the small pictures' lenses (UmeTrack's thread).
static struct psvr2_hand_sight
ut_sight(struct psvr2_hand_tracking *h, int hd, const struct ut_lens four[4], const struct xrt_pose *head, int64_t ts)
{
	const struct ut_hand *u = &h->ut_hand[hd];
	struct psvr2_hand_sight o = {0};
	if (u->ns == 0) {
		return o;
	}
	float mid[3] = {0, 0, 0};
	for (int i = 0; i < 21 * 3; i++) {
		mid[i % 3] += u->lm[i / 3][i % 3] / 21.0f;
	}
	const int64_t since = u->ns - h->ut_going[hd].ns;
	if (since >= 40 * U_TIME_1MS_IN_NS || u->start_ns != h->ut_going[hd].start_ns) {
		const bool same = u->start_ns == h->ut_going[hd].start_ns && since < 150 * U_TIME_1MS_IN_NS;
		for (int a = 0; a < 3; a++) {
			h->ut_going[hd].speed[a] = same ? (mid[a] - h->ut_going[hd].at[a]) / ((float)since / 1e9f) : 0.0f;
			h->ut_going[hd].at[a] = mid[a];
		}
		h->ut_going[hd].ns = u->ns;
		h->ut_going[hd].start_ns = u->start_ns;
	}
	// Not seen since: it went on for a moment.
	const float on_s = fminf((float)(ts - u->ns) / 1e9f, 0.1f);
	float by[3];
	for (int a = 0; a < 3; a++) {
		by[a] = h->ut_going[hd].speed[a] * on_s;
	}
	const struct xrt_vec3 room = {(mid[0] + by[0]) / 1000.0f, (mid[1] + by[1]) / 1000.0f, (mid[2] + by[2]) / 1000.0f};
	struct xrt_pose inv;
	struct xrt_vec3 in_head;
	math_pose_invert(head, &inv);
	math_pose_transform_point(&inv, &room, &in_head);
	// One that is only held (UT_ALONE_NS), half out of the only picture: not seen since it was sure.
	o.ns = h->ut_result[hd].tracked && h->ut_result[hd].held ? u->sure_at_ns : u->ns;
	o.in_full = ut_whole_in(h->ut_lens[1], 0, 2, head, u->lm, by);
	o.in_small = ut_whole_in(four, 0, 4, head, u->lm, by);
	o.up_side = ut_up_side(&in_head) && ut_whole_in(four, 2, 4, head, u->lm, by);
	o.by_top = (h->ut_result[hd].cameras & 0xc) != 0;
	return o;
}

//! After each moment: the full-size bottom pair or all four cameras (UmeTrack's thread)? @p full: what these pictures were.
static void
ut_choose_cameras(struct psvr2_hand_tracking *h, bool full, int64_t ts)
{
	struct xrt_pose head;
	if (h->two_cameras || h->ut_shadow || !ut_head_at(h, ts, &head)) {
		return;
	}
	struct ut_lens four[4];
	memcpy(four, h->ut_look_lens, sizeof(four));
	for (int s = 0; s < 2; s++) {
		struct ut_lens *l = &four[2 + s];
		os_thread_helper_lock(&h->ut_thread);
		const bool known = h->top_known == 2;
		*l = h->ut_lens[0][2 + s];
		l->pose.orientation = top_orientation(h, s);
		os_thread_helper_unlock(&h->ut_thread);
		if (!known) { // about as on one headset: it's measured once they're on
			struct xrt_quat q;
			turn_quat(psvr2_top_turn_guess[s], &q);
			math_quat_rotate(&h->ut_straight, &q, &l->pose.orientation);
		}
	}
	const struct psvr2_hand_sight hands[2] = {ut_sight(h, 0, four, &head, ts), ut_sight(h, 1, four, &head, ts)};
	os_mutex_lock(&h->cam_lock);
	os_thread_helper_lock(&h->worker);
	const bool on = h->active;
	os_thread_helper_unlock(&h->worker);
	const bool was = h->choice.all, came = h->choice.came_ns != 0;
	const int64_t asked_ns = h->choice.asked_ns;
	if (on && psvr2_hand_cameras_choose(&h->choice, hands, full, ts) != was) {
		psvr2_camera_want(h->head, PSVR2_CAMERA_HANDS, was ? PSVR2_CAMERA_WANT_BOTTOM : PSVR2_CAMERA_WANT_ALL);
	}
	const struct psvr2_hand_cameras now = h->choice;
	os_mutex_unlock(&h->cam_lock);
	if (on && now.all != was) {
		HT_INFO(h, "Hands: %s asked for%s", now.all ? "all four cameras, one went up and to the side:" : "the full-size bottom pair",
		        now.all ? "" : now.wait_ns > PSVR2_HAND_CAMERAS_WAIT_NS ? ", the top cameras found nothing" : "");
	} else if (on && !came && now.came_ns != 0 && asked_ns != 0) {
		HT_INFO(h, "Hands: the first %s pictures %.0f ms after asking for them", full ? "full-size" : "four-camera", (ts - asked_ns) / 1e6);
	}
}

/*!
 * A full-size bottom pair and then a 640x640 one, 0.25 s apart at most and the head still: for measuring which way the small
 * ones look (UmeTrack's thread, the pictures in ut_now).
 */
static void
ut_offer_bottom(struct psvr2_hand_tracking *h)
{
	const struct ut_pair *now = &h->ut_now[0];
	struct xrt_pose head;
	if (!ut_head_at(h, now->ns, &head)) {
		return;
	}
	os_thread_helper_lock(&h->turn_thread);
	if (!h->bot_fresh && now->side == CAM_W) {
		memcpy(h->bot_full, now->pixels, (size_t)CAM_W * 2 * CAM_H);
		h->bot_full_ns = now->ns;
		h->bot_head = head;
	} else if (!h->bot_fresh && h->bot_full_ns != 0) {
		struct xrt_quat inv;
		math_quat_invert(&h->bot_head.orientation, &inv);
		math_quat_rotate(&inv, &head.orientation, &h->bot_moved);
		math_quat_normalize(&h->bot_moved);
		const struct xrt_vec3 a = h->bot_head.position, b = head.position;
		const float off = sqrtf((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
		if (now->ns - h->bot_full_ns < 250 * U_TIME_1MS_IN_NS && off < 0.004f && fabsf(h->bot_moved.w) > 0.9986f) { // 6 degrees
			memcpy(h->bot_small, now->pixels, (size_t)UT_PIC * 2 * UT_PIC);
			h->bot_fresh = true;
			os_thread_helper_signal_locked(&h->turn_thread);
		}
		h->bot_full_ns = 0;
	}
	os_thread_helper_unlock(&h->turn_thread);
}

//! With PSVR2_HAND_RATE=30, a pair this soon after the last one looked at is left out: every other one of the cameras' 60 a second.
#define UT_EVERY_NS (25 * (int64_t)U_TIME_1MS_IN_NS)

static void *
ut_thread_run(void *ptr)
{
	struct psvr2_hand_tracking *h = (struct psvr2_hand_tracking *)ptr;
	U_TRACE_SET_THREAD_NAME("PS VR2 UmeTrack");
	os_thread_name_self("PSVR2 UmeTrack");
	os_thread_helper_lock(&h->ut_thread);
	while (os_thread_helper_is_running_locked(&h->ut_thread)) {
		struct ut_pair *in = h->ut_in;
		const int64_t gap = in[0].ns > in[1].ns ? in[0].ns - in[1].ns : in[1].ns - in[0].ns;
		// The full-size bottom pair comes alone; mode 0xa's bottom pair waits for the top one, unless those have stopped.
		const int n = !in[0].fresh                          ? 0
		              : in[0].side == CAM_W                 ? 1
		              : in[1].fresh && gap < UT_PAIR_GAP_NS ? 2
		              : h->ut_alone >= 2                    ? 1
		                                                    : 0;
		if (n == 0) {
			os_thread_helper_wait_locked(&h->ut_thread);
			continue;
		}
		if (h->ut_step == 2 && in[0].ns > h->ut_now[0].ns && in[0].ns - h->ut_now[0].ns < UT_EVERY_NS) {
			in[0].fresh = in[1].fresh = false;
			continue;
		}
		for (int p = 0; p < n; p++) {
			struct ut_pair was = h->ut_now[p];
			h->ut_now[p] = in[p];
			in[p] = was;
			in[p].fresh = false;
			shot_drop(&in[p].shot);
		}
		const bool top = n == 2 && h->top_known > 0, measure = n == 2 && !h->turn_done && h->turn_thread_made;
		const int64_t gap_ns = h->turn_gap_ns;
		h->ut_swapped = h->top_swapped;
		for (int c = 0; c < 2; c++) {
			h->ut_look_lens[c] = h->ut_lens[0][c];
			h->ut_look_lens[c].measured = h->bottom_known[c];
			math_quat_rotate(&h->ut_straight, &h->bottom_look[c], &h->ut_look_lens[c].pose.orientation);
		}
		const bool bottoms = h->bottom_known[0] && h->bottom_known[1];
		for (int s = 0; s < 2 && top; s++) {
			struct ut_lens *l = &h->ut_look_lens[2 + s];
			*l = h->ut_lens[0][2 + s];
			l->pose.orientation = top_orientation(h, s);
			l->unknown = h->top_look[s].w == 0 && h->top_look[s].x == 0 && h->top_look[s].y == 0 && h->top_look[s].z == 0;
		}
		os_thread_helper_unlock(&h->ut_thread);
		if (measure && h->ut_now[0].ns - h->turn_ns > gap_ns) {
			os_thread_helper_lock(&h->turn_thread);
			if (!h->turn_fresh) {
				for (int p = 0; p < 2; p++) {
					memcpy(h->turn_pics[p], h->ut_now[p].pixels, (size_t)UT_PIC * 2 * UT_PIC);
				}
				h->turn_ns = h->ut_now[0].ns;
				h->turn_fresh = true;
				os_thread_helper_signal_locked(&h->turn_thread);
			}
			os_thread_helper_unlock(&h->turn_thread);
		}
		if (!bottoms && h->turn_thread_made && h->bot_small != NULL) {
			ut_offer_bottom(h);
		}
		const bool full = h->ut_now[0].side == CAM_W;
		if (full != h->ut_full) {
			h->ut_full = full;
			h->ut_switched_ns = h->ut_now[0].ns;
		}
		if (h->ut != NULL) {
			ut_look(h, top ? 2 : 1);
			ut_choose_cameras(h, full, h->ut_now[0].ns);
		}
		ut_report(h, os_monotonic_get_ns());
		os_thread_helper_lock(&h->ut_thread);
	}
	os_thread_helper_unlock(&h->ut_thread);
	return NULL;
}

//! Hand UmeTrack's thread a pair: the 640x640 one in @p shot, or the full-size pictures @p full (@p shot NULL).
static void
ut_offer(struct psvr2_hand_tracking *h, int pair, struct ut_shot *shot, uint8_t *const full[2], int64_t ts)
{
	const int side = shot != NULL ? UT_PIC : CAM_W;
	os_thread_helper_lock(&h->ut_thread);
	struct ut_pair *in = &h->ut_in[pair];
	shot_drop(&in->shot);
	if (shot != NULL) {
		xrt_reference_inc(&shot->users);
		in->shot = shot;
		in->pixels = shot->data + UT_HEADER;
	} else {
		for (int y = 0; y < CAM_H; y++) {
			uint8_t *row = in->full + (size_t)y * CAM_W * 2;
			memcpy(row, full[0] + (size_t)y * CAM_W, CAM_W);
			memcpy(row + CAM_W, full[1] + (size_t)y * CAM_W, CAM_W);
		}
		in->pixels = in->full;
	}
	in->side = side;
	in->ns = ts;
	h->ut_alone = pair == 1 || side == CAM_W ? 0 : h->ut_alone + 1;
	in->fresh = true;
	h->ut_got[pair]++;
	os_thread_helper_signal_locked(&h->ut_thread);
	os_thread_helper_unlock(&h->ut_thread);
	os_mutex_lock(&h->ut_lock);
	h->ut_offered_ns = ts;
	os_mutex_unlock(&h->ut_lock);
}

//! Rotations between psvr2_top_turn's form (row major, OpenCV camera axes) and ours (OpenXR's).
static void
turn_quat(const float m[9], struct xrt_quat *q)
{
	struct xrt_matrix_3x3 r;
	for (int i = 0; i < 9; i++) {
		r.v[i] = (i / 3 == 0) == (i % 3 == 0) ? m[i] : -m[i];
	}
	math_quat_from_matrix_3x3(&r, q);
	math_quat_normalize(q);
}

static void
turn_matrix(const struct xrt_quat *q, float m[9])
{
	struct xrt_matrix_3x3 r;
	math_matrix_3x3_from_quat(q, &r);
	for (int i = 0; i < 9; i++) {
		m[i] = (i / 3 == 0) == (i % 3 == 0) ? r.v[i] : -r.v[i];
	}
}

//! For psvr2_bottom_turn_add: where a straight direction is in a bottom camera's full-size picture.
struct bottom_where
{
	const struct ut_lens *full;
	struct xrt_quat to_lens;
};

static bool
bottom_where(const void *ctx, const float d[3], float *u, float *v)
{
	const struct bottom_where *w = (const struct bottom_where *)ctx;
	const struct xrt_vec3 in = {d[0], -d[1], -d[2]};
	struct xrt_vec3 p;
	math_quat_rotate_vec3(&w->to_lens, &in, &p);
	return ut_project(w->full, p.x, -p.y, -p.z, u, v);
}

//! What's known of the pictures' ways of looking, kept for the next session (ut_thread's lock not held).
static void
save_views(struct psvr2_hand_tracking *h)
{
	struct psvr2_camera_views v;
	os_thread_helper_lock(&h->ut_thread);
	v.top_known = h->top_known == 2;
	v.top_swapped = h->top_swapped;
	for (int c = 0; c < 2; c++) {
		v.bottom_known[c] = h->bottom_known[c];
		v.bottom[c] = h->bottom_look[c];
		v.top[c] = v.top_known ? h->top_look[c] : (struct xrt_quat)XRT_QUAT_IDENTITY;
	}
	os_thread_helper_unlock(&h->ut_thread);
	if (!psvr2_camera_views_save(h->views_key, &v)) {
		HT_WARN(h, "Which way the cameras' pictures look couldn't be saved: it's measured again next time");
	}
}

//! Measure the bottom pictures' turns from the pair in bot_full and bot_small (the measuring thread, unlocked). True: one more is known.
static bool
measure_bottom(struct psvr2_hand_tracking *h, struct psvr2_top_turn side[2])
{
	bool more = false;
	for (int c = 0; c < 2; c++) {
		if (side[c].done) {
			continue;
		}
		struct bottom_where w = {.full = &h->ut_lens[1][c]};
		struct xrt_quat look, inv;
		math_quat_rotate(&h->bot_moved, &h->ut_straight, &look);
		math_quat_invert(&w.full->pose.orientation, &inv);
		math_quat_rotate(&inv, &look, &w.to_lens);
		const bool done = psvr2_bottom_turn_add(&side[c], h->bot_small + c * UT_PIC, UT_PIC * 2, h->bot_full + c * CAM_W, CAM_W * 2,
		                                        CAM_W, bottom_where, &w);
		const float *m = side[c].turn;
		const float deg = done ? acosf(fminf(1.0f, (m[0] + m[4] + m[8] - 1.0f) / 2.0f)) * 180.0f / (float)M_PI : 0.0f;
		HT_INFO(h, "Bottom %s camera's small picture: %s (%d places matched, %d agree, halves %.2f deg apart); %.2f deg from straight",
		        c ? "right" : "left", done ? "measured" : "not measured yet, taken as straight", side[c].n, side[c].inliers,
		        side[c].halves_deg, deg);
		if (!done) {
			continue;
		}
		os_thread_helper_lock(&h->ut_thread);
		turn_quat(m, &h->bottom_look[c]);
		h->bottom_known[c] = true;
		os_thread_helper_unlock(&h->ut_thread);
		more = true;
	}
	return more;
}

/*!
 * Measures which way the cameras' 640x640 pictures look (psvr2_top_turn.h), then ends. With the last session's measurement in
 * use the top ones are measured once more all the same, to notice if it doesn't fit.
 */
static void *
turn_thread_run(void *ptr)
{
	struct psvr2_hand_tracking *h = (struct psvr2_hand_tracking *)ptr;
	U_TRACE_SET_THREAD_NAME("PS VR2 top cameras");
	os_thread_name_self("PSVR2 top cams");
	struct psvr2_top_turn *side = U_TYPED_ARRAY_CALLOC(struct psvr2_top_turn, 2);
	struct psvr2_top_turn *bottom = U_TYPED_ARRAY_CALLOC(struct psvr2_top_turn, 2);
	const struct xrt_quat straight = h->ut_straight;
	struct xrt_quat inv;
	math_quat_invert(&straight, &inv);
	float pos[4][3];
	for (int c = 0; c < 4; c++) {
		struct xrt_vec3 p;
		math_quat_rotate_vec3(&inv, &h->ut_pose[c].position, &p);
		pos[c][0] = p.x;
		pos[c][1] = -p.y;
		pos[c][2] = -p.z;
	}
	// Only this thread changes these once it runs.
	bool have = h->top_known == 2, better = false;
	for (int c = 0; c < 2; c++) {
		bottom[c].done = h->bottom_known[c];
		turn_matrix(&h->bottom_look[c], bottom[c].turn);
	}
	/*
	 * Where to look for the top ones: as they were last time or on one headset, or the way the cameras themselves look, with
	 * either order in the transfer. A wrong one can't pass psvr2_top_turn_add's checks.
	 */
	const bool saved_swap = have && h->top_swapped;
	int try = 0;
	int64_t said_ns = os_monotonic_get_ns();
	bool done = false;
	os_thread_helper_lock(&h->turn_thread);
	while (os_thread_helper_is_running_locked(&h->turn_thread) && !(done && bottom[0].done && bottom[1].done)) {
		if (h->bot_fresh) {
			os_thread_helper_unlock(&h->turn_thread);
			if (measure_bottom(h, bottom)) {
				save_views(h);
				// The top ones were measured against bottom pictures taken as straight: once more, better.
				memset(side, 0, sizeof(*side) * 2);
				done = false;
				better = true;
				os_thread_helper_lock(&h->ut_thread);
				h->turn_done = false;
				os_thread_helper_unlock(&h->ut_thread);
			}
			os_thread_helper_lock(&h->turn_thread);
			h->bot_fresh = false;
			continue;
		}
		if (!h->turn_fresh || done) {
			h->turn_fresh = false;
			os_thread_helper_wait_locked(&h->turn_thread);
			continue;
		}
		os_thread_helper_unlock(&h->turn_thread);
		const int64_t begin = os_monotonic_get_ns();
		const bool swapped = ((try & 2) != 0) != saved_swap;
		if (side[0].moments == 0) {
			for (int s = 0; s < 2; s++) {
				if ((try & 1) == 0) {
					memcpy(side[s].guess, psvr2_top_turn_guess[s], sizeof(side[s].guess));
					if (have) {
						turn_matrix(&h->top_look[s], side[s].guess);
					}
				} else {
					const struct xrt_quat q = turn_between(&h->ut_pose[2 + s].orientation, &straight);
					turn_matrix(&q, side[s].guess);
				}
			}
		}
		float look[2][9] = {{1, 0, 0, 0, 1, 0, 0, 0, 1}, {1, 0, 0, 0, 1, 0, 0, 0, 1}};
		for (int c = 0; c < 2; c++) {
			if (bottom[c].done) {
				memcpy(look[c], bottom[c].turn, sizeof(look[c]));
			}
		}
		int known = 0;
		for (int s = 0; s < 2; s++) {
			known += psvr2_top_turn_add(&side[s], s, h->turn_pics[0], h->turn_pics[1] + (s ^ swapped) * UT_PIC, pos, look);
		}
		done = known == 2;
		const int64_t now = os_monotonic_get_ns();
		if (done || now - said_ns > 5 * U_TIME_1S_IN_NS) {
			said_ns = now;
			for (int s = 0; s < 2; s++) {
				const struct psvr2_top_turn *t = &side[s];
				const float *m = t->turn;
				HT_INFO(h,
				        "Top %s camera's picture (try %d): %s after %u moments (%u places, %u with a distance, %u matched, %d agree; "
				        "halves %.2f deg apart; %.0f ms); looks %.1f deg to the side, %.1f up from the bottom ones",
				        s ? "right" : "left", try,
				        t->done ? "measured" : have ? "not measured again yet, used as before" : "not measured yet, not used", t->moments,
				        t->tried, t->deep, t->total, t->inliers, t->halves_deg, (now - begin) / 1e6,
				        t->done ? atan2f(m[2], m[8]) * 180.0f / (float)M_PI : 0.0f,
				        t->done ? asinf(-m[5]) * 180.0f / (float)M_PI : 0.0f);
			}
		}
		struct xrt_quat found[2];
		float apart = 0.0f;
		for (int s = 0; s < 2 && have && done; s++) {
			turn_quat(side[s].turn, &found[s]);
			apart = fmaxf(apart, psvr2_camera_views_apart(&found[s], &h->top_look[s]));
		}
		// What's in use stays if this one is no better: each measurement is a little different.
		const bool keep = have && (!done || (!better && swapped == h->top_swapped && apart < 0.5f));
		if (have && done) {
			HT_INFO(h, "The top cameras' pictures look %.2f deg from what was in use: %s", apart, keep ? "kept" : "replaced");
		}
		os_thread_helper_lock(&h->ut_thread);
		if (!keep) {
			for (int s = 0; s < 2; s++) {
				if (side[s].done) {
					turn_quat(side[s].turn, &h->top_look[s]);
				}
			}
			h->top_known = known;
			h->top_swapped = swapped;
		}
		h->turn_done = done;
		os_thread_helper_unlock(&h->ut_thread);
		// Enough to see for 20 moments and nothing agrees: elsewhere, and after a round of that less often.
		if (side[0].inliers < 12 && side[1].inliers < 12 && side[0].moments >= 20 && side[0].deep + side[1].deep >= 400) {
			memset(side, 0, sizeof(*side) * 2);
			try = (try + 1) % 4;
			if (try == 0) {
				HT_WARN(h, "The top cameras' pictures don't fit any known way of looking: %s",
				        have ? "used as they were last time" : "nothing can be found in them for now");
				os_thread_helper_lock(&h->ut_thread);
				h->turn_gap_ns = 2 * U_TIME_1S_IN_NS;
				os_thread_helper_unlock(&h->ut_thread);
			}
		}
		if (done && !keep) {
			have = true;
			better = false;
			save_views(h);
			os_thread_helper_lock(&h->worker); // starts Mercury for them, or tells it
			h->cameras_pending = true;
			os_thread_helper_signal_locked(&h->worker);
			os_thread_helper_unlock(&h->worker);
		}
		os_thread_helper_lock(&h->turn_thread);
		h->turn_fresh = false;
	}
	os_thread_helper_unlock(&h->turn_thread);
	free(side);
	free(bottom);
	return NULL;
}

static void
turn_start(struct psvr2_hand_tracking *h)
{
	h->bot_full = U_TYPED_ARRAY_CALLOC(uint8_t, (size_t)CAM_W * 2 * CAM_H);
	h->bot_small = U_TYPED_ARRAY_CALLOC(uint8_t, (size_t)UT_PIC * 2 * UT_PIC);
	h->turn_gap_ns = 200 * U_TIME_1MS_IN_NS;
	if (os_thread_helper_init(&h->turn_thread) != 0) {
		return;
	}
	if (os_thread_helper_start(&h->turn_thread, turn_thread_run, h) != 0) {
		HT_ERROR(h, "The top cameras' measuring thread didn't start: %s", h->top_known == 2 ? "they're used as last time" : "nothing can be found in them");
		os_thread_helper_destroy(&h->turn_thread);
		return;
	}
	os_thread_helper_lock(&h->ut_thread);
	h->turn_thread_made = true; // the worker, the only one to write it, also reads it without the lock
	os_thread_helper_unlock(&h->ut_thread);
}

//! Mercury's views of the small pictures made anew where it's known better now which way those look (worker thread).
static void
aim_small_pictures(struct psvr2_hand_tracking *h)
{
	struct xrt_quat look[4];
	os_thread_helper_lock(&h->ut_thread);
	for (int c = 0; c < 2; c++) {
		math_quat_rotate(&h->ut_straight, &h->bottom_look[c], &look[c]);
		look[2 + c] = h->top_async != NULL ? top_orientation(h, c) : h->aimed[2 + c];
	}
	bool changed[4];
	for (int c = 0; c < 4; c++) {
		changed[c] = psvr2_camera_views_apart(&look[c], &h->aimed[c]) > 0.02f;
		if (changed[c]) {
			h->ut_lens[0][c].pose.orientation = look[c];
		}
	}
	h->worker_swapped = h->top_swapped;
	os_thread_helper_unlock(&h->ut_thread);
	for (int p = 0; p < 2; p++) {
		if (!changed[p * 2] && !changed[p * 2 + 1]) {
			continue;
		}
		struct xrt_quat turns[2];
		for (int c = p * 2; c < p * 2 + 2; c++) {
			if (changed[c]) {
				const struct xrt_quat view = view_look(h, c, true);
				build_unwarp(&h->ut_lens[0][c], &view, view_fov(h, p, true), h->out_size, &h->map[0][c]);
				h->aimed[c] = look[c];
			}
			const struct xrt_quat view = view_look(h, c, true);
			turns[c & 1] = turn_between(&view, &look[c]);
		}
		if (h->fine) {
			t_hand_tracking_sync_mercury_turn_fine_images_small(p == 1 ? h->top_sync : h->sync, turns);
		}
	}
}

//! The cameras to start with, or for good (cam_lock).
static enum psvr2_camera_want
hands_want(const struct psvr2_hand_tracking *h)
{
	return h->mercury_alone && !h->two_cameras ? PSVR2_CAMERA_WANT_ALL : PSVR2_CAMERA_WANT_BOTTOM;
}

/*!
 * All four cameras, once their calibration and Mercury are there (worker thread): UmeTrack if it's wanted and can run, the thread
 * that has their pictures, and the one that measures which way those look.
 */
static void
four_start(struct psvr2_hand_tracking *h)
{
	h->views_key = psvr2_camera_views_key(h->ut_pose, &h->ut_straight);
	struct psvr2_camera_views saved;
	if (psvr2_camera_views_load(h->views_key, &saved)) {
		for (int c = 0; c < 2; c++) {
			h->bottom_known[c] = saved.bottom_known[c];
			if (saved.bottom_known[c]) {
				h->bottom_look[c] = saved.bottom[c];
			}
			if (saved.top_known) {
				h->top_look[c] = saved.top[c];
			}
		}
		h->top_known = saved.top_known ? 2 : 0;
		h->top_swapped = saved.top_swapped;
		h->top_saved = saved.top_known;
	}
	HT_INFO(h, "Which way the four cameras' pictures look: bottom left %s, bottom right %s, top %s", h->bottom_known[0] ? "from last time" : "still to be measured",
	        h->bottom_known[1] ? "from last time" : "still to be measured", h->top_saved ? "from last time" : "still to be measured");
	struct xrt_quat turns[2];
	for (int c = 0; c < 4; c++) {
		// A picture is taken from where the camera is, whichever way it was turned after.
		struct ut_lens *l = &h->ut_lens[0][c];
		l->pinhole = true;
		l->side = UT_PIC;
		l->pose.orientation = h->ut_straight;
		l->pose.position = h->ut_pose[c].position;
		if (c < 2) {
			math_quat_rotate(&h->ut_straight, &h->bottom_look[c], &l->pose.orientation);
			const struct xrt_quat view = view_look(h, c, true);
			build_unwarp(l, &view, view_fov(h, 0, true), h->out_size, &h->map[0][c]);
			turns[c] = turn_between(&view, &l->pose.orientation);
		}
		h->aimed[c] = l->pose.orientation;
	}
	if (h->fine) {
		const struct t_camera_calibration small = small_calibration();
		t_hand_tracking_sync_mercury_set_fine_images_small(h->sync, (const struct t_camera_calibration[2]){small, small}, turns,
		                                                   UT_PIC, UT_PIC);
		set_small_view(h, h->sync, 0);
	}
	for (int p = 0; p < 2; p++) {
		h->turn_pics[p] = U_TYPED_ARRAY_CALLOC(uint8_t, (size_t)UT_PIC * 2 * UT_PIC);
		h->ut_in[p].pixels = h->ut_in[p].full = U_TYPED_ARRAY_CALLOC(uint8_t, (size_t)CAM_W * 2 * CAM_H);
		h->ut_now[p].pixels = h->ut_now[p].full = U_TYPED_ARRAY_CALLOC(uint8_t, (size_t)CAM_W * 2 * CAM_H);
	}
	if (h->ut_enabled) {
		char models_dir[1024] = {0};
		if (u_file_get_hand_tracking_models_dir(models_dir, sizeof(models_dir)) >= 0) {
			h->ut = psvr2_ht_ut_create(models_dir, h->ut_intra_op, h->log_level);
		}
		h->ut_size_kept = h->ut != NULL ? psvr2_hand_size_load() : 0.0f;
		if (h->ut_size_kept > 0.0f) {
			psvr2_ht_ut_start_scale(h->ut, h->ut_size_kept);
			HT_INFO(h, "UmeTrack: the hands' size from last time: %.3f", h->ut_size_kept);
		}
		if (h->ut == NULL) {
			HT_ERROR(h, "UmeTrack didn't start (models in '%s'): Mercury follows the hands", models_dir);
		}
	}
	const char *frames = debug_get_option_psvr2_ht_frames();
	if (frames != NULL && h->ut != NULL) {
		h->ut_frames = fopen(frames, "w");
		if (h->ut_frames == NULL) {
			HT_WARN(h, "PSVR2_RECORD_HT_FRAMES: '%s' can't be written", frames);
		} else {
			fputs("moment_ns,camera,picture,picture_ns,side,direction_known,turn_deg,detector_left,detector_right,left_followed,left_points,"
			      "left_x,left_y,left_half,left_fused,left_result,right_followed,right_points,right_x,right_y,right_half,right_fused,"
			      "right_result\n",
			      h->ut_frames);
		}
	}
	if (os_thread_helper_init(&h->ut_thread) != 0) {
		HT_ERROR(h, "The cameras' thread didn't start: hands are found with the bottom cameras only");
		return;
	}
	if (os_thread_helper_start(&h->ut_thread, ut_thread_run, h) != 0) {
		os_thread_helper_destroy(&h->ut_thread);
		HT_ERROR(h, "The cameras' thread didn't start: hands are found with the bottom cameras only");
		return;
	}
	os_thread_helper_lock(&h->worker); // push_transfer reads it on the USB thread
	h->ut_thread_made = true;
	os_thread_helper_unlock(&h->worker);
	os_mutex_lock(&h->ut_lock);
	h->ut_live = h->ut != NULL && !h->ut_shadow;
	os_mutex_unlock(&h->ut_lock);
	if (h->ut == NULL) {
		os_mutex_lock(&h->cam_lock);
		h->mercury_alone = true;
		os_thread_helper_lock(&h->worker);
		const bool on = h->active;
		os_thread_helper_unlock(&h->worker);
		if (on) {
			psvr2_camera_want(h->head, PSVR2_CAMERA_HANDS, hands_want(h));
		}
		os_mutex_unlock(&h->cam_lock);
	}
	if (h->ut != NULL) {
		HT_INFO(h, "UmeTrack started: %d threads%s", h->ut_intra_op,
		        h->ut_shadow ? "; NOT shown (PSVR2_UMETRACK_SHADOW=1), the hands you see are Mercury's" : ", shown in the headset");
	}
}

/*!
 * UmeTrack gets pictures and hasn't finished one for so long: it doesn't work any more. Until then it's only late, and the hands stay
 * its. Mercury's own 3D hand stood in after 0.25 s, up to 60 cm off, and following the hands itself took more of the processor just
 * when there was too little (2026-12-23: with the PC's cores taken by something else UmeTrack was up to 0.8 s late).
 */
#define UT_STOPPED_NS (1000 * (int64_t)U_TIME_1MS_IN_NS)

//! The hands are UmeTrack's at @p at_ns, also when it's late (ut_lock held).
static bool
ut_is_source(const struct psvr2_hand_tracking *h, int64_t at_ns)
{
	if (!h->ut_live || h->ut_ran_ns == 0) {
		return false;
	}
	return psvr2_ht_result_fresh(at_ns, h->ut_ran_ns) ||
	       (psvr2_ht_result_fresh(at_ns, h->ut_offered_ns) && at_ns - h->ut_ran_ns < UT_STOPPED_NS);
}

/*!
 * A hand from UmeTrack, in the room. False: UmeTrack isn't the source (off, only computing, or no pictures reach it);
 * true with out_value inactive: it is, and doesn't have this hand. @p out_lm: its 21 points (mm). @p out_cameras: those it's from (bits),
 * and none for one that is only held.
 */
static bool
ut_deliver(struct psvr2_hand_tracking *h, int hand, int64_t at_ns, struct xrt_hand_joint_set *out_value, int64_t *out_ns, float out_lm[21][3], unsigned *out_cameras)
{
	os_mutex_lock(&h->ut_lock);
	struct ut_result r = h->ut_result[hand];
	const bool confirmed = h->ut_confirmed_ns[hand] >= r.start_ns;
	const bool source = ut_is_source(h, at_ns);
	os_mutex_unlock(&h->ut_lock);
	if (!source) {
		return false;
	}
	if (!r.tracked || !confirmed || !psvr2_ht_result_fresh(at_ns, r.ns)) {
		out_value->is_active = false;
		return true;
	}
	*out_cameras = r.held ? 0 : r.cameras;
	if (r.held) {
		memcpy(r.lm, r.held_lm, sizeof(r.lm));
	}
	struct xrt_pose move;
	if (room_moved(h, r.ns, os_monotonic_get_ns(), &r.head, &move)) {
		room_move_points(&move, r.lm);
	}
	psvr2_ht_ut_joint_set(r.lm, hand == 1, out_value);
	memcpy(out_lm, r.lm, sizeof(r.lm));
	*out_ns = r.ns;
	return true;
}

/*!
 * A hand from Mercury, in the axes of @p out_cam (in the head): from the pair that has it. False: neither does.
 */
static bool
mercury_deliver(struct psvr2_hand_tracking *h,
                int hand,
                int64_t at_ns,
                struct xrt_hand_joint_set *out_value,
                int64_t *out_ns,
                struct xrt_pose *out_cam)
{
	const enum xrt_input_name name = hand == 1 ? XRT_INPUT_HT_UNOBSTRUCTED_RIGHT : XRT_INPUT_HT_UNOBSTRUCTED_LEFT;
	os_mutex_lock(&h->ut_lock);
	struct t_hand_tracking_async *top = h->top_async;
	const int with = h->alone_pair[hand];
	os_mutex_unlock(&h->ut_lock);
	h->async->get_hand(h->async, name, at_ns, out_value, out_ns);
	*out_cam = h->view_pose[0];
	const bool bottom = out_value->is_active && psvr2_ht_result_fresh(at_ns, *out_ns);
	if (top != NULL && (with == 1 || !bottom)) {
		struct xrt_hand_joint_set set;
		int64_t ns = 0;
		top->get_hand(top, name, at_ns, &set, &ns);
		if (set.is_active && psvr2_ht_result_fresh(at_ns, ns)) {
			*out_value = set;
			*out_ns = ns;
			*out_cam = h->view_pose[2];
			return true;
		}
	}
	return bottom;
}

//! MediaPipe's points in the OpenXR joints.
static const uint8_t k_mp_to_xr[21] = {1, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13, 14, 15, 17, 18, 19, 20, 22, 23, 24, 25};

/*!
 * What Mercury does with one pair's picture when it follows the hands itself (worker thread): each hand in one pair, looked for
 * in both while it's in neither. False: nothing.
 */
static bool
mercury_plan(struct psvr2_hand_tracking *h, int pair, bool all_four, int64_t ts)
{
	struct t_hand_tracking_sync *sync = pair == 1 ? h->top_sync : h->sync;
	if (sync == NULL) {
		return false;
	}
	int with[2] = {-1, -1};
	if (!all_four || h->top_sync == NULL) {
		os_mutex_lock(&h->ut_lock);
		h->alone_pair[0] = h->alone_pair[1] = -1;
		os_mutex_unlock(&h->ut_lock);
		t_hand_tracking_sync_mercury_set_follow(sync, NULL);
		return true;
	}
	struct xrt_hand_joint_set js[2][2];
	bool has[2][2];
	struct xrt_vec3 palm[2]; // in the head
	os_mutex_lock(&h->ut_lock);
	with[0] = h->alone_pair[0], with[1] = h->alone_pair[1];
	os_mutex_unlock(&h->ut_lock);
	for (int hd = 0; hd < 2; hd++) {
		for (int p = 0; p < 2; p++) {
			struct t_hand_tracking_async *async = p == 1 ? h->top_async : h->async;
			int64_t ns = 0;
			async->get_hand(async, hd == 1 ? XRT_INPUT_HT_UNOBSTRUCTED_RIGHT : XRT_INPUT_HT_UNOBSTRUCTED_LEFT, ts, &js[p][hd], &ns);
			has[p][hd] = js[p][hd].is_active && ts - ns < 100 * U_TIME_1MS_IN_NS;
		}
		with[hd] = with[hd] >= 0 && has[with[hd]][hd] ? with[hd] : has[0][hd] ? 0 : has[1][hd] ? 1 : -1;
		if (with[hd] >= 0) {
			struct xrt_pose at;
			math_pose_transform(&h->view_pose[with[hd] * 2], &js[with[hd]][hd].hand_pose.pose, &at);
			math_pose_transform_point(&at, &js[with[hd]][hd].values.hand_joint_set_default[XRT_HAND_JOINT_PALM].relation.pose.position, &palm[hd]);
		}
	}
	bool let_go[2] = {false, false};
	if (with[0] >= 0 && with[1] >= 0 && with[0] != with[1] && m_vec3_len(m_vec3_sub(palm[0], palm[1])) < 0.08f) {
		// One hand, a left one to one pair and a right one to the other: the bottom pair, which sees hands from both cameras, is right.
		const int top = with[0] == 1 ? 0 : 1;
		with[top] = -1;
		let_go[top] = pair == 1;
	}
	os_mutex_lock(&h->ut_lock);
	h->alone_pair[0] = with[0], h->alone_pair[1] = with[1];
	os_mutex_unlock(&h->ut_lock);
	struct t_hand_follow follow[2] = {0};
	bool any = false;
	for (int hd = 0; hd < 2; hd++) {
		follow[hd].search = with[hd] < 0 || with[hd] == pair;
		follow[hd].let_go = let_go[hd];
		any = any || follow[hd].search;
		if (follow[hd].search) {
			continue;
		}
		struct xrt_pose inv, base;
		math_pose_invert(&h->view_pose[pair * 2], &inv);
		math_pose_transform(&h->view_pose[with[hd] * 2], &js[with[hd]][hd].hand_pose.pose, &base);
		math_pose_transform(&inv, &base, &base);
		for (int i = 0; i < 21; i++) {
			math_pose_transform_point(&base, &js[with[hd]][hd].values.hand_joint_set_default[k_mp_to_xr[i]].relation.pose.position,
			                          &follow[hd].points[i]);
		}
		follow[hd].placed = true;
	}
	if (any) {
		t_hand_tracking_sync_mercury_set_follow(sync, follow);
	}
	return any;
}

/*!
 * How well a camera sees a hand for MediaPipe: 0 not at all, else more is better. @p points: how many of the 21 it has. One with part
 * of the palm outside comes after every camera that has it whole: MediaPipe reads most of those too (the user's recording, left
 * hand cut off by the picture's edge: 9 in 10), and UmeTrack is wrong there most.
 */
static float
ut_view_score(const struct psvr2_hand_tracking *h, bool all_four, int cam, const struct xrt_pose *head, const struct xrt_pose room[21], int *points)
{
	const struct ut_lens *l = &h->ut_lens[all_four ? 0 : 1][cam];
	const struct xrt_pose view = {view_look(h, cam, all_four), h->view_pose[cam].position};
	struct xrt_pose at, inv;
	math_pose_transform(head, &view, &at);
	math_pose_invert(&at, &inv);
	const struct xrt_quat turn = turn_between(&view.orientation, &l->pose.orientation);
	const float edge = 0.97f * tanf(view_fov(h, cam / 2, all_four) * (float)M_PI / 360.0f);
	int in = 0;
	bool cut = false;
	float mx = 0, my = 0, mz = 0;
	*points = 0;
	for (int i = 0; i < 21; i++) {
		struct xrt_pose p;
		float u, v;
		math_pose_transform(&inv, &room[i], &p);
		const float x = p.position.x, y = -p.position.y, z = -p.position.z;
		struct xrt_vec3 d;
		math_quat_rotate_vec3(&turn, &p.position, &d);
		const bool ok = z > 0.02f && fabsf(x) < edge * z && fabsf(y) < edge * z && ut_project(l, d.x, -d.y, -d.z, &u, &v);
		cut = cut || (!ok && (i == 0 || i == 5 || i == 9 || i == 13 || i == 17));
		in += ok;
		mx += x, my += y, mz += z;
	}
	*points = in;
	if (cut && in < 8) {
		return 0.0f;
	}
	return (cut ? 1.0f : 36.0f) + (float)in + 10.0f * mz / sqrtf(mx * mx + my * my + mz * mz);
}

//! Keeps MediaPipe's bends of a followed hand for the finger log, and counts where they are UmeTrack's (worker thread).
static void
ut_keep_bends(struct psvr2_hand_tracking *h, int hd, const struct t_hand_gestures *got)
{
	if (!got->valid || !got->joint_features_valid || !got->fit_features_valid || got->follow_off_mm < 0.0f) {
		return;
	}
	float ours[UT_BENDS], theirs[UT_BENDS];
	ut_bends(got->fit_features, ours);
	ut_bends(got->joint_features, theirs);
	os_mutex_lock(&h->ut_lock);
	struct ut_seen *seen = &h->ut_seen[hd];
	if (got->timestamp_ns > seen->read_ns) {
		seen->read_ns = got->timestamp_ns;
		seen->off_mm = got->follow_off_mm;
		memcpy(seen->bend, theirs, sizeof(seen->bend));
		h->ut_work.compared[hd]++;
		h->ut_work.same[hd][0] += fabsf(ours[0] - theirs[0]) < UT_SAME_BEND;
		for (int f = 0; f < 4; f++) {
			h->ut_work.same[hd][1 + f] += fabsf(ours[1 + 2 * f] - theirs[1 + 2 * f]) < UT_SAME_BEND &&
			                              fabsf(ours[2 + 2 * f] - theirs[2 + 2 * f]) < UT_SAME_BEND;
		}
	}
	os_mutex_unlock(&h->ut_lock);
}

/*!
 * What Mercury and MediaPipe do with one pair's picture (worker thread). UmeTrack follows the hands: the detector only looks
 * for a missing one, in every picture of all four cameras, and MediaPipe reads each hand's gestures once, in the camera that
 * sees it best. False: nothing, the picture isn't even unwarped.
 */
static bool
ut_plan(struct psvr2_hand_tracking *h, int pair, bool all_four, int64_t ts)
{
	struct t_hand_tracking_sync *sync = pair == 1 ? h->top_sync : h->sync; // only this thread sets them
	os_mutex_lock(&h->ut_lock);
	const struct ut_result r[2] = {h->ut_result[0], h->ut_result[1]};
	const int64_t ran = h->ut_ran_ns;
	const bool running = ut_is_source(h, ts);
	struct ut_wrong wrong[UT_WRONGS];
	memcpy(wrong, h->ut_wrong, sizeof(wrong));
	os_mutex_unlock(&h->ut_lock);
	struct xrt_pose head;
	if (!running || !ut_head_at(h, ts, &head)) {
		return mercury_plan(h, pair, all_four, ts); // its own hands are the ones shown
	}
	const bool two = all_four && h->top_sync != NULL;
	struct t_hand_follow follow[2] = {0};
	struct ut_work w = {0};
	bool searching = false;
	for (int hd = 0; hd < 2; hd++) {
		struct ut_watch *g = &h->ut_watch[hd];
		// One picture in which UmeTrack wasn't sure isn't a lost hand: its gestures go on.
		// UmeTrack's last picture had it: that it's old means the next one takes long.
		const int64_t most = r[hd].tracked && r[hd].ns == ran ? 200 : 100;
		if (!(r[hd].tracked || r[hd].waiting) || ts - r[hd].ns > most * U_TIME_1MS_IN_NS) {
			g->cam = -1;
			g->sure_ns = 0;
			os_mutex_lock(&h->ut_lock);
			h->ut_chance_ns[hd] = 0;
			os_mutex_unlock(&h->ut_lock);
			follow[hd].search = true;
			follow[hd].any_name = true; // UmeTrack says which one it is
			searching = true;
			continue;
		}
		struct xrt_hand_joint_set set;
		struct xrt_pose room[21];
		psvr2_ht_ut_joint_set(r[hd].lm, hd == 1, &set);
		for (int i = 0; i < 21; i++) {
			math_pose_transform(&set.hand_pose.pose,
			                    &set.values.hand_joint_set_default[k_mp_to_xr[i]].relation.pose, &room[i]);
		}
		if (g->sure_ns == 0) {
			g->sure_ns = ts; // just picked up
			g->cam = -1;
		}
		if (g->start_ns != r[hd].start_ns) {
			g->start_ns = r[hd].start_ns;
			g->agreed = 0;
		}
		bool reads = true; // MediaPipe's models are there
		if (g->cam >= 0) {
			struct t_hand_gestures got = {0};
			const bool on = t_hand_tracking_sync_mercury_get_gestures(g->cam >= 2 ? h->top_sync : h->sync, hd, &got);
			reads = on;
			if (on) {
				ut_keep_bends(h, hd, &got);
			}
			// Of a hand in doubt there's only this: the gestures (valid) are of what the search has.
			const bool here = got.follow_off_mm >= 0.0f && got.follow_off_mm < UT_ON_HAND_MM;
			if (!on || (here && got.timestamp_ns >= g->since_ns)) {
				g->sure_ns = on ? got.timestamp_ns : ts; // without MediaPipe's models there's nothing to wait for
				os_mutex_lock(&h->ut_lock);
				const bool new_one = got.timestamp_ns > h->ut_seen[hd].ns && got.timestamp_ns >= g->start_ns;
				g->agreed += new_one;
				if (!on || g->agreed >= UT_SEEN_NEEDED) {
					h->ut_confirmed_ns[hd] = g->sure_ns;
				}
				h->ut_seen[hd].on += new_one;
				h->ut_seen[hd].ns = got.timestamp_ns;
				os_mutex_unlock(&h->ut_lock);
			}
			if (ts - g->since_ns > 100 * U_TIME_1MS_IN_NS && ts - g->sure_ns > 100 * U_TIME_1MS_IN_NS) {
				g->avoid_ns[g->cam] = ts + 500 * U_TIME_1MS_IN_NS;
			}
		}
		int best = -1;
		float best_score = 0;
		bool whole = false; // as much of it as UmeTrack asks of a picture (k_min_vis): MediaPipe should see a hand there
		for (int c = 0; c < (two ? 4 : 2); c++) {
			int points;
			float score = ut_view_score(h, all_four, c, &head, room, &points);
			whole = whole || points >= UT_WHOLE_POINTS;
			if (score > 0) {
				// One where MediaPipe saw none comes after every other that has some of the hand, also after one with the palm cut.
				score += (c == g->cam ? 3.0f : 0.0f) - (ts < g->avoid_ns[c] ? 60.0f : 0.0f) + 70.0f;
			}
			if (score > best_score) {
				best = c;
				best_score = score;
			}
		}
		if (best != g->cam) {
			g->cam = best;
			g->since_ns = ts;
		}
		os_mutex_lock(&h->ut_lock);
		h->ut_seen[hd].asked = best >= 0 && reads;
		const bool doubted = h->ut_doubt[hd];
		h->ut_chance_ns[hd] = h->ut_chance_ns[hd] > 0 ? h->ut_chance_ns[hd] : whole ? ts : -1;
		os_mutex_unlock(&h->ut_lock);
		if (best >= 0 && best >> 1 == pair) {
			follow[hd].views = 1u << (best & 1);
			w.gestures[best]++;
		}
		struct xrt_pose cam, inv;
		math_pose_transform(&head, &h->view_pose[pair * 2], &cam);
		math_pose_invert(&cam, &inv);
		for (int i = 0; i < 21; i++) {
			struct xrt_pose p;
			math_pose_transform(&inv, &room[i], &p);
			follow[hd].points[i] = p.position;
		}
		follow[hd].placed = true;
		// MediaPipe doesn't see it: the detector looks for it as for a missing one, in case UmeTrack is on something else. MediaPipe goes on.
		if (doubted) {
			follow[hd].search = true;
			searching = true;
		}
	}
	for (int i = 0; i < UT_WRONGS && searching; i++) {
		const bool refused = wrong[i].pair >= 0;
		if (wrong[i].ns == 0 || ts - wrong[i].ns >= (refused ? UT_REFUSED_NS : UT_WRONG_LOOK_NS) || (refused && wrong[i].pair != pair)) {
			continue; // none, or its turn to be looked at again, or not in this pair
		}
		struct xrt_pose cam, inv;
		math_pose_transform(&head, &h->view_pose[pair * 2], &cam);
		math_pose_invert(&cam, &inv);
		struct xrt_vec3 p = {0, 0, 0}; // the middle of what was taken for a hand
		for (int k = 0; k < 21; k++) {
			p.x += wrong[i].lm[k][0] / 21000.0f, p.y += wrong[i].lm[k][1] / 21000.0f, p.z += wrong[i].lm[k][2] / 21000.0f;
		}
		struct xrt_vec3 at;
		math_pose_transform_point(&inv, &p, &at);
		for (int hd = 0; hd < 2; hd++) {
			follow[hd].not_here[follow[hd].not_here_count++] = at;
		}
	}
	// On something that isn't the missing hand: dropped before the next picture is searched.
	os_mutex_lock(&h->ut_lock);
	for (int hd = 0; hd < 2; hd++) {
		follow[hd].let_go = h->ut_drop[pair][hd] && follow[hd].search && !follow[hd].placed;
		h->ut_drop[pair][hd] = false;
	}
	os_mutex_unlock(&h->ut_lock);
	const bool any = searching || follow[0].views != 0 || follow[1].views != 0;
	w.searched[pair] = searching;
	w.skipped[pair] = !any;
	os_mutex_lock(&h->ut_lock);
	h->ut_work.searched[pair] += w.searched[pair];
	h->ut_work.skipped[pair] += w.skipped[pair];
	for (int c = 0; c < 4 && any; c++) {
		h->ut_work.gestures[c] += w.gestures[c];
	}
	os_mutex_unlock(&h->ut_lock);
	if (sync != NULL && any) {
		t_hand_tracking_sync_mercury_set_follow(sync, follow);
	}
	return sync != NULL && any;
}

static void
decode_and_push(struct psvr2_hand_tracking *h, int pair, const uint8_t *transfer, size_t length, int64_t ts)
{
	const bool small = length == USB_CAM_MODE1_XFER_SIZE; // mode 0xa's pairs (UmeTrack)
	const size_t row_bytes = (CAM_STRIDE / 4) * BCDEC_BC4_BLOCK_SIZE;
	struct xrt_frame *out[2] = {NULL, NULL};
	struct view_map *const *maps = h->map[small ? 0 : 1];
	if (maps[pair * 2 + 1] == NULL) {
		return; // four-camera pictures before four_start
	}
	const bool wanted = ut_plan(h, pair, small, ts);
	if (!wanted && small) {
		return;
	}
	// With the room shown passthrough decodes the same pair: once for both (the same pixels, see psvr2_decode_share.c).
	const bool shared = !small && h->shared[0] != NULL && psvr2_decode_shared(PSVR2_DECODE_HANDS);
	if (shared) {
		psvr2_decode_pair(PSVR2_DECODE_HANDS, transfer + CAM_HEADER, h->shared);
	}
	for (int v = 0; v < 2; v++) {
		const uint8_t *src = transfer + CAM_HEADER + (size_t)v * CAM_IMAGE_BYTES;
		uint8_t *dst = h->decoded[v];
		for (int y = 0; shared && y < CAM_H; y++) {
			memcpy(dst + (size_t)y * CAM_W, h->shared[v] + (size_t)y * CAM_STRIDE, CAM_W);
		}
		for (int by = 0; !shared && !small && by < CAM_H / 4; by++) {
			for (int bx = 0; bx < CAM_W / 4; bx++) {
				bcdec_bc4(src + by * row_bytes + bx * BCDEC_BC4_BLOCK_SIZE, dst + (by * 4) * CAM_W + bx * 4,
				          CAM_W, 0);
			}
		}

		// The camera's picture: its first pixel, bytes a row and side.
		const uint8_t *pic = small ? transfer + UT_HEADER + (v ^ (pair == 1 && h->worker_swapped)) * UT_PIC : dst;
		const int stride = small ? UT_PIC * 2 : CAM_W, side = small ? UT_PIC : CAM_W;
		const struct view_map *m = maps[pair * 2 + v];
		out[v] = view_frame_create(maps[pair * 2 + v], pic, stride, side, h->view_lut[pair * 2 + v], ts); // before update_levels changes it
		// The next frame's levels, from every 4th pixel each way of the view.
		uint32_t *vh = h->view_hist[pair * 2 + v];
		for (int y = 0; y < m->n; y += 4) {
			for (int x = 0; x < m->n; x += 4) {
				const size_t i = (size_t)y * m->n + x;
				if (m->x[i] >= 0) {
					const uint8_t val = view_tone(m, i, pic, stride);
					vh[val]++;
					if (v + pair == 0) {
						h->bright_hist[val]++;
					}
				}
			}
		}
		update_levels(h, pair * 2 + v);
	}
	if (pair == 1) {
		os_mutex_lock(&h->pose_lock);
		h->newest_frame_ns = ts;
		os_mutex_unlock(&h->pose_lock);
		xrt_sink_push_frame(&h->top_async->left, out[0]);
		xrt_sink_push_frame(&h->top_async->right, out[1]);
		xrt_frame_reference(&out[0], NULL);
		xrt_frame_reference(&out[1], NULL);
		return;
	}
	log_brightness(h, ts);
	const char *dump = debug_get_option_psvr2_ht_dump();
	if (dump != NULL && !small && h->processed % 30 == 0) {
		view_make(out[0]);
		view_make(out[1]);
		for (int v = 0; v < 2; v++) {
			char path[1024];
			snprintf(path, sizeof(path), "%s/f%05llu_view%d_raw.pgm", dump, (unsigned long long)h->processed, v);
			FILE *f = fopen(path, "wb");
			if (f != NULL) {
				fprintf(f, "P5\n%d %d\n255\n", CAM_W, CAM_H);
				fwrite(h->decoded[v], 1, (size_t)CAM_W * CAM_H, f);
				fclose(f);
			}
			snprintf(path, sizeof(path), "%s/f%05llu_view%d_unwarped.pgm", dump, (unsigned long long)h->processed, v);
			f = fopen(path, "wb");
			if (f != NULL) {
				fprintf(f, "P5\n%d %d\n255\n", out[v]->width, out[v]->height);
				for (uint32_t y = 0; y < out[v]->height; y++) {
					fwrite(out[v]->data + (size_t)y * out[v]->stride, 1, out[v]->width, f);
				}
				fclose(f);
			}
		}
	}
	write_crops(h, out, small, ts);
	if (h->ut_thread_made && !small) {
		// The room is shown (mode 0x10): only the bottom pair comes, UmeTrack goes on with that.
		ut_offer(h, 0, NULL, h->decoded, ts);
	}
	os_mutex_lock(&h->pose_lock);
	h->newest_frame_ns = ts;
	os_mutex_unlock(&h->pose_lock);
	// The async helper runs Mercury on its own thread once it has both views (same timestamp).
	if (wanted) {
		xrt_sink_push_frame(&h->async->left, out[0]);
		xrt_sink_push_frame(&h->async->right, out[1]);
	}
	xrt_frame_reference(&out[0], NULL);
	xrt_frame_reference(&out[1], NULL);
	h->processed++;
}

static void *
worker_thread(void *ptr)
{
	struct psvr2_hand_tracking *h = (struct psvr2_hand_tracking *)ptr;
	U_TRACE_SET_THREAD_NAME("PS VR2 hand tracking");
	os_thread_name_self("PSVR2 hands");
	struct ut_shot *local = NULL;

	os_thread_helper_lock(&h->worker);
	while (os_thread_helper_is_running_locked(&h->worker)) {
		if (!h->have_transfer && !h->have_top && !h->cameras_pending) {
			os_thread_helper_wait_locked(&h->worker);
			continue;
		}
		bool start = h->cameras_pending && h->async == NULL;
		struct t_camera_calibration cams[2];
		struct xrt_pose poses[2];
		if (start) {
			memcpy(cams, h->pending_cams, sizeof(cams));
			memcpy(poses, h->pending_poses, sizeof(poses));
		}
		h->cameras_pending = false;
		// The older one first.
		bool have = h->have_transfer && !(h->have_top && h->top_ns < h->transfer_ns);
		int64_t ts = h->transfer_ns;
		size_t tlen = h->transfer_len;
		if (have) {
			local = h->transfer;
			h->transfer = NULL;
			h->have_transfer = false;
		}
		const bool have_top = h->have_top && !have;
		const bool four = h->ut_cams_valid && !h->four_tried && (h->async != NULL || start);
		const int64_t top_ts = h->top_ns;
		if (have_top) {
			local = h->top;
			h->top = NULL;
			h->have_top = false;
		}
		os_thread_helper_unlock(&h->worker);

		if (start) {
			start_mercury(h, 0, cams, poses);
		}
		if (four && h->async != NULL) {
			os_thread_helper_lock(&h->worker);
			h->four_tried = true;
			os_thread_helper_unlock(&h->worker);
			four_start(h);
			if (h->ut_thread_made) {
				turn_start(h);
			}
		}
		if (h->ut_thread_made) {
			aim_small_pictures(h);
		}
		if (h->ut_thread_made && h->top_async == NULL && !h->top_failed && !h->two_cameras) {
			os_thread_helper_lock(&h->ut_thread);
			const bool known = h->top_known == 2;
			for (int s = 0; s < 2 && known; s++) {
				h->aimed[2 + s] = h->ut_lens[0][2 + s].pose.orientation = top_orientation(h, s);
			}
			h->worker_swapped = h->top_swapped;
			os_thread_helper_unlock(&h->ut_thread);
			if (known) {
				const struct t_camera_calibration small = small_calibration();
				start_mercury(h, 1, (const struct t_camera_calibration[2]){small, small},
				              (const struct xrt_pose[2]){h->ut_lens[0][2].pose, h->ut_lens[0][3].pose});
				h->top_failed = h->top_async == NULL;
			}
		}
		if (have && h->async != NULL) {
			decode_and_push(h, 0, local->data, tlen, ts);
		}
		if (have_top && h->top_async != NULL) {
			decode_and_push(h, 1, local->data, USB_CAM_MODE1_XFER_SIZE, top_ts);
		}
		shot_drop(&local);
		int64_t now = os_monotonic_get_ns();
		if (now - h->last_report_ns > 10 * U_TIME_1S_IN_NS) {
			HT_DEBUG(h, "Hand tracking: %llu frames processed", (unsigned long long)h->processed);
			h->last_report_ns = now;
		}

		os_thread_helper_lock(&h->worker);
	}
	os_thread_helper_unlock(&h->worker);
	return NULL;
}


/*
 *
 * Device.
 *
 */

/*!
 * Smooths one found hand in place (under pose_lock): the palm's pose in the room, then each joint relative to the
 * palm; the result has the filtered palm as the hand pose and the joints relative to it. A query within one display
 * refresh of the last step (or for an older time) gets that result again (several threads ask for each hand, the
 * SteamVR plugin's pose thread every 1 ms; the filter steps forward once per refresh). After a loss up to the hold time the filter carries on from where it was, with its step capped at one
 * 30 Hz frame, so the hand slides to its new place instead of snapping there; after a longer loss it starts afresh.
 */
static void
smooth_hand(struct psvr2_hand_tracking *h, int hand, struct xrt_hand_joint_set *set, int64_t ts, struct xrt_vec3 head)
{
	struct ht_hand_filter *f = &h->filter[hand];
	const int64_t hold_ns = (int64_t)h->prof.hold_ms * U_TIME_1MS_IN_NS;
	/*
	 * Called once per new result (the caller hands repeated and older ones the stored result), so the filter steps
	 * once per camera result. Before (until 2026-12-04) an 11 ms gate on the result's own time stood in for that: two
	 * results arriving less than 11 ms apart returned the previous pose for the new one, which the caller then pushed
	 * into glide under the new time and marked handled, so the new result was lost (a stall, then a jump).
	 */
	if (psvr2_ht_filter_restart(f->last_ns, ts, hold_ns)) {
		memset(f, 0, sizeof(*f));
	}
	float dt = f->last_ns != 0 ? (float)(ts - f->last_ns) / 1e9f : 1.0f / 90.0f;
	dt = fminf(fmaxf(dt, 0.001f), 1.0f / 30.0f);
	f->last_ns = ts;

	const float min_cutoff = h->prof.filter_min_cutoff;
	const float beta_pos = h->prof.filter_beta_pos;
	const float beta_rot = h->prof.filter_beta_rot;

	/*
	 * How far to follow this result, from Mercury's fit error for it (psvr2_ht_fit_trust.h carries the
	 * measured rationale). Only when the error is for this very frame. PSVR2_HT_FIT_TRUST=0: off.
	 */
	float trust = 1.0f;
	if (debug_get_bool_option_psvr2_ht_fit_trust() && h->sync != NULL && f->palm.init) {
		struct t_hand_gestures g;
		memset(&g, 0, sizeof(g));
		if (t_hand_tracking_sync_mercury_get_gestures(h->sync, hand, &g) && g.timestamp_ns == ts) {
			trust = psvr2_ht_fit_trust(g.fit_error, f->palm.speed_pos);
		}
	}
	f->trust = trust;

	// Every joint in the room, then relative to the raw palm.
	struct xrt_pose world[XRT_HAND_JOINT_COUNT];
	for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
		math_pose_transform(&set->hand_pose.pose, &set->values.hand_joint_set_default[j].relation.pose, &world[j]);
	}
	struct xrt_pose palm_inv;
	math_pose_invert(&world[XRT_HAND_JOINT_PALM], &palm_inv);

	const bool palm_fresh = !f->palm.init;
	const struct xrt_vec3 palm_was = f->palm.pos;
	ht_oe_step(&f->palm, &world[XRT_HAND_JOINT_PALM], dt, min_cutoff, beta_pos, beta_rot, trust);
	const float depth = debug_get_float_option_psvr2_ht_depth_filter();
	if (h->prof.mediapipe_fit && depth > 0.0f && !palm_fresh) {
		// The distance from the head with a lower cutoff; sideways as ht_oe_step left it.
		const float cutoff = min_cutoff + beta_pos * f->palm.speed_pos;
		f->palm.pos = psvr2_ht_step_split(palm_was, world[XRT_HAND_JOINT_PALM].position, head,
		                                  ht_oe_alpha(cutoff, dt) * trust, ht_oe_alpha(cutoff * depth, dt) * trust);
	}
	const struct xrt_pose palm = {f->palm.rot, f->palm.pos};
	for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
		struct xrt_pose rel;
		math_pose_transform(&palm_inv, &world[j], &rel);
		ht_oe_step(&f->joint[j], &rel, dt, 2.0f * min_cutoff, beta_pos, beta_rot, trust);
		set->values.hand_joint_set_default[j].relation.pose.position = f->joint[j].pos;
		set->values.hand_joint_set_default[j].relation.pose.orientation = f->joint[j].rot;
	}
	set->hand_pose.pose = palm;
}

//! UmeTrack's hand as it is at @p at_ns, into the place of @p set (under pose_lock).
static void
predicted_hand(const struct psvr2_hand_tracking *h, int hand, int64_t at_ns, struct xrt_hand_joint_set *set)
{
	float lm[21][3];
	if (!psvr2_ht_predict_get(&h->predict[hand], at_ns, lm)) {
		return;
	}
	const enum xrt_space_relation_flags flags = set->hand_pose.relation_flags;
	psvr2_ht_ut_joint_set(lm, hand == 1, set);
	set->hand_pose.relation_flags = flags;
}

/*!
 * Diagnostics (t_hand_diag.h SHOWN): the pose this query returns, what SteamVR draws, at most every 11 ms per hand
 * (under pose_lock).
 */
static void
diag_shown(struct psvr2_hand_tracking *h, int hand, int64_t at_ns, int64_t result_ns, bool held,
           const struct xrt_hand_joint_set *set)
{
	if (!t_hand_diag_on() || !set->is_active || at_ns - h->diag_shown_ns[hand] < 11 * U_TIME_1MS_IN_NS) {
		return;
	}
	h->diag_shown_ns[hand] = at_ns;
	struct t_hand_diag_rec r = {0};
	r.kind = T_HAND_DIAG_SHOWN;
	r.hand = (int8_t)hand;
	r.view = -1;
	r.flags = held ? T_HAND_DIAG_RESULT_HELD : 0;
	r.frame_ns = result_ns;
	r.aux_ns = at_ns;
	struct xrt_pose wrist, tip, knuckle;
	math_pose_transform(&set->hand_pose.pose, &set->values.hand_joint_set_default[XRT_HAND_JOINT_WRIST].relation.pose,
	                    &wrist);
	math_pose_transform(&set->hand_pose.pose,
	                    &set->values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_TIP].relation.pose, &tip);
	math_pose_transform(&set->hand_pose.pose,
	                    &set->values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_PROXIMAL].relation.pose, &knuckle);
	r.a[0] = wrist.position.x, r.a[1] = wrist.position.y, r.a[2] = wrist.position.z;
	r.b[0] = tip.position.x, r.b[1] = tip.position.y, r.b[2] = tip.position.z;
	r.c[0] = knuckle.position.x, r.c[1] = knuckle.position.y, r.c[2] = knuckle.position.z;
	r.q[0] = wrist.orientation.x, r.q[1] = wrist.orientation.y, r.q[2] = wrist.orientation.z;
	r.q[3] = wrist.orientation.w;
	t_hand_diag_put(&r);
}

static xrt_result_t
psvr2_ht_get_hand_tracking(struct xrt_device *xdev,
                           enum xrt_input_name name,
                           int64_t at_timestamp_ns,
                           struct xrt_hand_joint_set *out_value,
                           int64_t *out_timestamp_ns)
{
	struct psvr2_hand_tracking *h = psvr2_ht(xdev);
	if (name != XRT_INPUT_HT_UNOBSTRUCTED_LEFT && name != XRT_INPUT_HT_UNOBSTRUCTED_RIGHT) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&h->base, h->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}
	{
		int64_t now = os_monotonic_get_ns();
		os_mutex_lock(&h->pose_lock);
		if (h->stats_since_ns == 0) {
			h->stats_since_ns = now;
		} else if (now - h->stats_since_ns > 5 * U_TIME_1S_IN_NS) {
			HT_INFO(h,
			        "Hands (5 s): left found %u/%u (+%u held), right found %u/%u (+%u held) queries (%llu frames "
			        "processed); last "
			        "right wrist: head frame %.2f %.2f %.2f m, room %.2f %.2f %.2f m; last left wrist: head "
			        "frame %.2f %.2f %.2f m",
			        h->stats_active[0], h->stats_queries[0], h->stats_held[0], h->stats_active[1],
			        h->stats_queries[1], h->stats_held[1], (unsigned long long)h->processed, h->stats_wrist_head[1].x, h->stats_wrist_head[1].y,
			        h->stats_wrist_head[1].z, h->stats_wrist_world[1].x, h->stats_wrist_world[1].y,
			        h->stats_wrist_world[1].z, h->stats_wrist_head[0].x, h->stats_wrist_head[0].y,
			        h->stats_wrist_head[0].z);
			/*
			 * Why each hand was or wasn't tracked over the same 5 s, per camera frame (Mercury's own reasons): a hand
			 * seen and rejected (keypoint, with the keypoint model's best score) vs never found (not detected).
			 */
			for (int k4 = 0; k4 < 4; k4++) {
				const int hd = k4 & 1;
				struct t_hand_tracking_sync *sync = k4 < 2 ? h->sync : h->top_sync;
				const char *cams = k4 < 2 ? "bottom" : "top";
				struct t_hand_loss_stats ls;
				if (sync == NULL || !t_hand_tracking_sync_mercury_take_loss_stats(sync, hd, &ls) || ls.frames == 0) {
					continue;
				}
				const double k = 100.0 / ls.frames;
				HT_INFO(h,
				        "%s hand, %s cameras (5 s, %u frames): tracked %.0f%%; not tracked: not detected %.0f%%, rejected by "
				        "the keypoint model %.0f%% (its best score <0.90: %u, 0.90-0.96: %u, 0.96-0.98: %u, "
				        ">=0.98: %u frames), left the views %.0f%%, outside the views %.0f%%, reprojection %.0f%%, "
				        "too far %.0f%%, hands overlapping %.0f%%, other %.0f%%; MediaPipe rejected %u views",
				        hd ? "Right" : "Left", cams, ls.frames, ls.tracked * k, ls.not_detected * k, ls.keypoint * k,
				        ls.keypoint_score[0], ls.keypoint_score[1], ls.keypoint_score[2], ls.keypoint_score[3],
				        ls.no_region * k, ls.outside_view * k, ls.reprojection * k, ls.too_far * k, ls.overlap * k,
				        ls.other * k, ls.mediapipe_rejected_views);
				// By time, not frames (frames with a hand to search for take longer), and where the search stood.
				const uint32_t miss = ls.frames > ls.tracked ? ls.frames - ls.tracked : 1;
				HT_INFO(h,
				        "%s hand by time, %s cameras: tracked %.1f%% of %.1f s; found again %u times, longest missing %.2f s; "
				        "dropped as not a hand %u times; refused for overlapping the other hand %u frames; both hands in one place %u frames; "
				        "detector's best score while missing: not searched %.0f%%, <=0.3 %.0f%%, 0.3-0.55 %.0f%%, "
				        ">=0.55 %.0f%%; result age mean %.0f ms, max %.0f ms",
				        hd ? "Right" : "Left", cams, ls.time_ns > 0 ? 100.0 * ls.tracked_ns / ls.time_ns : 0.0,
				        ls.time_ns / 1e9, ls.acquired, ls.longest_missing_ns / 1e9, ls.not_a_hand, ls.refused, ls.same_place,
				        100.0 * ls.detector_score[0] / miss, 100.0 * ls.detector_score[1] / miss,
				        100.0 * ls.detector_score[2] / miss, 100.0 * ls.detector_score[3] / miss,
				        h->age_count[hd] > 0 ? h->age_sum_ns[hd] / 1e6 / h->age_count[hd] : 0.0,
				        h->age_max_ns[hd] / 1e6);
			}
			for (int hd = 0; hd < 2; hd++) {
				h->age_sum_ns[hd] = h->age_max_ns[hd] = 0;
				h->age_count[hd] = 0;
			}
			memset(h->stats_queries, 0, sizeof(h->stats_queries));
			memset(h->stats_active, 0, sizeof(h->stats_active));
			memset(h->stats_held, 0, sizeof(h->stats_held));
			h->stats_since_ns = now;
		}
		os_mutex_unlock(&h->pose_lock);
	}
	os_thread_helper_lock(&h->worker);
	const bool active = h->active;
	os_thread_helper_unlock(&h->worker);
	if (!h->running || !active) {
		memset(out_value, 0, sizeof(*out_value));
		out_value->is_active = false;
		*out_timestamp_ns = at_timestamp_ns;
		return XRT_SUCCESS;
	}

	int hand = name == XRT_INPUT_HT_UNOBSTRUCTED_RIGHT ? 1 : 0;
	// Asked for the moment it will be seen: that's no reason to call a result old, or a lost hand gone, sooner.
	const int64_t real_ns = os_monotonic_get_ns(), age_at_ns = at_timestamp_ns < real_ns ? at_timestamp_ns : real_ns;
	room_follow(h, hand);
	float ut_lm[21][3];
	unsigned ut_cameras = 0;
	const bool from_ut = ut_deliver(h, hand, age_at_ns, out_value, out_timestamp_ns, ut_lm, &ut_cameras);
	struct xrt_pose cam_in_head = XRT_POSE_IDENTITY;
	if (!from_ut) {
		out_value->is_active = mercury_deliver(h, hand, age_at_ns, out_value, out_timestamp_ns, &cam_in_head);
	}
	// The async helper keeps its last result: when frames stop, that hand would stay valid where it was.
	if (out_value->is_active && !psvr2_ht_result_fresh(age_at_ns, *out_timestamp_ns)) {
		out_value->is_active = false;
	}
	os_mutex_lock(&h->pose_lock);
	if (out_value->is_active && *out_timestamp_ns != h->age_seen_ns[hand]) {
		h->age_seen_ns[hand] = *out_timestamp_ns;
		const int64_t age = os_monotonic_get_ns() - *out_timestamp_ns;
		h->age_sum_ns[hand] += age;
		h->age_max_ns[hand] = age > h->age_max_ns[hand] ? age : h->age_max_ns[hand];
		h->age_count[hand]++;
	}
	os_mutex_unlock(&h->pose_lock);
	if (!out_value->is_active) {
		const int64_t hold_ns = (int64_t)h->prof.hold_ms * U_TIME_1MS_IN_NS;
		os_mutex_lock(&h->pose_lock);
		h->stats_queries[hand]++;
		const bool hold = psvr2_ht_hold(hold_ns, h->last_found_ns[hand], age_at_ns);
		if (hold) {
			// The last found hand, where it was in the room, stands in for a moment (no velocity: it stays put).
			*out_value = h->last_found[hand];
			if (h->predicted[hand]) {
				predicted_hand(h, hand, at_timestamp_ns, out_value);
			} else if (debug_get_bool_option_psvr2_ht_glide()) {
				psvr2_ht_glide_get(&h->glide[hand], at_timestamp_ns, 0, out_value);
			}
			*out_timestamp_ns = at_timestamp_ns;
			h->stats_held[hand]++;
			if (!h->diag_holding[hand] && t_hand_diag_on()) {
				struct t_hand_diag_rec r = {0};
				r.kind = T_HAND_DIAG_RESULT;
				r.hand = (int8_t)hand;
				r.view = -1;
				r.flags = T_HAND_DIAG_RESULT_HELD;
				r.frame_ns = h->last_found_ns[hand];
				r.aux_ns = at_timestamp_ns;
				t_hand_diag_put(&r);
			}
			h->diag_holding[hand] = true;
			diag_shown(h, hand, at_timestamp_ns, h->last_found_ns[hand], true, out_value);
		}
		os_mutex_unlock(&h->pose_lock);
		return XRT_SUCCESS;
	}

	// Mercury's joints are in its pair's first camera (OpenXR camera axes): placed with the head pose at that time.
	struct xrt_space_relation head = XRT_SPACE_RELATION_ZERO;
	xrt_result_t xret = xrt_device_get_tracked_pose(h->head, XRT_INPUT_GENERIC_HEAD_POSE, *out_timestamp_ns, &head);
	if (xret != XRT_SUCCESS || (head.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) == 0) {
		out_value->is_active = false;
		return XRT_SUCCESS;
	}
	struct xrt_pose cam_in_world, hand_in_world;
	math_pose_transform(&head.pose, &cam_in_head, &cam_in_world);
	math_pose_transform(&cam_in_world, &out_value->hand_pose.pose, &hand_in_world);
	if (from_ut) {
		hand_in_world = out_value->hand_pose.pose; // already in the room
	}
	out_value->hand_pose.pose = hand_in_world;

	{
		// Status: the last wrist position in the room and in the head frame, and the found ratio per hand.
		const struct xrt_pose *wrist = &out_value->values.hand_joint_set_default[XRT_HAND_JOINT_WRIST].relation.pose;
		struct xrt_pose in_world, head_inv, in_head;
		math_pose_transform(&hand_in_world, wrist, &in_world);
		math_pose_invert(&head.pose, &head_inv);
		math_pose_transform(&head_inv, &in_world, &in_head);
		os_mutex_lock(&h->pose_lock);
		h->stats_queries[hand]++;
		h->stats_active[hand]++;
		h->stats_wrist_head[hand] = in_head.position;
		h->stats_wrist_world[hand] = in_world.position;
		os_mutex_unlock(&h->pose_lock);
	}
	out_value->hand_pose.linear_velocity = (struct xrt_vec3)XRT_VEC3_ZERO;
	out_value->hand_pose.angular_velocity = (struct xrt_vec3)XRT_VEC3_ZERO;
	out_value->hand_pose.relation_flags =
	    (enum xrt_space_relation_flags)(out_value->hand_pose.relation_flags & head.relation_flags &
	                                    (XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	                                     XRT_SPACE_RELATION_POSITION_VALID_BIT |
	                                     XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
	                                     XRT_SPACE_RELATION_POSITION_TRACKED_BIT));
	os_mutex_lock(&h->pose_lock);
	if (h->last_found_ns[hand] != 0 && *out_timestamp_ns <= h->last_found_ns[hand]) {
		/*
		 * A result already handled (several threads ask for each hand, the SteamVR plugin's pose thread every 1 ms)
		 * or an older one, read before another thread stored a newer one: the stored result stands, its time too.
		 * Before (until 2026-12-04) the older one set the stored time back and, without the filter, its pose too.
		 */
		const bool older = *out_timestamp_ns < h->last_found_ns[hand];
		*out_value = h->last_found[hand];
		*out_timestamp_ns = h->last_found_ns[hand];
		if (h->predicted[hand]) {
			predicted_hand(h, hand, at_timestamp_ns, out_value);
		} else if (debug_get_bool_option_psvr2_ht_glide()) {
			psvr2_ht_glide_get(&h->glide[hand], at_timestamp_ns,
			                   (int64_t)(debug_get_float_option_psvr2_ht_lead_ms() * 1e6f), out_value);
		}
		h->diag_holding[hand] = false;
		if (older && t_hand_diag_on()) {
			struct t_hand_diag_rec r = {0};
			r.kind = T_HAND_DIAG_RESULT;
			r.hand = (int8_t)hand;
			r.view = -1;
			r.flags = T_HAND_DIAG_RESULT_OLDER;
			r.frame_ns = *out_timestamp_ns;
			r.aux_ns = at_timestamp_ns;
			t_hand_diag_put(&r);
		}
		diag_shown(h, hand, at_timestamp_ns, *out_timestamp_ns, false, out_value);
		os_mutex_unlock(&h->pose_lock);
		return XRT_SUCCESS;
	}
	h->predicted[hand] = from_ut && h->prof.filter;
	if (h->predicted[hand]) {
		psvr2_ht_predict_push(&h->predict[hand], ut_lm, ut_cameras, *out_timestamp_ns, at_timestamp_ns);
		predicted_hand(h, hand, at_timestamp_ns, out_value);
	} else if (h->prof.filter) {
		smooth_hand(h, hand, out_value, *out_timestamp_ns, head.pose.position);
	}
	const bool new_result = *out_timestamp_ns != h->last_found_ns[hand];
	h->last_found[hand] = *out_value;
	if (!h->predicted[hand] && debug_get_bool_option_psvr2_ht_glide()) {
		if (new_result) {
			psvr2_ht_glide_push(&h->glide[hand], out_value, *out_timestamp_ns, at_timestamp_ns);
		}
		const int64_t lead_ns = (int64_t)(debug_get_float_option_psvr2_ht_lead_ms() * 1e6f);
		psvr2_ht_glide_get(&h->glide[hand], at_timestamp_ns, lead_ns, out_value);
	}
	h->last_found_ns[hand] = *out_timestamp_ns;
	h->found_head[hand] = head.pose;
	h->diag_holding[hand] = false;
	if (new_result && t_hand_diag_on()) {
		// The result as published: wrist and index tip in the room after filter and glide (t_hand_diag.h RESULT).
		struct t_hand_diag_rec r = {0};
		r.kind = T_HAND_DIAG_RESULT;
		r.hand = (int8_t)hand;
		r.view = -1;
		r.flags = 0;
		r.frame_ns = *out_timestamp_ns;
		r.aux_ns = at_timestamp_ns;
		struct xrt_pose wrist, tip;
		math_pose_transform(&out_value->hand_pose.pose,
		                    &out_value->values.hand_joint_set_default[XRT_HAND_JOINT_WRIST].relation.pose, &wrist);
		math_pose_transform(&out_value->hand_pose.pose,
		                    &out_value->values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_TIP].relation.pose, &tip);
		r.a[0] = wrist.position.x, r.a[1] = wrist.position.y, r.a[2] = wrist.position.z;
		r.b[0] = tip.position.x, r.b[1] = tip.position.y, r.b[2] = tip.position.z;
		struct xrt_pose knuckle;
		math_pose_transform(&out_value->hand_pose.pose,
		                    &out_value->values.hand_joint_set_default[XRT_HAND_JOINT_INDEX_PROXIMAL].relation.pose,
		                    &knuckle);
		r.c[0] = knuckle.position.x, r.c[1] = knuckle.position.y, r.c[2] = knuckle.position.z;
		r.q[0] = wrist.orientation.x, r.q[1] = wrist.orientation.y, r.q[2] = wrist.orientation.z;
		r.q[3] = wrist.orientation.w;
		r.f[0] = (float)((double)(os_monotonic_get_ns() - *out_timestamp_ns) / 1e6);
		r.f[1] = h->prof.filter ? h->filter[hand].trust : 1.0f; // how far the filter followed this result
		t_hand_diag_put(&r);
	}
	diag_shown(h, hand, at_timestamp_ns, *out_timestamp_ns, false, out_value);
	os_mutex_unlock(&h->pose_lock);
	return XRT_SUCCESS;
}

const char *
psvr2_hand_tracking_get_profile(struct xrt_device *ht)
{
	if (ht == NULL) {
		return NULL;
	}
	struct psvr2_hand_tracking *h = psvr2_ht(ht);
	os_mutex_lock(&h->pose_lock);
	const bool running = h->sync != NULL;
	os_mutex_unlock(&h->pose_lock);
	return running ? h->prof.name : NULL;
}

/*!
 * MediaPipe loses a hand that is half out of the picture or blurred for some tenths of a second, UmeTrack hardly ever: a pinch
 * ended there, or was missed. For so long the gestures go on with what UmeTrack's 3D hand shows. (2026-12-22, the user's own
 * recording: thumb to index 0.05 to 0.13 palm widths in pinches with no reading at all.)
 */
#define UT_BRIDGE_NS (500 * (int64_t)U_TIME_1MS_IN_NS)

//! @p out: MediaPipe's reading (or none) in, what the gestures go by out.
static void
ut_bridge(struct psvr2_hand_tracking *h, int hand, int64_t newest, struct t_hand_gestures *out)
{
	os_mutex_lock(&h->ut_lock);
	const struct ut_result r = h->ut_result[hand];
	const bool confirmed = h->ut_confirmed_ns[hand] >= r.start_ns;
	struct t_hand_gestures *read = &h->gest_read[hand], *last = &h->gest_out[hand];
	if (out->valid) {
		*read = *out;
		if (last->bridged && out->timestamp_ns <= last->timestamp_ns && newest - last->timestamp_ns <= 100 * U_TIME_1MS_IN_NS) {
			*out = *last; // UmeTrack is a picture or two ahead: time doesn't go back
		}
	} else if (h->ut_live && r.tracked && confirmed && newest - r.ns <= 100 * U_TIME_1MS_IN_NS && read->valid &&
	           read->timestamp_ns >= r.start_ns && r.ns - read->timestamp_ns <= UT_BRIDGE_NS) {
		struct t_hand_gestures g = {0};
		g.confidence = read->confidence;
		g.pinch_distance_normalized = read->pinch_distance_normalized;
		g.extended_mask = read->extended_mask;
		g.bridged = true;
		g.fit_error = -1.0f;
		g.timestamp_ns = r.ns > read->timestamp_ns ? r.ns : read->timestamp_ns;
		g.valid = psvr2_ht_ut_gestures(r.lm, &g);
		if (g.valid) {
			*out = g;
		}
	}
	*last = *out;
	os_mutex_unlock(&h->ut_lock);
}

bool
psvr2_hand_tracking_get_gestures(struct xrt_device *ht, int hand, struct t_hand_gestures *out)
{
	memset(out, 0, sizeof(*out));
	if (ht == NULL || hand < 0 || hand > 1) {
		return false;
	}
	struct psvr2_hand_tracking *h = psvr2_ht(ht);
	// Mercury is read under pose_lock: destroy clears h->sync under it before Mercury goes away.
	os_mutex_lock(&h->pose_lock);
	const bool have = h->sync != NULL && t_hand_tracking_sync_mercury_get_gestures(h->sync, hand, out);
	struct t_hand_gestures top;
	if (have && h->top_sync != NULL && t_hand_tracking_sync_mercury_get_gestures(h->top_sync, hand, &top) && top.valid &&
	    (!out->valid || top.timestamp_ns > out->timestamp_ns)) {
		*out = top; // the camera that sees this hand best is a top one now
	}
	const int64_t newest = h->newest_frame_ns;
	/*
	 * One result without the hand isn't a hand let go: a pinch held through it stays one. Before, the gesture ended at once
	 * and began again with the next result (a dropped object, a second click) while the hand's pose was held.
	 */
	const bool found = h->last_found_ns[hand] != 0 && newest - h->last_found_ns[hand] <= 100 * U_TIME_1MS_IN_NS;
	os_mutex_unlock(&h->pose_lock);
	if (!have) {
		return false;
	}
	os_thread_helper_lock(&h->worker);
	const bool active = h->active && h->running;
	os_thread_helper_unlock(&h->worker);
	// Only for a hand found just now (not lost), measured on a recent frame: Mercury runs a frame or two behind
	// the newest camera frame; older than 100 ms means it fell behind or the hand's result is old.
	const bool fresh = newest != 0 && out->timestamp_ns != 0 && newest - out->timestamp_ns <= 100 * U_TIME_1MS_IN_NS;
	out->valid = out->valid && active && found && fresh;
	if (active && found) {
		ut_bridge(h, hand, newest, out);
	}
	return true;
}

void
psvr2_hand_tracking_stop(struct xrt_device *xdev)
{
	struct psvr2_hand_tracking *h = psvr2_ht(xdev);
	if (h->stopped) {
		return;
	}
	h->stopped = true;
	os_thread_helper_stop_and_wait(&h->worker);
	h->running = false;
	if (h->ut_thread_made) {
		os_thread_helper_stop_and_wait(&h->ut_thread); // it hands turn_thread pictures
	}
	if (h->turn_thread_made) {
		os_thread_helper_stop_and_wait(&h->turn_thread);
	}
}

static void
psvr2_ht_destroy(struct xrt_device *xdev)
{
	struct psvr2_hand_tracking *h = psvr2_ht(xdev);

	psvr2_hand_tracking_stop(xdev);
	if (h->turn_thread_made) {
		os_thread_helper_destroy(&h->turn_thread); // it takes the worker's and ut_thread's locks
	}
	os_thread_helper_destroy(&h->worker);
	if (h->ut_thread_made) {
		h->ut_thread_made = false;
		os_thread_helper_destroy(&h->ut_thread); // before Mercury goes: it asks it for hands
	}
	// UmeTrack: stop the backend and free its buffers (the worker is joined, so nothing uses them now).
	if (h->ut != NULL) {
		psvr2_ht_ut_destroy(h->ut);
		h->ut = NULL;
	}
	if (h->ut_frames != NULL) {
		fclose(h->ut_frames);
		h->ut_frames = NULL;
	}
	for (int p = 0; p < 2; p++) {
		free(h->ut_in[p].full);
		free(h->ut_now[p].full);
	}
	os_mutex_lock(&h->pose_lock);
	h->sync = h->top_sync = NULL; // no gesture reads from here on
	os_mutex_unlock(&h->pose_lock);
	xrt_frame_context_destroy_nodes(&h->xfctx); // the async helper and Mercury
	t_hand_diag_stop(); // saves a failure window still being collected
	if (h->crops != NULL) {
		fclose(h->crops);
		h->crops = NULL;
	}
	os_mutex_destroy(&h->pose_lock);
	os_mutex_destroy(&h->ut_lock);
	os_mutex_destroy(&h->cam_lock);
	HT_INFO(h, "Hand tracking stopped: %llu of %llu offered frames processed", (unsigned long long)h->processed,
	        (unsigned long long)h->offered);
	for (int v = 0; v < 8; v++) {
		view_map_drop(&h->map[v / 4][v % 4]);
	}
	free(h->turn_pics[0]);
	free(h->turn_pics[1]);
	free(h->bot_full);
	free(h->bot_small);
	for (int v = 0; v < 2; v++) {
		free(h->decoded[v]);
		free(h->shared[v]);
	}
	free(h->shots);
	u_device_free(&h->base);
}

struct xrt_device *
psvr2_hand_tracking_create(struct xrt_device *head)
{
	struct psvr2_hand_tracking *h =
	    U_DEVICE_ALLOCATE(struct psvr2_hand_tracking, U_DEVICE_ALLOC_NO_FLAGS, 2, 0);
	if (h == NULL) {
		return NULL;
	}
	h->log_level = debug_get_log_option_psvr2_ht_log();
	char ut_models[1024] = {0};
	const bool ut_have = u_file_get_hand_tracking_models_dir(ut_models, sizeof(ut_models)) >= 0 &&
	                     psvr2_ht_ut_models_present(ut_models);
	h->ut_enabled = ut_have && env_on_default("PSVR2_UMETRACK", true);
	if (!ut_have) {
		HT_INFO(h, "UmeTrack's models aren't all in '%s': Mercury alone", ut_models);
	}
	h->ut_step = debug_get_num_option("PSVR2_HAND_RATE", 60) == 30 ? 2 : 1;
	h->two_cameras = debug_get_num_option("PSVR2_HAND_CAMERAS", 4) == 2;
	HT_INFO(h, "Hands are looked for with %s (PSVR2_HAND_CAMERAS)", h->two_cameras ? "the 2 bottom cameras" : "the 2 bottom cameras, and all 4 when needed");
	if (h->ut_enabled) {
		HT_INFO(h, "Hands are followed %d times a second (PSVR2_HAND_RATE)", 60 / h->ut_step);
	}
	h->ut_shadow = env_on("PSVR2_UMETRACK_SHADOW");
	h->mercury_alone = !h->ut_enabled || h->ut_shadow;
	h->ut_intra_op = (int)env_float("PSVR2_UMETRACK_INTRA_OP", 2.0f);
	/*
	 * Pinch thresholds for the emulated controllers (ht_ctrl_emu reads them once, after this). Its 20/40 mm press/
	 * release fired once in a 40 s run with several pinches: Mercury's fingertips on these cameras close to 19-35 mm
	 * (right) and 38-47 mm (left) in a pinch, 60-90 mm relaxed. 40/55 mm caught 6 right and 2 left pinches on the
	 * recording. An explicit setting wins.
	 */
	setenv("CEMU_PINCH_ON_MM", "40", 0);
	setenv("CEMU_PINCH_OFF_MM", "55", 0);
	h->bottom_look[0] = h->bottom_look[1] = (struct xrt_quat)XRT_QUAT_IDENTITY;
	h->head = head;
	// Same space as the head: hands are placed with the head pose.
	h->base.tracking_origin = head->tracking_origin;

	h->base.update_inputs = u_device_noop_update_inputs;
	h->base.get_hand_tracking = psvr2_ht_get_hand_tracking;
	h->base.destroy = psvr2_ht_destroy;
	snprintf(h->base.str, XRT_DEVICE_NAME_LEN, "PS VR2 Hand Tracking");
	snprintf(h->base.serial, XRT_DEVICE_NAME_LEN, "PS VR2 Hand Tracking");
	h->base.inputs[0].name = XRT_INPUT_HT_UNOBSTRUCTED_LEFT;
	h->base.inputs[1].name = XRT_INPUT_HT_UNOBSTRUCTED_RIGHT;
	h->base.name = XRT_DEVICE_HAND_TRACKER;
	h->base.device_type = XRT_DEVICE_TYPE_HAND_TRACKER;
	h->base.supported.orientation_tracking = true;
	h->base.supported.position_tracking = true;
	h->base.supported.hand_tracking = true;

	h->shots = U_TYPED_ARRAY_CALLOC(struct ut_shot, UT_SHOTS);
	h->ut_watch[0].cam = h->ut_watch[1].cam = -1;
	h->alone_pair[0] = h->alone_pair[1] = -1;
	struct os_mutex *locks[3] = {&h->pose_lock, &h->ut_lock, &h->cam_lock};
	int made = 0;
	while (made < 3 && os_mutex_init(locks[made]) == 0) {
		made++;
	}
	const bool worker = made == 3 && h->shots != NULL && os_thread_helper_init(&h->worker) == 0;
	if (!worker || os_thread_helper_start(&h->worker, worker_thread, h) != 0) {
		HT_ERROR(h, "Hand tracking couldn't start its thread");
		if (worker) {
			os_thread_helper_destroy(&h->worker);
		}
		while (made > 0) {
			os_mutex_destroy(locks[--made]);
		}
		free(h->shots);
		u_device_free(&h->base);
		return NULL;
	}
	HT_INFO(h, "Hand tracking device created; waiting for the camera calibration");
	return &h->base;
}

void
psvr2_hand_tracking_set_cameras(struct xrt_device *xdev,
                                const struct t_camera_calibration cams[2],
                                const struct xrt_pose cam_in_head[2])
{
	struct psvr2_hand_tracking *h = psvr2_ht(xdev);
	os_thread_helper_lock(&h->worker);
	memcpy(h->pending_cams, cams, sizeof(h->pending_cams));
	memcpy(h->pending_poses, cam_in_head, sizeof(h->pending_poses));
	h->cameras_pending = true;
	os_thread_helper_signal_locked(&h->worker);
	os_thread_helper_unlock(&h->worker);
}

void
psvr2_hand_tracking_set_all_cameras(struct xrt_device *xdev,
                                    const struct t_camera_calibration cams[4],
                                    const struct xrt_pose cam_in_head[4],
                                    const struct xrt_quat *straight)
{
	struct psvr2_hand_tracking *h = psvr2_ht(xdev);
	os_thread_helper_lock(&h->worker);
	if (h->four_tried) {
		// Handed over again with each change of the camera mode; the same from the same headset, and the threads read it.
		if (memcmp(h->ut_pose, cam_in_head, sizeof(h->ut_pose)) != 0) {
			HT_WARN(h, "The headset's cameras are elsewhere now than at the start: used from the next start on");
		}
		os_thread_helper_unlock(&h->worker);
		return;
	}
	memcpy(h->ut_cal, cams, sizeof(h->ut_cal));
	memcpy(h->ut_pose, cam_in_head, sizeof(h->ut_pose));
	h->ut_straight = *straight;
	h->ut_cams_valid = true;
	h->cameras_pending = true; // wake the worker so it can start UmeTrack once Mercury is up
	os_thread_helper_signal_locked(&h->worker);
	os_thread_helper_unlock(&h->worker);
}

void
psvr2_hand_tracking_push_transfer(struct xrt_device *xdev, const uint8_t *data, size_t length, int64_t timestamp_ns)
{
	struct psvr2_hand_tracking *h = psvr2_ht(xdev);
	const bool small = length == USB_CAM_MODE1_XFER_SIZE; // mode 0xa: all four cameras, two at a time
	if ((length != CAM_TRANSFER_BYTES && !small) || !h->running) {
		return;
	}
	os_thread_helper_lock(&h->worker);
	if (!h->active) {
		// The frames are someone else's (Room View): no hands wanted now, no work.
		os_thread_helper_unlock(&h->worker);
		return;
	}
	// One copy (~1 MB), for everyone who reads it. Under the lock, but nobody holds that for long.
	struct ut_shot *shot = shot_take(h);
	if (shot == NULL) {
		os_thread_helper_unlock(&h->worker);
		return;
	}
	memcpy(shot->data, data, length);
	if (small) {
		const bool ut = h->ut_thread_made;
		const int pair = psvr2_small_is_top(data) ? 1 : 0;
		if (h->ut_headers < 12) {
			// Which byte tells the pairs apart isn't confirmed on every headset: the first headers, in the log.
			char hex[64 * 2 + 1];
			for (int i = 0; i < 64; i++) {
				snprintf(hex + i * 2, 3, "%02x", data[i]);
			}
			h->ut_headers++;
			HT_INFO(h, "Four cameras: picture header %u, taken for the %s pair: %s", h->ut_headers, pair ? "top" : "bottom", hex);
		}
		if (ut) {
			ut_offer(h, pair, shot, NULL, timestamp_ns);
		}
		if (pair == 1) {
			// The newest: one the worker hasn't got to is out of date.
			shot_drop(&h->top);
			h->top = shot;
			h->top_ns = timestamp_ns;
			h->have_top = true;
			os_thread_helper_signal_locked(&h->worker);
			os_thread_helper_unlock(&h->worker);
			return;
		}
	}
	h->offered++;
	const bool taken = !h->have_transfer; // else it takes the place of one the worker hasn't got to: the newest counts
	shot_drop(&h->transfer);
	h->transfer = shot;
	h->transfer_ns = timestamp_ns;
	h->transfer_len = length;
	h->have_transfer = true;
	h->taken += taken;
	os_thread_helper_signal_locked(&h->worker);
	os_thread_helper_unlock(&h->worker);
	if (t_hand_diag_on()) {
		// Arrival and the headset's exposure stamp (header u32 at 8, us), taken or dropped (t_hand_diag.h CAPTURE).
		uint32_t vts_us;
		memcpy(&vts_us, (const uint8_t *)data + 8, sizeof(vts_us));
		struct t_hand_diag_rec r = {0};
		r.kind = T_HAND_DIAG_CAPTURE;
		r.hand = -1;
		r.view = -1;
		r.flags = taken ? T_HAND_DIAG_CAPTURE_TAKEN : 0;
		r.frame_ns = timestamp_ns;
		r.aux_ns = (int64_t)le32toh(vts_us) * 1000;
		t_hand_diag_put(&r);
	}
}

void
psvr2_hand_tracking_set_active(struct xrt_device *xdev, bool active)
{
	struct psvr2_hand_tracking *h = psvr2_ht(xdev);
	os_mutex_lock(&h->cam_lock);
	os_thread_helper_lock(&h->worker);
	const bool changed = h->active != active;
	h->active = active;
	os_thread_helper_unlock(&h->worker);
	if (!changed) {
		os_mutex_unlock(&h->cam_lock);
		return;
	}
	memset(&h->choice, 0, sizeof(h->choice));
	const bool all = hands_want(h) == PSVR2_CAMERA_WANT_ALL;
	psvr2_camera_want(h->head, PSVR2_CAMERA_HANDS, active ? hands_want(h) : PSVR2_CAMERA_WANT_NONE);
	os_mutex_unlock(&h->cam_lock);
	HT_INFO(h, "Hand tracking %s",
	        !active          ? "off (both controllers are on)"
	        : h->two_cameras ? "on (a controller is off): the 2 bottom cameras"
	        : all            ? "on (a controller is off): all four cameras"
	                         : "on (a controller is off): the bottom cameras at full size, the top ones for a hand up and to the side");
}
