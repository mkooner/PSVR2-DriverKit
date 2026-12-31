// Copyright 2020-2021, Collabora, Ltd.
// Copyright 2023, Jan Schmidt
// Copyright 2024, Joel Valenciano
// Copyright 2025, Beyley Cardellio
// Copyright 2026, Conner Bondurant
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PSVR2 HMD device
 *
 * @author Jan Schmidt <jan@centricular.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @author Joel Valenciano <joelv1907@gmail.com>
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @author Conner Bondurant <conner.bondurant@triptych.me>
 * @ingroup drv_psvr2
 */

#include "tracking/t_time_sync.h"
#include "util/u_startup_log.h"
#include "xrt/xrt_device.h"
#include "xrt/xrt_prober.h"
#include "xrt/xrt_tracking.h"
#include "xrt/xrt_defines.h"

#include "os/os_threading.h"
#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_clock_tracking.h"
#include "math/m_mathinclude.h"
#include "math/m_relation_history.h"
#include "math/m_vec3.h"
#include "math/m_space.h"

#include "tracking/t_dead_reckoning.h"
#include "tracking/t_constellation.h"

#include "util/u_misc.h"
#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_distortion_mesh.h"
#include "util/u_frame.h"
#include "util/u_logging.h"
#include "util/u_sink.h"
#include "util/u_time.h"
#include "util/u_trace_marker.h"
#include "util/u_var.h"
#include "util/u_debug.h"

#include "b_timing_source.h"

#include <stdio.h>
#include <ctype.h>
#include <sys/stat.h>
#include <assert.h>
#include <inttypes.h>
#ifdef _MSC_VER
#include <winsock2.h> // struct timeval, which WIN32_LEAN_AND_MEAN leaves out
#endif
#include <libusb.h>

#ifdef XRT_OS_WINDOWS
#include <direct.h> // _mkdir
#endif

// The implementation (u_sink_converter.c) is built with the precise BC4 decoder, so declare the same signature.
#define BCDEC_BC4BC5_PRECISE
#include "bcdec.h"

#include "psvr2_small_pair.h"
#include "psvr2_imu_time.h"
#include "psvr2_basalt.h"
#include "psvr2_cam_mount.h"
#include "psvr2.h"
#include "psvr2_camera_recorder.h"
#include "psvr2_interface.h"
#include "psvr2_passthrough.h"
#include "psvr2_room_record.h"
#include "psvr2_start_watch.h"
#ifdef XRT_OS_OSX
#include "psvr2_calibration_path_macos.h"
#include "psvr2_panel_size_macos.h"
#include "psvr2_usb2_macos.h"
#endif
#include "xrt/xrt_config_drivers.h"
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
#include "psvr2_hand_tracking.h"
#endif
#include "psvr2_constellation_tracking.h"


/*
 *
 * Structs and defines.
 *
 */

// @todo Once clang format is updated in CI, remove this
// clang-format off
#define SLAM_POSE_CORRECTION {.orientation = {.x = 0, .y = 0, .z = sqrt(2) / 2, .w = sqrt(2) / 2}}
// clang-format on

#ifdef XRT_OS_OSX
//! The headset on a USB 2 port, without motion samples (WP-22). One for the process: the driver opens one headset.
static struct psvr2_usb2 usb2;

//! The size of the picture for both eyes (WP-24), from PSVR2_MACOS_PANEL_SIZE.
static const struct psvr2_panel_size *panel_size = &psvr2_panel_sizes[0];
DEBUG_GET_ONCE_OPTION(psvr2_macos_panel_size, "PSVR2_MACOS_PANEL_SIZE", "4000x2040")

//! WP-30, for the fake headset tests only: run the passthrough in-process, with no service and no WayVR.
DEBUG_GET_ONCE_BOOL_OPTION(xrt_macos_test_passthrough, "XRT_MACOS_TEST_PASSTHROUGH", false)
#endif

DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_default_brightness, "PSVR2_DEFAULT_BRIGHTNESS", 1.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_refresh_hz, "PSVR2_REFRESH_HZ", 89.91f)
//! How long to wait for the headset's calibration block before using the saved copy (take_calibration_block).
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_calib_wait_s, "PSVR2_CALIB_WAIT_S", 5.0f)

DEBUG_GET_ONCE_LOG_OPTION(psvr2_log, "PSVR2_LOG", U_LOGGING_WARN)

// Head pose filter: set PSVR2_POSE_FILTER=0 for the previous SLAM + gyro dead reckoning behaviour (A/B testing).
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_pose_filter, "PSVR2_POSE_FILTER", true)
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_pose_orient_tau, "PSVR2_POSE_ORIENT_TAU", 0.15f)
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_pose_pos_tau, "PSVR2_POSE_POS_TAU", 0.03f)
/*
 * The headset's SLAM origin is where the head was at startup, not the floor. Raise the tracking origin by this much
 * so poses are floor-relative: about your standing head height, or seated head height if you start seated.
 */
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_floor_height, "PSVR2_FLOOR_HEIGHT", 1.6f)
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_recenter, "PSVR2_RECENTER", true)
/*!
 * Accelerometer-aided head position in the pose filter (accel_enable): velocity from the 2 kHz accelerometer between
 * SLAM poses. On for SteamVR since 2026-11, for everything since 2026-12-22: in four recordings the pose predicted 11 ms
 * ahead was 39-64 % nearer to where the headset then said it was (median), and nothing else got worse.
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_accel_fusion, "PSVR2_ACCEL_FUSION", true)
/*!
 * Gyro bias estimation time constant in seconds (pose filter gyro_bias_tau_s), 0: off. This headset's gyro reads
 * about (0.8, -0.2, 0.05) deg/s at rest (same in four recordings, 2026-11-17); steamvr_sim SIM_GYRO_BIAS_TAU replays.
 */
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_gyro_bias_tau, "PSVR2_GYRO_BIAS_TAU", 0.0f)
/*!
 * With PSVR2_ACCEL_FUSION: pause the gravity/bias average while turning faster than this (deg/s, 0: never). Replay of
 * three 2026-11-17 recordings: 250 ms prediction drift in fast turns 4.8 -> 2.7 mm, slow motion unchanged.
 */
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_gravity_pause_deg, "PSVR2_GRAVITY_PAUSE_DEG", 30.0f)
/*!
 * Basalt VIO (bottom camera pair + IMU, camera mode 0x10) as the referee of the headset's SLAM steps in the pose filter
 * (psvr2_basalt.h): a SLAM step the IMU and Basalt both reject is replaced by the IMU step. Needs libbasalt.so
 * (VIT_SYSTEM_LIBRARY_PATH) and turns accelerometer fusion on. Replay of the 2026-11-17 19:12 recording through this
 * module in real time: fast-move position jitter worst-10% 0.71 -> 0.34 mm, worst-1% 1.65 -> 0.79 mm, still unchanged.
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_basalt, "PSVR2_BASALT", false)
/*!
 * Head position correction blend time (ms, 0: take each correction at once), see pos_blend_ns. 100 ms: replay of two
 * 2026-11-17 recordings, worst-1% position jitter still 1.63 -> 0.71 mm, turning 0.61 -> 0.40, fast moves worst-10%
 * 1.03 -> 0.71 (fusion on; fusion off similar); the output follows SLAM ~0.1-0.5 mm more loosely (was 17).
 */
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_pose_blend_ms, "PSVR2_POSE_BLEND_MS", 100.0f)
/*!
 * PSVR2_SMOOTH_CORRECTION_MS > 0 (with accelerometer fusion): SLAM corrections are brought in at a rate that ramps
 * smoothly with this time constant, and the velocity includes it (psvr2_pose_filter_params::corr_smooth_tau_s), so the
 * reported velocity matches the pose's motion. Affects SteamVR (which predicts with the
 * velocity) and the OpenXR path's position extrapolation alike; the pose itself stays as before. Default 30 ms,
 * 0 turns it off (the earlier exponential blend, velocity without the correction's motion).
 */
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_smooth_correction_ms, "PSVR2_SMOOTH_CORRECTION_MS", 30.0f)
//! Head point distance in front of the neck pivot for the pose filter (metres, 0 disables), see pivot_offset.
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_head_pivot_m, "PSVR2_HEAD_PIVOT_M", 0.10f)
/*
 * Tracking camera exposure time reported to LED sync, which centres the LED blink on exposure/2 (BG included).
 * Measured on hardware from the LED visibility edges found by the basic LED sync: 841us. Earlier, 0 centred the
 * blink on the exposure start and a 500us guess put it too early, so the LEDs left the exposure during BG. The LD
 * header has a 1000 constant (float at byte 36, u16 at byte 48) that may be the nominal value. 0 = unknown.
 */
/*!
 * Send the LED detector settings Sony's driver sends at start-up (reports 0x14 and 0x09, from a USB capture of the
 * PlayStation VR2 App on 2026-11-17). Without them the headset keeps its defaults: the detector's settings, which it
 * echoes in every LED detector frame header (bytes 24-63), read 128 / 1000 and 0x78 under our driver in every
 * recording, and 85 / 500 and 0xb4 under Sony's. 500 is likely the exposure in us (half ours) and 0xb4 a higher
 * detection threshold: short exposures are how constellation trackers keep room light out (Meta, Microsoft), and in
 * bright rooms the defaults let 270-430 background blobs per frame through, more than LED sync and tracking can cope with.
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_sony_ld_config, "PSVR2_SONY_LD_CONFIG", true)
//! Exposure reported to LED sync (us); 500 with Sony's LED detector settings (above), 840 measured without.
DEBUG_GET_ONCE_NUM_OPTION(psvr2_camera_exposure_us, "PSVR2_CAMERA_EXPOSURE_US", 0)
// Path to record raw IMU and SLAM samples to (CSV), for replaying through the pose simulator.
DEBUG_GET_ONCE_OPTION(psvr2_record_file, "PSVR2_RECORD_FILE", NULL)
/*!
 * Directory to save a pair of bottom camera images to every 2 s (PGM, 1000x1000), to judge whether they could
 * drive a room relocalizer (are they exposed for the room, or dark like the LED frames?). Off when unset.
 */
DEBUG_GET_ONCE_OPTION(psvr2_record_images, "PSVR2_RECORD_IMAGES", NULL)
/*!
 * Record every raw SLAM transfer (512 byte records, PV2C format of psvr2_camera_recorder.h) to this file, to find
 * the headset's tracking state among the record's unknown bytes. Off when unset.
 */
DEBUG_GET_ONCE_OPTION(psvr2_record_slam_raw, "PSVR2_RECORD_SLAM_RAW", NULL)
/*!
 * Turn the headset's RelocPre output on (report 0xA subcommand 4, as Sony's driver does at start) and record every
 * RelocPre transfer (interface 9) to this file (PV2C format of psvr2_camera_recorder.h), for building room
 * relocalisation offline. Off when unset: the stream stays off and its transfers are dropped as before.
 */
DEBUG_GET_ONCE_OPTION(psvr2_record_reloc, "PSVR2_RECORD_RELOC", NULL)
//! Take the slide of the headset's own tracking out of the head position, from its room pictures (psvr2_room_hold.h).
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_room_hold, "PSVR2_ROOM_HOLD", true)
//! Record what that works from to this file, for a minute (psvr2_room_record.h). Off when unset.
DEBUG_GET_ONCE_OPTION(psvr2_record_room, "PSVR2_RECORD_ROOM", NULL)
//! Optical hand tracking from the bottom camera pair (Mercury), see psvr2_hand_tracking.h. Off when unset.
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_hand_tracking, "PSVR2_HAND_TRACKING", false)
/*!
 * Record the camera transfers (all four cameras' while hand tracking has them, else the bottom pair at full size) to this
 * file, for offline work on the images. Format in psvr2_camera_recorder.h. Off when unset.
 */
DEBUG_GET_ONCE_OPTION(psvr2_record_camera, "PSVR2_RECORD_CAMERA", NULL)
//! At most this many transfers per second in PSVR2_RECORD_CAMERA (0: all).
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_record_camera_hz, "PSVR2_RECORD_CAMERA_HZ", 30.0f)
//! End PSVR2_RECORD_CAMERA this long after its first transfer, and record only while the headset is worn and hands are tracked (0: neither).
DEBUG_GET_ONCE_FLOAT_OPTION(psvr2_record_camera_seconds, "PSVR2_RECORD_CAMERA_SECONDS", 0.0f)

static void
psvr2_usb_stop(struct psvr2_hmd *hmd);

static void
psvr2_usb_destroy(struct psvr2_hmd *hmd);

/*!
 * Tells the headset to stop sending: eye tracking and cameras off. It used to be left sending, with nobody reading. While
 * its streams are still being read; what's on the way gets 150 ms. Not from a transfer's callback.
 */
static void
psvr2_tell_stop(struct psvr2_hmd *hmd)
{
	const bool gaze = send_psvr2_control(hmd, PSVR2_REPORT_ID_SET_GAZE_STREAM, PSVR2_GAZE_STREAM_SUBCMD_DISABLE, NULL, 0);
	const bool camera = psvr2_set_camera_mode(hmd, PSVR2_CAMERA_MODE_OFF);
	PSVR2_INFO(hmd, "Headset told to stop: eye tracking %s, cameras %s", gaze ? "ok" : "failed",
	           camera ? "ok" : "failed");
}

static void
room_hold_stop(struct psvr2_hmd *hmd);

static void
psvr2_hmd_destroy(struct xrt_device *xdev)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	psvr2_stop_et_thread(hmd);

	if (hmd->passthrough != NULL) {
		psvr2_passthrough_stop(hmd->passthrough);
	}

	// The USB thread still reads the streams and finishes what it's told here.
	if (hmd->xfer_lock_ok) {
		os_mutex_lock(&hmd->xfer_lock);
		const bool started = hmd->usb_started;
		hmd->streams_off = true;
		os_mutex_unlock(&hmd->xfer_lock);
		if (started && hmd->dev != NULL) {
			psvr2_tell_stop(hmd);
			os_nanosleep(150 * U_TIME_1MS_IN_NS);
		}
	}

	// A failed create can get here before the mutex exists (and before the USB thread does).
	if (hmd->xfer_lock_ok) {
		os_mutex_lock(&hmd->xfer_lock);
		hmd->usb_complete = 1;
		os_mutex_unlock(&hmd->xfer_lock);
	} else {
		hmd->usb_complete = 1;
	}
	/*
	 * Wake the USB thread now: it waits in libusb for the next transfer, which a headset that stopped sending never
	 * completes, and the join below then waited for it; SteamVR's 10 s cleanup watchdog aborted vrserver every time
	 * (2026-11-20 14:45-14:51), so the transfers were never cancelled and the next session got nothing from the
	 * headset (grey screen) until it was power-cycled.
	 */
	if (hmd->ctx != NULL) {
		libusb_interrupt_event_handler(hmd->ctx);
	}
	os_thread_helper_destroy(&hmd->usb_thread);
	room_hold_stop(hmd);                // likewise: its pictures come from there
	psvr2_free_et_data(hmd);            // likewise: its eye data callback uses it
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
	// Destroyed after the headset, being made after it; its threads ask this one where the head is.
	if (hmd->hand_tracker != NULL) {
		psvr2_hand_tracking_stop(hmd->hand_tracker);
		hmd->hand_tracker = NULL;
	}
#endif
	psvr2_basalt_destroy(&hmd->basalt); // after the USB thread: nothing feeds it any more
	psvr2_passthrough_destroy(&hmd->passthrough);

	psvr2_usb_destroy(hmd);
	psvr2_camera_recorder_destroy(&hmd->camera_recorder);
	psvr2_camera_recorder_destroy(&hmd->slam_recorder);
	psvr2_camera_recorder_destroy(&hmd->reloc_recorder);

	// @note We appear to be hitting a bug in libusb, so this is commented out
	//       see: https://github.com/libusb/libusb/issues/1605
	// if (hmd->dev != NULL) {
	// 	libusb_close(hmd->dev);
	// }

	if (hmd->ctx != NULL) {
		libusb_exit(hmd->ctx);
	}

	// Remove the variable tracking.
	u_var_remove_root(hmd);

	m_ff_vec3_f32_free(&hmd->ff_gyro);
	m_ff_vec3_f32_free(&hmd->ff_accel);
	m_relation_history_destroy(&hmd->slam_relation_history);
	if (hmd->ld_clock != NULL) {
		m_clock_windowed_skew_tracker_destroy(hmd->ld_clock);
		hmd->ld_clock = NULL;
	}
	if (hmd->record_file != NULL) {
		fclose(hmd->record_file);
		hmd->record_file = NULL;
	}
	/*
	 * @todo The LED tracker lives on hmd->xfctx, which is never torn down, and its worker thread can still call
	 * mark_blob_device on the blobwatch. Until the tracker is destroyed here first, the blobwatch and origin
	 * source are deliberately left alive with it rather than freed under it.
	 */
	os_mutex_destroy(&hmd->data_lock);
	os_mutex_destroy(&hmd->camera_mode_lock);
	os_mutex_destroy(&hmd->calib_lock);
	if (hmd->xfer_lock_ok) {
		os_mutex_destroy(&hmd->xfer_lock);
	}
	free(hmd->calib_block);
	u_device_free(&hmd->base);
}

static xrt_result_t
psvr2_compute_distortion(struct xrt_device *xdev, uint32_t view, float u, float v, struct xrt_uv_triplet *result)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	psvr2_compute_distortion_asymmetric(hmd->distortion_calibration, result, view, u, v);

	return XRT_SUCCESS;
}

static xrt_result_t
psvr2_hmd_update_inputs(struct xrt_device *xdev)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	timepoint_ns now = os_monotonic_get_ns();

	int32_t proximity = hmd->proximity_sensor;
	hmd->base.inputs[PSVR2_HMD_INPUT_HEAD_DETECT].value.boolean = proximity;
	hmd->base.inputs[PSVR2_HMD_INPUT_HEAD_DETECT].timestamp = now;

	os_mutex_lock(&hmd->data_lock);
	hmd->base.inputs[PSVR2_HMD_INPUT_FUNCTION_BUTTON].value.boolean = hmd->function_button;
	hmd->base.inputs[PSVR2_HMD_INPUT_FUNCTION_BUTTON].timestamp = now;
	os_mutex_unlock(&hmd->data_lock);

	return XRT_SUCCESS;
}

static void
hmd_get_raw_tracker_pose(struct psvr2_hmd *hmd, timepoint_ns at_timestamp_ns, struct xrt_space_relation *out_relation)
{
	struct xrt_space_relation latest_relation;
	timepoint_ns latest_relation_ts;
	if (hmd->use_pose_filter && psvr2_pose_filter_get(&hmd->pose_filter, at_timestamp_ns, out_relation)) {
		return;
	}

	if (!m_relation_history_get_latest(hmd->slam_relation_history, &latest_relation_ts, &latest_relation)) {
		*out_relation = (struct xrt_space_relation)XRT_SPACE_RELATION_ZERO;
		return;
	}

	if (at_timestamp_ns <= latest_relation_ts) {
		m_relation_history_get(hmd->slam_relation_history, at_timestamp_ns, out_relation);
		return;
	}

	// Predict forward using dead reckoning
	if (!t_apply_dead_reckoning( //
	        hmd->ff_gyro,        //
	        NULL,                //
	        NULL,                //
	        at_timestamp_ns,     //
	        &latest_relation,    //
	        latest_relation_ts,  //
	        out_relation)) {
		// If dead reckoning fails, return the latest SLAM pose
		*out_relation = latest_relation;
	}
}

static xrt_result_t
psvr2_hmd_get_tracked_pose(struct xrt_device *xdev,
                           enum xrt_input_name name,
                           int64_t at_timestamp_ns,
                           struct xrt_space_relation *out_relation)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	switch (name) {
	case XRT_INPUT_GENERIC_HEAD_POSE:
	case XRT_INPUT_GENERIC_EYE_GAZE_POSE: break;
	default: PSVR2_ERROR(hmd, "unknown input name"); return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	os_mutex_lock(&hmd->data_lock);

	if (hmd->timestamp_samples < TIMESTAMP_SAMPLES) {
		os_mutex_unlock(&hmd->data_lock);
		*out_relation = (struct xrt_space_relation)XRT_SPACE_RELATION_ZERO;
#ifdef XRT_OS_OSX
		if (name == XRT_INPUT_GENERIC_HEAD_POSE && __atomic_load_n(&usb2.fixed_view, __ATOMIC_ACQUIRE)) {
			// Straight ahead, valid but not tracked: apps draw nothing without a valid view.
			out_relation->pose.orientation.w = 1.0f;
			out_relation->relation_flags = (enum xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
			                                                               XRT_SPACE_RELATION_POSITION_VALID_BIT);
		}
#endif
		return XRT_SUCCESS;
	}

	timepoint_ns prediction_ns_hw = at_timestamp_ns - hmd->hw2mono_vts;

	struct xrt_relation_chain chain = {0};

	// Push the eye pose before the head pose if required, so that we're returning the gaze relative to the head
	if (name == XRT_INPUT_GENERIC_EYE_GAZE_POSE) {
		m_relation_history_get(hmd->et_data.gaze_relation_history, prediction_ns_hw,
		                       m_relation_chain_reserve(&chain));
	}

	// Push the SLAM->head offset
	m_relation_chain_push_pose(&chain, &hmd->T_imu_head);

	// Push the normal head pose
	hmd_get_raw_tracker_pose(hmd, prediction_ns_hw, m_relation_chain_reserve(&chain));

#ifdef XRT_OS_OSX
	const bool usb2_quiet = usb2.on && os_monotonic_get_ns() - hmd->checks.imu.last.host_ns > PSVR2_USB2_QUIET_NS;
#endif
	os_mutex_unlock(&hmd->data_lock);

	// Resolve the final relation
	m_relation_chain_resolve(&chain, out_relation);

	// The headset has left USB (neither motion samples nor positions come any more): the view stays, and the app can tell.
	if (__atomic_load_n(&hmd->checks.status_ended, __ATOMIC_ACQUIRE) && __atomic_load_n(&hmd->checks.slam_ended, __ATOMIC_ACQUIRE)) {
		out_relation->relation_flags &= ~(XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
	}
#ifdef XRT_OS_OSX
	if (usb2_quiet) { // no motion samples carry the view on: as if it had left
		out_relation->relation_flags &= ~(XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
	}
#endif

	return XRT_SUCCESS;
}

//! Logs when the position is lost and when it's back (psvr2_pose_filter_position_lost). data_lock held.
static void
position_lost_locked(struct psvr2_hmd *hmd, timepoint_ns now)
{
	const bool lost = hmd->use_pose_filter && psvr2_pose_filter_position_lost(&hmd->pose_filter);
	if (lost == hmd->position_lost) {
		return;
	}
	hmd->position_lost = lost;
	if (lost) {
		hmd->position_lost_since = now;
		PSVR2_WARN(hmd, "Head position lost (%s): rotation only until it's back; headset %s",
		           psvr2_slam_watch_stuck(&hmd->slam_watch)       ? "the headset sends the same one again and again"
		           : !psvr2_slam_tracked(&hmd->slam_watch.now) ? "the headset doesn't track"
		                                                       : "none from the headset",
		           hmd->proximity_sensor != 0 ? "worn" : "not worn");
	} else {
		PSVR2_INFO(hmd, "Head position back after %.2f s", time_ns_to_s(now - hmd->position_lost_since));
	}
}

static xrt_result_t
psvr2_hmd_get_view_poses(struct xrt_device *xdev,
                         const struct xrt_vec3 *default_eye_relation,
                         int64_t at_timestamp_ns,
                         enum xrt_view_type view_type,
                         uint32_t view_count,
                         struct xrt_space_relation *out_head_relation,
                         struct xrt_fov *out_fovs,
                         struct xrt_pose *out_poses)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	os_mutex_lock(&hmd->data_lock);
	if (hmd->ipd_updated) {
		hmd->info.lens_horizontal_separation_meters = hmd->ipd_mm / 1000.0;
		PSVR2_DEBUG(hmd, "IPD updated to %u mm", hmd->ipd_mm);
		hmd->ipd_updated = false;
	}
	os_mutex_unlock(&hmd->data_lock);

	struct xrt_vec3 eye_relation = *default_eye_relation;
	eye_relation.x = hmd->info.lens_horizontal_separation_meters;

	return u_device_get_view_poses(xdev, &eye_relation, at_timestamp_ns, view_type, view_count, out_head_relation,
	                               out_fovs, out_poses);
}

void
process_imu_record(struct psvr2_hmd *hmd, size_t index, struct imu_usb_record *in, timepoint_ns estimated_sample_time)
{
	struct imu_record imu_data;

	// First: a sample with a wrong time stamp would put the clock 71.6 minutes ahead for good.
	const uint32_t new_clocks = hmd->checks.imu.new_clocks;
	int64_t step_ns = 0;
	if (!psvr2_imu_clock_push(&hmd->checks.imu, __le32_to_cpu(in->vts_us), estimated_sample_time, &step_ns)) {
		if (hmd->checks.imu.left_out % 2000 == 1) {
			PSVR2_WARN(hmd, "Motion sample with a wrong time stamp left out (%u so far): %u us after %u us",
			           hmd->checks.imu.left_out, __le32_to_cpu(in->vts_us), hmd->checks.imu.last.us);
		}
		return;
	}
	if (hmd->checks.imu.new_clocks != new_clocks) {
		PSVR2_WARN(hmd, "The headset's clock is another one now, on from there (%u samples left out so far)", hmd->checks.imu.left_out);
	}

	if (!hmd->startup_imu) {
		hmd->startup_imu = true;
		u_startup_mark("headset: first IMU sample");
	}

	imu_data.vts_us = __le32_to_cpu(in->vts_us);
	for (int i = 0; i < 3; i++) {
		imu_data.accel[i] = __le16_to_cpu(in->accel[i]);
		imu_data.gyro[i] = __le16_to_cpu(in->gyro[i]);
	}
	imu_data.dp_frame_cnt = __le16_to_cpu(in->dp_frame_cnt);
	imu_data.dp_line_cnt = __le16_to_cpu(in->dp_line_cnt);
	imu_data.imu_ts_us = __le16_to_cpu(in->imu_ts_us);
	imu_data.status = __le16_to_cpu(in->status);

	PSVR2_TRACE(hmd,
	            "Record #%d: TS %u vts %u "
	            "accel { %d, %d, %d } gyro { %d, %d, %d } "
	            "dp_frame_cnt %u dp_line_cnt %u status %u",
	            (int)index, imu_data.imu_ts_us, imu_data.vts_us, imu_data.accel[0], imu_data.accel[1],
	            imu_data.accel[2], imu_data.gyro[0], imu_data.gyro[1], imu_data.gyro[2], imu_data.dp_frame_cnt,
	            imu_data.dp_line_cnt, imu_data.status);

	/*
	 * The headset's own display frame counter and scan line, carried by every IMU sample: what the panel is showing.
	 * Recorded once per displayed frame ("D,host_ns,vts_us,frame,line"), so a recording shows whether the panel shows
	 * every frame once and on time (analysis/panel_frames.py), independent of SteamVR's or Monado's own timing.
	 */
	if (hmd->record_file != NULL && (!hmd->have_dp_frame_cnt || imu_data.dp_frame_cnt != hmd->last_dp_frame_cnt)) {
		fprintf(hmd->record_file, "D,%" PRId64 ",%u,%u,%u\n", (int64_t)estimated_sample_time, imu_data.vts_us,
		        imu_data.dp_frame_cnt, imu_data.dp_line_cnt);
	}
	hmd->last_dp_frame_cnt = imu_data.dp_frame_cnt;
	hmd->have_dp_frame_cnt = true;

	uint32_t last_imu_ts = hmd->last_imu_ts;

	hmd->last_imu_vts_us = imu_data.vts_us; /* Last VTS timestamp */
	hmd->last_imu_ts = imu_data.imu_ts_us;

	hmd->last_gyro.x = -DEG_TO_RAD(imu_data.gyro[1] * GYRO_SCALE);
	hmd->last_gyro.y = DEG_TO_RAD(imu_data.gyro[2] * GYRO_SCALE);
	hmd->last_gyro.z = -DEG_TO_RAD(imu_data.gyro[0] * GYRO_SCALE);

	hmd->last_accel.x = -imu_data.accel[1] * ACCEL_SCALE;
	hmd->last_accel.y = imu_data.accel[2] * ACCEL_SCALE;
	hmd->last_accel.z = -imu_data.accel[0] * ACCEL_SCALE;


	// @note Overflow expected and fine, since this is an unsigned subtraction
	uint16_t imu_delta_us = imu_data.imu_ts_us - last_imu_ts;

	hmd->last_imu_vts_ns += step_ns;
	hmd->last_imu_ns += (timepoint_ns)imu_delta_us * U_TIME_1US_IN_NS;

	const timepoint_ns now_vts = hmd->last_imu_vts_ns;
	const timepoint_ns now_imu = hmd->last_imu_ns;

	m_clock_offset_a2b(IMU_FREQ, now_vts, estimated_sample_time, &hmd->hw2mono_vts);
	/*
	 * The first quarter second of the stream is a USB backlog whose sample times are estimated up to 6ms early
	 * (11:45) or 650ms late (10:58), against +-0.1ms afterwards. The camera clock tracker kept such a minimum for its
	 * whole 2s window and then crept toward the real offset, so camera frames waited 3-8s for it to settle; skip
	 * the first 0.5s. The camera stream starts ~2.2s after the IMU, so this costs nothing.
	 */
	if (hmd->imu_stream_start_ns == 0) {
		hmd->imu_stream_start_ns = estimated_sample_time;
	}
	if (hmd->ld_clock != NULL &&
	    estimated_sample_time - hmd->imu_stream_start_ns >= (timepoint_ns)U_TIME_1MS_IN_NS * 500) {
		m_clock_windowed_skew_tracker_push(hmd->ld_clock, estimated_sample_time, now_vts);
	}
	m_clock_offset_a2b(IMU_FREQ, now_imu, estimated_sample_time, &hmd->hw2mono_imu);

	if (hmd->timestamp_samples < TIMESTAMP_SAMPLES) {
		hmd->timestamp_samples++;
	}

	// Two samples share each VTS millisecond, see psvr2_imu_time.h.
	struct xrt_imu_sample sample = {
	    .timestamp_ns = psvr2_imu_time_fix(&hmd->imu_time, hmd->last_imu_vts_ns),
	    .accel_m_s2 = {hmd->last_accel.x, hmd->last_accel.y, hmd->last_accel.z},
	    .gyro_rad_secs = {hmd->last_gyro.x, hmd->last_gyro.y, hmd->last_gyro.z},
	};

	m_ff_vec3_f32_push(hmd->ff_gyro, &hmd->last_gyro, sample.timestamp_ns);
	m_ff_vec3_f32_push(hmd->ff_accel, &hmd->last_accel, sample.timestamp_ns);
	psvr2_pose_filter_push_gyro(&hmd->pose_filter, sample.timestamp_ns, &hmd->last_gyro);
	psvr2_pose_filter_push_accel(&hmd->pose_filter, sample.timestamp_ns, &hmd->last_accel);
	position_lost_locked(hmd, sample.timestamp_ns);

	if (hmd->basalt != NULL) {
		// Basalt runs on the headset's clock (VTS), like the filter: IMU here, camera transfers by their header time.
		psvr2_basalt_push_imu(hmd->basalt, sample.timestamp_ns, &hmd->last_accel, &hmd->last_gyro);
		// Referee: SLAM poses whose Basalt pose is there now (oldest first), dropped after 150 ms.
		while (hmd->ref_pend_count > 0) {
			struct xrt_pose ref;
			timepoint_ns rts = hmd->ref_pend[0].ts;
			if (psvr2_basalt_ref_pose(hmd->basalt, rts, &hmd->ref_pend[0].pose, &ref)) {
				psvr2_pose_filter_push_ref(&hmd->pose_filter, rts, &ref);
			} else if (sample.timestamp_ns - rts < U_TIME_1MS_IN_NS * 150) {
				break; // not there yet
			}
			memmove(&hmd->ref_pend[0], &hmd->ref_pend[1], sizeof(hmd->ref_pend[0]) * (hmd->ref_pend_count - 1));
			hmd->ref_pend_count--;
		}
	}

	if (hmd->room_record != NULL) {
		const float v[6] = {hmd->last_gyro.x,  hmd->last_gyro.y,  hmd->last_gyro.z,
		                    hmd->last_accel.x, hmd->last_accel.y, hmd->last_accel.z};
		const int64_t ts = sample.timestamp_ns;
		psvr2_room_record_push(hmd->room_record, PSVR2_ROOM_RECORD_IMU, estimated_sample_time, &ts, sizeof(ts), v, sizeof(v));
	}
	if (hmd->record_file != NULL) {
		fprintf(hmd->record_file, "I,%" PRId64 ",%" PRId64 ",%.7f,%.7f,%.7f,%.5f,%.5f,%.5f\n",
		        (int64_t)estimated_sample_time, (int64_t)sample.timestamp_ns, hmd->last_gyro.x, hmd->last_gyro.y,
		        hmd->last_gyro.z, hmd->last_accel.x, hmd->last_accel.y, hmd->last_accel.z);
	}
}

static void
process_status_report(struct psvr2_hmd *hmd, uint8_t *buf, int bytes_read, timepoint_ns received_ns)
{
	struct status_record_hdr *hdr = (struct status_record_hdr *)buf;

	__atomic_store_n(&hmd->checks.status_ended, false, __ATOMIC_RELEASE);

#ifdef XRT_OS_OSX
	// Whether the headset takes the Mac's picture signal: the one thing only the headset knows.
	if (!hmd->dprx_told || hmd->dprx_status != hdr->dprx_status) {
		hmd->dprx_told = true;
		PSVR2_INFO(hmd, "DisplayPort receiver of the headset: %u (0: not ready)", hdr->dprx_status);
	}
#endif
	hmd->dprx_status = hdr->dprx_status;
	hmd->proximity_sensor = hdr->prox_sensor_flag;
	hmd->function_button = hdr->function_button;
	struct psvr2_passthrough *pt = __atomic_load_n(&hmd->passthrough, __ATOMIC_ACQUIRE);
	if (pt != NULL) {
		psvr2_passthrough_button(pt, hmd->function_button, received_ns);
	}

	hmd->ipd_updated |= (hmd->ipd_mm != hdr->ipd_dial_mm);
	hmd->ipd_mm = hdr->ipd_dial_mm;

	size_t i = 0;
	uint8_t *cur = buf + sizeof(struct status_record_hdr);
	uint8_t *end = buf + bytes_read;
	size_t num_imu_samples = (size_t)(end - cur) / sizeof(struct imu_usb_record);
	while (cur < end && i < num_imu_samples) {
		struct imu_usb_record imu;
		memcpy(&imu, cur, sizeof(struct imu_usb_record));

		process_imu_record(hmd, i, &imu, received_ns - (num_imu_samples - 1 - i) * IMU_PERIOD_NS);

		cur += sizeof(struct imu_usb_record);
		i++;
	}
}

static const char *
psvr2_xfer_status_name(enum libusb_transfer_status status)
{
	switch (status) {
	case LIBUSB_TRANSFER_COMPLETED: return "completed";
	case LIBUSB_TRANSFER_ERROR: return "error";
	case LIBUSB_TRANSFER_TIMED_OUT: return "timed out";
	case LIBUSB_TRANSFER_CANCELLED: return "cancelled";
	case LIBUSB_TRANSFER_STALL: return "stall";
	case LIBUSB_TRANSFER_NO_DEVICE: return "no device (the headset left USB)";
	case LIBUSB_TRANSFER_OVERFLOW: return "overflow";
	}
	return "unknown";
}

//! A transfer was submitted: count it, so the shutdown waits for its cancellation (see xfer_lock).
static void
psvr2_usb_count_xfer(struct psvr2_hmd *hmd)
{
	os_mutex_lock(&hmd->xfer_lock);
	hmd->usb_active_xfers++;
	os_mutex_unlock(&hmd->xfer_lock);
}

static bool
psvr2_usb_is_complete(struct psvr2_hmd *hmd)
{
	os_mutex_lock(&hmd->xfer_lock);
	bool complete = hmd->usb_complete != 0;
	os_mutex_unlock(&hmd->xfer_lock);
	return complete;
}

//! A stream ended, and not because we're stopping it. See psvr2_hmd_get_tracked_pose.
static void
psvr2_usb_ended(struct psvr2_hmd *hmd, const struct libusb_transfer *xfer)
{
	if (xfer == hmd->status_xfer) {
		__atomic_store_n(&hmd->checks.status_ended, true, __ATOMIC_RELEASE);
	} else if (xfer == hmd->slam_xfer) {
		__atomic_store_n(&hmd->checks.slam_ended, true, __ATOMIC_RELEASE);
	}
}

bool
psvr2_usb_xfer_continue(struct libusb_transfer *xfer, const char *type)
{
	struct psvr2_hmd *hmd = xfer->user_data;

	// Shutting down: a transfer that completed just before its cancellation isn't submitted again (it would never be
	// cancelled), it ends here like a cancelled one.
	os_mutex_lock(&hmd->xfer_lock);
	if (hmd->usb_complete || hmd->usb_restarting) {
		hmd->usb_active_xfers--;
		os_mutex_unlock(&hmd->xfer_lock);
		return false;
	}
	os_mutex_unlock(&hmd->xfer_lock);

	switch (xfer->status) {
	case LIBUSB_TRANSFER_OVERFLOW:
	case LIBUSB_TRANSFER_ERROR:
	case LIBUSB_TRANSFER_TIMED_OUT:
	case LIBUSB_TRANSFER_CANCELLED:
	case LIBUSB_TRANSFER_STALL:
	case LIBUSB_TRANSFER_NO_DEVICE:
		os_mutex_lock(&hmd->xfer_lock);
		hmd->usb_active_xfers--;
		os_mutex_unlock(&hmd->xfer_lock);
		/*
		 * Not shutting down (that returned above), so this stream has stopped for the rest of the session: it
		 * isn't submitted again. Logged as an error with the reason, so a run summary shows which stream died
		 * and why (a stream that stopped without a word left head tracking, the calibration block or LED data
		 * missing).
		 */
		psvr2_usb_ended(hmd, xfer);
		PSVR2_ERROR(hmd, "USB stream stopped: %s transfer ended with %s (status %d); no more %s data",
		            type, psvr2_xfer_status_name(xfer->status), (int)xfer->status, type);
		return false;

	case LIBUSB_TRANSFER_COMPLETED: break;
	}

	return true;
}

/*!
 * The stream's next transfer (its callback, data_lock held). One that can't be asked for is a stream, or one of the cameras'
 * transfers, that has stopped: said, and no longer waited for at shutdown.
 */
void
psvr2_usb_submit_again(struct psvr2_hmd *hmd, struct libusb_transfer *xfer, const char *type)
{
	const int res = libusb_submit_transfer(xfer);
	if (res == 0) {
		return;
	}
	os_mutex_lock(&hmd->xfer_lock);
	hmd->usb_active_xfers--;
	os_mutex_unlock(&hmd->xfer_lock);
	psvr2_usb_ended(hmd, xfer);
	PSVR2_ERROR(hmd, "USB stream stopped: %s transfer couldn't be asked for again: %s", type, libusb_error_name(res));
}

static void LIBUSB_CALL
status_xfer_cb(struct libusb_transfer *xfer)
{
	DRV_TRACE_MARKER();

	if (!psvr2_usb_xfer_continue(xfer, "Status")) {
		return;
	}

	timepoint_ns received_ns = os_monotonic_get_ns();

	/* handle status packet */
	struct psvr2_hmd *hmd = xfer->user_data;
	os_mutex_lock(&hmd->data_lock);
	if ((size_t)xfer->actual_length >= sizeof(struct status_record_hdr)) {
		hmd->status_reports++;
		PSVR2_TRACE(hmd, "Status - %d bytes", xfer->actual_length);
		PSVR2_TRACE_HEX(hmd, xfer->buffer, xfer->actual_length);

		process_status_report(hmd, xfer->buffer, xfer->actual_length, received_ns);
	}

	psvr2_usb_submit_again(hmd, xfer, "Status");
	os_mutex_unlock(&hmd->data_lock);
}

/*!
 * PSVR2_RECORD_IMAGES: decode the two BC4 images of a mode 10 transfer and write them as PGM, every 2 s. Opt-in
 * diagnostics only: the write (2 x 1 MB) happens on the USB thread.
 */
static void
psvr2_record_images(struct psvr2_hmd *hmd, const uint8_t *src, size_t img_size, int64_t now)
{
	const char *dir = debug_get_option_psvr2_record_images();
	if (dir == NULL || now - hmd->last_image_record_ns < 2 * U_TIME_1S_IN_NS) {
		return;
	}
	hmd->last_image_record_ns = now;

	static uint8_t pixels[USB_CAM_MODE10_WIDTH * USB_CAM_MODE10_HEIGHT];
	const size_t row_blocks = USB_CAM_MODE10_PIXEL_STRIDE / 4;
	for (int i = 0; i < 2; i++) {
		for (uint32_t by = 0; by < USB_CAM_MODE10_HEIGHT / 4; by++) {
			for (uint32_t bx = 0; bx < USB_CAM_MODE10_WIDTH / 4; bx++) {
				const uint8_t *block = src + (by * row_blocks + bx) * BCDEC_BC4_BLOCK_SIZE;
				bcdec_bc4(block, pixels + (by * 4) * USB_CAM_MODE10_WIDTH + bx * 4, USB_CAM_MODE10_WIDTH, 0);
			}
		}
		char path[512];
		snprintf(path, sizeof(path), "%s/cam%d-%" PRId64 ".pgm", dir, i, now);
		FILE *f = fopen(path, "wb");
		if (f == NULL) {
			PSVR2_WARN(hmd, "PSVR2_RECORD_IMAGES: can't write %s", path);
			return;
		}
		fprintf(f, "P5\n%d %d\n255\n", USB_CAM_MODE10_WIDTH, USB_CAM_MODE10_HEIGHT);
		fwrite(pixels, 1, sizeof(pixels), f);
		fclose(f);
		src += img_size + (BCDEC_BC4_BLOCK_SIZE * row_blocks * (24 / 4));
	}
}

/*!
 * When a camera pair was taken, on the host's clock. Its header's stamp @p stamp (@p exposure_ns), unless that stood still
 * since an earlier pair (the first pairs of the four-camera mode all had one and the same, 2026-12-22): then the arrival
 * less how long pairs have been taking. USB thread.
 */
static int64_t
psvr2_camera_time(struct psvr2_hmd *hmd,
                  const uint8_t *transfer,
                  bool small,
                  bool top,
                  uint32_t stamp,
                  int64_t arrival_ns,
                  int64_t exposure_ns)
{
	struct psvr2_camera_clock *c = &hmd->camera_clock;
	uint32_t count;
	memcpy(&count, transfer + 12, sizeof(count));
	if (count != c->count) { // the two pairs of a moment have one count
		c->stands = stamp == c->stamp;
		c->count = count;
		c->stamp = stamp;
	}
	const int64_t age = arrival_ns - exposure_ns;
	const bool good = !c->stands && age > 0 && age < 100 * (int64_t)U_TIME_1MS_IN_NS;
	if (good) {
		c->age_ns = c->age_ns == 0 ? age : c->age_ns + (age - c->age_ns) / 16;
	}
	if (small) {
		c->pairs[top]++;
		c->stood[top] += good ? 0 : 1;
		c->ages_ns[top] += good ? age : 0;
		if (c->pairs[0] + c->pairs[1] >= 1200) {
			const uint32_t n0 = c->pairs[0] - c->stood[0], n1 = c->pairs[1] - c->stood[1];
			PSVR2_INFO(hmd,
			           "Four cameras: %u bottom and %u top pairs; %u and %u without a usable time stamp; %.1f and %.1f "
			           "ms from exposure to here",
			           c->pairs[0], c->pairs[1], c->stood[0], c->stood[1], n0 ? c->ages_ns[0] * 1e-6 / n0 : 0.0,
			           n1 ? c->ages_ns[1] * 1e-6 / n1 : 0.0);
			memset(c->pairs, 0, sizeof(c->pairs));
			memset(c->stood, 0, sizeof(c->stood));
			memset(c->ages_ns, 0, sizeof(c->ages_ns));
		}
	}
	return good ? exposure_ns : arrival_ns - c->age_ns;
}

static void LIBUSB_CALL
img_xfer_cb(struct libusb_transfer *xfer)
{
	DRV_TRACE_MARKER();

	{
		/*
		 * Camera stream report every 5 s (info level): whether image transfers arrive at all, their sizes, and
		 * how the others ended. Two PSVR2_RECORD_CAMERA runs recorded nothing; failures were only traced.
		 */
		struct psvr2_hmd *h = xfer->user_data;
		int st = xfer->status >= 0 && xfer->status < 8 ? (int)xfer->status : 7;
		h->cam_stats.status[st]++;
		if (xfer->status == LIBUSB_TRANSFER_COMPLETED) {
			if (xfer->actual_length == 0) {
				h->cam_stats.empty++;
			} else {
				h->cam_stats.last_length = xfer->actual_length;
				h->cam_stats.with_data++;
				if (!h->startup_camera) {
					h->startup_camera = true;
					u_startup_mark("headset: first camera frame (%d bytes)", xfer->actual_length);
				}
			}
		}
		int64_t now = os_monotonic_get_ns();
		if (h->cam_stats.since_ns == 0) {
			h->cam_stats.since_ns = now;
		} else if (now - h->cam_stats.since_ns > 5 * U_TIME_1S_IN_NS) {
			PSVR2_INFO(h,
			           "Camera stream: %u with data (last %d bytes), %u empty; ended: completed %u, error %u, "
			           "timed out %u, cancelled %u, stall %u, no device %u, overflow %u (camera %s, mode 0x%x)",
			           h->cam_stats.with_data, h->cam_stats.last_length, h->cam_stats.empty, h->cam_stats.status[0],
			           h->cam_stats.status[1], h->cam_stats.status[2], h->cam_stats.status[3],
			           h->cam_stats.status[4], h->cam_stats.status[5], h->cam_stats.status[6],
			           h->camera_enable ? "on" : "off", (unsigned)h->camera_mode);
			memset(&h->cam_stats, 0, sizeof(h->cam_stats));
			h->cam_stats.since_ns = now;
		}
	}

	if (!psvr2_usb_xfer_continue(xfer, "Camera frame")) {
		return;
	}

	struct psvr2_hmd *hmd = xfer->user_data;
	if (xfer->actual_length > 0) {
		const int64_t arrival_ns = os_monotonic_get_ns(); // for the recorder
		int64_t exposure_ns = 0;                          // the pair's exposure on the host clock (0: not known yet)
		const bool pair_10 = xfer->actual_length == USB_CAM_MODE10_XFER_SIZE;
		if (pair_10 || xfer->actual_length == USB_CAM_MODE1_XFER_SIZE) {
			// A client of the bottom camera images (the SteamVR plugin's passthrough): exposure time on the host
			// clock (VTS as below, plus the VTS -> host offset). First, before the recorder and hand tracking's copy:
			// SteamVR places each picture with a pose predicted back to its exposure, which is worse the older the
			// picture is (2026-12-03).
			os_mutex_lock(&hmd->data_lock);
			psvr2_camera_image_cb cb = hmd->camera_image_cb;
			void *user = hmd->camera_image_user;
			struct psvr2_passthrough *pt = __atomic_load_n(&hmd->passthrough, __ATOMIC_ACQUIRE);
			const time_duration_ns hw2mono = hmd->hw2mono_vts;
			const timepoint_ns imu_ns_now = hmd->last_imu_vts_ns;
			const uint32_t imu_us_now = hmd->last_imu_vts_us;
			os_mutex_unlock(&hmd->data_lock);
			uint32_t vts32;
			memcpy(&vts32, xfer->buffer + 8, sizeof(vts32));
			vts32 = __le32_to_cpu(vts32);
			const int64_t vts_ns = psvr2_time_on_imu_clock(vts32, imu_us_now, imu_ns_now);
			// Hand tracking takes it only once the IMU has set the clock offset (below).
			exposure_ns = (hw2mono != 0 && imu_ns_now != 0) ? vts_ns + hw2mono : 0;
			const bool top = !pair_10 && psvr2_small_is_top(xfer->buffer);
			if (exposure_ns != 0) {
				exposure_ns = psvr2_camera_time(hmd, xfer->buffer, !pair_10, top, vts32, arrival_ns, exposure_ns);
			}
			const size_t size = (size_t)xfer->actual_length - 256;
			if (pair_10 && cb != NULL) {
				cb(user, xfer->buffer + 256, size, vts_ns + hw2mono);
			}
			if (pair_10 && pt != NULL) {
				psvr2_passthrough_push(pt, xfer->buffer + 256, size, vts_ns + hw2mono);
			}
		}

		const int64_t age_ns = arrival_ns - exposure_ns;
		const bool use_exposure = exposure_ns != 0 && age_ns > -50 * (int64_t)U_TIME_1MS_IN_NS &&
		                          age_ns < 200 * (int64_t)U_TIME_1MS_IN_NS;
		const int64_t picture_ns = use_exposure ? exposure_ns : arrival_ns; // the picture's time, for hand tracking

		// Whatever mode the headset sends: with mode 10 requested it streamed 819456 byte (mode 1) transfers at
		// 120/s (19:58 run), which the mode 10 only hook never saw.
		os_mutex_lock(&hmd->data_lock);
		const bool hands_on = hmd->proximity_sensor != 0 && hmd->camera_wants[PSVR2_CAMERA_HANDS] != PSVR2_CAMERA_WANT_NONE;
		os_mutex_unlock(&hmd->data_lock);
		if (hmd->camera_recorder != NULL && (hands_on || !hmd->camera_recorder_hands)) {
			struct psvr2_camera_note note = {.exposure_ns = picture_ns, .before_ns = hmd->camera_noted_ns};
			struct xrt_space_relation head = XRT_SPACE_RELATION_ZERO, before = XRT_SPACE_RELATION_ZERO;
			xrt_device_get_tracked_pose(&hmd->base, XRT_INPUT_GENERIC_HEAD_POSE, picture_ns, &head);
			if (note.before_ns != 0) {
				xrt_device_get_tracked_pose(&hmd->base, XRT_INPUT_GENERIC_HEAD_POSE, note.before_ns, &before);
			}
			note.head = head.pose;
			note.head_before = before.pose;
			hmd->camera_noted_ns = picture_ns;
			psvr2_camera_recorder_push(hmd->camera_recorder, arrival_ns, xfer->buffer, (size_t)xfer->actual_length, &note);
		}
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
		/*
		 * Copies the camera transfer for hand tracking -- all four cameras' pairs in turn (mode 0xa), or while the room
		 * is shown the bottom pair (mode 0x10); push_transfer ignores other sizes -- stamped
		 * with its exposure time as passthrough's are: the hand is placed with the head pose at that time. Until
		 * 2026-12-04 the USB arrival time, a camera-to-USB delay later and with the USB delivery's jitter (p95 ~2 ms
		 * against the exposure stamps in a replay). Arrival while the clock offset isn't known yet or is implausible.
		 */
		os_mutex_lock(&hmd->data_lock);
		struct xrt_device *ht = hmd->hand_tracker;
		os_mutex_unlock(&hmd->data_lock);
		if (ht != NULL) {
			psvr2_hand_tracking_push_transfer(ht, xfer->buffer, (size_t)xfer->actual_length, picture_ns);
		}
#endif
		PSVR2_TRACE(hmd, "Camera frame - %d bytes", xfer->actual_length);
		PSVR2_TRACE_HEX(hmd, xfer->buffer, MIN(256, xfer->actual_length));

		if (xfer->actual_length == USB_CAM_MODE10_XFER_SIZE && hmd->basalt != NULL) {
			// Header u32 at 8: exposure VTS in us, on the IMU's clock (wraps every 71 min).
			uint32_t vts_us;
			memcpy(&vts_us, xfer->buffer + 8, sizeof(vts_us));
			vts_us = __le32_to_cpu(vts_us);
			psvr2_basalt_push_transfer(hmd->basalt,
			                           psvr2_time_on_imu_clock(vts_us, hmd->last_imu_vts_us, hmd->last_imu_vts_ns),
			                           xfer->buffer, (size_t)xfer->actual_length);
		}

		if (xfer->actual_length == USB_CAM_MODE10_XFER_SIZE) {
			struct xrt_frame *frames[2] = {0};

			uint8_t *src = xfer->buffer + 256;

			const size_t img_size =
			    BCDEC_BC4_COMPRESSED_SIZE(USB_CAM_MODE10_PIXEL_STRIDE, USB_CAM_MODE10_HEIGHT);

			int64_t now = os_monotonic_get_ns();
			psvr2_record_images(hmd, src, img_size, now);
			for (int i = 0; i < 2; i++) {
				bool debug_active = u_sink_debug_is_active(&hmd->debug_sinks[i]);

				if (debug_active) {
					u_frame_create_one_off(XRT_FORMAT_BC4, USB_CAM_MODE10_WIDTH,
					                       USB_CAM_MODE10_HEIGHT, &frames[i]);

					struct xrt_frame *xf = frames[i];

					// chop off the rightmost pixels, which are corrupt/control data[?]
					uint8_t *copy_src = src;
					uint8_t *copy_dst = xf->data;
					for (uint32_t y = 0; y < USB_CAM_MODE10_HEIGHT; y += 4) {
						const size_t src_stride =
						    BCDEC_BC4_BLOCK_SIZE * (USB_CAM_MODE10_PIXEL_STRIDE / 4);
						const size_t width = BCDEC_BC4_BLOCK_SIZE * (USB_CAM_MODE10_WIDTH / 4);
						memcpy(copy_dst, copy_src, width);

						copy_src += src_stride;
						copy_dst += xf->stride;
					}

					xf->timestamp = now;


					u_sink_debug_push_frame(&hmd->debug_sinks[i], xf);


					xrt_frame_reference(&xf, NULL);
				}

				// move them padding bytes outta here
				src += img_size + (BCDEC_BC4_BLOCK_SIZE * (USB_CAM_MODE10_PIXEL_STRIDE / 4) * (24 / 4));
			}
		} else if (xfer->actual_length == USB_CAM_MODE1_XFER_SIZE) {
			if (u_sink_debug_is_active(&hmd->debug_sinks[3])) {

				struct xrt_frame *xf = NULL;
				u_frame_create_one_off(XRT_FORMAT_L8, 1280, 640, &xf);

				uint8_t *src = xfer->buffer + 256;
				uint8_t *dest = xf->data;
				memcpy(dest, src, 640 * 1280);
				xf->timestamp = os_monotonic_get_ns();
				u_sink_debug_push_frame(&hmd->debug_sinks[3], xf);
				xrt_frame_reference(&xf, NULL);
			}
		} else if (xfer->actual_length == USB_CAM_MODE4_XFER_SIZE) {
			bool debug_sink_active = u_sink_debug_is_active(&hmd->debug_sinks[2]);


			if (debug_sink_active) {
				struct xrt_frame *xf = NULL;
				u_frame_create_one_off(XRT_FORMAT_L8, 512, 508 * 2, &xf);

				uint8_t *src = xfer->buffer + 256;
				uint8_t *dest = xf->data;

				memcpy(dest, src, 512 * 508 * 2);
				xf->timestamp = os_monotonic_get_ns();

				u_sink_debug_push_frame(&hmd->debug_sinks[2], xf);

				xrt_frame_reference(&xf, NULL);
			}
		} else if (xfer->actual_length == USB_CAM_MODE12_XFER_SIZE) {
			// Mode 0xc: nothing asks for it, and nothing here reads it.
		} else {
			// wa
			PSVR2_ERROR(hmd, "WAA");
		}
	}

	os_mutex_lock(&hmd->data_lock);
	psvr2_usb_submit_again(hmd, xfer, "Camera frame");
	os_mutex_unlock(&hmd->data_lock);
}

//! Logs SLAM rate and how much the pose filter corrects, every 2 seconds at debug level.
static void
psvr2_pose_stats_update_locked(struct psvr2_hmd *hmd, timepoint_ns vts_ns, const struct psvr2_pose_filter_update *u)
{
	if (hmd->pose_stats.window_start_ns == 0) {
		hmd->pose_stats.window_start_ns = vts_ns;
	}

	hmd->pose_stats.slam_count++;
	hmd->pose_stats.snaps += (u->orientation_snapped || u->position_reset) ? 1 : 0;
	hmd->pose_stats.orient_error_sum_rad += u->orient_error_rad;
	hmd->pose_stats.pos_residual_sum_m += u->pos_residual_m;
	if (u->orient_error_rad > hmd->pose_stats.orient_error_max_rad) {
		hmd->pose_stats.orient_error_max_rad = u->orient_error_rad;
	}

	time_duration_ns window_ns = vts_ns - hmd->pose_stats.window_start_ns;
	if (window_ns < U_TIME_1S_IN_NS * 2) {
		return;
	}

	uint32_t n = hmd->pose_stats.slam_count;
	PSVR2_DEBUG(hmd,
	            "Pose stats: SLAM %.1f Hz, gyro-vs-SLAM error mean %.3f max %.3f deg, position residual mean %.2f "
	            "mm, %u snaps/resets, filter %s",
	            (double)n / time_ns_to_s(window_ns), hmd->pose_stats.orient_error_sum_rad / n * 180.0 / M_PI,
	            hmd->pose_stats.orient_error_max_rad * 180.0 / M_PI, hmd->pose_stats.pos_residual_sum_m / n * 1000.0,
	            hmd->pose_stats.snaps, hmd->use_pose_filter ? "on" : "off");

	memset(&hmd->pose_stats, 0, sizeof(hmd->pose_stats));
	hmd->pose_stats.window_start_ns = vts_ns;
}

//! Logs what the headset says about its tracking: every change (a burst only counted), and a summary every 30 s. data_lock held.
static void
slam_watch_locked(struct psvr2_hmd *hmd, timepoint_ns vts_ns, const uint8_t *record)
{
	struct psvr2_slam_watch *w = &hmd->slam_watch;
	struct psvr2_slam_state before;
	const bool first = !w->have;
	if (psvr2_slam_watch_push(w, vts_ns, record, &before)) {
		const struct psvr2_slam_state *s = &w->now;
		if (first) {
			PSVR2_INFO(hmd, "Headset tracking: record version %04x, state %u %u %u, restarts %u, 6DoF %u, map %08x", s->version,
			           s->state[0], s->state[1], s->state[2], s->restarts, s->six_dof, s->map);
		} else if (hmd->slam_changes_logged++ < 40) {
			PSVR2_INFO(hmd,
			           "Headset tracking: state %u %u %u -> %u %u %u, restarts %u -> %u, 6DoF %u -> %u, map %08x -> %08x; %s; "
			           "mono %.1f ms",
			           before.state[0], before.state[1], before.state[2], s->state[0], s->state[1], s->state[2],
			           before.restarts, s->restarts, before.six_dof, s->six_dof, before.map, s->map,
			           hmd->proximity_sensor != 0 ? "worn" : "not worn", (double)os_monotonic_get_ns() / 1e6);
		}
	}
	const double s = time_ns_to_s(vts_ns - w->since);
	if (s >= 30.0) {
		PSVR2_INFO(hmd,
		           "Headset tracking (%.0f s): %.1f positions a second, longest gap %.0f ms, %u not tracking, %u stuck; moved "
		           "within %.2f x %.2f x %.2f m; restarts %u, 6DoF %u, %u state changes",
		           s, w->poses / s, time_ns_to_ms_f(w->longest_gap), w->not_tracking, w->stuck_poses, w->high[0] - w->low[0],
		           w->high[1] - w->low[1], w->high[2] - w->low[2], w->now.restarts, w->now.six_dof,
		           hmd->slam_changes_logged);
		psvr2_slam_watch_restart_report(w);
		hmd->slam_changes_logged = 0;
	}
}

/*!
 * Every 5 s: how far the headset's position went, how fast it turned, and how many points of the room and how much light its
 * tracking had. A slide with the head still shows here with what the headset saw then. Only for the log.
 */
static void
slam_sight_locked(struct psvr2_hmd *hmd, timepoint_ns vts_ns, const uint8_t *record)
{
	float p[3], in_map[3];
	memcpy(p, record + 0x10, sizeof(p));
	memcpy(in_map, record + 0x2C, sizeof(in_map)); // where its own world is in the map it was told of, if any
	if (hmd->slam_sight.poses > 0 && vts_ns - hmd->slam_sight.since >= 5 * (timepoint_ns)U_TIME_1S_IN_NS) {
		const uint32_t n = hmd->slam_sight.pictures > 0 ? hmd->slam_sight.pictures : 1;
		const float *from = hmd->slam_sight.from;
		PSVR2_INFO(hmd,
		           "Headset's sight (%.0f s): moved %.1f cm, turned at most %.0f deg/s, %s; %u of %u not tracking; %u pictures "
		           "with %u points (fewest %u), brightness %u; map offset %.2f %.2f %.2f",
		           time_ns_to_s(vts_ns - hmd->slam_sight.since),
		           100.0f * sqrtf((p[0] - from[0]) * (p[0] - from[0]) + (p[1] - from[1]) * (p[1] - from[1]) +
		                          (p[2] - from[2]) * (p[2] - from[2])),
		           hmd->slam_sight.max_gyro * 180.0f / (float)M_PI, hmd->proximity_sensor != 0 ? "worn" : "not worn",
		           hmd->slam_sight.not_tracking, hmd->slam_sight.poses, hmd->slam_sight.pictures,
		           hmd->slam_sight.points / n, hmd->slam_sight.fewest_points, hmd->slam_sight.brightness / n, in_map[0],
		           in_map[1], in_map[2]);
		U_ZERO(&hmd->slam_sight);
	}
	if (hmd->slam_sight.poses++ == 0) {
		hmd->slam_sight.since = vts_ns;
		memcpy(hmd->slam_sight.from, p, sizeof(p));
	}
	hmd->slam_sight.not_tracking += !psvr2_slam_tracked(&hmd->slam_watch.now) ? 1 : 0;
	hmd->slam_sight.max_gyro = fmaxf(hmd->slam_sight.max_gyro, m_vec3_len(hmd->last_gyro));
}

static void
process_slam_record(struct psvr2_hmd *hmd, uint8_t *buf, int bytes_read)
{
	struct slam_usb_record slam;
	assert(bytes_read >= (int)sizeof(struct slam_usb_record));
	memcpy(&slam, buf, sizeof(struct slam_usb_record));

	__atomic_store_n(&hmd->checks.slam_ended, false, __ATOMIC_RELEASE);

	/*
	 * Before anything of it is used. The first motion samples come 2 to 5 seconds before the first position; what's there with them
	 * is left over from the session before (2026-12-26 21:55: six positions, 17 minutes old, and the first one became the middle
	 * of the room).
	 */
	const uint32_t slam_us = __le32_to_cpu(slam.vts_ts_us);
	if (!psvr2_slam_pose_usable(&slam)) {
		if (hmd->checks.wrong_poses++ % 600 == 0) {
			PSVR2_WARN(hmd, "Head position that isn't one left out (%u so far)", hmd->checks.wrong_poses);
		}
		return;
	}
#ifdef XRT_OS_OSX
	if (usb2.on) {
		os_mutex_lock(&hmd->data_lock);
		const bool in_time = psvr2_usb2_time(&usb2, &hmd->checks.imu, slam_us, (int64_t)os_monotonic_get_ns(),
		                                     &hmd->last_imu_vts_ns, &hmd->hw2mono_vts);
		if (in_time) {
			hmd->last_imu_vts_us = slam_us;
			hmd->timestamp_samples = TIMESTAMP_SAMPLES;
		}
		os_mutex_unlock(&hmd->data_lock);
		if (!in_time) {
			return;
		}
	}
#endif
	int64_t step_ns = 0;
	if (hmd->timestamp_samples < TIMESTAMP_SAMPLES ||
	    !psvr2_stream_time_usable(&hmd->checks.slam, &hmd->checks.imu, slam_us, (int64_t)os_monotonic_get_ns(), &step_ns)) {
		if (hmd->checks.old_poses++ % 600 == 0) {
			PSVR2_WARN(hmd, "Head position that isn't from now left out (%u so far): %.1f s from the motion samples",
			           hmd->checks.old_poses, (double)(int32_t)(slam_us - hmd->checks.imu.last.us) / 1e6);
		}
		return;
	}

	os_mutex_lock(&hmd->data_lock);

	const struct xrt_quat old_pose_orientation = hmd->last_slam_pose.orientation;
	const struct xrt_vec3 last_position = hmd->pose.position;

	hmd->last_slam_vts_us = slam_us;
	const timepoint_ns vts_ns = hmd->last_slam_vts_ns = hmd->last_imu_vts_ns + step_ns;

	slam_watch_locked(hmd, vts_ns, buf);
	slam_sight_locked(hmd, vts_ns, buf);
	const bool stuck = psvr2_slam_watch_stuck(&hmd->slam_watch);

	//@todo: Manual axis correction should come from calibration somewhere I think
	hmd->last_slam_pose.position.x = __lef32_to_cpu(slam.pos[2]);
	hmd->last_slam_pose.position.y = __lef32_to_cpu(slam.pos[1]);
	hmd->last_slam_pose.position.z = -__lef32_to_cpu(slam.pos[0]);
	hmd->last_slam_pose.orientation.w = __lef32_to_cpu(slam.orient[0]);
	hmd->last_slam_pose.orientation.x = -__lef32_to_cpu(slam.orient[2]);
	hmd->last_slam_pose.orientation.y = -__lef32_to_cpu(slam.orient[1]);
	hmd->last_slam_pose.orientation.z = __lef32_to_cpu(slam.orient[3]);

	// Always choose nearest quaternion to last slam pose. This prevents the motion estimation from thinking the
	// device has rotated nearly 360 degrees when the SLAM tracker gives us the 2nd poled quaternion for the
	// orientation, since it does not appear to do any kind of continuity checking itself.
	if (math_quat_dot(&old_pose_orientation, &hmd->last_slam_pose.orientation) < 0.0f) {
		hmd->last_slam_pose.orientation.w = -hmd->last_slam_pose.orientation.w;
		hmd->last_slam_pose.orientation.x = -hmd->last_slam_pose.orientation.x;
		hmd->last_slam_pose.orientation.y = -hmd->last_slam_pose.orientation.y;
		hmd->last_slam_pose.orientation.z = -hmd->last_slam_pose.orientation.z;
	}

	struct xrt_pose tmp = hmd->slam_correction_pose;
	math_quat_normalize(&tmp.orientation);
	math_quat_rotate(&tmp.orientation, &hmd->last_slam_pose.orientation, &hmd->pose.orientation);
	hmd->pose.position = hmd->last_slam_pose.position;
	math_vec3_accum(&tmp.position, &hmd->pose.position);

	if (hmd->recenter_enabled) {
		if (!hmd->recenter_done) {
			// Head at the origin, facing -Z, keeping the headset's gravity alignment (yaw only).
			struct xrt_vec3 fwd = {0, 0, -1};
			math_quat_rotate_vec3(&hmd->pose.orientation, &fwd, &fwd);
			float yaw = atan2f(-fwd.x, -fwd.z);
			struct xrt_quat yaw_q;
			math_quat_from_angle_vector(yaw, &(struct xrt_vec3){0, 1, 0}, &yaw_q);
			struct xrt_pose start = {.orientation = yaw_q, .position = hmd->pose.position};
			math_pose_invert(&start, &hmd->recenter_pose);
			hmd->recenter_done = true;
			u_startup_mark("headset: first head-tracking (SLAM) pose");
			PSVR2_INFO(hmd,
			           "Re-centered SLAM space on the first pose: head was at (%.3f, %.3f, %.3f), yaw %.1f deg",
			           start.position.x, start.position.y, start.position.z, yaw * 180.0f / (float)M_PI);
		}
		math_pose_transform(&hmd->recenter_pose, &hmd->pose, &hmd->pose);
	}

	// Before anything uses the pose: the view, the controllers' cameras and the room all get the same position.
	struct xrt_vec3 room_step = XRT_VEC3_ZERO;
	if (hmd->room_hold != NULL) {
		const struct xrt_vec3 before = hmd->room_correction.now;
		const struct xrt_vec3 added = psvr2_room_correction_step(&hmd->room_correction, vts_ns);
		math_vec3_accum(&before, &hmd->pose.position);
		room_step = m_vec3_sub(added, before);
	}

	/*
	 * Only a position the headset tracked is one. Where it can't see enough (on a table, in the dark, a hand before the
	 * cameras) it guesses on from its motion sensors: 17-41 cm away within seconds on a table, 94% of the records marked so
	 * (2026-12-25 17:53). Until it tracks again the filter goes on from the motion sensors for a moment, then stays.
	 */
	struct xrt_space_relation here = {.pose.position = hmd->slam_latch.have ? last_position : hmd->pose.position};
	if (hmd->use_pose_filter) {
		psvr2_pose_filter_get(&hmd->pose_filter, vts_ns, &here);
	}
	const float ours[3] = {here.pose.position.x, here.pose.position.y, here.pose.position.z};
	float at[3] = {hmd->pose.position.x, hmd->pose.position.y, hmd->pose.position.z};
	const uint32_t latches = hmd->slam_latch.latches;
	const timepoint_ns last_taken = hmd->slam_latch.last_ts;
	const uint8_t restarts = hmd->slam_latch.restarts;
	const bool settling = hmd->slam_latch.settling;
	const bool taken = psvr2_slam_latch_push(&hmd->slam_latch, vts_ns, &hmd->slam_watch.now, stuck, ours, at);
	hmd->pose.position = taken ? (struct xrt_vec3){at[0], at[1], at[2]} : here.pose.position;
	if (hmd->slam_latch.latches != latches) {
		const float *off = hmd->slam_latch.offset;
		PSVR2_INFO(hmd, "Headset %s after %.2f s (restarts %u -> %u): on from where the head is, its world %.1f %.1f %.1f cm off; "
		           "head %.2f m above the floor as it's set",
		           settling ? "tracks, its world settled," : "tracks again",
		           time_ns_to_s(vts_ns - last_taken), restarts, hmd->slam_latch.restarts, off[0] * 100.0f, off[1] * 100.0f,
		           off[2] * 100.0f, at[1] + hmd->base.tracking_origin->initial_offset.position.y);
	}
	if (taken) {
		if (hmd->room_hold_since == 0 || vts_ns - hmd->room_hold_last > (timepoint_ns)U_TIME_1S_IN_NS) {
			hmd->room_hold_since = vts_ns; // the first position, or the first one after a gap
		}
		hmd->room_hold_last = vts_ns;
	}

#ifdef XRT_OS_OSX
	if (usb2.on) {
		psvr2_usb2_push_rate(&usb2, &hmd->pose_filter, vts_ns, &hmd->pose.orientation);
		hmd->last_gyro = usb2.rate;
	}
#endif
	struct psvr2_pose_filter_update filter_update = {0};
	if (!taken) {
		psvr2_pose_filter_push_slam_orientation(&hmd->pose_filter, vts_ns, &hmd->pose.orientation);
	} else {
		psvr2_pose_filter_push_slam(&hmd->pose_filter, vts_ns, &hmd->pose, &filter_update);
	}
#ifdef XRT_OS_OSX
	if (usb2.on) {
		position_lost_locked(hmd, vts_ns); // else with every motion sample
	}
#endif
	// What the room correction adds from this pose on: by itself, so the filter doesn't take it for movement or a slide.
	psvr2_pose_filter_shift(&hmd->pose_filter, &room_step);
	math_vec3_accum(&room_step, &hmd->pose.position);

	// Copied under the lock for the constellation tracker's camera placement below.
	const struct xrt_pose head_pose_for_tracker = hmd->pose;

	if (hmd->basalt != NULL) {
		if (hmd->ref_pend_count == ARRAY_SIZE(hmd->ref_pend)) {
			memmove(&hmd->ref_pend[0], &hmd->ref_pend[1], sizeof(hmd->ref_pend[0]) * (ARRAY_SIZE(hmd->ref_pend) - 1));
			hmd->ref_pend_count--;
		}
		hmd->ref_pend[hmd->ref_pend_count].ts = vts_ns;
		hmd->ref_pend[hmd->ref_pend_count].pose = hmd->pose;
		hmd->ref_pend_count++;
	}
	psvr2_pose_stats_update_locked(hmd, vts_ns, &filter_update);

	if (hmd->room_record != NULL) {
		const struct psvr2_room_record_pose p = {
		    .vts_ns = vts_ns,
		    .pose = {hmd->pose.position.x, hmd->pose.position.y, hmd->pose.position.z, hmd->pose.orientation.x,
		             hmd->pose.orientation.y, hmd->pose.orientation.z, hmd->pose.orientation.w},
		    .added = {hmd->room_correction.now.x, hmd->room_correction.now.y, hmd->room_correction.now.z},
		    .worn = hmd->proximity_sensor != 0,
		};
		psvr2_room_record_push(hmd->room_record, PSVR2_ROOM_RECORD_SLAM, os_monotonic_get_ns(), buf,
		                       sizeof(struct slam_usb_record), &p, sizeof(p));
	}
	if (hmd->record_file != NULL) {
		fprintf(hmd->record_file, "S,%" PRId64 ",%" PRId64 ",%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f\n",
		        (int64_t)os_monotonic_get_ns(), (int64_t)vts_ns, hmd->pose.position.x, hmd->pose.position.y,
		        hmd->pose.position.z, hmd->pose.orientation.x, hmd->pose.orientation.y,
		        hmd->pose.orientation.z, hmd->pose.orientation.w);
	}
	os_mutex_unlock(&hmd->data_lock);

	PSVR2_TRACE(hmd, "SLAM - %d leftover bytes", (int)sizeof(slam.remainder));
	PSVR2_TRACE_HEX(hmd, slam.remainder, sizeof(slam.remainder));

	struct xrt_pose_sample pose_sample = {
	    .timestamp_ns = vts_ns,
	    .pose = hmd->pose,
	};

	struct xrt_space_relation relation = {
	    .pose = pose_sample.pose,
	    .relation_flags = (enum xrt_space_relation_flags)(
	        XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
	        XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT),
	};

	struct xrt_space_relation cam0_relation = {
	    .pose = {.orientation = {.x = __lef32_to_cpu(slam.cam0orient[0]),
	                             .y = __lef32_to_cpu(slam.cam0orient[1]),
	                             .z = __lef32_to_cpu(slam.cam0orient[2]),
	                             .w = __lef32_to_cpu(slam.cam0orient[3])},
	             .position =
	                 {
	                     .x = __lef32_to_cpu(slam.cam0offset[0]),
	                     .y = __lef32_to_cpu(slam.cam0offset[1]),
	                     .z = __lef32_to_cpu(slam.cam0offset[2]),
	                 }},
	    .relation_flags = (enum xrt_space_relation_flags)(
	        XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
	        XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT),
	};

	/*
	 * The constellation tracker's cameras are placed relative to this origin. The record's cam0 fields are always
	 * identity on hardware (recorded over a whole session), which made the tracker treat the cameras as fixed in
	 * the room: controllers swung away or flew off whenever the head moved. Use the tracked head pose (same space
	 * as the head pose we report, so controllers and head agree); the camera mount is applied per camera.
	 */
	// In the head frame (like the camera-to-head calibration and the pose we report), not the IMU/SLAM body.
	struct xrt_space_relation head_relation_for_tracker = {
	    .relation_flags = cam0_relation.relation_flags,
	};
	math_pose_transform(&head_pose_for_tracker, &hmd->T_imu_head, &head_relation_for_tracker.pose);
	psvr2_constellation_tracking_source_push(hmd->constellation_origin_source, &head_relation_for_tracker, vts_ns);

	if (hmd->record_file != NULL) {
		// Raw camera 0 fields next to the head pose, to work out which frame they are in (offline).
		os_mutex_lock(&hmd->data_lock);
		fprintf(hmd->record_file, "C,%" PRId64 ",%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f\n", (int64_t)vts_ns,
		        cam0_relation.pose.position.x, cam0_relation.pose.position.y, cam0_relation.pose.position.z,
		        cam0_relation.pose.orientation.x, cam0_relation.pose.orientation.y,
		        cam0_relation.pose.orientation.z, cam0_relation.pose.orientation.w);
		os_mutex_unlock(&hmd->data_lock);
	}

	m_relation_history_push_with_motion_estimation(hmd->slam_relation_history, &relation, pose_sample.timestamp_ns);
}

#ifdef XRT_OS_OSX
/*
 * WP-10 (macOS port): test-only seam for macos/tests/headset_sim — the simulated-headset test feeds raw USB
 * transfers (a status report with its IMU records, a 512 byte SLAM record) into this file's own decoding
 * (process_status_report, process_slam_record), which are static here and have no other entry point. Purely
 * additive: no other line of this file changes, the driver never calls these, and Linux/Windows do not compile
 * this block at all.
 */
void
psvr2_sim_process_status_report(struct psvr2_hmd *hmd, uint8_t *buf, int bytes_read, timepoint_ns received_ns)
{
	process_status_report(hmd, buf, bytes_read, received_ns);
}

void
psvr2_sim_process_slam_record(struct psvr2_hmd *hmd, uint8_t *buf, int bytes_read)
{
	process_slam_record(hmd, buf, bytes_read);
}
#endif

/*
 *
 * The room's pictures against the headset's slide (psvr2_room_hold.h).
 *
 */

// A RelocPre packet (ovrn_reloc.cpp has the same): the picture, then the camera's number, matrix and pose.
#define ROOM_PACKET_HEADER 0x2c
#define ROOM_PACKET_IMAGE 0x36e68
#define ROOM_PACKET_TAIL 0x9ae68
#define ROOM_PACKET_TAIL_SIZE (72 * 4)
#define ROOM_PICTURE_SIZE (PSVR2_ROOM_HOLD_SIDE * PSVR2_ROOM_HOLD_SIDE)

//! One bottom camera's picture of the room, as it came.
struct room_hold_picture
{
	int64_t host_ns;
	uint32_t ts_us;
	uint32_t tail[ROOM_PACKET_TAIL_SIZE / 4];
	uint8_t pixels[ROOM_PICTURE_SIZE];
};

//! USB thread: keeps the newest picture for the comparing thread.
static void
room_hold_packet(struct psvr2_hmd *hmd, const uint8_t *packet, size_t size, int64_t host_ns)
{
	if (hmd->room_hold == NULL || size < ROOM_PACKET_HEADER + ROOM_PACKET_TAIL + ROOM_PACKET_TAIL_SIZE) {
		return;
	}
	uint32_t camera, points, light = 0;
	memcpy(&points, packet + ROOM_PACKET_HEADER + 4, sizeof(points)); // the room points the headset found in it
	points = __le32_to_cpu(points);
	for (int i = 0; i < ROOM_PICTURE_SIZE; i += ROOM_PICTURE_SIZE / 1024) {
		light += packet[ROOM_PACKET_HEADER + ROOM_PACKET_IMAGE + i];
	}
	os_mutex_lock(&hmd->data_lock);
	hmd->slam_sight.fewest_points =
	    hmd->slam_sight.pictures == 0 || points < hmd->slam_sight.fewest_points ? points : hmd->slam_sight.fewest_points;
	hmd->slam_sight.pictures++;
	hmd->slam_sight.points += points;
	hmd->slam_sight.brightness += light / 1024;
	os_mutex_unlock(&hmd->data_lock);
	memcpy(&camera, packet + ROOM_PACKET_HEADER + ROOM_PACKET_TAIL, sizeof(camera));
	if (__le32_to_cpu(camera) > 1) {
		return; // the top cameras: nothing gives their distances
	}
	os_thread_helper_lock(&hmd->room_hold_thread);
	struct room_hold_picture *p = hmd->room_hold_new;
	p->host_ns = host_ns;
	memcpy(&p->ts_us, packet + ROOM_PACKET_HEADER, sizeof(p->ts_us));
	memcpy(p->tail, packet + ROOM_PACKET_HEADER + ROOM_PACKET_TAIL, sizeof(p->tail));
	memcpy(p->pixels, packet + ROOM_PACKET_HEADER + ROOM_PACKET_IMAGE, sizeof(p->pixels));
	hmd->room_hold_have = true;
	os_thread_helper_signal_locked(&hmd->room_hold_thread);
	os_thread_helper_unlock(&hmd->room_hold_thread);
	if (hmd->room_record != NULL) {
		uint32_t head[ROOM_PACKET_TAIL_SIZE / 4 + 1];
		memcpy(head, packet + ROOM_PACKET_HEADER + ROOM_PACKET_TAIL, ROOM_PACKET_TAIL_SIZE);
		memcpy(&head[ROOM_PACKET_TAIL_SIZE / 4], packet + ROOM_PACKET_HEADER, 4);
		psvr2_room_record_push(hmd->room_record, PSVR2_ROOM_RECORD_PICTURE, host_ns, head, sizeof(head),
		                       packet + ROOM_PACKET_HEADER + ROOM_PACKET_IMAGE, ROOM_PICTURE_SIZE);
	}
}

static float
room_hold_float(uint32_t v)
{
	float f;
	v = __le32_to_cpu(v);
	memcpy(&f, &v, sizeof(f));
	return f;
}

//! Compares @p p with the room as seen before and gives what it finds to the head position.
static void
room_hold_compare(struct psvr2_hmd *hmd, const struct room_hold_picture *p)
{
	os_mutex_lock(&hmd->data_lock);
	/*
	 * When it was taken: the packet's time is on the headset's clock, as the tracking records' is. If it isn't within what
	 * a picture can be old, the measured 90 ms (ovrn_reloc.cpp, two sessions).
	 */
	const int32_t old_us = (int32_t)(hmd->last_slam_vts_us - __le32_to_cpu(p->ts_us));
	const bool known = old_us > -50 * 1000 && old_us < 400 * 1000;
	const timepoint_ns ts = hmd->last_slam_vts_ns - (known ? (timepoint_ns)old_us * U_TIME_1US_IN_NS : 90 * U_TIME_1MS_IN_NS);
	// And while the headset tracked: a picture from where the head only seems to be teaches the wrong room.
	const bool ready = hmd->room_hold_since != 0 && ts - hmd->room_hold_since > 3 * (timepoint_ns)U_TIME_1S_IN_NS &&
	                   hmd->room_hold_last >= ts;
	const bool reset = hmd->room_hold_reset_due;
	hmd->room_hold_reset_due = false;
	os_mutex_unlock(&hmd->data_lock);
	if (reset) {
		psvr2_room_hold_reset(hmd->room_hold);
	}
	struct xrt_space_relation now = XRT_SPACE_RELATION_ZERO, before = XRT_SPACE_RELATION_ZERO;
	const timepoint_ns apart = 33 * U_TIME_1MS_IN_NS;
	if (!ready || m_relation_history_get(hmd->slam_relation_history, ts, &now) == M_RELATION_HISTORY_RESULT_INVALID ||
	    m_relation_history_get(hmd->slam_relation_history, ts - apart, &before) == M_RELATION_HISTORY_RESULT_INVALID) {
		return; // the headset's tracking has just begun: it settles first
	}
	struct psvr2_room_picture picture = {
	    .pixels = p->pixels,
	    .camera = (int)__le32_to_cpu(p->tail[0]),
	    .fx = room_hold_float(p->tail[2]),
	    .cx = room_hold_float(p->tail[4]),
	    .fy = room_hold_float(p->tail[6]),
	    .cy = room_hold_float(p->tail[7]),
	    .ts = ts,
	};
	math_pose_transform(&now.pose, &hmd->T_imu_head, &picture.head);
	const float dot = fminf(1.0f, fabsf(math_quat_dot(&now.pose.orientation, &before.pose.orientation)));
	picture.turn_rad_s = 2.0f * acosf(dot) / (float)time_ns_to_s(apart);
	os_mutex_lock(&hmd->data_lock);
	picture.added = psvr2_room_correction_added(&hmd->room_correction, ts);
	os_mutex_unlock(&hmd->data_lock);

	struct psvr2_room_hold_info info;
	psvr2_room_hold_look(hmd->room_hold, &picture, &info);

	struct xrt_vec3 added = XRT_VEC3_ZERO;
	os_mutex_lock(&hmd->data_lock);
	if (info.result == PSVR2_ROOM_HOLD_MEASURED && !hmd->room_hold_reset_due) {
		psvr2_room_correction_measured(&hmd->room_correction, ts, &info.off);
	}
	added = hmd->room_correction.now;
	os_mutex_unlock(&hmd->data_lock);
	const int64_t at = ts;
	psvr2_room_record_push(hmd->room_record, PSVR2_ROOM_RECORD_LOOK, p->host_ns, &at, sizeof(at), &info, sizeof(info));

	// For the log, every 30 s.
	hmd->room_hold_looks++;
	if (info.result == PSVR2_ROOM_HOLD_MEASURED) {
		hmd->room_hold_measured++;
		hmd->room_hold_agree += (uint32_t)info.agree;
		if (!hmd->room_hold_said) {
			hmd->room_hold_said = true;
			PSVR2_INFO(hmd, "Room pictures: the head position is checked against them (%d of %d patches agree, picture %d ms old%s)",
			           info.agree, info.found, known ? old_us / 1000 : 90, known ? "" : " assumed");
		}
	}
	if (hmd->room_hold_report_ns == 0) {
		hmd->room_hold_report_ns = p->host_ns;
	} else if (p->host_ns - hmd->room_hold_report_ns > 30 * (int64_t)U_TIME_1S_IN_NS) {
		PSVR2_INFO(hmd,
		           "Room pictures (30 s): %u compared, %u gave the position (%u patches each), %d views; taken out of the "
		           "headset's slide so far %.1f %.1f %.1f cm",
		           hmd->room_hold_looks, hmd->room_hold_measured,
		           hmd->room_hold_measured > 0 ? hmd->room_hold_agree / hmd->room_hold_measured : 0, info.views,
		           added.x * 100.0f, added.y * 100.0f, added.z * 100.0f);
		hmd->room_hold_report_ns = p->host_ns;
		hmd->room_hold_looks = hmd->room_hold_measured = hmd->room_hold_agree = 0;
	}
}

static void *
room_hold_thread(void *ptr)
{
	struct psvr2_hmd *hmd = (struct psvr2_hmd *)ptr;
	os_thread_name_self("PSVR2 room hold");
	os_thread_helper_lock(&hmd->room_hold_thread);
	while (os_thread_helper_is_running_locked(&hmd->room_hold_thread)) {
		if (!hmd->room_hold_have) {
			os_thread_helper_wait_locked(&hmd->room_hold_thread);
			continue;
		}
		struct room_hold_picture *p = hmd->room_hold_new;
		hmd->room_hold_new = hmd->room_hold_work;
		hmd->room_hold_work = p;
		hmd->room_hold_have = false;
		os_thread_helper_unlock(&hmd->room_hold_thread);
		room_hold_compare(hmd, p);
		os_thread_helper_lock(&hmd->room_hold_thread);
	}
	os_thread_helper_unlock(&hmd->room_hold_thread);
	return NULL;
}

/*!
 * Before the USB streams. The bottom cameras' straightened pictures in the head: turned as measured from two sessions' packets
 * (ovrn_reloc.cpp's mounts and link; the rest is learned from the head's turns), placed as the controllers' camera rig is.
 */
static void
room_hold_start(struct psvr2_hmd *hmd)
{
	if (!debug_get_bool_option_psvr2_room_hold()) {
		return;
	}
	static const float to_head[2][9] = {
	    {0.998427f, -0.026838f, 0.049228f, -0.013419f, -0.966865f, -0.254934f, 0.054440f, 0.253874f, -0.965705f},
	    {0.998065f, -0.021019f, 0.058532f, -0.005208f, -0.966102f, -0.258111f, 0.061974f, 0.257307f, -0.964341f},
	};
	static const struct xrt_vec3 at[2] = {{-0.029f, -0.016f, -0.113f}, {0.050f, -0.015f, -0.113f}};
	hmd->room_hold_new = U_TYPED_CALLOC(struct room_hold_picture);
	hmd->room_hold_work = U_TYPED_CALLOC(struct room_hold_picture);
	struct psvr2_room_hold *hold = psvr2_room_hold_create();
	for (int i = 0; i < 2; i++) {
		psvr2_room_hold_set_camera(hold, i, to_head[i], &at[i]);
	}
	if (os_thread_helper_init(&hmd->room_hold_thread) != 0) {
		psvr2_room_hold_destroy(&hold);
		return;
	}
	hmd->room_hold = hold;
	if (debug_get_option_psvr2_record_room() != NULL) {
		hmd->room_record = psvr2_room_record_create(debug_get_option_psvr2_record_room(), 60.0f);
	}
	if (os_thread_helper_start(&hmd->room_hold_thread, room_hold_thread, hmd) != 0) {
		PSVR2_ERROR(hmd, "Room pictures: their thread didn't start, the headset's slide stays in");
		os_thread_helper_destroy(&hmd->room_hold_thread);
		psvr2_room_hold_destroy(&hmd->room_hold);
	}
}

//! After the USB thread.
static void
room_hold_stop(struct psvr2_hmd *hmd)
{
	if (hmd->room_hold != NULL) {
		os_thread_helper_destroy(&hmd->room_hold_thread);
		psvr2_room_hold_destroy(&hmd->room_hold);
	}
	psvr2_room_record_destroy(&hmd->room_record);
	free(hmd->room_hold_new);
	free(hmd->room_hold_work);
	hmd->room_hold_new = hmd->room_hold_work = NULL;
}

static void LIBUSB_CALL
slam_xfer_cb(struct libusb_transfer *xfer)
{
	DRV_TRACE_MARKER();

	if (!psvr2_usb_xfer_continue(xfer, "SLAM frame")) {
		return;
	}
	if (xfer->actual_length > 0) {
		((struct psvr2_hmd *)xfer->user_data)->seen_slam = true;
	}

	struct psvr2_hmd *hmd = xfer->user_data;
	if (xfer->actual_length > 0) {
		psvr2_camera_recorder_push(hmd->slam_recorder, os_monotonic_get_ns(), xfer->buffer,
		                           (size_t)xfer->actual_length, NULL);
	}
	if (xfer->actual_length == sizeof(struct slam_usb_record)) {
		process_slam_record(hmd, xfer->buffer, xfer->actual_length);
	}

	os_mutex_lock(&hmd->data_lock);
	psvr2_usb_submit_again(hmd, xfer, "SLAM frame");
	os_mutex_unlock(&hmd->data_lock);
}


static void LIBUSB_CALL
led_xfer_cb(struct libusb_transfer *xfer)
{
	DRV_TRACE_MARKER();

	if (!psvr2_usb_xfer_continue(xfer, "LED Detector")) {
		return;
	}

	struct psvr2_hmd *hmd = xfer->user_data;

	uint8_t *buffer = xfer->buffer;

	if (xfer->actual_length == 0) {
		goto led_xfer_end;
	}

	if (xfer->actual_length != 36944) {
		PSVR2_WARN(hmd, "Got LD data of unexpected size %d", xfer->actual_length);
		goto led_xfer_end;
	}

	if (buffer[0] != 'L' || buffer[1] != 'D') {
		PSVR2_WARN(hmd, "Got LD data of unexpected header %d %d", buffer[0], buffer[1]);
		goto led_xfer_end;
	}

	// PSVR2_INFO_HEX(hmd, xfer->buffer, xfer->actual_length);

#if 0
	FILE *out = fopen("LED_DETECTOR_DATA.bin", "wb");
	size_t written = 0;
	while (written < (size_t)xfer->actual_length) {
		written += fwrite(buffer + written, 1, xfer->actual_length - written, out);
	}
	fflush(out);
	fclose(out);
#endif

	// @todo this is invalid on some arches, pointer may not be aligned.
	struct ld_payload *payload = (struct ld_payload *)buffer;

	// Once, a second in: did the headset take the LED detector settings? It echoes them in header bytes 24-63.
	if (!hmd->ld_config_checked && debug_get_bool_option_psvr2_sony_ld_config() && hmd->ld_stats_frames >= 60) {
		hmd->ld_config_checked = true;
		const uint8_t *h = (const uint8_t *)&payload->header;
		static const uint8_t want_09[4] = {0xb4, 0x20, 0x40, 0x20};
		static const uint8_t want_14[8] = {0x00, 0x00, 0xaa, 0x42, 0x00, 0x00, 0xfa, 0x43}; // 85.0f, 500.0f
		bool ok = memcmp(h + 24, want_09, 4) == 0 && memcmp(h + 32, want_14, 8) == 0;
		PSVR2_INFO(hmd, "LED detector settings %s (header %02x %02x %02x %02x ... %02x %02x %02x %02x %02x %02x %02x %02x)",
		           ok ? "applied" : "NOT applied", h[24], h[25], h[26], h[27], h[32], h[33], h[34], h[35], h[36], h[37],
		           h[38], h[39]);
	}

	{
		/*
		 * What the headset says its LED detector runs with (gain and exposure, floats at header bytes 32 and 36): logged
		 * whenever it changes. Report 0x14 changes these at any time (2026-11-20: 500-8000 us all echoed) but not the
		 * camera images (their brightness stayed the same): it sets the LED detector only.
		 */
		const uint8_t *h = (const uint8_t *)&payload->header;
		float gain, exposure;
		memcpy(&gain, h + 32, sizeof(gain));
		memcpy(&exposure, h + 36, sizeof(exposure));
		if (gain != hmd->ld_echo_gain || exposure != hmd->ld_echo_exposure) {
			hmd->ld_echo_gain = gain;
			hmd->ld_echo_exposure = exposure;
			PSVR2_INFO(hmd, "Headset LED detector now: gain %.0f, exposure %.0f", gain, exposure);
		}
	}

	PSVR2_TRACE(hmd, "timestamp: %u, frame_counter: %u, unk3: %u", payload->header.timestamp,
	            payload->header.frame_counter, payload->header.unk3);

	/*
	 * The LD timestamp is a 32-bit microsecond counter that appears to share the VTS clock of the IMU records
	 * (same width and units; PSVR2Toolkit also maps camera timestamps through the IMU timestamp offset). Unwrap
	 * it against the last IMU VTS sample and move it into host monotonic time.
	 */
	os_mutex_lock(&hmd->data_lock);
	int32_t ld_vts_delta_us = (int32_t)(payload->header.timestamp - hmd->last_imu_vts_us);
	timepoint_ns ld_vts_ns = hmd->last_imu_vts_ns + (timepoint_ns)ld_vts_delta_us * U_TIME_1US_IN_NS;
	/*
	 * The offset follows the minimum-delay tracker, slew limited so the camera's hardware cadence passes through.
	 * It used to be latched from hw2mono_vts on the first frame (often tens of ms off before the tracker was ready)
	 * and slewed at 2us/frame, which is just the headset's real VTS -> host skew (~120ppm, 16683.4us VTS vs 16681.4us
	 * host frames), so it never caught up: camera timestamps sat 23-80ms in the future and drifted ~120us/s, which
	 * moved the controller LED window and misaligned the optical poses with the IMUs. Now LD frames wait for the
	 * tracker, a far-off offset re-latches at once, and the slew (10us/frame) covers the skew with room to spare.
	 */
	timepoint_ns ld_tracked_ns;
	bool have_tracked = hmd->ld_clock != NULL &&
	                    m_clock_windowed_skew_tracker_to_local(hmd->ld_clock, ld_vts_ns, &ld_tracked_ns);
	if (have_tracked) {
		time_duration_ns target_offset_ns = ld_tracked_ns - ld_vts_ns;
		const time_duration_ns max_slew_ns = U_TIME_1US_IN_NS * 10;
		time_duration_ns d = target_offset_ns - hmd->ld_offset_ns;
		timepoint_ns now_ns = (timepoint_ns)os_monotonic_get_ns();
		/*
		 * Re-latch above 0.3ms (was 2ms). At startup the offset was 1.5-3.5ms off its target (02:54) and slewed
		 * there at the 10us/frame limit, ~600us/s for 3-6s; LED calibration started meanwhile and chased a window
		 * moving ~550us/s (left edge 5557 -> 7312 -> 8793us in successive passes), so the first controller took
		 * 13s. Settled, the timestamps stay within +-70us of the camera's steady cadence (02:03, 02:54), well
		 * inside 0.3ms, so the slew still carries the cadence and the real skew.
		 */
		if (!hmd->ld_offset_valid || d > U_TIME_1US_IN_NS * 300 || d < -U_TIME_1US_IN_NS * 300) {
			hmd->ld_offset_ns = target_offset_ns;
			if (!hmd->ld_offset_valid) {
				hmd->ld_offset_valid_since_ns = now_ns;
			}
			hmd->ld_offset_valid = true;
			hmd->ld_offset_steady_since_ns = now_ns;
		} else {
			hmd->ld_offset_ns += CLAMP(d, -max_slew_ns, max_slew_ns);
		}
		/*
		 * Camera frames go to the tracker and LED sync only once the offset hasn't had to re-latch (more than 0.3ms
		 * off) for 0.5s (was 1s; with the startup backlog skipped it moves <0.1ms/s by then): the tracker's own estimate also moves while it fills (02:03: 31ms off at start, 11.5ms at
		 * 2s, 3ms at 6s). Requiring it within 0.1ms of the tracker instead never held (12:06: hit the 8s limit), the
		 * tracker's frame-to-frame noise is larger than that, and delayed tracking 8s. Once only, so a later hiccup
		 * can't stop tracking; at most 8s after the offset became valid.
		 */
		if (!hmd->ld_clock_settled && hmd->ld_offset_valid &&
		    (now_ns - hmd->ld_offset_steady_since_ns >= (timepoint_ns)U_TIME_1MS_IN_NS * 500 ||
		     now_ns - hmd->ld_offset_valid_since_ns >= (timepoint_ns)U_TIME_1S_IN_NS * 8)) {
			hmd->ld_clock_settled = true;
			PSVR2_INFO(hmd, "Camera clock settled %.1fs after it became valid%s",
			           (double)(now_ns - hmd->ld_offset_valid_since_ns) / 1e9,
			           now_ns - hmd->ld_offset_steady_since_ns >= (timepoint_ns)U_TIME_1MS_IN_NS * 500
			               ? ""
			               : " (time limit, still moving)");
		}
	}
	timepoint_ns ld_timestamp_ns = ld_vts_ns + hmd->ld_offset_ns;
	bool clock_ready =
	    hmd->timestamp_samples >= TIMESTAMP_SAMPLES && hmd->ld_offset_valid && hmd->ld_clock_settled;
	os_mutex_unlock(&hmd->data_lock);

	if (clock_ready) {
		psvr2_blobwatch_push_ld_payload(hmd->blobwatch, payload, payload->header.frame_counter, ld_timestamp_ns);
	}

	// Raw LED records for the first frames of a recording, to identify the brightness field offline.
	if (hmd->record_file != NULL && hmd->ld_stats_frames < 3000) {
		// The 64 byte LD header too, it has undecoded fields (exposure time is still unknown).
		const uint8_t *hraw = (const uint8_t *)&payload->header;
		fprintf(hmd->record_file, "H,%u,", payload->header.frame_counter);
		for (size_t b = 0; b < sizeof(payload->header); b++) {
			fprintf(hmd->record_file, "%02x", hraw[b]);
		}
		fprintf(hmd->record_file, "\n");

		for (int c = 0; c < 4; c++) {
			const struct ld_camera *cam = &payload->cameras[c];
			for (int j = 0; j < cam->num_leds && j < PSVR2_MAX_LEDS_PER_CAMERA; j++) {
				const uint8_t *raw = (const uint8_t *)&cam->leds[j];
				fprintf(hmd->record_file, "L,%u,%d,", payload->header.frame_counter, c);
				for (size_t b = 0; b < sizeof(struct ld_led); b++) {
					fprintf(hmd->record_file, "%02x", raw[b]);
				}
				fprintf(hmd->record_file, "\n");
			}
		}
	}

	// Periodic summary for testing: is LD data arriving, and are LEDs being seen per camera?
	if ((hmd->ld_stats_frames++ % 300) == 0) {
		PSVR2_DEBUG(hmd,
		            "LD stats: frame %u, clock %s, tracker %s, LEDs per camera [%u %u %u %u], "
		            "ts host-now %+.2fms",
		            payload->header.frame_counter, clock_ready ? "ready" : "waiting",
		            hmd->blobwatch != NULL ? "running" : "not created", payload->cameras[0].num_leds,
		            payload->cameras[1].num_leds, payload->cameras[2].num_leds, payload->cameras[3].num_leds,
		            clock_ready ? (double)(ld_timestamp_ns - (timepoint_ns)os_monotonic_get_ns()) / 1e6 : 0.0);
	}

	uint32_t ld_frames_delta =
	    hmd->have_last_led_frame ? (uint32_t)(payload->header.frame_counter - hmd->last_led_frame_counter) : 0;

	if (hmd->timing_source && clock_ready) {
		// Use the headset's own frame timestamp rather than USB arrival time, which adds transfer latency and
		// jitter. Sony's driver does the same for camera frames (header timestamp + IMU clock offset), per
		// PSVR2Toolkit's CaesarUsbThreadImage__pollHook.
		struct t_timing_event event = {
		    .type = T_TIMING_EVENT_TYPE_CAMERA_EXPOSURE_START,
		    .camera_exposure_start =
		        {
		            .sequence_id = payload->header.frame_counter,
		            .timestamp_ns = ld_timestamp_ns,
		            // Per frame, so a dropped LD payload doesn't report a doubled period. 0 lets pssense fall
		            // back to its own estimate (first frame, or no frame counter progress).
		            .frame_period_ns = ld_frames_delta > 0 ? (time_duration_ns)(payload->header.timestamp -
		                                                                        hmd->last_led_timestamp_us) *
		                                                         U_TIME_1US_IN_NS / ld_frames_delta
		                                                   : 0,
		            .exposure_time_ns =
		                (time_duration_ns)(debug_get_num_option_psvr2_camera_exposure_us() > 0
		                                       ? debug_get_num_option_psvr2_camera_exposure_us()
		                                       : (debug_get_bool_option_psvr2_sony_ld_config() ? 500 : 840)) *
		                U_TIME_1US_IN_NS,
		            // All blobs the headset detected this frame, for the PS Sense count calibration.
		            .blob_count = (uint32_t)payload->cameras[0].num_leds + payload->cameras[1].num_leds +
		                          payload->cameras[2].num_leds + payload->cameras[3].num_leds,
		            .has_blob_count = true,
		        },
		};
		hmd->last_led_timestamp_us = payload->header.timestamp;
		hmd->last_led_frame_counter = payload->header.frame_counter;
		hmd->have_last_led_frame = true;

		t_timing_event_sink_push_timing_event(hmd->timing_sink, &event);
	}

led_xfer_end:
	os_mutex_lock(&hmd->data_lock);
	psvr2_usb_submit_again(hmd, xfer, "LED Detector");
	os_mutex_unlock(&hmd->data_lock);
}


#ifdef _MSC_VER
#pragma pack(push, 1)
#endif
struct gen_data_hdr
{
	uint16_t magic;
	uint16_t unk1;
	uint32_t len;
	uint16_t entries_unk;
	uint8_t unk2[22];
} PSVR2_PACKED;
static_assert(sizeof(struct gen_data_hdr) == 0x20, "bad size");
#ifdef _MSC_VER
#pragma pack(pop)
#endif

enum gen_data_entry_type
{
	// Position of camera 0 relative to hmd origin.
	GEN_DATA_CAMERA_CALIB_VRTRACE_0 = 0x0a,
	// seems to be debug calibration, zero'd out on my unit
	GEN_DATA_CAMERA_CALIB_VRTRACE_1 = 0x0b,
	GEN_DATA_IMU_CALIB = 0x0c,
	GEN_DATA_IMU_SET_CALIB = 0x0d,
	GEN_DATA_0F = 0x0f,
	GEN_DATA_CALIBRATION_BLOCK = 0x11,
	GEN_DATA_12 = 0x12,
	GEN_DATA_13 = 0x13,
	GEN_DATA_14 = 0x14,
};

struct gen_data_entry
{
	uint16_t type;
	uint8_t unk[2];
	uint32_t size;
	uint32_t offset;
};
static_assert(sizeof(struct gen_data_entry) == 12, "bad data");

static void
take_calibration_block(struct psvr2_hmd *hmd, uint8_t *data, uint32_t size, bool from_cache);

static void LIBUSB_CALL
vd_xfer_cb(struct libusb_transfer *xfer)
{
	DRV_TRACE_MARKER();

	if (!psvr2_usb_xfer_continue(xfer, "GenData")) {
		return;
	}

	struct psvr2_hmd *hmd = xfer->user_data;

	if (xfer->actual_length == 0) {
		goto vd_xfer_end;
	}

	PSVR2_TRACE(hmd, "Parsing VD xfer");

	uint32_t to_go = (uint32_t)xfer->actual_length;
	uint8_t *buf = xfer->buffer;
	while (to_go >= 0x200) {
		struct gen_data_hdr *data_hdr = (struct gen_data_hdr *)buf;

		PSVR2_TRACE(hmd, "Parsing VD at %zu", (size_t)buf - (size_t)xfer->buffer);

		if (buf[0] != 'V' || buf[1] != 'D' || to_go < data_hdr->len || data_hdr->unk1 != 0x200u) {
			PSVR2_ERROR(hmd, "Error parsing gendata");
			break;
		}
		if (!psvr2_vd_block_fits(data_hdr->len, data_hdr->entries_unk, to_go)) {
			PSVR2_ERROR(hmd, "Gendata block with a wrong length %u (%u entries, %u bytes left)", data_hdr->len,
			            data_hdr->entries_unk, to_go);
			break;
		}

		struct gen_data_entry *entry = (struct gen_data_entry *)(buf + 0x20);
		for (int i = 0; i < data_hdr->entries_unk; i++) {
			if (!psvr2_vd_entry_fits(entry->offset, entry->size, to_go)) {
				PSVR2_ERROR(hmd, "Invalid entry left out: offset %u, size %u, %u bytes left", entry->offset, entry->size, to_go);
				entry++;
				continue;
			}

			// PSVR2_DEBUG(hmd, "Entry with offset %u, size %u, type %u", entry->offset, entry->size,
			// entry->type);

			/*
			 * Record every gen-data entry raw, handled or not: some are still undecoded (camera-to-head
			 * extrinsics, which PSVR2Toolkit reads from Sony's driver, aren't in any decoded entry).
			 */
			if (hmd->record_file != NULL) {
				fprintf(hmd->record_file, "V,%" PRId64 ",%d,%u,", (int64_t)os_monotonic_get_ns(), entry->type,
				        (unsigned)entry->size);
				const uint8_t *p = buf + entry->offset;
				for (uint32_t b = 0; b < entry->size; b++) {
					fprintf(hmd->record_file, "%02x", p[b]);
				}
				fprintf(hmd->record_file, "\n");
			}

			switch (entry->type) {
			case GEN_DATA_CAMERA_CALIB_VRTRACE_0: {
				PSVR2_DEBUG_HEX(hmd, buf + entry->offset, entry->size);
				break;
			}
			case GEN_DATA_CAMERA_CALIB_VRTRACE_1: {
				PSVR2_DEBUG_HEX(hmd, buf + entry->offset, entry->size);
				break;
			}
			case GEN_DATA_IMU_CALIB: {
				PSVR2_DEBUG_HEX(hmd, buf + entry->offset, entry->size);
				break;
			}
			case GEN_DATA_IMU_SET_CALIB: {
				PSVR2_DEBUG_HEX(hmd, buf + entry->offset, entry->size);
				break;
			}
			case GEN_DATA_0F: {
				break;
			}
			case GEN_DATA_CALIBRATION_BLOCK: {
				take_calibration_block(hmd, buf + entry->offset, entry->size, false);
				break;
			}
			case GEN_DATA_12: {
				break;
			}
			case GEN_DATA_13: {
				break;
			}
			case GEN_DATA_14: {
				break;
			}
			default: {
				/*
				 * Undecoded data from the headset, possibly its stored play area / floor. Log the first few
				 * of each type in full and record every one, so it can be identified from a real session.
				 */
				uint32_t type_idx = entry->type % ARRAY_SIZE(hmd->vd_unknown_seen);
				if (hmd->vd_unknown_seen[type_idx]++ < 3) {
					PSVR2_WARN(hmd, "Unknown VD entry type %d, %u bytes (logged %u/3)", entry->type,
					           (unsigned)entry->size, hmd->vd_unknown_seen[type_idx]);
					PSVR2_DEBUG_HEX(hmd, buf + entry->offset, entry->size);
				}
			} break;
			}

			entry++;
		}

		to_go -= data_hdr->len;
		buf += data_hdr->len;
	}

vd_xfer_end:
	os_mutex_lock(&hmd->data_lock);
	psvr2_usb_submit_again(hmd, xfer, "GenData");
	os_mutex_unlock(&hmd->data_lock);
}

static void LIBUSB_CALL
dump_xfer_cb(struct libusb_transfer *xfer)
{
	DRV_TRACE_MARKER();
	struct psvr2_hmd *hmd = xfer->user_data;
	const char *name = NULL;

	if (xfer == hmd->led_detector_xfer)
		name = "LED Detector";
	else if (xfer == hmd->relocalizer_xfer)
		name = "RP";
	else if (xfer == hmd->vd_xfer)
		name = "VD";
	assert(name != NULL);

	if (!psvr2_usb_xfer_continue(xfer, name)) {
		return;
	}

	PSVR2_TRACE(hmd, "%s xfer size %u", name, xfer->actual_length);
	PSVR2_TRACE_HEX(hmd, xfer->buffer, xfer->actual_length);
	if (xfer == hmd->relocalizer_xfer && xfer->actual_length > 0) {
		hmd->reloc_count++;
		if (hmd->reloc_count == 1 || hmd->reloc_count % 200 == 0) {
			// The general log: the driver's own INFO level is off by default (PSVR2_LOG).
			U_LOG_I("psvr2: RelocPre transfer %llu: %d bytes", (unsigned long long)hmd->reloc_count,
			        xfer->actual_length);
		}
		const int64_t host_ns = os_monotonic_get_ns();
		if (hmd->reloc_recorder != NULL) {
			psvr2_camera_recorder_push(hmd->reloc_recorder, host_ns, xfer->buffer, (size_t)xfer->actual_length, NULL);
		}
		os_mutex_lock(&hmd->data_lock);
		psvr2_reloc_cb cb = hmd->reloc_cb;
		void *user = hmd->reloc_user;
		os_mutex_unlock(&hmd->data_lock);
		if (cb != NULL) {
			cb(user, xfer->buffer, (size_t)xfer->actual_length, host_ns);
		}
		room_hold_packet(hmd, xfer->buffer, (size_t)xfer->actual_length, host_ns);
		if ((hmd->reloc_recorder != NULL || cb != NULL || hmd->room_hold != NULL) && xfer->actual_length >= 0x30) {
			// The packet's timestamp: the first u32 after the 0x2C byte header (Sony echoes it back).
			memcpy(&hmd->reloc_reply_ts, xfer->buffer + 0x2c, sizeof(hmd->reloc_reply_ts));
			hmd->reloc_reply_due = true;
		}
	}

	os_mutex_lock(&hmd->data_lock);
	psvr2_usb_submit_again(hmd, xfer, name);
	os_mutex_unlock(&hmd->data_lock);
}

/*!
 * The saved copy of this headset's calibration block: $XDG_CONFIG_HOME (or ~/.config)/monado/psvr2-calibration-<serial>.bin.
 * The block (camera intrinsics and placement, from the factory) is the same every session.
 */
static bool
calibration_cache_path(struct psvr2_hmd *hmd, char *out, size_t len)
{
#ifdef XRT_OS_OSX
	// macOS: the name holds a one-way value of the serial number, not the number.
	return psvr2_calibration_path_macos(hmd->base.serial, out, len);
#endif
#ifdef XRT_OS_WINDOWS
	// Windows: the same file-naming scheme under %LOCALAPPDATA%, the XDG config dir's counterpart.
	char dir[512];
	const char *local_appdata = getenv("LOCALAPPDATA");
	if (local_appdata != NULL && local_appdata[0] != '\0') {
		snprintf(dir, sizeof dir, "%s/monado", local_appdata);
	} else {
		return false;
	}
#else
	const char *xdg = getenv("XDG_CONFIG_HOME");
	const char *home = getenv("HOME");
	char dir[512];
	if (xdg != NULL && xdg[0] != '\0') {
		snprintf(dir, sizeof dir, "%s/monado", xdg);
	} else if (home != NULL) {
		snprintf(dir, sizeof dir, "%s/.config/monado", home);
	} else {
		return false;
	}
#endif
	char serial[XRT_DEVICE_NAME_LEN];
	size_t n = 0;
	for (const char *c = hmd->base.serial; *c != '\0' && n + 1 < sizeof serial; c++) {
		serial[n++] = (isalnum((unsigned char)*c) || *c == '-' || *c == '_') ? *c : '_';
	}
	serial[n] = '\0';
	snprintf(out, len, "%s/psvr2-calibration-%s.bin", dir, serial);
#ifdef XRT_OS_WINDOWS
	_mkdir(dir); // may exist already
#else
	mkdir(dir, 0755); // may exist already
#endif
	return true;
}

/*!
 * The headset's calibration block (GEN_DATA_CALIBRATION_BLOCK), from the headset or (@p from_cache) the saved copy:
 * builds the LED tracker for the controllers (psvr2_parse_gen_calibration_block) and Basalt if on. A block from the
 * headset is saved, so a session where the headset doesn't send it (23:00 run 2026-11-17: never arrived, no error, no
 * LED tracker, controllers untracked all session) still gets one.
 */
static void
take_calibration_block(struct psvr2_hmd *hmd, uint8_t *data, uint32_t size, bool from_cache)
{
	if (!from_cache) {
		hmd->seen_calibration = true;
	}
	os_mutex_lock(&hmd->calib_lock);
	bool parse = true;
	if (hmd->calib_block == NULL) {
		u_startup_mark("headset: calibration block (%s, %u bytes)", from_cache ? "saved copy" : "from the headset",
		               size);
		hmd->calib_block = malloc(size);
		if (hmd->calib_block != NULL) {
			memcpy(hmd->calib_block, data, size);
			hmd->calib_block_size = size;
			hmd->calib_from_cache = from_cache;
		}
	} else if (!from_cache && hmd->calib_from_cache) {
		/*
		 * The saved copy was taken at start (calibration_block_load_saved); the headset's own block confirms it, or
		 * replaces it while nothing was built from it yet. Once the LED tracker exists it can't be rebuilt, so a
		 * different block (after a firmware update or a repair?) is only saved, for the next start.
		 */
		hmd->calib_from_cache = false;
		const bool same = size == hmd->calib_block_size && memcmp(data, hmd->calib_block, size) == 0;
		if (same) {
			u_startup_mark("headset: calibration block from the headset (matches the saved copy)");
		} else if (hmd->led_tracker == NULL) {
			u_startup_mark("headset: calibration block from the headset differs from the saved copy: using it");
			uint8_t *block = malloc(size);
			if (block != NULL) {
				memcpy(block, data, size);
				free(hmd->calib_block);
				hmd->calib_block = block;
				hmd->calib_block_size = size;
			}
		} else {
			PSVR2_WARN(hmd,
			           "The headset's calibration block differs from the saved copy, and the controllers' tracker "
			           "was already built from the saved one: it's saved now; restart SteamVR to use it");
			parse = false;
		}
	}
	if (parse && hmd->calib_block != NULL) {
		psvr2_parse_gen_calibration_block(hmd, hmd->calib_block, hmd->calib_block_size);
		if (debug_get_bool_option_psvr2_basalt() && hmd->basalt == NULL && !hmd->basalt_tried) {
			// Once: it needs the camera calibration in this block. Published only when fully set up.
			hmd->basalt_tried = true;
			struct psvr2_basalt *b = psvr2_basalt_create(NULL, hmd->calib_block, hmd->calib_block_size);
			__atomic_store_n(&hmd->basalt, b, __ATOMIC_RELEASE);
			if (b == NULL) {
				PSVR2_ERROR(hmd, "PSVR2_BASALT: Basalt didn't start, running without the referee");
			}
		}
	}
	const bool check_saved = !from_cache && !hmd->calib_saved_checked;
	hmd->calib_saved_checked = hmd->calib_saved_checked || !from_cache;
	os_mutex_unlock(&hmd->calib_lock);

	char path[1024];
	if (check_saved && calibration_cache_path(hmd, path, sizeof path)) {
		// Save it when there's no copy yet or it differs (another headset with the same serial string is unlikely).
		bool same = false;
		FILE *f = fopen(path, "rb");
		if (f != NULL) {
			uint8_t *old = malloc(size + 1);
			same = old != NULL && fread(old, 1, size + 1, f) == size && memcmp(old, data, size) == 0;
			free(old);
			fclose(f);
		}
		if (!same) {
			f = fopen(path, "wb");
			if (f != NULL && fwrite(data, 1, size, f) == size) {
				PSVR2_INFO(hmd, "Saved the headset's calibration block (%u bytes) to %s", size, path);
			} else {
				PSVR2_WARN(hmd, "Couldn't save the calibration block to %s", path);
			}
			if (f != NULL) {
				fclose(f);
			}
		}
	}
}

/*!
 * The saved copy of this headset's calibration block (from its last session), taken now: at the end of the headset's
 * create, so the controllers' LED tracker and the cameras don't wait for the headset to send its own (which then
 * confirms or replaces it, see take_calibration_block); and as the fallback when the headset sends none
 * (PSVR2_CALIB_WAIT_S). Only for the headset's own serial number. @p at_start: quiet when there's no copy yet (first
 * session on this headset: the headset's own block is waited for).
 */
static bool
calibration_block_load_saved(struct psvr2_hmd *hmd, bool at_start)
{
	char path[1024];
	if (!hmd->calib_serial_known || !calibration_cache_path(hmd, path, sizeof path)) {
		return false;
	}
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		if (at_start) {
			PSVR2_INFO(hmd, "No saved calibration block yet (%s): waiting for the headset's", path);
		} else {
			PSVR2_ERROR(hmd,
			            "The headset sent no calibration block and there's no saved copy (%s): the controllers "
			            "won't be tracked optically this session; restarting usually brings it back",
			            path);
		}
		return false;
	}
	uint8_t buf[65536];
	size_t n = fread(buf, 1, sizeof buf, f);
	fclose(f);
	if (n < 16) {
		PSVR2_ERROR(hmd, "Saved calibration block %s is too short (%zu bytes)", path, n);
		return false;
	}
	if (at_start) {
		PSVR2_INFO(hmd, "Using the saved calibration block %s (%zu bytes) until the headset sends its own", path, n);
	} else {
		PSVR2_WARN(hmd, "The headset sent no calibration block in %.0f s: using the saved copy %s (%zu bytes)",
		           debug_get_float_option_psvr2_calib_wait_s(), path, n);
	}
	take_calibration_block(hmd, buf, (uint32_t)n, true); // the parse checks its magic and size
	return true;
}

//! No calibration block from the headset PSVR2_CALIB_WAIT_S after USB start: use the saved copy, if there is one.
static void
calibration_block_fallback(struct psvr2_hmd *hmd)
{
	calibration_block_load_saved(hmd, false);
}

static void
psvr2_usb_restart(struct psvr2_hmd *hmd, bool reset);

#ifdef XRT_OS_OSX
/*!
 * On USB 2, in place of the below: without status reports nothing tells a silent headset from one that isn't worn, so the
 * streams aren't started again and USB isn't reset. Says when no position comes, and when they stop. USB thread.
 */
static void
psvr2_usb2_watch(struct psvr2_hmd *hmd)
{
	os_mutex_lock(&hmd->xfer_lock);
	const bool started = hmd->usb_started;
	os_mutex_unlock(&hmd->xfer_lock);
	if (!started) {
		return;
	}
	const int64_t now = os_monotonic_get_ns();
	if (usb2.settled < PSVR2_USB2_SETTLE) {
		usb2.started_ns = usb2.started_ns == 0 ? now : usb2.started_ns;
		if (!usb2.told_wait && now - usb2.started_ns > PSVR2_START_WAIT_NS) {
			usb2.told_wait = true;
			__atomic_store_n(&usb2.fixed_view, true, __ATOMIC_RELEASE);
			PSVR2_WARN(hmd, "No head position from the headset yet: the picture has a fixed view until one comes. Put it on, in "
			                "a lit room. If none comes, plug its USB in again");
		}
		return;
	}
	os_mutex_lock(&hmd->data_lock);
	const bool quiet = now - hmd->checks.imu.last.host_ns > PSVR2_USB2_QUIET_NS;
	os_mutex_unlock(&hmd->data_lock);
	if (quiet != usb2.quiet) {
		usb2.quiet = quiet;
		PSVR2_WARN(hmd, "%s", quiet ? "No head position from the headset any more: the view stands still until one comes"
		                            : "Head positions come again");
	}
}
#endif

//! Watches a start for a headset that sends nothing (psvr2_start_watch.h). USB thread.
static void
psvr2_watch_start(struct psvr2_hmd *hmd, struct psvr2_start_watch *watch)
{
#ifdef XRT_OS_OSX
	if (usb2.on) {
		psvr2_usb2_watch(hmd);
		return;
	}
#endif
	os_mutex_lock(&hmd->xfer_lock);
	const bool started = hmd->usb_started;
	os_mutex_unlock(&hmd->xfer_lock);
	if (!started || watch->stage >= 3) {
		return;
	}
	const struct psvr2_start_seen seen = {
	    .status_reports = hmd->status_reports,
	    .calibration = hmd->seen_calibration,
	    .camera = hmd->startup_camera,
	    .slam = hmd->seen_slam,
	};
	const enum psvr2_start_action action = psvr2_start_watch_update(watch, os_monotonic_get_ns(), &seen);
	switch (action) {
	case PSVR2_START_NOTHING: break;
	case PSVR2_START_RESTART:
	case PSVR2_START_RESET:
		PSVR2_WARN(hmd,
		           "The headset answers but sends nothing (%u status reports, calibration %s, camera %s, SLAM %s): %s",
		           seen.status_reports, seen.calibration ? "yes" : "no", seen.camera ? "yes" : "no",
		           seen.slam ? "yes" : "no",
		           action == PSVR2_START_RESET ? "resetting its USB connection" : "starting its streams again");
		psvr2_usb_restart(hmd, action == PSVR2_START_RESET);
		break;
	case PSVR2_START_GIVE_UP:
		PSVR2_ERROR(hmd, "The headset still sends nothing (%u status reports): turn it off and on, then start again",
		            seen.status_reports);
		break;
	case PSVR2_START_REVIVED: PSVR2_WARN(hmd, "The headset sends data again"); break;
	}
}

static void
psvr2_release_all_interfaces(struct psvr2_hmd *hmd);

static bool
send_psvr2_control_value(
    struct psvr2_hmd *hmd, uint16_t report_id, uint8_t subcmd, uint16_t w_value, uint8_t *pkt_data, uint32_t pkt_len);

static void
psvr2_send_camera_mode(struct psvr2_hmd *hmd);

static void
psvr2_start_tracking(struct psvr2_hmd *hmd);

static void *
psvr2_usb_thread(void *ptr)
{
	U_TRACE_SET_THREAD_NAME("PSVR2: USB communication");
	os_thread_name_self("PSVR2 USB");

	struct psvr2_hmd *hmd = ptr;

	timepoint_ns start_ns = os_monotonic_get_ns();
	bool calib_checked = false;
	struct psvr2_start_watch start_watch = {0};
	int64_t camera_tried_ns = 0, camera_wait_ns = 200 * (int64_t)U_TIME_1MS_IN_NS;
	os_thread_helper_lock(&hmd->usb_thread);
	while (os_thread_helper_is_running_locked(&hmd->usb_thread) && !psvr2_usb_is_complete(hmd)) {
		os_thread_helper_unlock(&hmd->usb_thread);

		// At most 100 ms per wait, so stopping never depends on the headset sending something.
		struct timeval wait = {0, 100 * 1000};
		libusb_handle_events_timeout_completed(hmd->ctx, &wait, &hmd->usb_complete);

		psvr2_watch_start(hmd, &start_watch);
		psvr2_start_tracking(hmd);

		// Every 200 ms at first, less and less often down to every 5 s (a headset that has left USB).
		if (!__atomic_load_n(&hmd->camera_mode_unsent, __ATOMIC_ACQUIRE)) {
			camera_wait_ns = 200 * (int64_t)U_TIME_1MS_IN_NS;
		} else if (os_monotonic_get_ns() - camera_tried_ns > camera_wait_ns) {
			if (camera_tried_ns != 0) {
				camera_wait_ns = MIN(camera_wait_ns * 3 / 2, 5 * (int64_t)U_TIME_1S_IN_NS);
			}
			os_mutex_lock(&hmd->camera_mode_lock);
			psvr2_send_camera_mode(hmd);
			os_mutex_unlock(&hmd->camera_mode_lock);
			camera_tried_ns = os_monotonic_get_ns();
		}

		// After the camera mode, as always: not before the headset is worn.
		if (hmd->reloc_enable_due && !hmd->reloc_on && !__atomic_load_n(&hmd->tracking_held, __ATOMIC_ACQUIRE)) {
			hmd->reloc_enable_due = false;
			uint8_t on[PSVR2_RELOC_PAYLOAD_SIZE] = {0};
			on[0] = 1; // u32 1, little endian
			// wValue 0 as Sony's driver sends it (its USB send puts 0 there for this report).
			hmd->reloc_on = send_psvr2_control_value(hmd, PSVR2_REPORT_ID_SET_RELOC_PRE, PSVR2_RELOC_SUBCMD_OUTPUT, 0,
			                                         on, sizeof(on));
			U_LOG_I("psvr2: RelocPre output on (report 0xA subcommand 4): %s", hmd->reloc_on ? "sent" : "FAILED");
		}
		if (hmd->reloc_reply_due) {
			/*
			 * "Not relocalised" as Sony's driver answers without a match (RunLocalizer's output, 2026-12-02
			 * disassembly): u32 packet timestamp, u32 flag 0, u32 keyframe -1, the rest zero.
			 */
			hmd->reloc_reply_due = false;
			uint8_t reply[PSVR2_RELOC_PAYLOAD_SIZE] = {0};
			const uint32_t no_keyframe = 0xffffffffu;
			memcpy(reply, &hmd->reloc_reply_ts, 4);
			memcpy(reply + 8, &no_keyframe, 4);
			const bool sent = send_psvr2_control_value(hmd, PSVR2_REPORT_ID_SET_RELOC_PRE, PSVR2_RELOC_SUBCMD_RESULT,
			                                           0, reply, sizeof(reply));
			hmd->reloc_replies++;
			if (!sent || hmd->reloc_replies == 1 || hmd->reloc_replies % 200 == 0) {
				U_LOG_I("psvr2: RelocPre answer %llu (not relocalised): %s", (unsigned long long)hmd->reloc_replies,
				        sent ? "sent" : "FAILED");
			}
		}

#ifdef XRT_OS_OSX
		calib_checked |= usb2.on; // that stream isn't read there
#endif
		if (!calib_checked &&
		    os_monotonic_get_ns() - start_ns > time_s_to_ns(debug_get_float_option_psvr2_calib_wait_s())) {
			calib_checked = true;
			os_mutex_lock(&hmd->calib_lock);
			bool have = hmd->calib_block != NULL;
			os_mutex_unlock(&hmd->calib_lock);
			if (!have) {
				calibration_block_fallback(hmd);
			}
		}

		os_thread_helper_lock(&hmd->usb_thread);
	}

	os_thread_helper_unlock(&hmd->usb_thread);

	PSVR2_INFO(hmd, "USB shutdown: stopping the streams (%u status reports, calibration %s, camera %s, SLAM %s)",
	           hmd->status_reports, hmd->seen_calibration ? "yes" : "no", hmd->startup_camera ? "yes" : "no",
	           hmd->seen_slam ? "yes" : "no");

	// Shut down USB communication: cancel every transfer, then wait until each has called back (cancelled) before
	// they're freed, at most 1 s (one pass used to be all, and a transfer still in flight could be freed).
	psvr2_usb_stop(hmd);

	const timepoint_ns give_up_ns = os_monotonic_get_ns() + U_TIME_1S_IN_NS;
	int left = 0;
	for (;;) {
		os_mutex_lock(&hmd->xfer_lock);
		left = hmd->usb_active_xfers;
		os_mutex_unlock(&hmd->xfer_lock);
		if (left <= 0 || os_monotonic_get_ns() > give_up_ns) {
			break;
		}
		struct timeval wait = {0, 50 * 1000};
		libusb_handle_events_timeout(hmd->ctx, &wait);
	}
	if (left > 0) {
		PSVR2_WARN(hmd, "USB shutdown: %d transfers still not cancelled after 1 s", left);
	} else {
		PSVR2_INFO(hmd, "USB shutdown: all streams stopped");
		psvr2_release_all_interfaces(hmd);
	}

	return NULL;
}

struct psvr2_interface_info
{
	int interface_no;
	int altmode;
	const char *name;
};

struct psvr2_interface_info interface_list[] = {
    {.interface_no = PSVR2_STATUS_INTERFACE, .altmode = 1, .name = "status"},
    {.interface_no = PSVR2_SLAM_INTERFACE, .altmode = 0, .name = "SLAM"},
    {.interface_no = PSVR2_GAZE_INTERFACE, .altmode = 0, .name = "Gaze"},
    {.interface_no = PSVR2_CAMERA_INTERFACE, .altmode = 0, .name = "Camera"},
    {.interface_no = PSVR2_LD_INTERFACE, .altmode = 0, .name = "LED Detector"},
    {.interface_no = PSVR2_RP_INTERFACE, .altmode = 0, .name = "Relocalizer"},
    {.interface_no = PSVR2_VD_INTERFACE, .altmode = 0, .name = "VD"},
};

/*!
 * Puts the first @p count interfaces back to the setting they have without us (the status one to 0: its stream ends) and lets go
 * of them, once nothing is being read any more. The device itself stays open, see psvr2_hmd_destroy.
 */
static void
psvr2_release_interfaces(struct psvr2_hmd *hmd, size_t count)
{
#ifdef XRT_OS_OSX
	if (usb2.on) { // it has only this one
		const int res = libusb_release_interface(hmd->dev, PSVR2_SLAM_INTERFACE);
		if (res < 0) {
			PSVR2_WARN(hmd, "USB shutdown: letting go of the SLAM interface: %s", libusb_error_name(res));
		} else {
			PSVR2_INFO(hmd, "USB shutdown: every interface released");
		}
		return;
	}
#endif
	int failed = 0;
	for (size_t i = 0; i < count; i++) {
		const int no = interface_list[i].interface_no;
		const int alt = interface_list[i].altmode == 0 ? 0 : libusb_set_interface_alt_setting(hmd->dev, no, 0);
		const int res = libusb_release_interface(hmd->dev, no);
		if (alt < 0 || res < 0) {
			PSVR2_WARN(hmd, "USB shutdown: letting go of the %s interface: %s", interface_list[i].name,
			           libusb_error_name(alt < 0 ? alt : res));
			failed++;
		}
	}
	if (failed == 0 && count > 0) {
		PSVR2_INFO(hmd, "USB shutdown: every interface released");
	}
}

static void
psvr2_release_all_interfaces(struct psvr2_hmd *hmd)
{
	psvr2_release_interfaces(hmd, ARRAY_SIZE(interface_list));
}

static bool
psvr2_usb_open(struct psvr2_hmd *hmd, struct xrt_prober_device *xpdev)
{
	int res;

	res = libusb_init(&hmd->ctx);
	if (res < 0) {
		PSVR2_ERROR(hmd, "Failed to init USB");
		return false;
	}

	hmd->dev = libusb_open_device_with_vid_pid(hmd->ctx, xpdev->vendor_id, xpdev->product_id);
	if (hmd->dev == NULL) {
		PSVR2_ERROR(hmd, "Failed to open USB device");
		return false;
	}

#ifdef XRT_OS_OSX
	memset(&usb2, 0, sizeof(usb2));
	usb2.on = psvr2_usb2_detect(hmd->dev);
	if (usb2.on) {
		PSVR2_WARN(hmd,
		           "The headset is on a USB 2 port (%s, no motion sensor there): the view follows its head position only, a "
		           "little less smoothly. For full tracking plug its USB into a USB 3 port; if this is one, plug it in again",
		           libusb_get_device_speed(libusb_get_device(hmd->dev)) == LIBUSB_SPEED_FULL ? "12 Mbit/s" : "not at 12 Mbit/s");
		// Only what is read there (psvr2_usb2_start). Whether the headset has all the others on USB 2 isn't known.
		res = libusb_claim_interface(hmd->dev, PSVR2_SLAM_INTERFACE);
		if (res < 0) {
			PSVR2_ERROR(hmd, "Failed to claim USB SLAM interface: %s", libusb_error_name(res));
			return false;
		}
		res = libusb_set_interface_alt_setting(hmd->dev, PSVR2_SLAM_INTERFACE, 0);
		if (res < 0) {
			PSVR2_ERROR(hmd, "Failed to set USB SLAM interface alt 0: %s", libusb_error_name(res));
			psvr2_release_all_interfaces(hmd);
			return false;
		}
		return true;
	}
#endif

	for (size_t i = 0; i < sizeof(interface_list) / sizeof(interface_list[0]); i++) {
		int intf_no = interface_list[i].interface_no;
		int altmode = interface_list[i].altmode;
		const char *name = interface_list[i].name;

		// With libusb's reason: BUSY is another program holding the headset, ACCESS the udev rule, PIPE / IO /
		// TIMEOUT / NO_DEVICE the headset or its USB link (a user's 2026-11-23 starts failed here until it opened).
		res = libusb_claim_interface(hmd->dev, intf_no);
		if (res < 0) {
			PSVR2_ERROR(hmd, "Failed to claim USB %s interface: %s", name, libusb_error_name(res));
			psvr2_release_interfaces(hmd, i); // or the headset stays taken until this program ends
			return false;
		}
		res = libusb_set_interface_alt_setting(hmd->dev, intf_no, altmode);
		if (res < 0) {
			PSVR2_ERROR(hmd, "Failed to set USB %s interface alt %d: %s", name, altmode, libusb_error_name(res));
			psvr2_release_interfaces(hmd, i + 1);
			return false;
		}
	}

	return true;
}

bool
get_psvr2_control(struct psvr2_hmd *hmd, uint16_t report_id, uint8_t subcmd, uint8_t *out_data, uint32_t buf_size)
{
	struct sie_ctrl_pkt pkt = {0};
	int ret;

	assert(buf_size <= sizeof(pkt.data));

	pkt.report_id = __cpu_to_le16(report_id);
	pkt.subcmd = __cpu_to_le16(subcmd);
	pkt.len = __cpu_to_le32(buf_size);

	ret = libusb_control_transfer(hmd->dev, LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_ENDPOINT | 0x80, 0x1,
	                              report_id, 0x0, (unsigned char *)&pkt, buf_size + 8, 100);
	if (ret < 0) {
		PSVR2_ERROR(hmd, "Failed to get report id %u subcmd %u, reason %s", report_id, subcmd,
		            libusb_error_name(ret));
		return false;
	}

	memcpy(out_data, pkt.data, buf_size);

	return true;
}

/*!
 * As send_psvr2_control, with the setup packet's wValue given: Sony's driver sends every report with wValue 0 (the
 * report ID is in the payload), ours puts the report ID there too; the LED detector settings are sent exactly as Sony
 * does.
 */
static bool
send_psvr2_control_value(
    struct psvr2_hmd *hmd, uint16_t report_id, uint8_t subcmd, uint16_t w_value, uint8_t *pkt_data, uint32_t pkt_len)
{
	struct sie_ctrl_pkt pkt;
	assert(pkt_len <= sizeof(pkt.data));
	pkt.report_id = __cpu_to_le16(report_id);
	pkt.subcmd = __cpu_to_le16(subcmd);
	pkt.len = __cpu_to_le32(pkt_len);
	memcpy(pkt.data, pkt_data, pkt_len);
	int ret = libusb_control_transfer(hmd->dev, LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_ENDPOINT, 0x9, w_value,
	                                  0x0, (unsigned char *)&pkt, pkt_len + 8, 100);
	if (ret < 0) {
		PSVR2_ERROR(hmd, "Failed to send report id 0x%02x subcmd %u: %s", report_id, subcmd,
		            libusb_error_name(ret));
		return false;
	}
	return true;
}

bool
send_psvr2_control(struct psvr2_hmd *hmd, uint16_t report_id, uint8_t subcmd, uint8_t *pkt_data, uint32_t pkt_len)
{
	struct sie_ctrl_pkt pkt;
	int ret;

	assert(pkt_len <= sizeof(pkt.data));

	pkt.report_id = __cpu_to_le16(report_id);
	pkt.subcmd = __cpu_to_le16(subcmd);
	pkt.len = __cpu_to_le32(pkt_len);
	memcpy(pkt.data, pkt_data, pkt_len);

	ret = libusb_control_transfer(hmd->dev, LIBUSB_REQUEST_TYPE_VENDOR | LIBUSB_RECIPIENT_ENDPOINT, 0x9, report_id,
	                              0x0, (unsigned char *)&pkt, pkt_len + 8, 100);
	if (ret < 0) {
		PSVR2_ERROR(hmd, "Failed to send report id 0x%02x subcmd %u: %s", report_id, subcmd,
		            libusb_error_name(ret));
		return false;
	}

	return true;
}

bool
psvr2_set_camera_mode(struct psvr2_hmd *hmd, enum psvr2_camera_mode mode)
{
	struct camera_cmd
	{
		__le32 data[2];
	} cmd;

	os_mutex_lock(&hmd->xfer_lock);
	const bool streams_off = hmd->streams_off;
	os_mutex_unlock(&hmd->xfer_lock);
	if (streams_off && mode != PSVR2_CAMERA_MODE_OFF) {
		return true; // shutting down: hand tracking, for one, gives its camera mode back after this
	}

	cmd.data[0] = __cpu_to_le32(0x1);
	cmd.data[1] = __cpu_to_le32(mode);

	PSVR2_DEBUG(hmd, "Setting camera mode to 0x%x", mode);

	return send_psvr2_control(hmd, PSVR2_REPORT_ID_SET_CAMERA_MODE, 0x1, (uint8_t *)(&cmd), sizeof(cmd));
}

/*!
 * The camera mode as decided, sent to the headset (camera_mode_lock held). When it doesn't arrive the headset goes on with the
 * old one, for hand tracking the bottom pair only: the USB thread sends it again until it does.
 */
static void
psvr2_send_camera_mode(struct psvr2_hmd *hmd)
{
	if (__atomic_load_n(&hmd->tracking_held, __ATOMIC_ACQUIRE)) {
		return; // psvr2_start_tracking sends the one decided on by then
	}
	const bool sent = psvr2_set_camera_mode(hmd, hmd->camera_enable ? hmd->camera_mode : PSVR2_CAMERA_MODE_OFF);
	const bool was = __atomic_exchange_n(&hmd->camera_mode_unsent, !sent, __ATOMIC_ACQ_REL);
	if (!sent && !was) {
		PSVR2_WARN(hmd, "Camera mode 0x%x didn't reach the headset: sent again until it does", (unsigned)hmd->camera_mode);
	} else if (sent && was) {
		PSVR2_INFO(hmd, "Camera mode 0x%x has reached the headset now", (unsigned)hmd->camera_mode);
	}
}

static void
toggle_camera_enable(struct psvr2_hmd *hmd)
{
	os_mutex_lock(&hmd->camera_mode_lock);
	hmd->camera_enable = !hmd->camera_enable;

	struct u_var_button *btn = &hmd->camera_enable_btn;
	snprintf(btn->label, sizeof(btn->label),
	         hmd->camera_enable ? "Disable camera streams" : "Enable camera streams");

	psvr2_send_camera_mode(hmd);
	os_mutex_unlock(&hmd->camera_mode_lock);
}

bool
set_brightness(struct psvr2_hmd *hmd, float brightness)
{
	uint8_t brightness_byte = CLAMP(brightness * 31, 0, 31);

	return send_psvr2_control(hmd, PSVR2_REPORT_ID_SET_BRIGHTNESS, 1, &brightness_byte, sizeof(brightness_byte));
}

bool
get_firmware_info(struct psvr2_hmd *hmd, struct pkt_firmware_info *out_firmware_info)
{
	if (!get_psvr2_control(hmd, 0x81, 0x1, (uint8_t *)out_firmware_info, sizeof(*out_firmware_info))) {
		PSVR2_ERROR(hmd, "Failed to get device firmware info packet.");
		return false;
	}

	return true;
}

static xrt_result_t
psvr2_get_brightness(struct xrt_device *xdev, float *brightness)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	os_mutex_lock(&hmd->data_lock);
	*brightness = hmd->brightness;
	os_mutex_unlock(&hmd->data_lock);

	return XRT_SUCCESS;
}

static xrt_result_t
psvr2_set_brightness(struct xrt_device *xdev, float brightness, bool relative)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	// Handle relative brightness adjustment
	brightness = relative ? hmd->brightness + brightness : brightness;

	if (!set_brightness(hmd, brightness)) {
		PSVR2_ERROR(hmd, "Failed to set brightness to %.2f", brightness);
		return XRT_ERROR_OUTPUT_REQUEST_FAILURE;
	}

	os_mutex_lock(&hmd->data_lock);
	hmd->brightness = brightness;
	os_mutex_unlock(&hmd->data_lock);

	return XRT_SUCCESS;
}

static xrt_result_t
psvr2_hmd_set_output(struct xrt_device *xdev, enum xrt_output_name name, const struct xrt_output_value *value)
{
	switch (name) {
	case XRT_OUTPUT_NAME_PSVR2_HAPTIC: {
		struct xrt_output_value_vibration vibration = value->vibration;
		(void)vibration;

		// @todo: Implement headset haptics.

		break;
	}
	default: return XRT_ERROR_OUTPUT_UNSUPPORTED;
	}

	return XRT_SUCCESS;
}

static xrt_result_t
psvr2_hmd_get_compositor_info(struct xrt_device *xdev,
                              const struct xrt_device_compositor_mode *mode,
                              struct xrt_device_compositor_info *out_info)
{
	// @note The scanout duration is the same for both 90hz and 120hz VR modes
	const double scanout_duration = 2040.0 / 2200.0;

	*out_info = (struct xrt_device_compositor_info){
	    .panel_refresh_type = XRT_PANEL_REFRESH_TYPE_ROLLING,
	    .scanout_direction = XRT_SCANOUT_DIRECTION_TOP_TO_BOTTOM,
	    .scanout_time_ns = mode->frame_interval_ns * scanout_duration,
	};
#ifdef XRT_OS_OSX
	if (panel_size != &psvr2_panel_sizes[0]) { // their timing has less blanking
		out_info->scanout_time_ns = mode->frame_interval_ns * ((double)panel_size->h / panel_size->v_total);
	}
#endif

	return XRT_SUCCESS;
}

static void
cycle_camera_mode(struct psvr2_hmd *hmd)
{
	struct u_var_button *btn = &hmd->camera_mode_btn;

	os_mutex_lock(&hmd->camera_mode_lock);
	switch (hmd->camera_mode) {
	default:
		hmd->camera_mode++;
		snprintf(btn->label, sizeof(btn->label), "Camera Mode 0x%x", hmd->camera_mode);
		break;
	case PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4:
		hmd->camera_mode = PSVR2_CAMERA_MODE_BOTTOM_SBS_CROPPED;
		snprintf(btn->label, sizeof(btn->label), "Camera Mode 0x1");
		break;
	}

	psvr2_send_camera_mode(hmd);
	os_mutex_unlock(&hmd->camera_mode_lock);
}


#ifdef XRT_OS_OSX
/*!
 * psvr2_usb_start on USB 2: the head positions and nothing else. The status stream isn't there, and cameras, room pictures and
 * the like are far too much for 12 Mbit/s, so the headset isn't told to send them.
 */
static bool
psvr2_usb2_start(struct psvr2_hmd *hmd)
{
	bool result = false;
	os_thread_helper_lock(&hmd->usb_thread);

	hmd->proximity_sensor = 1;                                           // no wear sensor: taken for worn
	__atomic_store_n(&hmd->checks.status_ended, true, __ATOMIC_RELEASE); // so the end of the positions is the end of tracking

	// Eye tracking isn't started, but the app may ask for it: it gets nothing.
	if (os_mutex_init(&hmd->et_data.data_mutex) != 0) {
		goto out;
	}
	hmd->et_data.data_mutex_created = true;
	hmd->et_data.calib = psvr2_eye_calib_none();
	m_relation_history_create(&hmd->et_data.gaze_relation_history);

	hmd->slam_xfer = libusb_alloc_transfer(0);
	uint8_t *buf = malloc(sizeof(struct slam_usb_record));
	if (hmd->slam_xfer == NULL || buf == NULL) {
		free(buf);
		goto out;
	}
	/*
	 * Exactly one record long. At 12 Mbit/s a packet has 64 bytes, a record is 8 full ones, and only a shorter one ends a
	 * transfer early: asked for more, two records could come as one. If the headset does end them itself, an empty transfer
	 * comes in between, which slam_xfer_cb leaves out.
	 */
	libusb_fill_bulk_transfer(hmd->slam_xfer, hmd->dev, LIBUSB_ENDPOINT_IN | PSVR2_SLAM_ENDPOINT, buf,
	                          sizeof(struct slam_usb_record), slam_xfer_cb, hmd, 0);
	hmd->slam_xfer->flags |= LIBUSB_TRANSFER_FREE_BUFFER;
	const int res = libusb_submit_transfer(hmd->slam_xfer);
	if (res < 0) {
		PSVR2_ERROR(hmd, "Could not submit USB transfer for SLAM data: %s", libusb_error_name(res));
		goto out;
	}
	psvr2_usb_count_xfer(hmd);

	u_startup_mark("headset: USB streams started (USB 2: head positions only)");
	os_mutex_lock(&hmd->xfer_lock);
	hmd->usb_started = true;
	os_mutex_unlock(&hmd->xfer_lock);
	result = true;

out:
	os_thread_helper_unlock(&hmd->usb_thread);
	return result;
}
#endif

static bool
psvr2_usb_start(struct psvr2_hmd *hmd)
{
#ifdef XRT_OS_OSX
	if (usb2.on) {
		return psvr2_usb2_start(hmd);
	}
#endif
	bool result = false;
	int res;

	os_thread_helper_lock(&hmd->usb_thread);

	/* Status endpoint */
	hmd->status_xfer = libusb_alloc_transfer(0);
	if (hmd->status_xfer == NULL) {
		PSVR2_ERROR(hmd, "Could not alloc USB transfer for status reports");
		goto out;
	}
	uint8_t *status_buf = malloc(USB_STATUS_XFER_SIZE);
	libusb_fill_interrupt_transfer(hmd->status_xfer, hmd->dev, LIBUSB_ENDPOINT_IN | PSVR2_STATUS_ENDPOINT,
	                               status_buf, USB_STATUS_XFER_SIZE, status_xfer_cb, hmd, 0);
	hmd->status_xfer->flags |= LIBUSB_TRANSFER_FREE_BUFFER;

	res = libusb_submit_transfer(hmd->status_xfer);
	if (res < 0) {
		PSVR2_ERROR(hmd, "Could not submit USB transfer for status reports");
		goto out;
	}
	psvr2_usb_count_xfer(hmd);

	/* Camera data */
	hmd->camera_enable = true;
	/*
	 * Mode 0xa (640x640 SBS, bottom and top pairs interleaved) by default. PSVR2_RECORD_CAMERA asks for mode 0x10
	 * instead: the 1000x1000 BC4 bottom pair that the BC4 parsing below (USB_CAM_MODE10_XFER_SIZE, "10" = 0x10)
	 * and the hand tracking prototype use. With 0xa the recordings got only 819456 byte mode 0xa transfers.
	 */
	// Hand tracking asks for all four cameras while hands are wanted (psvr2_hand_tracking_set_active).
	hmd->camera_mode = hmd->camera_recorder != NULL || debug_get_bool_option_psvr2_basalt()
	                       ? PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4
	                       : PSVR2_CAMERA_MODE_10;
	hmd->camera_mode_default = hmd->camera_mode;
	PSVR2_INFO(hmd, "Camera mode 0x%x", (unsigned)hmd->camera_mode);
	if (debug_get_bool_option_psvr2_sony_ld_config()) {
		// Byte for byte as Sony's driver sends them, in its order, before the camera mode.
		uint8_t ld_14[16] = {0x55, 0x00, 0x00, 0x00, 0xf4, 0x01, 0x00, 0x00,
		                     0x01, 0x00, 0x80, 0x24, 0x00, 0x00, 0x00, 0x00};
		uint8_t ld_09[24] = {0xfe, 0x00, 0x00, 0x00, 0xfe, 0x00, 0x00, 0x00, 0xb4, 0x20, 0x40, 0x20,
		                     0x80, 0x3c, 0xb4, 0x04, 0x0a, 0x20, 0x02, 0x02, 0x00, 0x00, 0x00, 0x00};
		bool ok14 = send_psvr2_control_value(hmd, 0x14, 1, 0, ld_14, sizeof(ld_14));
		bool ok09 = send_psvr2_control_value(hmd, 0x09, 1, 0, ld_09, sizeof(ld_09));
		PSVR2_INFO(hmd, "Sent Sony's LED detector settings (0x14 %s, 0x09 %s)", ok14 ? "ok" : "failed",
		           ok09 ? "ok" : "failed");
	}
	// The camera mode, the cameras' transfers and the head tracking's: once the headset is worn, see psvr2_start_tracking.
	os_mutex_lock(&hmd->camera_mode_lock);
	__atomic_store_n(&hmd->tracking_held, true, __ATOMIC_RELEASE);
	os_mutex_unlock(&hmd->camera_mode_lock);

	for (int i = 0; i < NUM_CAM_XFERS; i++) {
		hmd->camera_xfers[i] = libusb_alloc_transfer(0);
		if (hmd->camera_xfers[i] == NULL) {
			PSVR2_ERROR(hmd, "Could not alloc USB transfer %d for camera data", i);
			goto out;
		}

		uint8_t *recv_buf = malloc(USB_CAM_MODE10_XFER_SIZE);

		libusb_fill_bulk_transfer(hmd->camera_xfers[i], hmd->dev, LIBUSB_ENDPOINT_IN | PSVR2_CAMERA_ENDPOINT,
		                          recv_buf, USB_CAM_MODE10_XFER_SIZE, img_xfer_cb, hmd, 0);
		hmd->camera_xfers[i]->flags |= LIBUSB_TRANSFER_FREE_BUFFER;
	}

	/* SLAM endpoint */
	hmd->slam_xfer = libusb_alloc_transfer(0);
	if (hmd->slam_xfer == NULL) {
		PSVR2_ERROR(hmd, "Could not alloc USB transfer for SLAM data");
		goto out;
	}
	uint8_t *slam_buf = malloc(USB_SLAM_XFER_SIZE);
	libusb_fill_bulk_transfer(hmd->slam_xfer, hmd->dev, LIBUSB_ENDPOINT_IN | PSVR2_SLAM_ENDPOINT, slam_buf,
	                          USB_SLAM_XFER_SIZE, slam_xfer_cb, hmd, 0);
	hmd->slam_xfer->flags |= LIBUSB_TRANSFER_FREE_BUFFER;

	/* LD endpoint */
	hmd->led_detector_xfer = libusb_alloc_transfer(0);
	if (hmd->led_detector_xfer == NULL) {
		PSVR2_ERROR(hmd, "Could not alloc USB transfer for LED Detector data");
		goto out;
	}
	uint8_t *led_detector_buf = malloc(USB_LD_XFER_SIZE);
	libusb_fill_bulk_transfer(hmd->led_detector_xfer, hmd->dev, LIBUSB_ENDPOINT_IN | PSVR2_LD_ENDPOINT,
	                          led_detector_buf, USB_LD_XFER_SIZE, led_xfer_cb, hmd, 0);
	hmd->led_detector_xfer->flags |= LIBUSB_TRANSFER_FREE_BUFFER;

	res = libusb_submit_transfer(hmd->led_detector_xfer);
	if (res < 0) {
		PSVR2_ERROR(hmd, "Could not submit USB transfer for LED Detector data");
		goto out;
	}
	psvr2_usb_count_xfer(hmd);

	/* RP endpoint */
	hmd->relocalizer_xfer = libusb_alloc_transfer(0);
	if (hmd->relocalizer_xfer == NULL) {
		PSVR2_ERROR(hmd, "Could not alloc USB transfer for RP data");
		goto out;
	}
	uint8_t *relocalizer_buf = malloc(USB_RP_XFER_SIZE);
	libusb_fill_bulk_transfer(hmd->relocalizer_xfer, hmd->dev, LIBUSB_ENDPOINT_IN | PSVR2_RP_ENDPOINT,
	                          relocalizer_buf, USB_RP_XFER_SIZE, dump_xfer_cb, hmd, 0);
	hmd->relocalizer_xfer->flags |= LIBUSB_TRANSFER_FREE_BUFFER;

	res = libusb_submit_transfer(hmd->relocalizer_xfer);
	if (res < 0) {
		PSVR2_ERROR(hmd, "Could not submit USB transfer for RP data");
		goto out;
	}
	psvr2_usb_count_xfer(hmd);
	if (hmd->room_hold != NULL) {
		hmd->reloc_enable_due = true; // sent from the USB thread's loop
	}
	if (hmd->reloc_recorder != NULL) {
		hmd->reloc_enable_due = true; // sent from the USB thread's loop
		U_LOG_I("psvr2: RelocPre recording to %s", debug_get_option_psvr2_record_reloc());
	}

	/* VD endpoint */
	hmd->vd_xfer = libusb_alloc_transfer(0);
	if (hmd->vd_xfer == NULL) {
		PSVR2_ERROR(hmd, "Could not alloc USB transfer for VD data");
		goto out;
	}
	uint8_t *vd_buf = malloc(USB_VD_XFER_SIZE);
	libusb_fill_bulk_transfer(hmd->vd_xfer, hmd->dev, LIBUSB_ENDPOINT_IN | PSVR2_VD_ENDPOINT, vd_buf,
	                          USB_VD_XFER_SIZE, vd_xfer_cb, hmd, 0);
	hmd->vd_xfer->flags |= LIBUSB_TRANSFER_FREE_BUFFER;

	res = libusb_submit_transfer(hmd->vd_xfer);
	if (res < 0) {
		PSVR2_ERROR(hmd, "Could not submit USB transfer for VD data");
		goto out;
	}
	psvr2_usb_count_xfer(hmd);

	res = psvr2_start_gaze_tracking(hmd);
	if (res < 0) {
		PSVR2_ERROR(hmd, "Could not start gaze tracking");
		goto out;
	}

	u_startup_mark("headset: USB streams started");
	os_mutex_lock(&hmd->xfer_lock);
	hmd->usb_started = true;
	os_mutex_unlock(&hmd->xfer_lock);
	result = true;

out:
	os_thread_helper_unlock(&hmd->usb_thread);
	return result;
}

static void
set_slam_correction(struct psvr2_hmd *hmd)
{
	os_mutex_lock(&hmd->data_lock);
	math_pose_invert(&hmd->last_slam_pose, &hmd->slam_correction_pose);
	U_ZERO(&hmd->room_correction); // a new zero, without what was added to the old one
	hmd->room_hold_reset_due = true;
	os_mutex_unlock(&hmd->data_lock);
}

static void
reset_slam_correction(struct psvr2_hmd *hmd)
{
	os_mutex_lock(&hmd->data_lock);
	hmd->slam_correction_pose = (struct xrt_pose)SLAM_POSE_CORRECTION;
	U_ZERO(&hmd->room_correction); // a new zero, without what was added to the old one
	hmd->room_hold_reset_due = true;
	os_mutex_unlock(&hmd->data_lock);
}

static void
update_brightness(struct psvr2_hmd *hmd)
{
	(void)set_brightness(hmd, hmd->brightness);
}

#define TRANSFERS_LIST(_, hmd)                                                                                         \
	for (int i = 0; i < NUM_CAM_XFERS; i++) {                                                                      \
		_(hmd->camera_xfers[i])                                                                                \
	}                                                                                                              \
	_(hmd->status_xfer)                                                                                            \
	_(hmd->slam_xfer)                                                                                              \
	_(hmd->led_detector_xfer)                                                                                      \
	_(hmd->relocalizer_xfer)                                                                                       \
	_(hmd->vd_xfer)                                                                                                \
	_(hmd->gaze_xfer)

//! Whether @p xfer is one that psvr2_start_tracking hasn't submitted yet.
static bool
psvr2_xfer_held(struct psvr2_hmd *hmd, const struct libusb_transfer *xfer)
{
	bool tracking = xfer == hmd->slam_xfer;
	for (int i = 0; i < NUM_CAM_XFERS; i++) {
		tracking = tracking || xfer == hmd->camera_xfers[i];
	}
	return tracking && __atomic_load_n(&hmd->tracking_held, __ATOMIC_ACQUIRE);
}

/*!
 * Starts the cameras and the head tracking once the headset is worn. USB thread, between its event handling.
 *
 * The headset begins its tracking when they're started. Lying on a table or on its way to the head it began anew up to every 0.3 s,
 * and what came of that went on badly: in the first 15 s worn 2 to 39 % of the positions weren't tracked (10 runs, 12-26 and
 * 12-27; median 15) and slid away, against 1 to 6 % where it was worn from the start (6 runs, 12-25 to 12-26).
 */
static void
psvr2_start_tracking(struct psvr2_hmd *hmd)
{
	if (!__atomic_load_n(&hmd->tracking_held, __ATOMIC_ACQUIRE) || hmd->proximity_sensor == 0) {
		return;
	}
	os_mutex_lock(&hmd->xfer_lock);
	const bool ready = hmd->usb_started && !hmd->streams_off;
	os_mutex_unlock(&hmd->xfer_lock);
	if (!ready) {
		return;
	}
	os_mutex_lock(&hmd->camera_mode_lock);
	__atomic_store_n(&hmd->tracking_held, false, __ATOMIC_RELEASE);
	psvr2_send_camera_mode(hmd);
	os_mutex_unlock(&hmd->camera_mode_lock);

	int failed = 0;
	os_mutex_lock(&hmd->data_lock);
	for (int i = 0; i <= NUM_CAM_XFERS; i++) {
		struct libusb_transfer *xfer = i < NUM_CAM_XFERS ? hmd->camera_xfers[i] : hmd->slam_xfer;
		const int res = libusb_submit_transfer(xfer);
		if (res == 0) {
			psvr2_usb_count_xfer(hmd);
			continue;
		}
		failed++;
		psvr2_usb_ended(hmd, xfer);
		PSVR2_ERROR(hmd, "Could not submit USB transfer for %s data: %s", i < NUM_CAM_XFERS ? "camera" : "SLAM",
		            libusb_error_name(res));
	}
	os_mutex_unlock(&hmd->data_lock);
	u_startup_mark("headset: worn, cameras and head tracking started");
	PSVR2_INFO(hmd, "Headset worn: cameras and head tracking started%s", failed > 0 ? ", not all of them" : "");
}

static void
psvr2_usb_stop(struct psvr2_hmd *hmd)
{
#define X(xfer)                                                                                                        \
	if (xfer && !psvr2_xfer_held(hmd, xfer)) {                                                                                                    \
		int cancel_ret = libusb_cancel_transfer(xfer);                                                         \
		if (cancel_ret == LIBUSB_ERROR_NOT_FOUND) {                                                            \
			PSVR2_INFO(hmd, "USB shutdown: %s had already stopped (logged when it stopped)", #xfer);       \
		} else if (cancel_ret != 0) {                                                                          \
			PSVR2_ERROR(hmd, "USB shutdown: cannot cancel %s: %s", #xfer, libusb_error_name(cancel_ret));  \
		}                                                                                                      \
	}

	os_mutex_lock(&hmd->data_lock);
	TRANSFERS_LIST(X, hmd);
	os_mutex_unlock(&hmd->data_lock);

#undef X
}

/*!
 * Cancels every stream, sets the interfaces up as at the start (with @p reset after a USB reset) and submits the same
 * transfers again. USB thread, between its event handling.
 */
static void
psvr2_usb_restart(struct psvr2_hmd *hmd, bool reset)
{
	// Off first, so that it's turned on again below and not just told what it is already doing.
	psvr2_tell_stop(hmd);
	const timepoint_ns quiet_ns = os_monotonic_get_ns() + 150 * U_TIME_1MS_IN_NS;
	while (os_monotonic_get_ns() < quiet_ns) {
		struct timeval wait = {0, 20 * 1000};
		libusb_handle_events_timeout(hmd->ctx, &wait);
	}

	os_mutex_lock(&hmd->xfer_lock);
	hmd->usb_restarting = true;
	os_mutex_unlock(&hmd->xfer_lock);

#define X(xfer)                                                                                                        \
	if (xfer) {                                                                                                    \
		libusb_cancel_transfer(xfer);                                                                          \
	}
	// Again every round: one that was being submitted again as it was cancelled is caught by the next.
	int left = 0;
	const timepoint_ns give_up_ns = os_monotonic_get_ns() + U_TIME_1S_IN_NS;
	for (;;) {
		os_mutex_lock(&hmd->data_lock);
		TRANSFERS_LIST(X, hmd);
		os_mutex_unlock(&hmd->data_lock);
		struct timeval wait = {0, 20 * 1000};
		libusb_handle_events_timeout(hmd->ctx, &wait);
		os_mutex_lock(&hmd->xfer_lock);
		left = hmd->usb_active_xfers;
		const bool stopping = hmd->usb_complete != 0;
		os_mutex_unlock(&hmd->xfer_lock);
		if (left <= 0 || stopping || os_monotonic_get_ns() > give_up_ns) {
			break;
		}
	}
#undef X
	if (left > 0) {
		PSVR2_WARN(hmd, "USB restart: %d transfers couldn't be cancelled, leaving the streams as they are", left);
		os_mutex_lock(&hmd->xfer_lock);
		hmd->usb_restarting = false;
		os_mutex_unlock(&hmd->xfer_lock);
		return;
	}

	if (reset) {
		const int res = libusb_reset_device(hmd->dev);
		PSVR2_WARN(hmd, "USB reset: %s", res == 0 ? "ok" : libusb_error_name(res));
	}
	for (size_t i = 0; i < ARRAY_SIZE(interface_list); i++) {
		if (interface_list[i].altmode != 0) {
			(void)libusb_set_interface_alt_setting(hmd->dev, interface_list[i].interface_no, 0);
		}
		const int res = libusb_set_interface_alt_setting(hmd->dev, interface_list[i].interface_no,
		                                                 interface_list[i].altmode);
		if (res < 0) {
			PSVR2_WARN(hmd, "USB restart: setting up the %s interface: %s", interface_list[i].name,
			           libusb_error_name(res));
		}
	}

	os_mutex_lock(&hmd->xfer_lock);
	hmd->usb_restarting = false;
	os_mutex_unlock(&hmd->xfer_lock);

	// As psvr2_usb_start: the status stream first, then the camera mode, then the others.
	int submitted = 0, failed = 0;
#define X(xfer)                                                                                                        \
	if (xfer && !psvr2_xfer_held(hmd, xfer)) {                                                                     \
		const int res = libusb_submit_transfer(xfer);                                                          \
		if (res == 0) {                                                                                        \
			psvr2_usb_count_xfer(hmd);                                                                     \
			submitted++;                                                                                   \
		} else {                                                                                               \
			psvr2_usb_ended(hmd, xfer);                                                                    \
			PSVR2_WARN(hmd, "USB restart: %s: %s", #xfer, libusb_error_name(res));                         \
			failed++;                                                                                      \
		}                                                                                                      \
	}
	if (hmd->camera_enable) {
		os_mutex_lock(&hmd->camera_mode_lock);
		psvr2_send_camera_mode(hmd);
		os_mutex_unlock(&hmd->camera_mode_lock);
	}
	os_mutex_lock(&hmd->data_lock);
	TRANSFERS_LIST(X, hmd);
	os_mutex_unlock(&hmd->data_lock);
#undef X
	PSVR2_WARN(hmd, "USB restart: %d streams submitted again, %d failed", submitted, failed);
}

void
psvr2_usb_destroy(struct psvr2_hmd *hmd)
{
#define X(xfer)                                                                                                        \
	if (xfer) {                                                                                                    \
		libusb_free_transfer(xfer);                                                                            \
		xfer = NULL;                                                                                           \
	}

	TRANSFERS_LIST(X, hmd);

#undef X
}

struct distortion_calibration_block
{
	uint8_t version_unk;
	uint8_t unk[7];
	float distortion_params[32];
};

static void
psvr2_setup_distortion_and_fovs(struct psvr2_hmd *hmd)
{
	/* Each eye has an X offset, a Y offset, and two scale
	 * factors (the main scale factor, and another that
	 * allows for tilting the view, set to 0 for no tilt).
	 * It seems to be stored like this:
	 * struct calibration_t {
	 *	float offsetx_left;
	 *	float offsety_left;
	 *	float offsetx_right;
	 *	float offsety_right;
	 *	float scale1_left;
	 *	float scale2_left;
	 *	float scale1_right;
	 *	float scale2_right;
	 * } calibration;
	 * */
	struct distortion_calibration_block calibration_block;

	uint8_t buf[0x100];
	memset(buf, 0, sizeof buf); // a failed request reads as version 0 (the default model), not leftover memory
	bool lens_calib_ok = get_psvr2_control(hmd, 0x8f, 1, buf, sizeof buf);
	memcpy(&calibration_block, buf, sizeof calibration_block);

	memset(hmd->distortion_calibration, 0, sizeof(hmd->distortion_calibration));
	if (calibration_block.version_unk < 4) {
		/*
		 * Which lens model the headset got (Sony's driver computes its distortion from this headset calibration; with
		 * the default, ours differs from Sony's, e.g. SteamVR's "Raw ideal render target scale" 1.82 vs Sony's 1.35).
		 */
		PSVR2_WARN(hmd, "Lens calibration (0x8f): %s, version %u: using the default lens model, not this headset's",
		           lens_calib_ok ? "read" : "request failed", calibration_block.version_unk);
		hmd->distortion_calibration[0] = -0.09919293;
		hmd->distortion_calibration[2] = 0.09919293;
	} else {
		PSVR2_INFO(hmd, "Lens calibration (0x8f): version %u, params %.4f %.4f %.4f %.4f %.4f %.4f %.4f",
		           calibration_block.version_unk, calibration_block.distortion_params[0],
		           calibration_block.distortion_params[1], calibration_block.distortion_params[2],
		           calibration_block.distortion_params[3], calibration_block.distortion_params[4],
		           calibration_block.distortion_params[5], calibration_block.distortion_params[6]);
		float *p = calibration_block.distortion_params;

		hmd->distortion_calibration[0] = (((-p[0] - p[6]) * 29.9 + 14.95) / 1000.0 - 3.22) / 32.46199;
		hmd->distortion_calibration[1] = (((-p[1] * 29.9) + 14.95) / 1000.0) / 32.46199;

		hmd->distortion_calibration[2] = (((p[6] - p[2]) * 29.9 + 14.95) / 1000.0 + 3.22) / 32.46199;
		hmd->distortion_calibration[3] = (((-p[3] * 29.9) + 14.95) / 1000.0) / 32.46199;

		float left = -p[4] * M_PI / 180.0;
		hmd->distortion_calibration[4] = cosf(left);
		hmd->distortion_calibration[5] = sinf(left);

		float right = -p[5] * M_PI / 180.0;
		hmd->distortion_calibration[6] = cosf(right);
		hmd->distortion_calibration[7] = sinf(right);
	}

	struct xrt_fov *fovs = hmd->base.hmd->distortion.fov;
	fovs[0].angle_up = 53.0f * (M_PI / 180.0f);
	fovs[0].angle_down = -53.0f * (M_PI / 180.0f);
	fovs[0].angle_left = -61.5f * (M_PI / 180.0f);
	fovs[0].angle_right = 43.5f * (M_PI / 180.0f);

	fovs[1].angle_up = fovs[0].angle_up;
	fovs[1].angle_down = fovs[0].angle_down;
	fovs[1].angle_left = -fovs[0].angle_right;
	fovs[1].angle_right = -fovs[0].angle_left;
}

static xrt_result_t
psvr2_begin_feature(struct xrt_device *xdev, enum xrt_device_feature_type type)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	switch (type) {
	case XRT_DEVICE_FEATURE_EYE_TRACKING: hmd->eye_feature_enabled = true; break;
	case XRT_DEVICE_FEATURE_FACE_TRACKING: hmd->face_feature_enabled = true; break;
	default: return XRT_ERROR_FEATURE_NOT_SUPPORTED;
	}

	if (hmd->eye_feature_enabled || hmd->face_feature_enabled) {
		hmd->et_data.want_enabled = true;
	}

	return XRT_SUCCESS;
}

static xrt_result_t
psvr2_end_feature(struct xrt_device *xdev, enum xrt_device_feature_type type)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);

	switch (type) {
	case XRT_DEVICE_FEATURE_EYE_TRACKING: hmd->eye_feature_enabled = false; break;
	case XRT_DEVICE_FEATURE_FACE_TRACKING: hmd->face_feature_enabled = false; break;
	default: return XRT_ERROR_FEATURE_NOT_SUPPORTED;
	}

	if (!hmd->eye_feature_enabled && !hmd->face_feature_enabled) {
		hmd->et_data.want_enabled = false;
	}

	return XRT_SUCCESS;
}

void
psvr2_hmd_controllers_attached(struct xrt_device *hmd_xdev)
{
	struct psvr2_hmd *hmd = (struct psvr2_hmd *)hmd_xdev;
	// If the calibration block came before the controllers were attached, create the LED tracker from it now; if it
	// comes later, the USB thread does (both under calib_lock, the parse returns once the tracker exists).
	os_mutex_lock(&hmd->calib_lock);
	if (hmd->calib_block != NULL && hmd->led_tracker == NULL) {
		PSVR2_INFO(hmd, "Creating the LED tracker from the calibration block received before the controllers");
		psvr2_parse_gen_calibration_block(hmd, hmd->calib_block, hmd->calib_block_size);
	}
	os_mutex_unlock(&hmd->calib_lock);
}

//! Cleared by the builder when Sense controllers are connected (psvr2_hand_tracking_set_allowed).
static bool hand_tracking_allowed = true;
//! Set by the SteamVR driver from DriverKit's setting (psvr2_hand_tracking_want), before the system is created.
static bool hand_tracking_wanted = false;

void
psvr2_hand_tracking_want(bool want)
{
	hand_tracking_wanted = want;
}

struct xrt_device *
psvr2_hmd_get_hand_tracker(struct xrt_device *hmd_xdev)
{
	struct psvr2_hmd *hmd = psvr2_hmd(hmd_xdev);
	os_mutex_lock(&hmd->data_lock);
	struct xrt_device *ht = hmd->hand_tracker;
	os_mutex_unlock(&hmd->data_lock);
	return ht;
}

void
psvr2_hand_tracking_set_allowed(bool allowed)
{
	hand_tracking_allowed = allowed;
}

bool
psvr2_hand_tracking_enabled(void)
{
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
	return hand_tracking_allowed && (hand_tracking_wanted || debug_get_bool_option_psvr2_hand_tracking());
#else
	return false;
#endif
}

void
psvr2_hmd_offer_hand_tracking_cameras(struct psvr2_hmd *hmd,
                                      const struct t_camera_calibration cams[2],
                                      const struct xrt_pose poses[2])
{
	os_mutex_lock(&hmd->data_lock);
	memcpy(hmd->ht_cams, cams, sizeof(hmd->ht_cams));
	memcpy(hmd->ht_cam_poses, poses, sizeof(hmd->ht_cam_poses));
	hmd->ht_cams_valid = true;
	struct xrt_device *ht = hmd->hand_tracker;
	os_mutex_unlock(&hmd->data_lock);
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
	if (ht != NULL) {
		psvr2_hand_tracking_set_cameras(ht, cams, poses);
	}
#else
	(void)ht;
#endif
}

void
psvr2_hmd_offer_all_hand_tracking_cameras(struct psvr2_hmd *hmd,
                                          const struct t_camera_calibration cams[4],
                                          const struct xrt_pose poses[4],
                                          const struct xrt_quat *straight)
{
	os_mutex_lock(&hmd->data_lock);
	memcpy(hmd->ht_cams_all, cams, sizeof(hmd->ht_cams_all));
	memcpy(hmd->ht_cam_poses_all, poses, sizeof(hmd->ht_cam_poses_all));
	hmd->ht_straight = *straight;
	hmd->ht_cams_all_valid = true;
	struct xrt_device *ht = hmd->hand_tracker;
	os_mutex_unlock(&hmd->data_lock);
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
	if (ht != NULL) {
		psvr2_hand_tracking_set_all_cameras(ht, cams, poses, straight);
	}
#else
	(void)ht;
#endif
}

bool
psvr2_hmd_enable_passthrough(struct xrt_device *hmd_xdev)
{
	struct psvr2_hmd *hmd = (struct psvr2_hmd *)hmd_xdev;
	struct xrt_hmd_parts *parts = hmd->base.hmd;
	if (hmd->passthrough != NULL) {
		return true;
	}
	struct psvr2_passthrough *pt = NULL;
	if (parts->blend_mode_count < XRT_MAX_DEVICE_BLEND_MODES) {
		pt = psvr2_passthrough_create(hmd_xdev);
	}
	if (pt == NULL) {
		return false;
	}
	parts->passthrough = psvr2_passthrough_source(pt);
	parts->blend_modes[parts->blend_mode_count++] = XRT_BLEND_MODE_ALPHA_BLEND;
	__atomic_store_n(&hmd->passthrough, pt, __ATOMIC_RELEASE);
	return true;
}

void
psvr2_hmd_attach_hand_tracking(struct xrt_device *hmd_xdev, struct xrt_device *hand_tracking)
{
	struct psvr2_hmd *hmd = (struct psvr2_hmd *)hmd_xdev;
	struct t_camera_calibration cams[2];
	struct xrt_pose poses[2];
	struct t_camera_calibration cams_all[4];
	struct xrt_pose poses_all[4];
	struct xrt_quat straight = XRT_QUAT_IDENTITY;
	os_mutex_lock(&hmd->data_lock);
	hmd->hand_tracker = hand_tracking;
	bool have = hmd->ht_cams_valid;
	if (have) {
		memcpy(cams, hmd->ht_cams, sizeof(cams));
		memcpy(poses, hmd->ht_cam_poses, sizeof(poses));
	}
	// The all-four set for UmeTrack, when it arrived before the hand tracker was attached.
	bool have_all = hmd->ht_cams_all_valid;
	if (have_all) {
		memcpy(cams_all, hmd->ht_cams_all, sizeof(cams_all));
		memcpy(poses_all, hmd->ht_cam_poses_all, sizeof(poses_all));
		straight = hmd->ht_straight;
	}
	os_mutex_unlock(&hmd->data_lock);
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
	if (have) {
		psvr2_hand_tracking_set_cameras(hand_tracking, cams, poses);
	}
	if (have_all) {
		psvr2_hand_tracking_set_all_cameras(hand_tracking, cams_all, poses_all, &straight);
	}
#else
	(void)have;
	(void)have_all;
	(void)straight;
#endif
}

struct t_timing_event_source *
psvr2_hmd_get_timing_event_source(struct psvr2_hmd *hmd)
{
	if (hmd->timing_source != NULL) {
		return hmd->timing_source;
	}

	return NULL;
}


/*!
 * A headset that was only just plugged in or turned on answers with an empty serial number and lens calibration. Started
 * like that (2026-11-29 17:53:24, 0.2 s after USB saw it) it ran with the default lens, and SteamVR took it for another
 * headset. Waits until it has its serial number, at most 5 s; then 1 s more for the lens calibration.
 */
static void
psvr2_wait_ready(struct psvr2_hmd *hmd)
{
	const timepoint_ns begin_ns = os_monotonic_get_ns();
	timepoint_ns serial_ns = 0;
	bool waited = false;
	for (;;) {
		struct pkt_firmware_info info = {0};
		uint8_t lens[0x100] = {0};
		const bool serial = get_firmware_info(hmd, &info) && psvr2_serial_known(info.pcb_id, sizeof(info.pcb_id));
		const bool lens_ok = serial && get_psvr2_control(hmd, 0x8f, 1, lens, sizeof lens) && lens[0] >= 4;
		const timepoint_ns now = os_monotonic_get_ns();
		if (serial && serial_ns == 0) {
			serial_ns = now;
		}
		if (psvr2_ready_stop_waiting(serial, lens_ok, now - begin_ns, serial ? now - serial_ns : 0)) {
			if (waited) {
				PSVR2_WARN(hmd, "Waited %.1f s for the headset to be ready: serial number %s, lens calibration %s",
				           time_ns_to_s(now - begin_ns), serial ? "ok" : "missing", lens_ok ? "ok" : "missing");
			}
			return;
		}
		if (!waited) {
			PSVR2_WARN(hmd, "The headset isn't ready yet (serial number %s, lens calibration %s): waiting",
			           serial ? "ok" : "missing", lens_ok ? "ok" : "missing");
		}
		waited = true;
		os_nanosleep(100 * U_TIME_1MS_IN_NS);
	}
}

struct xrt_device *
psvr2_hmd_create(struct xrt_prober_device *xpdev)
{
	DRV_TRACE_MARKER();
	u_startup_mark("headset: driver create begins");

	// This indicates you won't be using Monado's built-in tracking algorithms.
	enum u_device_alloc_flags flags =
	    (enum u_device_alloc_flags)(U_DEVICE_ALLOC_HMD | U_DEVICE_ALLOC_TRACKING_NONE);

	struct psvr2_hmd *hmd = U_DEVICE_ALLOCATE(struct psvr2_hmd, flags, PSVR2_HMD_INPUT_COUNT, 1);

	snprintf(hmd->base.tracking_origin->name, XRT_TRACKING_NAME_LEN, "PS VR2 Tracking");
	hmd->base.tracking_origin->type = XRT_TRACKING_TYPE_EXTERNAL_SLAM;
	hmd->base.tracking_origin->initial_offset = (struct xrt_pose)XRT_POSE_IDENTITY;
	hmd->base.tracking_origin->initial_offset.position.y = debug_get_float_option_psvr2_floor_height();
	hmd->recenter_enabled = debug_get_bool_option_psvr2_recenter();
	if (debug_get_option_psvr2_record_camera() != NULL) {
		hmd->camera_recorder = psvr2_camera_recorder_create(
		    debug_get_option_psvr2_record_camera(), debug_get_float_option_psvr2_record_camera_hz(),
		    USB_CAM_MODE10_XFER_SIZE, debug_get_float_option_psvr2_record_camera_seconds());
		hmd->camera_recorder_hands = debug_get_float_option_psvr2_record_camera_seconds() > 0.0f;
	}
	if (debug_get_option_psvr2_record_slam_raw() != NULL) {
		// Every record (no rate limit), up to the transfer size.
		hmd->slam_recorder =
		    psvr2_camera_recorder_create(debug_get_option_psvr2_record_slam_raw(), 0.0f, USB_SLAM_XFER_SIZE, 0.0f);
	}
	if (debug_get_option_psvr2_record_reloc() != NULL) {
		// Every transfer, up to the transfer size.
		hmd->reloc_recorder =
		    psvr2_camera_recorder_create(debug_get_option_psvr2_record_reloc(), 0.0f, USB_RP_XFER_SIZE, 0.0f);
	}

	os_mutex_init(&hmd->camera_mode_lock);
	if (os_mutex_init(&hmd->data_lock) != 0) {
		PSVR2_ERROR(hmd, "Failed to init data mutex!");
		goto cleanup;
	}
	if (os_mutex_init(&hmd->calib_lock) != 0) {
		PSVR2_ERROR(hmd, "Failed to init calibration mutex!");
		goto cleanup;
	}
	if (os_mutex_init(&hmd->xfer_lock) != 0) {
		PSVR2_ERROR(hmd, "Failed to init USB transfer mutex!");
		goto cleanup;
	}
	hmd->xfer_lock_ok = true;

	if (os_thread_helper_init(&hmd->usb_thread) != 0) {
		PSVR2_ERROR(hmd, "Failed to initialise threading");
		goto cleanup;
	}

	m_relation_history_create(&hmd->slam_relation_history);
	room_hold_start(hmd);

	if (!psvr2_usb_open(hmd, xpdev)) {
		goto cleanup;
	}

	psvr2_wait_ready(hmd);

	psvr2_constellation_tracking_source_create(hmd, &hmd->constellation_origin_source);

	// This list should be ordered, most preferred first.
	size_t idx = 0;
	hmd->base.hmd->blend_modes[idx++] = XRT_BLEND_MODE_OPAQUE;
	hmd->base.hmd->blend_mode_count = idx;

	u_device_populate_function_pointers(&hmd->base, psvr2_hmd_get_tracked_pose, psvr2_hmd_destroy);

	hmd->base.update_inputs = psvr2_hmd_update_inputs;
	hmd->base.get_view_poses = psvr2_hmd_get_view_poses;
	hmd->base.get_brightness = psvr2_get_brightness;
	hmd->base.set_brightness = psvr2_set_brightness;
	hmd->base.set_output = psvr2_hmd_set_output;
	hmd->base.get_compositor_info = psvr2_hmd_get_compositor_info;
	hmd->base.begin_feature = psvr2_begin_feature;
	hmd->base.end_feature = psvr2_end_feature;
	hmd->base.get_face_tracking = psvr2_get_face_tracking;

	hmd->pose = (struct xrt_pose)XRT_POSE_IDENTITY;
	hmd->log_level = debug_get_log_option_psvr2_log();
	hmd->T_imu_head = (struct xrt_pose){
	    .position = {.x = 0.000247f, .y = -0.000273f, .z = 0.104826f},
	    .orientation = XRT_QUAT_IDENTITY,
	};

	m_ff_vec3_f32_alloc(&hmd->ff_gyro, 1024);
	m_ff_vec3_f32_alloc(&hmd->ff_accel, 1024);

	struct psvr2_pose_filter_params pose_filter_params;
	psvr2_pose_filter_default_params(&pose_filter_params);
	pose_filter_params.orient_tau_s = debug_get_float_option_psvr2_pose_orient_tau();
	pose_filter_params.pos_tau_s = debug_get_float_option_psvr2_pose_pos_tau();
	pose_filter_params.pivot_offset.z = -debug_get_float_option_psvr2_head_pivot_m();
	pose_filter_params.pos_blend_ns = (time_duration_ns)(debug_get_float_option_psvr2_pose_blend_ms() * U_TIME_1MS_IN_NS);
	pose_filter_params.corr_smooth_tau_s = debug_get_float_option_psvr2_smooth_correction_ms() / 1000.0f;
	pose_filter_params.accel_enable = debug_get_bool_option_psvr2_accel_fusion() || debug_get_bool_option_psvr2_basalt();
	if (debug_get_bool_option_psvr2_basalt()) {
		// The referee needs the accelerometer-aided position. 3 mm: 13 catches in the 19:12 replay, all real.
		pose_filter_params.ref_jump_m = 0.003f;
	}
	pose_filter_params.gyro_bias_tau_s = debug_get_float_option_psvr2_gyro_bias_tau();
	pose_filter_params.accel_gravity_pause_rad_s = DEG_TO_RAD(debug_get_float_option_psvr2_gravity_pause_deg());
#ifdef XRT_OS_OSX
	if (usb2.on) {
		// No motion samples: nothing to learn a gyro's offset from, and the rotation can't rest on it (0.15 s) either.
		pose_filter_params.accel_enable = false;
		pose_filter_params.gyro_bias_tau_s = 0.0f;
		pose_filter_params.orient_tau_s = PSVR2_USB2_ORIENT_TAU_S;
	}
#endif
	PSVR2_INFO(hmd, "Gyro bias estimation: %s (PSVR2_GYRO_BIAS_TAU %.1f s)",
	           pose_filter_params.gyro_bias_tau_s > 0.0f ? "on" : "off", pose_filter_params.gyro_bias_tau_s);
	PSVR2_INFO(hmd, "Head position: %s (PSVR2_ACCEL_FUSION)",
	         pose_filter_params.accel_enable ? "accelerometer-aided" : "SLAM only");
	psvr2_pose_filter_init(&hmd->pose_filter, &pose_filter_params);
	// ~2s of IMU samples (2kHz)
	hmd->ld_clock = m_clock_windowed_skew_tracker_alloc(4096);
	hmd->use_pose_filter = debug_get_bool_option_psvr2_pose_filter();

	const char *record_path = debug_get_option_psvr2_record_file();
	if (record_path != NULL && record_path[0] != '\0') {
		hmd->record_file = fopen(record_path, "w");
		if (hmd->record_file != NULL) {
			fprintf(hmd->record_file,
			        "# I,host_est_ns,vts_ns,gx,gy,gz,ax,ay,az | S,host_rx_ns,vts_ns,px,py,pz,qx,qy,qz,qw\n");
		}
	}

	// Print name.
	snprintf(hmd->base.str, XRT_DEVICE_NAME_LEN, "PS VR2 HMD");
	snprintf(hmd->base.serial, XRT_DEVICE_NAME_LEN, "PS VR2 HMD S/N");

	// Setup input.
	hmd->base.name = XRT_DEVICE_PSVR2;
	hmd->base.device_type = XRT_DEVICE_TYPE_HMD;
	hmd->base.inputs[PSVR2_HMD_INPUT_HEAD_POSE].name = XRT_INPUT_GENERIC_HEAD_POSE;
	hmd->base.inputs[PSVR2_HMD_INPUT_HEAD_DETECT].name = XRT_INPUT_GENERIC_HEAD_DETECT;
	hmd->base.inputs[PSVR2_HMD_INPUT_FUNCTION_BUTTON].name = XRT_INPUT_PSVR2_SYSTEM_CLICK;
	hmd->base.inputs[PSVR2_HMD_INPUT_EYE_GAZE_POSE].name = XRT_INPUT_GENERIC_EYE_GAZE_POSE;
	hmd->base.inputs[PSVR2_HMD_INPUT_FB_FACE_TRACKING2_VISUAL].name = XRT_INPUT_FB_FACE_TRACKING2_VISUAL;
	hmd->base.inputs[PSVR2_HMD_INPUT_HTC_EYE_FACE_TRACKING].name = XRT_INPUT_HTC_EYE_FACE_TRACKING;
	hmd->base.inputs[PSVR2_HMD_INPUT_ANDROID_FACE_TRACKING].name = XRT_INPUT_ANDROID_FACE_TRACKING;

	hmd->base.outputs[0].name = XRT_OUTPUT_NAME_PSVR2_HAPTIC;

	hmd->base.supported.orientation_tracking = true;
	hmd->base.supported.position_tracking = true;
	hmd->base.supported.presence = true;
	hmd->base.supported.brightness_control = true;
	hmd->base.supported.compositor_info = true;
	hmd->base.supported.eye_gaze = true;
	hmd->base.supported.face_tracking = true;
#ifdef XRT_OS_OSX
	if (usb2.on) { // the app is told so instead of waiting for them
		hmd->base.supported.presence = false;
		hmd->base.supported.eye_gaze = false;
		hmd->base.supported.face_tracking = false;
	}
#endif

	// Set up display details
	// refresh rate
	/*
	 * SteamVR's compositor runs the PS VR2 panel in its 4000x2040@89.91Hz mode (it matches a desired 90Hz; the
	 * 119.88Hz mode is also offered), but this said 120Hz, which SteamVR takes as Prop_DisplayFrequency for its frame
	 * timing and pose prediction: every frame's head pose was predicted for the wrong moment (8.3 vs 11.1ms frames),
	 * judder while turning. PSVR2_REFRESH_HZ sets it (89.91 default, or 119.88). Monado direct picks the display mode to
	 * match (choose_best_vk_mode_auto, comp_window_direct.c). SteamVR doesn't: it picks the mode from its own
	 * steamvr.preferredRefreshRate setting ("Trying to match desired rate of 90.000000Hz" while this said 89.91), so the
	 * launcher writes that setting to the same rate.
	 */
	hmd->base.hmd->screens[0].nominal_frame_interval_ns =
	    time_s_to_ns(1.0f / debug_get_float_option_psvr2_refresh_hz());
	hmd->base.compute_distortion = psvr2_compute_distortion;

	struct xrt_hmd_parts *parts = hmd->base.hmd;
	parts->distortion.models = XRT_DISTORTION_MODEL_COMPUTE;
	parts->distortion.preferred = XRT_DISTORTION_MODEL_COMPUTE;

	// This default matches the default lens separation
	hmd->ipd_mm = 65;

	hmd->info.display.w_pixels = 4000;
	hmd->info.display.h_pixels = 2040;
#ifdef XRT_OS_OSX
	const char *wanted_size = debug_get_option_psvr2_macos_panel_size();
	panel_size = psvr2_panel_size_find(wanted_size);
	if (panel_size == NULL) {
		panel_size = &psvr2_panel_sizes[0];
		PSVR2_ERROR(hmd,
		            "PSVR2_MACOS_PANEL_SIZE=%s REFUSED: it takes 4000x2040, 3200x1632 or 2000x1020; using %s",
		            wanted_size, panel_size->name);
	}
	hmd->info.display.w_pixels = panel_size->w;
	hmd->info.display.h_pixels = panel_size->h;
	PSVR2_INFO(hmd, "Picture size: %ux%u for both eyes", hmd->info.display.w_pixels, hmd->info.display.h_pixels);
#endif
	hmd->info.display.w_meters = 0.13f;
	hmd->info.display.h_meters = 0.07f;
	hmd->info.lens_horizontal_separation_meters = 0.13f / 2.0f;
	hmd->info.lens_vertical_position_meters = 0.07f / 2.0f;
	// These need to be set to avoid an error, but the fovs
	// computed further down are preferred.
	hmd->info.fov[0] = (float)(106.0 * (M_PI / 180.0));
	hmd->info.fov[1] = (float)(106.0 * (M_PI / 180.0));

	if (!u_device_setup_split_side_by_side(&hmd->base, &hmd->info)) {
		PSVR2_ERROR(hmd, "Failed to setup basic device info");
		goto cleanup;
	}

	psvr2_setup_distortion_and_fovs(hmd);

	u_distortion_mesh_fill_in_compute(&hmd->base);

	const struct xrt_pose slam_correction_pose = SLAM_POSE_CORRECTION;
	hmd->slam_correction_pose = slam_correction_pose;

	for (size_t i = 0; i < ARRAY_SIZE(hmd->debug_sinks); i++) {
		u_sink_debug_init(&hmd->debug_sinks[i]);
	}

	b_timing_source_create(&hmd->xfctx, &hmd->timing_sink, &hmd->timing_source);

	u_var_add_root(hmd, "PS VR2 HMD", true);
	u_var_add_pose(hmd, &hmd->pose, "pose");
	u_var_add_pose(hmd, &hmd->slam_correction_pose, "SLAM correction pose");
	{
		hmd->slam_correction_set_btn.cb = (void (*)(void *))set_slam_correction;
		hmd->slam_correction_set_btn.ptr = hmd;
		u_var_add_button(hmd, &hmd->slam_correction_set_btn, "Set");
	}
	{
		hmd->slam_correction_reset_btn.cb = (void (*)(void *))reset_slam_correction;
		hmd->slam_correction_reset_btn.ptr = hmd;
		u_var_add_button(hmd, &hmd->slam_correction_reset_btn, "Reset");
	}

	/* DROPDOWN */
	u_var_add_gui_header(hmd, NULL, "Last IMU data");
	{
		u_var_add_ro_u32(hmd, &hmd->last_imu_vts_us, "VTS Timestamp");
		u_var_add_ro_i64_ns(hmd, &hmd->last_imu_vts_ns, "VTS Timestamp (ns)");
		u_var_add_ro_i64_ns(hmd, &hmd->hw2mono_vts, "hw2mono_vts");
		u_var_add_u16(hmd, &hmd->last_imu_ts, "Timestamp");
		u_var_add_ro_vec3_f32(hmd, &hmd->last_accel, "accel");
		u_var_add_ro_vec3_f32(hmd, &hmd->last_gyro, "gyro");
	}

	u_var_add_gui_header(hmd, NULL, "Last SLAM data");
	{
		u_var_add_ro_u32(hmd, &hmd->last_slam_vts_us, "VTS Timestamp");
		u_var_add_ro_i64_ns(hmd, &hmd->last_slam_vts_ns, "VTS Timestamp (ns)");
		u_var_add_pose(hmd, &hmd->last_slam_pose, "Pose");
	}

	u_var_add_gui_header(hmd, NULL, "Status");
	{
		u_var_add_u8(hmd, &hmd->dprx_status, "HMD Display Port RX status");
		u_var_add_ro_i32(hmd, (int32_t *)&hmd->proximity_sensor, "HMD Proximity");
		u_var_add_bool(hmd, &hmd->function_button, "HMD Function button");
		u_var_add_u8(hmd, &hmd->ipd_mm, "HMD IPD (mm)");

		u_var_add_f32(hmd, &hmd->brightness, "Brightness");
		hmd->brightness_btn.cb = (void (*)(void *))update_brightness;
		hmd->brightness_btn.ptr = hmd;
		u_var_add_button(hmd, &hmd->brightness_btn, "Set Brightness");
	}

	u_var_add_gui_header(hmd, NULL, "Camera data");
	{
		hmd->camera_enable_btn.cb = (void (*)(void *))toggle_camera_enable;
		hmd->camera_enable_btn.ptr = hmd;
		u_var_add_button(hmd, &hmd->camera_enable_btn, "Disable camera streams");

		hmd->camera_mode_btn.cb = (void (*)(void *))cycle_camera_mode;
		hmd->camera_mode_btn.ptr = hmd;
		u_var_add_button(hmd, &hmd->camera_mode_btn, "Camera Mode 0x10");
	}
	for (int i = 0; i < 3; i++) {
		char name[32];
		sprintf(name, "Substream %d", i);
		u_var_add_sink_debug(hmd, &hmd->debug_sinks[i], name);
	}
	u_var_add_sink_debug(hmd, &hmd->debug_sinks[3], "Mode 1/10 stream");

	/* DROPDOWN */
	u_var_add_gui_header(hmd, NULL, "Logging");
	{
		u_var_add_log_level(hmd, &hmd->log_level, "log_level");
	}

	float initial_brightness = debug_get_float_option_psvr2_default_brightness();
	if (!set_brightness(hmd, initial_brightness)) {
		PSVR2_WARN(hmd, "Failed to set initial brightness");
	}
	hmd->brightness = initial_brightness;

	struct pkt_firmware_info firmware_info;
	if (get_firmware_info(hmd, &firmware_info) &&
	    psvr2_serial_known(firmware_info.pcb_id, sizeof(firmware_info.pcb_id))) {
		snprintf(hmd->base.serial, XRT_DEVICE_NAME_LEN, "%.*s", (int)sizeof(firmware_info.pcb_id),
		         firmware_info.pcb_id);
		hmd->calib_serial_known = true;

		PSVR2_INFO(hmd, "Headset has firmware version of %08x", __le32_to_cpu(firmware_info.version));
	} else {
		PSVR2_WARN(hmd, "Failed to get device firmware info, serial number will not be correct.");
	}

	// Start USB communications
	os_mutex_lock(&hmd->xfer_lock);
	hmd->usb_complete = 0;
	os_mutex_unlock(&hmd->xfer_lock);
	if (os_thread_helper_start(&hmd->usb_thread, psvr2_usb_thread, hmd) != 0) {
		PSVR2_ERROR(hmd, "Failed to start USB thread");
		goto cleanup;
	}

	if (!psvr2_usb_start(hmd)) {
		PSVR2_ERROR(hmd, "Failed to submit USB transfers");
		goto cleanup;
	}

	/*
	 * This headset's saved calibration block now, instead of after the headset sends its own (or PSVR2_CALIB_WAIT_S
	 * without one): the LED tracker for the controllers and the cameras are built from it right away.
	 */
	calibration_block_load_saved(hmd, true);

#ifdef XRT_OS_OSX
	// WP-30, test only: the fake headset tests run the room path in-process, with no service and no WayVR.
	// This does what the builder does for monado-service (and what WP-27 adds for macOS): the passthrough
	// source on, and the headset's function button taken without WayVR. Nothing but the tests sets the
	// variable; the driver itself never calls this, and the service's own path is untouched.
	if (debug_get_bool_option_xrt_macos_test_passthrough()) {
		if (!psvr2_hmd_enable_passthrough(&hmd->base)) {
			PSVR2_ERROR(hmd, "XRT_MACOS_TEST_PASSTHROUGH: the passthrough couldn't be set up");
		} else {
			hmd->base.hmd->passthrough->without_wayvr = true;
			PSVR2_INFO(hmd, "XRT_MACOS_TEST_PASSTHROUGH: passthrough on, the button taken without WayVR (tests)");
		}
	}
#endif

	u_startup_mark("headset: driver created (USB streams submitted)");
	return &hmd->base;

cleanup:
	psvr2_hmd_destroy(&hmd->base);
	return NULL;
}

struct xrt_vec3
psvr2_get_room_correction(struct xrt_device *xdev)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);
	os_mutex_lock(&hmd->data_lock);
	const struct xrt_vec3 added = hmd->room_correction.now;
	os_mutex_unlock(&hmd->data_lock);
	return added;
}

void
psvr2_set_reloc_callback(struct xrt_device *xdev, psvr2_reloc_cb cb, void *user)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);
	os_mutex_lock(&hmd->data_lock);
	hmd->reloc_cb = cb;
	hmd->reloc_user = user;
	if (cb != NULL) {
		hmd->reloc_enable_due = true; // the USB thread turns the output on
	}
	os_mutex_unlock(&hmd->data_lock);
}

void
psvr2_set_camera_image_callback(struct xrt_device *xdev, psvr2_camera_image_cb cb, void *user)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);
	os_mutex_lock(&hmd->data_lock);
	hmd->camera_image_cb = cb;
	hmd->camera_image_user = user;
	os_mutex_unlock(&hmd->data_lock);
}

#ifdef XRT_OS_OSX
/*!
 * True when the headset is on a USB 2 port (WP-22): there are no cameras there. The passthrough's room is refused there
 * (WP-27); its sky needs no cameras. One headset per process (usb2).
 */
bool
psvr2_is_usb2(void)
{
	return usb2.on;
}
#endif

/*!
 * What one user wants of the cameras (psvr2_camera_users.h). Decided and sent under one lock: with two users changing
 * their minds at once, the headset gets the modes in the order they were decided.
 */
void
psvr2_camera_want(struct xrt_device *xdev, enum psvr2_camera_user user, enum psvr2_camera_want want)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);
	os_mutex_lock(&hmd->camera_mode_lock);
	os_mutex_lock(&hmd->data_lock);
	hmd->camera_wants[user] = want;
	const enum psvr2_camera_want hands = hmd->camera_wants[PSVR2_CAMERA_HANDS];
	const bool room = hmd->camera_wants[PSVR2_CAMERA_STEAMVR] == PSVR2_CAMERA_WANT_BOTTOM ||
	                  hmd->camera_wants[PSVR2_CAMERA_PASSTHROUGH] == PSVR2_CAMERA_WANT_BOTTOM;
	const enum psvr2_camera_mode mode = psvr2_camera_pick(hmd->camera_wants, hmd->camera_mode_default);
	const bool changed = mode != hmd->camera_mode;
	hmd->camera_mode = mode;
	os_mutex_unlock(&hmd->data_lock);
	if (changed) {
		PSVR2_INFO(hmd, "Camera mode 0x%x (%s)", (unsigned)mode,
		           room && hands == PSVR2_CAMERA_WANT_ALL ? "the bottom pair at full size, for passthrough: hands have no top cameras"
		           : room                                 ? "the bottom pair at full size, for passthrough"
		           : hands == PSVR2_CAMERA_WANT_ALL       ? "all four cameras, for hand tracking"
		           : hands == PSVR2_CAMERA_WANT_BOTTOM    ? "the bottom pair at full size, for hand tracking"
		           : mode == PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4 ? "the bottom pair at full size, for SteamVR's camera"
		                                                  : "back to the default");
		if (hmd->camera_enable) {
			psvr2_send_camera_mode(hmd);
		}
	}
	os_mutex_unlock(&hmd->camera_mode_lock);
}

bool
psvr2_get_bottom_cameras(struct xrt_device *xdev,
                         struct t_camera_calibration *out_cams,
                         struct xrt_pose *out_poses,
                         bool tracker_poses)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);
	os_mutex_lock(&hmd->data_lock);
	const bool valid = hmd->ht_cams_valid;
	if (valid) {
		memcpy(out_cams, hmd->ht_cams, sizeof(hmd->ht_cams));
		memcpy(out_poses, hmd->ht_cam_poses, sizeof(hmd->ht_cam_poses));
	}
	os_mutex_unlock(&hmd->data_lock);
	if (!valid) {
		return false;
	}
	if (tracker_poses) {
		return true; // ht_cam_poses as they are
	}
	/*
	 * The poses for a viewer (the SteamVR plugin's passthrough): the cameras' true placement from the calibration
	 * block (psvr2_bottom_cameras_in_head), not ht_cam_poses, which follow the controller tracker's camera chain with
	 * its legacy camera 0 mount (PSVR2_CAM0_MOUNT_LEGACY; ~40 deg from the measured direction, which put SteamVR's
	 * camera picture at the wrong angle, warped and swimming, 2026-11-19).
	 */
	os_mutex_lock(&hmd->calib_lock);
	struct xrt_pose true_poses[2];
	const bool have = hmd->calib_block != NULL &&
	                  psvr2_bottom_cameras_in_head(hmd->calib_block, hmd->calib_block_size, true_poses);
	os_mutex_unlock(&hmd->calib_lock);
	if (have) {
		out_poses[0] = true_poses[0];
		out_poses[1] = true_poses[1];
	}
	return true;
}

uint32_t
psvr2_get_slam_reset_count(struct xrt_device *xdev)
{
	struct psvr2_hmd *hmd = psvr2_hmd(xdev);
	os_mutex_lock(&hmd->data_lock);
	uint32_t count = hmd->slam_latch.latches;
	os_mutex_unlock(&hmd->data_lock);
	return count;
}
