// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Implementation of the main logic for the constellation tracker.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup tracking
 */

#include "xrt/xrt_config_build.h"
#include "xrt/xrt_defines.h"

#include "util/u_time.h"
#include "util/u_file.h"

#include "tracking/t_euroc_recorder.h"

#include "math/m_predict.h"
#include "math/m_vec3.h"

#include "constellation/correspondence_search.h"
#include "constellation/lambdatwist/lambdatwist_p3p.h"

#include "t_constellation_tracker_internal.hpp"
#include "t_constellation_tracker_dataset.hpp"

#ifdef XRT_FEATURE_RERUN
#include "constellation_tracker_rerun.hpp"
#endif

#include <atomic>
#include <unordered_set>
#include <algorithm>
#include <vector>
#include <limits>
#include <string>
#include <cstring>
#include <cstdio>
#include <mutex>


namespace xrt::tracking::constellation {

DEBUG_GET_ONCE_LOG_OPTION(constellation_tracker_log, "CONSTELLATION_TRACKER_LOG", U_LOGGING_WARN)
/*
 * See the gravity gate in Camera::pushPose; 0 turns it off. 70, was 35: while a device is lost the 3DoF fusion's tilt
 * drifts (the optical correction only holds while tracked — 13-47 deg in play, pssense_optical_tilt's comment), and
 * the 35 deg gate then turned down correct poses: the 2026-12-13 replays' found-again logs showed 176-525 per-camera
 * search candidates turned down as "IMU up" per event. Widening it to 90 on dataset 215431 found 344 more exposures
 * (96.5% of the new fixes verified with their LEDs landing on the recorded blobs), and over the four datasets:
 * +658/+859/+1122 fixes at 55/70/90 deg, the new fixes 1.4-2.4 cm from the trajectory's fixes, healthy tracking
 * unchanged (0.0 mm at common fixes). 70 keeps a margin against the upside-down/mirror ambiguity the gate exists
 * for (those sit near 180 deg) without the 90 deg thinness; the hardware run decides between them.
 */
DEBUG_GET_ONCE_FLOAT_OPTION(constellation_tracker_gravity_gate_deg, "T_CONSTELLATION_GRAVITY_GATE_DEG", 70.0f)
// See the gyro gate in Camera::pushPose; 0 turns it off.
DEBUG_GET_ONCE_FLOAT_OPTION(constellation_tracker_gyro_gate_deg, "T_CONSTELLATION_GYRO_GATE_DEG", 15.0f)
/*!
 * Solve a device that no camera found on its own from the LEDs all cameras saw at that exposure together
 * (ConstellationTracker::multiCameraSolve). Every single-camera path needs 4 of the device's LEDs in one camera; a
 * user's Pavlov session (2026-12-06 21:25, two-handed rifle grip) had the left controller lost for 5-30 s at a time
 * with 2-3.6 of its LEDs on each of 2-4 cameras, 7-11 in all.
 */
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_multi_camera, "T_CONSTELLATION_MULTI_CAMERA", true)
/*!
 * After a solve, how long the slow search leaves a device to the fast one (ms). Was 150: replaying the 19:34 PS VR2
 * run (psvr2-test/ctreplay), 50 cut the time in optical gaps from 45/53% to 35/33% (left/right controller), 0 to
 * 33/30%, with no position jumps or gravity gate failures; 50 costs about the same CPU as 150, 0 about 30% more.
 */
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_slow_skip_ms, "T_CONSTELLATION_SLOW_SKIP_MS", 50)
/*!
 * Upstream 026c4ab4e: a device nearer the camera may take blobs already matched to a farther one (overlapping
 * controllers: two-handed grips, hands crossing). Off until measured (psvr2-test/ctreplay).
 */
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_near_takes_blobs, "T_CONSTELLATION_NEAR_TAKES_BLOBS", false)
//! How long shallow searches must have failed before a deep search (ms), see processSampleSlow.
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_deep_delay_ms, "T_CONSTELLATION_DEEP_DELAY_MS", 1000)
/*
 * Searching for a lost device (no solve for T_CONSTELLATION_LOST_MS): each camera searches for it only every Nth sample,
 * the cameras and devices offset so they take turns (with 4 cameras, one searches each exposure). 1 = every sample.
 * The sunny PS VR2 replay (2026-11-17 15:22) spent 82% of the tracker's time in samples where no device was solved by
 * any camera, and live a lost controller sent every frame of every camera to the search: on 2026-12-08 (sun, 14:52)
 * all four cameras' search threads ran flat out and dropped up to 115 samples a second (about four cores) while the
 * left controller stayed lost. On by default (4) since then: replay of 20261119-211827 (long losses) deterministic
 * 5.6 -> 1.65 ms a camera sample (p95 26.8 -> 5.7 ms), fixes identical; real time (two runs each) dropped samples
 * 443/530 -> 12/8, fixes 39-43%/91-92% -> 40-46%/91%; 20261119-205843 unchanged. The fast path (prediction, recovery,
 * snap) still runs every sample, and the first T_CONSTELLATION_LOST_MS of a gap are searched every sample. The
 * 2026-11-19 normal-light real-time replay that lost fixes with 2 (left 91-92% -> 86-88%) is no longer on disk.
 */
/*
 * Find a lost device again with 2 LEDs in each of two cameras, see kFarFewLightMinLeds. Off: after 100 ms it takes 3 LEDs
 * in one camera and 5 in all.
 */
DEBUG_GET_ONCE_BOOL_OPTION(constellation_far_few_light, "T_CONSTELLATION_FAR_FEW_LIGHT", true)
/*!
 * One model per device over all cameras (joint_estimator.hpp): 1 = once the headset's cameras are calibrated against each
 * other (it relies on that), 2 = always, 0 = the per-camera tracker alone, as before.
 */
DEBUG_GET_ONCE_NUM_OPTION(constellation_joint, "T_CONSTELLATION_JOINT", 1)
/*
 * Degraded optical tracking: when the joint model measures exactly one LED and its prediction is still fresh, steer
 * the state across that LED's ray instead of refusing the exposure, claiming no full fix (the loss is not masked).
 * Off until simulated against ground truth (psvr2-test); see joint_estimator.hpp find()/degrade_correct().
 */
DEBUG_GET_ONCE_BOOL_OPTION(constellation_degraded, "T_CONSTELLATION_DEGRADED", false)
/*
 * A pose the joint model turns down for too little evidence (2 or 3 LEDs) is taken once it agreed with the motion sensor over
 * several exposures while the device moved. Off: better with few LEDs, but more wrong poses in two of eight tests; see
 * joint_estimator.hpp kAgreePictures.
 */
DEBUG_GET_ONCE_BOOL_OPTION(constellation_agree, "T_CONSTELLATION_AGREE", false)
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_lost_search_every, "T_CONSTELLATION_LOST_SEARCH_EVERY", 4)
/*
 * While this camera's searches for a lost device keep finding nothing, it searches for it less often: every
 * T_CONSTELLATION_LOST_SEARCH_EVERY << min(failed searches since the device was last found, this) samples; 0 = the
 * fixed every-N rate alone, as before. Clutter is what makes those searches expensive (every blob anchors every LED
 * combination): replay of 20261213-203924 with 20 room-light clusters and both controllers hidden for 20 s (28-38
 * blobs a frame, like the 21-43 of the 2026-12-15 sessions that dropped 22,354 slow samples), the hidden window cost
 * 9.6 s of processing at the fixed every-4 (p50 2.4 ms, p99 47 ms, max 62 ms a camera frame) against 1.3 s cramped
 * to every-64 — and cramping cost re-acquisition little: the controllers came back +0.01 -> +0.39 s later, because
 * the fast path, the multi-camera search and the joint estimator are not throttled. Shift 4 (16x, about a second at
 * 60 Hz) keeps losses under ~1.5 s at the fixed rate and cuts the long-loss waste; measured below in implementation-
 * results.md.
 */
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_lost_backoff_max_shift, "T_CONSTELLATION_LOST_BACKOFF_MAX_SHIFT", 4)
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_lost_ms, "T_CONSTELLATION_LOST_MS", 300)
/*
 * Blobs larger than this (pixels, the larger side) are left out of matching; 0 = all. In that replay the LED-matched
 * blobs were at most 30 px (p99) while sun patches reached 98-240 px: 48 px dropped 15% of the other blobs and 0.05% of
 * the LED ones. On by default (48): sunny replay right controller fixes 73% -> 78%, 16 -> 11 gaps, -16% tracker time;
 * the 10:58 normal-light replay unchanged (deterministic and real time). T_CONSTELLATION_MAX_BLOB_PX=0 turns it off.
 * T_CONSTELLATION_LOST_SEARCH_EVERY: see above.
 */
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_max_blob_px, "T_CONSTELLATION_MAX_BLOB_PX", 48)
/*!
 * Larger blobs are kept for a camera with a controller this close to it: an LED's blob grows as it comes closer (size x
 * distance about 4 px m in three recordings, so 48 px at about 8 cm), and in those recordings the LEDs facing a camera
 * showed up as a blob in 97.7% of the cases at 10 cm, 72% at 8 cm and 20% at 6 cm, as the 48 px limit predicts; from 12
 * to 40 cm 93-100%. Sun patches, what the limit is for, aren't that near a held controller.
 */
#define CT_NEAR_BLOB_DEVICE_M 0.15
#define CT_NEAR_MAX_BLOB_PX 160
//! A controller's last pose is good for the check above this long.
#define CT_NEAR_BLOB_POSE_NS (U_TIME_1MS_IN_NS * 300)
//! Above this rotation rate (deg/s), the fast path skips blob recovery and wipes the blob associations.
DEBUG_GET_ONCE_FLOAT_OPTION(constellation_tracker_blob_recovery_max_dps, "T_CONSTELLATION_BLOB_RECOVERY_MAX_DPS", 360.0f)
/*!
 * Fast path: when the prior doesn't match, find the image shift that lines its LEDs up with blobs and solve from those.
 * Replays of 3 PS VR2 sessions (psvr2-test/ctreplay, real-time, live IMU lag): losses over 150 ms 43/60/87 -> 20/22/36,
 * time without a fix about halved, no extra CPU; with the blob recovery prior gate, no single-frame spikes.
 */
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_prior_snap, "T_CONSTELLATION_PRIOR_SNAP", true)
//! 1: solve through the blob recovery (trusts any RANSAC solve over 4 blobs); 2: require an unambiguous shift and a
//! good match. Mode 2 was a guard against "spikes" that turned out to be the replay mixing two cameras' poses.
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_prior_snap_mode, "T_CONSTELLATION_PRIOR_SNAP_MODE", 1)
//! Mode 1: the snapped pose must be this close to the prior (m, deg); good snaps were within 2 cm / 6.7 deg (p90).
DEBUG_GET_ONCE_FLOAT_OPTION(constellation_tracker_prior_snap_max_m, "T_CONSTELLATION_PRIOR_SNAP_MAX_M", 0.05f)
DEBUG_GET_ONCE_FLOAT_OPTION(constellation_tracker_prior_snap_max_deg, "T_CONSTELLATION_PRIOR_SNAP_MAX_DEG", 15.0f)
//! Blob recovery: reject a solve further than the snap limits from the prior (when there is one).
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_blob_recovery_prior_gate, "T_CONSTELLATION_BLOB_RECOVERY_PRIOR_GATE", true)
//! Largest prior image error the snap searches (undistorted px).
DEBUG_GET_ONCE_FLOAT_OPTION(constellation_tracker_prior_snap_radius_px, "T_CONSTELLATION_PRIOR_SNAP_RADIUS_PX", 60.0f)
//! Run the prior-seeded shallow correspondence search in the fast path when the prior itself didn't match.
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_fast_prior_search, "T_CONSTELLATION_FAST_PRIOR_SEARCH", false)
DEBUG_GET_ONCE_OPTION(constellation_tracker_data_recorder_output, "CONSTELLATION_TRACKER_DATA_RECORDER_OUTPUT", "")
//! Head camera calibration (head_rig_calibration.hpp): on (it measures a headset without a calibration by itself, once,
//! and uses the saved one); recalibrate (DriverKit's "Recalibrate cameras": measure again); where its per-unit file
//! goes (default: Monado's config directory), and how much time (seconds of 3 s blocks with data, across sessions) it
//! needs before a fit.
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_head_calib, "T_CONSTELLATION_HEAD_CALIB", true)
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_head_calib_recalibrate, "T_CONSTELLATION_HEAD_CALIB_RECALIBRATE", false)
DEBUG_GET_ONCE_OPTION(constellation_tracker_head_calib_dir, "T_CONSTELLATION_HEAD_CALIB_DIR", "")
DEBUG_GET_ONCE_NUM_OPTION(constellation_tracker_head_calib_min_s, "T_CONSTELLATION_HEAD_CALIB_MIN_S", 180)

// Unconditionally present to allow warning that the feature is not enabled.
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_enable_rerun, "CONSTELLATION_TRACKER_RERUN_ENABLE", false)
#ifdef XRT_FEATURE_RERUN
DEBUG_GET_ONCE_BOOL_OPTION(constellation_tracker_rerun_spawn, "CONSTELLATION_TRACKER_RERUN_SPAWN", true)
#endif

/*
 *
 * Helper functions
 *
 */

//! The report counters of device @p id, or NULL for an id past TrackerDiag::kDevices.
static TrackerDiag::Dev *
diag_dev(ConstellationTracker *tracker, int id)
{
	return (id >= 0 && id < TrackerDiag::kDevices) ? &tracker->diag.dev[id] : nullptr;
}

static void
diag_dev_inc(ConstellationTracker *tracker, int id, std::atomic<uint64_t> TrackerDiag::Dev::*field)
{
	TrackerDiag::Dev *d = diag_dev(tracker, id);
	if (d != nullptr) {
		(d->*field).fetch_add(1, std::memory_order_relaxed);
	}
}

static void
diag_count_observation(ConstellationTracker *tracker, uint32_t num_blobs)
{
	TrackerDiag &g = tracker->diag;
	g.observations.fetch_add(1, std::memory_order_relaxed);
	g.blobs.fetch_add(num_blobs, std::memory_order_relaxed);
	uint64_t prev = g.max_blobs.load(std::memory_order_relaxed);
	while (num_blobs > prev && !g.max_blobs.compare_exchange_weak(prev, num_blobs, std::memory_order_relaxed)) {
	}
}

/*!
 * Every 5 s, one camera thread logs the tracker report and resets the counters: blobs per observation, dropped
 * samples, and per controller what the searches found and why poses were turned down.
 */
static void
diag_maybe_report(ConstellationTracker *tracker)
{
	TrackerDiag &g = tracker->diag;
	const int64_t now_ns = (int64_t)os_monotonic_get_ns();
	int64_t last_ns = g.last_report_ns.load(std::memory_order_relaxed);
	if (last_ns == 0) {
		g.last_report_ns.compare_exchange_strong(last_ns, now_ns, std::memory_order_relaxed);
		return;
	}
	if (now_ns - last_ns < (int64_t)U_TIME_1S_IN_NS * 5 ||
	    !g.last_report_ns.compare_exchange_strong(last_ns, now_ns, std::memory_order_relaxed)) {
		return;
	}
	const double secs = (double)(now_ns - last_ns) / (double)U_TIME_1S_IN_NS;
	const uint64_t obs = g.observations.exchange(0, std::memory_order_relaxed);
	const uint64_t blobs = g.blobs.exchange(0, std::memory_order_relaxed);
	CT_INFO(tracker,
	        "Tracker report (%.0fs): %" PRIu64 " observations, %.1f blobs each (max %" PRIu64 "), dropped %" PRIu64
	        " fast / %" PRIu64 " slow samples; blobs over the size limit: %" PRIu64 " left out, %" PRIu64
	        " kept (a controller close to that camera)",
	        secs, obs, obs > 0 ? (double)blobs / (double)obs : 0.0, g.max_blobs.exchange(0, std::memory_order_relaxed),
	        g.fast_drops.exchange(0, std::memory_order_relaxed), g.slow_drops.exchange(0, std::memory_order_relaxed),
	        g.big_dropped.exchange(0, std::memory_order_relaxed), g.big_kept.exchange(0, std::memory_order_relaxed));
	const int n = std::min<int>((int)tracker->next_device_id, TrackerDiag::kDevices);
	for (int i = 0; i < n; i++) {
		TrackerDiag::Dev &d = g.dev[i];
		const uint64_t searches = d.slow_searches.exchange(0, std::memory_order_relaxed);
		const uint64_t found = d.slow_found.exchange(0, std::memory_order_relaxed);
		const uint64_t unique = d.slow_unique.exchange(0, std::memory_order_relaxed);
		const uint64_t fast = d.fast_found.exchange(0, std::memory_order_relaxed);
		const uint64_t refine = d.refine_failed.exchange(0, std::memory_order_relaxed);
		const uint64_t up = d.rejected_up.exchange(0, std::memory_order_relaxed);
		const uint64_t gyro = d.rejected_gyro.exchange(0, std::memory_order_relaxed);
		const uint64_t accepted = d.accepted.exchange(0, std::memory_order_relaxed);
		const uint64_t multi = d.multi_camera.exchange(0, std::memory_order_relaxed);
		const uint64_t multi_search = d.multi_camera_search.exchange(0, std::memory_order_relaxed);
		const uint64_t multi_two = d.multi_camera_two_light.exchange(0, std::memory_order_relaxed);
		CT_INFO(tracker,
		        "Tracker report device %d: searches %" PRIu64 " found %" PRIu64 " (%" PRIu64
		        " by the gyro's rotation), fast path %" PRIu64
		        ", refinement failed %" PRIu64 ", rejected by IMU up %" PRIu64 " / gyro %" PRIu64
		        ", accepted %" PRIu64 " (multi-camera %" PRIu64 ", %" PRIu64 " of them searched, %" PRIu64
		        " from 2-3 lights)",
		        i, searches, found, unique, fast, refine, up, gyro, accepted, multi, multi_search, multi_two);
	}
}

/*
 *
 * Unchanged pictures (see Camera::LostSearchMemo)
 *
 */

/*!
 * A lost device's search is skipped while the camera's blobs are the ones its last search for it already found nothing
 * in (the same count, each within kLostSameBlobPx of one then), for at most kLostSameRecheckNs: the search only sees the
 * blobs, so the same blobs give the same answer. A controller lying still, out of view, with the head still left every
 * camera searching the same picture for nothing (2026-12-08: a user's controllers put down after a game, 25 dropped
 * samples a second). Anything that moves changes the blobs, and so do the LED timing checks lighting the LEDs at a
 * test offset.
 */
static constexpr float kLostSameBlobPx = 1.0f;
static constexpr int64_t kLostSameRecheckNs = U_TIME_1MS_IN_NS * 500;

static bool
lost_search_blobs_same(const std::vector<xrt_vec2> &then, const t_blob *blobs, uint32_t count)
{
	if (then.size() != count) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		bool near = false;
		for (const xrt_vec2 &p : then) {
			const float dx = blobs[i].center_undistorted.x - p.x, dy = blobs[i].center_undistorted.y - p.y;
			if (dx * dx + dy * dy <= kLostSameBlobPx * kLostSameBlobPx) {
				near = true;
				break;
			}
		}
		if (!near) {
			return false;
		}
	}
	return true;
}

static void
lost_search_blobs_keep(std::vector<xrt_vec2> &out, const t_blob *blobs, uint32_t count)
{
	out.resize(count);
	for (uint32_t i = 0; i < count; i++) {
		out[i] = {blobs[i].center_undistorted.x, blobs[i].center_undistorted.y};
	}
}

/*
 *
 * Fit log (see FitDiag)
 *
 */

static void
fit_diag_log_sum(char *out, size_t size, size_t &n, const char *label, const FitDiag::Sum &s)
{
	if (s.n == 0 || n >= size) {
		return;
	}
	n += (size_t)snprintf(out + n, size - n, "%s%s %.2f px, outward %+.2f, sideways %.2f (%u)", n > 0 ? "; " : "",
	                      label, sqrt(s.sq / s.n), s.outward / s.n, s.sideways / s.n, s.n);
}

//! The 30 s fit report (lock held), then the sums start over.
static void
fit_diag_report_locked(ConstellationTracker *tracker, FitDiag &f, int64_t now_ns)
{
	static const char *const ring_names[FitDiag::kRings] = {"0-20 deg", "20-40 deg", "40-60 deg", "over 60 deg"};
	const double secs = (double)(now_ns - f.window_start_ns) / (double)U_TIME_1S_IN_NS;
	for (int c = 0; c < FitDiag::kCams; c++) {
		char line[512] = "";
		size_t n = 0;
		for (int r = 0; r < FitDiag::kRings; r++) {
			fit_diag_log_sum(line, sizeof(line), n, ring_names[r], f.ring[c][r]);
		}
		if (n > 0) {
			CT_INFO(tracker, "Fit by picture position (%.0fs sampled) cam%d, by angle from the camera's axis: %s", secs, c, line);
		}
	}
	for (int d = 0; d < FitDiag::kDevices; d++) {
		if (f.poses[d] == 0) {
			continue;
		}
		char line[2048] = "";
		size_t n = 0;
		for (int i = 0; i < FitDiag::kLeds && n < sizeof(line); i++) {
			const FitDiag::Sum &s = f.led[d][i];
			if (s.n > 0) {
				n += (size_t)snprintf(line + n, sizeof(line) - n, "%sLED%d %.2f/%+.2f (%u)", n > 0 ? ", " : "",
				                      i, sqrt(s.sq / s.n), s.outward / s.n, s.n);
			}
		}
		CT_INFO(tracker, "Fit per LED (%.0fs sampled) device %d, %u poses (LED px / outward px (count)): %s", secs, d,
		        f.poses[d], line);
	}
	std::memset(f.ring, 0, sizeof(f.ring));
	std::memset(f.led, 0, sizeof(f.led));
	std::memset(f.poses, 0, sizeof(f.poses));
	f.window_start_ns = now_ns;
}

/*!
 * An accepted single-camera pose: about every kSampleNs per device, add its LEDs' errors to the fit sums. On the
 * other frames only the time check runs.
 */
static void
fit_diag_maybe_sample(ConstellationTracker *tracker,
                      const camera_model &model,
                      uint32_t cam,
                      Device *device,
                      CameraSample &camera_sample,
                      const xrt_pose &Tcv_cam_device)
{
	FitDiag &f = tracker->fit_diag;
	if (device->id < 0 || device->id >= FitDiag::kDevices || cam >= (uint32_t)FitDiag::kCams) {
		return;
	}
	const int64_t ts = camera_sample.timestamp_ns;
	int64_t last = f.sampled_ns[device->id].load(std::memory_order_relaxed);
	if (ts - last < FitDiag::kSampleNs ||
	    !f.sampled_ns[device->id].compare_exchange_strong(last, ts, std::memory_order_relaxed)) {
		return;
	}

	// The pose's own match (the accept path's may be from before the refinement); read only, blobs untouched.
	pose_metrics_blob_match_info info;
	if (!pose_metrics_match_pose_to_blobs_ranked(&Tcv_cam_device, camera_sample.blobs, camera_sample.blob_count,
	                                             &device->params.led_model, device->id, camera_sample.nearRanking(),
	                                             const_cast<camera_model *>(&model), &info)) {
		return;
	}
	const double cx = model.calib_pinhole.cx, cy = model.calib_pinhole.cy, fx = model.calib_pinhole.fx;
	if (fx <= 0) {
		return;
	}

	std::lock_guard<std::mutex> lock(f.lock);
	if (f.window_start_ns == 0) {
		f.window_start_ns = ts;
	}
	f.poses[device->id]++;
	for (int i = 0; i < info.num_visible_leds; i++) {
		const pose_metrics_visible_led_info &v = info.visible_leds[i];
		if (v.matched_blob == nullptr || v.led == nullptr || v.led->id < 0 || v.led->id >= FitDiag::kLeds) {
			continue;
		}
		const double px = v.pos_px_undistorted.x, py = v.pos_px_undistorted.y;
		const double ex = v.matched_blob->center_undistorted.x - px, ey = v.matched_blob->center_undistorted.y - py;
		const double rx = px - cx, ry = py - cy, r = std::hypot(rx, ry);
		const double ux = r > 1e-6 ? rx / r : 0.0, uy = r > 1e-6 ? ry / r : 0.0;
		const double out = ex * ux + ey * uy, side = std::fabs(ex * uy - ey * ux), sq = ex * ex + ey * ey;
		// By the angle from the camera's axis (pinhole radius = fx tan(angle)): 0-20, 20-40, 40-60, over 60 deg.
		const double angle_deg = RAD_TO_DEG(std::atan(r / fx));
		const int ring = std::min(FitDiag::kRings - 1, (int)(angle_deg / FitDiag::kRingDeg));
		for (FitDiag::Sum *s : {&f.ring[cam][ring], &f.led[device->id][v.led->id]}) {
			s->n++;
			s->sq += sq;
			s->outward += out;
			s->sideways += side;
		}
	}
	if (ts - f.window_start_ns >= FitDiag::kReportNs) {
		fit_diag_report_locked(tracker, f, ts);
	}
}

/*
 *
 * Loss log (see Device::LossDiag)
 *
 */

static const char *const loss_miss_names[CS_MISS_COUNT] = {
    "too few LEDs", "poor fit", "extra blobs in its area", "off the prediction", "other",
};

//! Lost: has been seen, and no pose for longer than T_CONSTELLATION_LOST_MS. Call with data_lock held.
static bool
loss_is_lost(Device *device, int64_t ts_ns)
{
	const auto &last = device->locked_data.last_known_pose;
	return last.has_value() &&
	       ts_ns - last->timestamp_ns > (int64_t)U_TIME_1MS_IN_NS * debug_get_num_option_constellation_tracker_lost_ms();
}

//! The summary of the loss so far (data_lock held).
static void
loss_log_progress(ConstellationTracker *tracker, Device *device, int64_t now_ns, const char *what)
{
	Device::LossDiag &l = device->loss;
	char cams[160] = "";
	size_t n = 0;
	for (uint32_t c = 0; c < Device::LossDiag::kCams && n < sizeof(cams); c++) {
		if (l.searches[c] == 0) {
			continue;
		}
		n += (size_t)snprintf(cams + n, sizeof(cams) - n, "%scam%u %" PRIu64 "x %.1f/%.1f", n > 0 ? ", " : "", c,
		                      l.searches[c], (double)l.blobs[c] / (double)l.searches[c],
		                      (double)l.free_blobs[c] / (double)l.searches[c]);
	}
	char best[128] = "none";
	if (l.have_best) {
		snprintf(best, sizeof(best), "%u LEDs matched of %u expected, %u extra blobs, fit %.2f px^2/LED on cam%u (%s)", l.best_matched,
		         l.best_visible, l.best_unmatched, l.best_err, l.best_cam, loss_miss_names[l.best_reason]);
	}
	CT_INFO(tracker,
	        "Device %d %s after %.1fs lost: searches per camera (blobs / not the other device's) [%s], skipped while "
	        "the LEDs weren't synced %" PRIu64 ", without a prediction %" PRIu64
	        "; the per-camera search's candidates turned down: out of range %" PRIu64 ", IMU up %" PRIu64
	        ", no LEDs in view %" PRIu64 ", too few LEDs %" PRIu64 ", poor fit %" PRIu64
	        ", extra blobs in its area %" PRIu64 ", off the prediction %" PRIu64 ", other %" PRIu64
	        " (refined and judged again %" PRIu64 ", passed %" PRIu64 "; taken by the gyro's rotation %" PRIu64
	        " (%" PRIu64 " from 4 LEDs), ambiguous %" PRIu64 "); its closest: %s",
	        device->id, what, (double)(now_ns - l.since_ns) / (double)U_TIME_1S_IN_NS, n > 0 ? cams : "none",
	        l.unsynced_skips, l.no_prior, l.rej_range, l.rej_imu_up, l.rej_no_leds,
	        l.miss[CS_MISS_FEW_LEDS], l.miss[CS_MISS_ERROR], l.miss[CS_MISS_EXTRA_BLOBS], l.miss[CS_MISS_OFF_PRIOR],
	        l.miss[CS_MISS_OTHER], l.refine_tried, l.refine_good, l.unique_accepted, l.four_accepted,
	        l.unique_ambiguous, best);
	l.last_log_ns = now_ns;
}

/*!
 * Where the device was at its last pose and how it moved, for the loss line: distance from the camera and angle from
 * its axis from the last pose, speed and turn rate from the
 * prediction the tracker already made for @p sample (nothing computed per frame for this).
 */
static void
loss_describe_motion(Device *device,
                     uint32_t cam,
                     const CameraSample *sample,
                     char *out,
                     size_t size)
{
	const DeviceLastPose &last = *device->locked_data.last_known_pose;
	const xrt_vec3 &p = last.Tcv_cam_device.position;
	const double dist = std::sqrt((double)p.x * p.x + (double)p.y * p.y + (double)p.z * p.z);
	// Its angle from the camera's axis (OpenCV axes: +z forward), lens independent.
	const double angle_deg = RAD_TO_DEG(std::atan2(std::hypot((double)p.x, (double)p.y), (double)p.z));
	char motion[80] = "speed unknown (no prediction)";
	if (sample != nullptr) {
		for (uint32_t i = 0; i < sample->device_count; i++) {
			const DeviceState &st = sample->device_states[i];
			if (st.device_id != device->id || !st.Tcv_cam_device_predicted.has_value()) {
				continue;
			}
			const xrt_space_relation &r = *st.Tcv_cam_device_predicted;
			// Magnitudes only (the prediction's velocities are in the world frame, their length is the same).
			snprintf(motion, sizeof(motion), "moving %.2f m/s, turning %.0f deg/s",
			         (r.relation_flags & XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT) ? m_vec3_len(r.linear_velocity)
			                                                                          : -1.0f,
			         (r.relation_flags & XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT)
			             ? RAD_TO_DEG(m_vec3_len(r.angular_velocity))
			             : -1.0f);
		}
	}
	snprintf(out, size, "at its last pose %.2f m from cam%u, %.0f deg off its axis; %s", dist, cam, angle_deg, motion);
}

//! Start a loss if the device just got lost (data_lock held): log what its last accepted poses looked like.
static bool
loss_maybe_start(ConstellationTracker *tracker, Device *device, int64_t ts_ns, const CameraSample *sample)
{
	Device::LossDiag &l = device->loss;
	if (l.active) {
		return true;
	}
	if (!loss_is_lost(device, ts_ns)) {
		return false;
	}
	const int64_t last_ns = device->locked_data.last_known_pose->timestamp_ns;
	// Keep what the accepted poses left (averages, cameras), clear the loss counters.
	Device::LossDiag fresh{};
	fresh.have_good = l.have_good;
	fresh.good_matched = l.good_matched;
	fresh.good_visible = l.good_visible;
	fresh.good_unmatched = l.good_unmatched;
	fresh.good_err = l.good_err;
	fresh.good_cam = l.good_cam;
	fresh.good_fast = l.good_fast;
	std::memcpy(fresh.cam_accept_ns, l.cam_accept_ns, sizeof(fresh.cam_accept_ns));
	l = fresh;
	l.active = true;
	l.since_ns = last_ns;
	l.last_log_ns = ts_ns; // camera frame time, as since_ns (live the host clock, in a replay the recording's)
	char cams[48] = "";
	size_t n = 0;
	for (uint32_t c = 0; c < Device::LossDiag::kCams; c++) {
		if (l.cam_accept_ns[c] != 0 && last_ns - l.cam_accept_ns[c] <= (int64_t)U_TIME_1MS_IN_NS * 500) {
			n += (size_t)snprintf(cams + n, sizeof(cams) - n, "%s%u", n > 0 ? "," : "", c);
		}
	}
	char motion[200];
	loss_describe_motion(device, l.good_cam, sample, motion, sizeof(motion));
	CT_INFO(tracker,
	        "Device %d lost (no pose for %.2fs): its last poses had %.1f of %.1f LEDs matched, %.1f extra blobs in "
	        "its area, fit %.2f px^2/LED; the last on cam%u (%s path); cameras with a pose in its last 0.5s: %s; %s",
	        device->id, (double)(ts_ns - last_ns) / (double)U_TIME_1S_IN_NS, l.good_matched, l.good_visible,
	        l.good_unmatched, l.good_err, l.good_cam, l.good_fast ? "fast" : "search", n > 0 ? cams : "none", motion);
	return true;
}

//! A slow search for a device ran (found or not) on camera @p cam: count what it saw while the device is lost.
static void
loss_note_search(ConstellationTracker *tracker,
                 Device *device,
                 uint32_t cam,
                 const CameraSample &sample,
                 const correspondence_search *cs,
                 bool had_prior)
{
	std::lock_guard<os::Mutex> lock(device->data_lock);
	if (!loss_maybe_start(tracker, device, sample.timestamp_ns, &sample)) {
		return;
	}
	Device::LossDiag &l = device->loss;
	const uint32_t c = std::min(cam, Device::LossDiag::kCams - 1);
	const cs_search_diag &d = cs->diag;
	l.searches[c]++;
	l.blobs[c] += sample.blob_count;
	l.free_blobs[c] += d.candidate_blobs;
	l.no_prior += had_prior ? 0 : 1;
	l.rej_range += d.rej_range;
	l.rej_imu_up += d.rej_imu_up;
	l.rej_no_leds += d.rej_no_leds;
	l.refine_tried += d.refine_tried;
	l.refine_good += d.refine_good;
	l.unique_accepted += d.unique_accepted;
	l.unique_ambiguous += d.unique_ambiguous;
	l.four_accepted += d.four_accepted;
	for (int i = 0; i < CS_MISS_COUNT; i++) {
		l.miss[i] += d.miss[i];
	}
	if (d.have_best_miss && (!l.have_best || d.best_miss_matched > l.best_matched ||
	                         (d.best_miss_matched == l.best_matched && d.best_miss_error_per_led < l.best_err))) {
		l.have_best = true;
		l.best_reason = d.best_miss_reason;
		l.best_matched = d.best_miss_matched;
		l.best_visible = d.best_miss_visible;
		l.best_unmatched = d.best_miss_unmatched;
		l.best_err = d.best_miss_error_per_led;
		l.best_cam = c;
	}
	if (sample.timestamp_ns - l.last_log_ns >= (int64_t)U_TIME_1S_IN_NS * 5) {
		loss_log_progress(tracker, device, sample.timestamp_ns, "still lost");
	}
}

//! A slow search was skipped because the device's LEDs aren't synced to the exposures.
static void
loss_note_unsynced(ConstellationTracker *tracker, Device *device, const CameraSample &sample)
{
	std::lock_guard<os::Mutex> lock(device->data_lock);
	if (loss_maybe_start(tracker, device, sample.timestamp_ns, &sample)) {
		device->loss.unsynced_skips++;
	}
}

//! A pose was accepted on camera @p cam (data_lock held): end a loss, and keep the averages for the next one.
static void
loss_note_accepted(ConstellationTracker *tracker,
                   Device *device,
                   uint32_t cam,
                   const pose_metrics &score,
                   bool fast,
                   int64_t ts_ns,
                   const char *found_by)
{
	Device::LossDiag &l = device->loss;
	if (l.active) {
		char what[96];
		snprintf(what, sizeof(what), "found again (by %s)", found_by);
		loss_log_progress(tracker, device, ts_ns, what);
		l.active = false;
	}
	const float err = score.matched_blobs > 0 ? (float)(score.fit_error / score.matched_blobs) : 0.0f;
	const float a = l.have_good ? 0.2f : 1.0f;
	l.good_matched += a * ((float)score.matched_blobs - l.good_matched);
	l.good_visible += a * ((float)score.visible_leds - l.good_visible);
	l.good_unmatched += a * ((float)score.unmatched_blobs - l.good_unmatched);
	l.good_err += a * (err - l.good_err);
	l.have_good = true;
	const uint32_t c = std::min(cam, Device::LossDiag::kCams - 1);
	l.good_cam = c;
	l.good_fast = fast;
	l.cam_accept_ns[c] = ts_ns;
}

//! Gets the gravity vector of a pose, in the pose's local frame.
static void
get_pose_gravity_vector(xrt_pose &T_world_pose, xrt_vec3 &gravity)
{
	// Extract the gravity vector from the pose's orientation
	gravity = XRT_VEC3_UNIT_Y;

	xrt_quat T_pose_world_orientation;
	math_quat_invert(&T_world_pose.orientation, &T_pose_world_orientation);

	math_quat_rotate_vec3(&T_pose_world_orientation, &gravity, &gravity);
}

static uint32_t
num_blobs_for_device(CameraSample &sample, t_constellation_device_id_t device_id)
{
	uint32_t out_num_blobs = 0;
	for (uint32_t i = 0; i < sample.blob_count; i++) {
		t_blob &b = sample.blobs[i];
		if (b.matched_device_id == device_id) {
			out_num_blobs++;
		}
	}
	return out_num_blobs;
}

/*!
 * Sort key used to search for the devices closest to the camera first, since a near device covers more of the image and
 * is the one most likely to explain the blobs. Devices we have no prediction for sort last.
 *
 * @note The prediction is stored on the sample, so this is usable from the slow thread as well, where the fast thread's
 *       predictions are no longer being recomputed.
 */
static float
device_state_camera_distance_sqrd(const DeviceState *device_state)
{
	if (device_state == nullptr || !device_state->Tcv_cam_device_predicted.has_value()) {
		return std::numeric_limits<float>::infinity();
	}

	return m_vec3_len_sqrd(device_state->Tcv_cam_device_predicted->pose.position);
}

/*
 * The linear velocity the tracker predicts and reports is physically bounded: a tracked controller tops out a long
 * way under 10 m/s even when thrown (the same bound the fusion's velocity seeds use, kMaxSeedVelocityMetersPerSecond).
 * Both sources of the predicted relation can hand out more than that when their motion runs away — the fusion
 * double-integrates the accelerometer's bias over a long loss, and the joint estimator with it — and that speed is
 * divergence, not motion: the 385 m/s in the 2026-12-15..17 loss telemetry is one. It is bounded here, where the
 * predicted velocity is taken for the prior, the loss diagnostics and the driver's display, so no consumer is ever
 * handed an impossible speed. Direction is kept; only the unphysical magnitude is scaled back.
 */
constexpr double kMaxReportedVelocityMetersPerSecond = 10.0;

static void
clampReportedVelocity(xrt_space_relation &relation)
{
	const double vx = relation.linear_velocity.x;
	const double vy = relation.linear_velocity.y;
	const double vz = relation.linear_velocity.z;
	const double speed = std::sqrt(vx * vx + vy * vy + vz * vz);
	if (speed > kMaxReportedVelocityMetersPerSecond) {
		const float scale = (float)(kMaxReportedVelocityMetersPerSecond / speed);
		relation.linear_velocity.x = (float)(vx * scale);
		relation.linear_velocity.y = (float)(vy * scale);
		relation.linear_velocity.z = (float)(vz * scale);
	}
}

/*!
 * T_CONSTELLATION_DUMP_JOINT=<path>: append, per device per camera sample, which motion source the tracker is
 * standing on and what it put out, for the offline snap question (is the joint model leading through a fast loss, and
 * is its motion any good). One line per call:
 *   dev, t_ns, joint_leads, from_model, model_running, seen_ns, other_fix_ns, pos(3), vel(3)
 * joint_leads is the handover flag the driver's good_motion reads; from_model is joint_leads && the model actually
 * produced a pose (the prior used this sample). Positions are in the frame the prior came in (the model's OpenXR
 * world when from_model, the fusion's otherwise). Writes nothing unless the env var is set.
 */
static void
dumpJointForBench(const Device &device,
                  int64_t ts,
                  bool joint_leads_flag,
                  bool from_model,
                  const xrt_space_relation &prior)
{
	static const char *const path = getenv("T_CONSTELLATION_DUMP_JOINT");
	if (path == nullptr) {
		return;
	}
	static std::mutex mutex;
	static FILE *file = nullptr;
	std::lock_guard<std::mutex> lock(mutex);
	if (file == nullptr) {
		file = fopen(path, "a");
		if (file == nullptr) {
			return;
		}
	}
	const bool has_joint = device.joint != nullptr;
	const bool model_running = has_joint && device.joint->running();
	const int64_t seen_ns = has_joint ? device.joint->seen() : 0;
	const int64_t other_ns = device.other_fix_ns.load(std::memory_order_relaxed);
	fprintf(file,
	        "%d, %lld, %d, %d, %d, %lld, %lld, %.9g %.9g %.9g %.9g %.9g %.9g\n",
	        static_cast<int>(device.id), static_cast<long long>(ts), static_cast<int>(joint_leads_flag),
	        static_cast<int>(from_model), static_cast<int>(model_running), static_cast<long long>(seen_ns),
	        static_cast<long long>(other_ns), prior.pose.position.x, prior.pose.position.y,
	        prior.pose.position.z, prior.linear_velocity.x, prior.linear_velocity.y, prior.linear_velocity.z);
}

//! The model's pose at @p ts as a relation; false while it isn't running.
static bool
joint_relation(const joint::Estimator &e, int64_t ts, xrt_space_relation &out)
{
	Eigen::Vector3d p, v, w;
	Eigen::Quaterniond q;
	if (!e.pose_at(ts, p, v, q, w)) {
		return false;
	}
	out.pose.position = {(float)p.x(), (float)p.y(), (float)p.z()};
	out.pose.orientation = {(float)q.x(), (float)q.y(), (float)q.z(), (float)q.w()};
	out.linear_velocity = {(float)v.x(), (float)v.y(), (float)v.z()};
	out.angular_velocity = {(float)w.x(), (float)w.y(), (float)w.z()};
	out.relation_flags = (xrt_space_relation_flags)(
	    XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
	    XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT | XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT |
	    XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
	return true;
}

/*!
 * Whether the model is the one to ask where the device is: not once another solve has found it since the model last did
 * (with too few LEDs to start it again). The model's guess is then older than what the sensor fusion has.
 */
static bool
joint_leads(const Device &device)
{
	return device.joint && device.joint->leads(device.other_fix_ns.load(std::memory_order_relaxed));
}

//! Another solve found the device at @p ts.
static void
joint_note_other_fix(Device &device, int64_t ts)
{
	int64_t known = device.other_fix_ns.load(std::memory_order_relaxed);
	while (known < ts && !device.other_fix_ns.compare_exchange_weak(known, ts, std::memory_order_relaxed)) {
	}
}

//! Is the model to be used: it needs the headset's cameras calibrated against each other (T_CONSTELLATION_JOINT).
static bool
joint_wanted(const ConstellationTracker *tracker)
{
	const int64_t option = debug_get_num_option_constellation_joint();
	return option >= 2 || (option == 1 && tracker->head_rig && tracker->head_rig->current().valid);
}

//! A pose of the per-camera tracker: the model starts from it, or over if it hasn't found the device for a while.
static void
joint_start(ConstellationTracker *tracker, Device &device, int64_t ts, const xrt_pose &Txr_world_device)
{
	if (device.joint->holds(ts) || !joint_wanted(tracker)) {
		return;
	}
	const xrt_pose &T = Txr_world_device;
	for (const auto &o : tracker->devices) {
		Eigen::Vector3d at, v, w;
		Eigen::Quaterniond q;
		if (o.get() != &device && o->joint && o->joint->holds(ts) && o->joint->pose_at(ts, at, v, q, w) &&
		    (at - Eigen::Vector3d(T.position.x, T.position.y, T.position.z)).norm() < joint::kMinApartM) {
			return; // on the other device's LEDs
		}
	}
	device.joint->start(ts, {T.position.x, T.position.y, T.position.z},
	                    {T.orientation.w, T.orientation.x, T.orientation.y, T.orientation.z});
}

//! Per exposure: what the model's log lines count (joint_lock held).
static void
joint_log_exposure(ConstellationTracker *tracker, Device &device, int64_t ts, bool found)
{
	Device::JointLog &l = device.joint_log;
	if (l.since_ns == 0) {
		l.since_ns = ts;
	}
	l.exposures++;
	const joint::Estimator::StrayNote note = device.joint->stray_note();
	l.beyond_reach += note.beyond_reach ? 1 : 0;
	l.gap_beyond_reach += note.beyond_reach ? 1 : 0;
	if (note.stray_best) {
		(found ? l.stray_found : l.stray_lost)++;
		l.gap_stray += found ? 0 : 1;
		l.stray_density_max = std::max(l.stray_density_max, note.stray_density);
	}
	l.graded += found && note.graded ? 1 : 0;
	if (!found && note.refused != joint::Estimator::StrayNote::Refused::NO) {
		const int why = (int)note.refused - 1;
		l.refused[why]++;
		l.gap_refused[why]++;
	}
	if (found) {
		const double gap = (double)(ts - l.found_ns) / 1e9;
		if (l.found_ns != 0 && gap > 0.3) {
			l.losses++;
			CT_INFO(tracker,
			        "Joint tracker: device %d found again after %.2f s; meanwhile turned down: positions beyond reach "
			        "in %u exposures, its best position on stray lights in %u; not found for fewer than 2 LEDs matched "
			        "in %u, too little evidence in %u, the next position too close in %u, its best position turned "
			        "down next to the other device in %u",
			        device.id, gap, l.gap_beyond_reach, l.gap_stray, l.gap_refused[0], l.gap_refused[1],
			        l.gap_refused[2], l.gap_refused[3]);
		}
		l.found++;
		l.found_ns = ts;
		l.gap_beyond_reach = l.gap_stray = 0;
		std::fill_n(l.gap_refused, 4, 0);
	}
	if (ts - l.since_ns > 60 * (int64_t)U_TIME_1S_IN_NS) {
		CT_INFO(tracker,
		        "Joint tracker: device %d found in %.1f %% of %u exposures, %u losses over 0.3 s, camera clock %+.1f ms "
		        "from its IMU's; stray lights in its outline (over %.1f per sr) when found %u, when not found %u (at "
		        "most %.0f per sr), positions beyond reach turned down in %u; not found for fewer than 2 LEDs matched in "
		        "%u, too little evidence in %u, the next position too close in %u, its best position turned down next to "
		        "the other device in %u; found with less than the full margin in %u",
		        device.id, 100.0 * l.found / l.exposures, l.exposures, l.losses, device.joint->clock_shift() * 1e3,
		        joint::kClutterPerSr, l.stray_found, l.stray_lost, l.stray_density_max, l.beyond_reach,
		        l.refused[0], l.refused[1], l.refused[2], l.refused[3], l.graded);
		const uint32_t gap_beyond_reach = l.gap_beyond_reach, gap_stray = l.gap_stray;
		uint32_t gap_refused[4];
		std::copy_n(l.gap_refused, 4, gap_refused);
		l = {.since_ns = ts, .found_ns = l.found_ns};
		l.gap_beyond_reach = gap_beyond_reach; // since last found: over the minute's end too
		l.gap_stray = gap_stray;
		std::copy_n(gap_refused, 4, l.gap_refused);
	}
}

/*!
 * Collects the tracker's devices into @p out_devices, ordered nearest-camera-first for @p sample.
 *
 * The caller must hold @ref ConstellationTracker::device_lock for as long as it uses the result, since these are
 * borrowed pointers into @ref ConstellationTracker::devices.
 */
static uint32_t
collect_devices_nearest_first(ConstellationTracker *tracker,
                              CameraSample &sample,
                              std::array<Device *, XRT_CONSTELLATION_MAX_DEVICES> &out_devices)
{
	uint32_t device_count = 0;
	for (std::unique_ptr<Device> &device : tracker->devices) {
		assert(device_count < out_devices.max_size());
		out_devices[device_count++] = device.get();
	}

	std::stable_sort(out_devices.data(), out_devices.data() + device_count, [&sample](Device *x, Device *y) {
		return device_state_camera_distance_sqrd(sample.getDeviceState(x->id).value_or(nullptr)) <
		       device_state_camera_distance_sqrd(sample.getDeviceState(y->id).value_or(nullptr));
	});

	// The nearer-device blob rule's ranking: only devices with a predicted pose in this camera.
	sample.device_ids_by_distance.fill(XRT_CONSTELLATION_INVALID_DEVICE_ID);
	sample.have_ranking = false;
	if (debug_get_bool_option_constellation_tracker_near_takes_blobs()) {
		uint32_t ranked = 0;
		for (uint32_t i = 0; i < device_count; i++) {
			const float d = device_state_camera_distance_sqrd(sample.getDeviceState(out_devices[i]->id).value_or(nullptr));
			if (std::isfinite(d)) {
				sample.device_ids_by_distance[ranked++] = out_devices[i]->id;
			}
		}
		sample.have_ranking = ranked > 1;
	}

	return device_count;
}

extern "C" void *
run_room_calibration_func(void *ptr)
{
	os_thread_name_self("CT rig calib");
	ConstellationTracker *tracker = static_cast<ConstellationTracker *>(ptr);
	auto &calib = tracker->rig_calibration;

	rig_calibration::CalibrationResult result;
	if (!calib->optimize(result)) {
		std::unique_lock<os::Mutex> lock(tracker->rig_calibration_lock);

		CT_ERROR(tracker, "Offline sensor calibration failed!");
		tracker->running_calibration = false;
		return nullptr;
	}

	for (const auto &calibration_camera : result.cameras) {
		if (calibration_camera.optimized) {
			auto &camera =
			    tracker->mosaics[calibration_camera.mosaic_idx]->cameras[calibration_camera.camera_idx];

			std::unique_lock<os::Mutex> cam_lock(camera->processing_lock);
			camera->locked_data.has_concrete_pose = true;
			// Copy the OpenCV pose in
			camera->locked_data.Txr_origin_cam = calibration_camera.Tcv_world_cam;
			// Convert to OpenXR
			math_pose_convert_from_opencv(&camera->locked_data.Txr_origin_cam,
			                              &camera->locked_data.Txr_origin_cam);
		}
	}

	{
		std::unique_lock<os::Mutex> lock(tracker->rig_calibration_lock);
		tracker->running_calibration = false;
	}

	std::shared_lock devices_lock(tracker->device_lock);
	for (auto &device : tracker->devices) {
		// Re-enable all devices now that setup is done.
		device->enabled.store(true);

		if (device->id == result.device_id) {
			device->sensor_fusion->setDeviceImuCalibration(sensor_fusion::DeviceImuCalibration{
			    .accel_bias = result.imu.accel_bias,
			    .gyro_bias = result.imu.gyro_bias,
			    .accel_scale = result.imu.accel_scale,
			    .Qcv_model_imu = result.imu.Qcv_model_imu,
			});
		}
	}

	return nullptr;
}

/*
 *
 * CameraSample implementations
 *
 */

std::optional<DeviceState *>
CameraSample::getDeviceState(t_constellation_device_id_t device_id)
{
	for (uint32_t i = 0; i < this->device_count; i++) {
		if (this->device_states[i].device_id == device_id) {
			return &this->device_states[i];
		}
	}

	return std::nullopt;
}

DeviceState &
CameraSample::putDeviceState(t_constellation_device_id_t device_id)
{
	assert(this->device_count < XRT_CONSTELLATION_MAX_DEVICES);

	DeviceState &new_device_state = this->device_states[this->device_count++];
	new_device_state = {
	    .device_id = device_id,
	    .Txr_world_device_prior = std::nullopt,
	    .found_pose = std::nullopt,
	    .needs_slow_processing = false,
	};

	return new_device_state;
}


CameraSample::CameraSample(t_blob_observation &blobservation, Camera *camera)
{
	// Copy the blob observation into this sample, since we need the data to be safe.
	this->source = blobservation.source;
	// Takes our own reference, the blob observation keeps its reference.
	this->trace_log = TraceLogRef(blobservation.trace_log);
	this->pipeline_latency_ns = os_monotonic_get_ns() - blobservation.timestamp_ns;
	this->id = blobservation.id;
	this->sequence_id = blobservation.sequence_id;
	this->timestamp_ns = blobservation.timestamp_ns;
	this->exposure_cameras = blobservation.exposure_cameras;
	/*
	 * The only place blobs enter the tracker, so the bound holds for every array sized by
	 * XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME behind it (the correspondence search's among them).
	 */
	uint32_t num_blobs = blobservation.num_blobs;
	if (num_blobs > XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME) {
		static bool warned = false;
		if (!warned) {
			warned = true;
			U_LOG_W("Camera frame with %u blobs, the tracker holds %u: using the first %u", num_blobs,
			        (unsigned)XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME, (unsigned)XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME);
		}
		num_blobs = XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME;
	}
	memcpy(blobs, blobservation.blobs, sizeof(t_blob) * num_blobs);
	this->blob_count = num_blobs;

	/*
	 * The head camera calibration's lens scale (projection u = scale * fx * x / z + cx): the blobs move to where the
	 * tracker's unscaled model projects, here where they enter, so every path sees the same.
	 */
	this->lens_scale = camera->lens_scale.load(std::memory_order_relaxed);
	if (this->lens_scale != 1.0f) {
		const float k = 1.0f / this->lens_scale;
		const float cx = camera->model.calib_pinhole.cx, cy = camera->model.calib_pinhole.cy;
		this->lens_cx = cx;
		this->lens_cy = cy;
		for (uint32_t i = 0; i < num_blobs; i++) {
			blobs[i].center_undistorted.x = (blobs[i].center_undistorted.x - cx) * k + cx;
			blobs[i].center_undistorted.y = (blobs[i].center_undistorted.y - cy) * k + cy;
			// The ray keeps its own z (blobwatch: z = 1): scaling x and y scales x/z, y/z.
			blobs[i].center_homogenized.x *= k;
			blobs[i].center_homogenized.y *= k;
		}
	}

	// Get the camera pose
	this->Txr_world_cam = camera->getWorldPose(blobservation.timestamp_ns);
	if (this->Txr_world_cam.has_value()) {
		xrt_pose Txr_origin_cam;
		{
			std::unique_lock<os::Mutex> lock(camera->processing_lock);
			Txr_origin_cam = camera->locked_data.Txr_origin_cam;
		}
		xrt_pose inv, Txr_world_origin, factory;
		math_pose_invert(&Txr_origin_cam, &inv);
		math_pose_transform(&this->Txr_world_cam.value(), &inv, &Txr_world_origin);
		math_pose_transform(&Txr_world_origin, &camera->Txr_origin_cam_factory, &factory);
		this->Txr_world_cam_factory = factory;
	}

	this->device_states = {};
	this->device_count = 0;

	auto mosaic = camera->mosaic.lock();
	U_ASSERT_WEAK_PTR_THROW(mosaic, "Camera's mosaic was destroyed while we still had a sample referencing it");

	this->mosaic_index = mosaic->index;
	this->camera_index = camera->index;
}

void
CameraSample::markMatchingBlobs(ConstellationTracker *ct,
                                t_constellation_tracker_led_model &led_model,
                                t_constellation_device_id_t device_id,
                                pose_metrics_blob_match_info &blob_match_info)
{
	// First clear existing blob labels for this device
	for (uint32_t i = 0; i < this->blob_count; i++) {
		t_blob &b = this->blobs[i];

		// Skip blobs which already have an ID not belonging to this device
		if (b.matched_device_id != device_id) {
			continue;
		}

		if (b.matched_device_led_id != XRT_CONSTELLATION_INVALID_LED_ID) {
			// @todo is this needed?
			// b.prev_led_id = b.led_id;
		}

		b.matched_device_led_id = XRT_CONSTELLATION_INVALID_LED_ID;
		b.matched_device_id = XRT_CONSTELLATION_INVALID_DEVICE_ID;
	}

	// Iterate the visible LEDs and mark matching blobs with this device ID and LED ID
	for (int i = 0; i < blob_match_info.num_visible_leds; i++) {
		pose_metrics_visible_led_info &led_info = blob_match_info.visible_leds[i];
		t_constellation_tracker_led *led = led_info.led;

		if (led_info.matched_blob != NULL) {
			t_blob *b = led_info.matched_blob;

			b->matched_device_led_id = led->id;
			b->matched_device_id = device_id;

			CT_DEBUG(ct, "Marking LED %d/%d at %f,%f angle %f now %d (was %d)", device_id, led->id,
			         b->center_distorted.x, b->center_distorted.y, RAD_TO_DEG(acosf(led_info.facing_dot)),
			         b->matched_device_led_id, /* b->prev_led_id */ -1);
		} else {
			CT_DEBUG(ct, "No blob for device %d LED %d @ %f,%f size %f px angle %f", device_id, led->id,
			         led_info.pos_px_undistorted.x, led_info.pos_px_undistorted.y,
			         2 * led_info.led_radius_px_undistorted, RAD_TO_DEG(acosf(led_info.facing_dot)));
		}
	}
}

/*
 *
 * Camera implementations
 *
 */

Camera::Camera(ConstellationTracker *tracker,
               std::weak_ptr<CameraMosaic> mosaic,
               const t_constellation_tracker_camera &camera_params,
               enum u_logging_level *log_level_ptr,
               uint32_t index)
    : tracker(tracker), mosaic(mosaic), calibration(camera_params.calibration), index(index)
{
	struct t_camera_model_params calib_true;
	t_camera_model_params_from_t_camera_calibration(&this->calibration, &calib_true);
	this->model = camera_model_init(calibration.image_size_pixels.w, calibration.image_size_pixels.h, &calib_true);

	this->locked_data = {
	    .Txr_origin_cam = camera_params.pose_in_origin,
	    .has_concrete_pose = camera_params.has_concrete_pose,
	};
	this->Txr_origin_cam_factory = camera_params.pose_in_origin;

	this->slow_processing_thread_data.cs = correspondence_search_new(log_level_ptr, &this->model);
	this->fast_processing_thread_data.cs = correspondence_search_new(log_level_ptr, &this->model);

	if (!this->tracker->deterministic) {
		if (os_thread_helper_init(&this->slow_processing_thread) < 0) {
			throw std::runtime_error("Slow processing thread failed to init");
		}
		if (os_thread_helper_init(&this->fast_processing_thread) < 0) {
			throw std::runtime_error("Fast processing thread failed to init");
		}

		if (os_thread_helper_start(&this->slow_processing_thread, constellation_tracker_camera_slow_thread,
		                           this) < 0) {
			throw std::runtime_error("Starting slow processing thread failed");
		}
		if (os_thread_helper_start(&this->fast_processing_thread, constellation_tracker_camera_fast_thread,
		                           this) < 0) {
			throw std::runtime_error("Starting fast processing thread failed");
		}
	}

	u_sink_debug_init(&this->slow_processing_thread_data.debug_sink);
	u_sink_debug_init(&this->fast_processing_thread_data.debug_sink);
}

Camera::~Camera()
{
	if (this->slow_processing_thread.initialized) {
		os_thread_helper_destroy(&this->slow_processing_thread);
	}

	if (this->fast_processing_thread.initialized) {
		os_thread_helper_destroy(&this->fast_processing_thread);
	}

	if (this->slow_processing_thread_data.cs) {
		correspondence_search_free(this->slow_processing_thread_data.cs);
		this->slow_processing_thread_data.cs = nullptr;
	}

	if (this->fast_processing_thread_data.cs) {
		correspondence_search_free(this->fast_processing_thread_data.cs);
		this->fast_processing_thread_data.cs = nullptr;
	}

	u_sink_debug_destroy(&this->slow_processing_thread_data.debug_sink);
	u_sink_debug_destroy(&this->fast_processing_thread_data.debug_sink);
}

std::optional<xrt_pose>
Camera::getWorldPose(timepoint_ns when_ns)
{
	std::shared_ptr<CameraMosaic> mosaic = this->mosaic.lock();
	U_ASSERT_WEAK_PTR_RET(
	    mosaic, "Camera's mosaic was destroyed while we still had a pointer to it, this should never happen",
	    std::nullopt);

	auto Txr_world_origin = mosaic->getTrackingOriginPose(when_ns);
	if (!Txr_world_origin.has_value()) {
		return std::nullopt;
	}

	std::unique_lock<os::Mutex> lock(this->processing_lock);

	if (!this->locked_data.has_concrete_pose) {
		return std::nullopt;
	}

	xrt_pose Txr_world_cam;
	math_pose_transform(&Txr_world_origin.value(), &this->locked_data.Txr_origin_cam, &Txr_world_cam);
	return Txr_world_cam;
}

void
Camera::deferSampleToSlowThread(CameraSample &sample)
{
	os_thread_helper_lock(&this->slow_processing_thread);
	{
		if (this->slow_processing_thread_data.sample.has_value()) {
			// Warn that we're dropping a frame.
			this->tracker->diag.slow_drops.fetch_add(1, std::memory_order_relaxed);
			CT_WARN(this->tracker,
			        "Dropping slow sample %" PRIu64 " at ts %" PRIi64 ". Tracker is likely running slow.",
			        this->slow_processing_thread_data.sample->id,
			        this->slow_processing_thread_data.sample->timestamp_ns);
		}

		this->slow_processing_thread_data.sample = sample;
		os_thread_helper_signal_locked(&this->slow_processing_thread);
	}
	os_thread_helper_unlock(&this->slow_processing_thread);
}

bool
Camera::tryDevicePose(Device *device,
                      CameraSample &sample,
                      DeviceState &device_state,
                      bool need_matching_ids,
                      const std::optional<xrt_space_relation> &Tcv_cam_device_prior,
                      const xrt_pose &Tcv_cam_device_candidate,
                      t_constellation_tracker_trace_log_solve_type solve_type)
{
	bool success;
	pose_metrics score;
	if (Tcv_cam_device_prior.has_value()) {
		success = pose_metrics_evaluate_pose_with_prior_ranked( //
		    &score,                                      //
		    &Tcv_cam_device_candidate,                   //
		    false,                                       //
		    &Tcv_cam_device_prior.value().pose,          //
		    &device->prior_pos_error,                    //
		    &device->prior_rot_error,                    //
		    sample.blobs,                                //
		    sample.blob_count,                           //
		    &device->params.led_model,                   //
		    device->id, sample.nearRanking(),                                  //
		    &this->model,                                //
		    POSE_FIT_BY_PIXELS, NULL);                                       //
	} else {
		success = pose_metrics_evaluate_pose_ranked( //
		    &score,                           //
		    &Tcv_cam_device_candidate,        //
		    sample.blobs,                     //
		    sample.blob_count,                //
		    &device->params.led_model,        //
		    device->id, sample.nearRanking(),                       //
		    &this->model,                     //
		    NULL);                            //
	}

	// The actual call itself failed.
	if (!success) {
		return false;
	}

	bool was_good = POSE_HAS_FLAGS(&score, POSE_MATCH_GOOD | (need_matching_ids ? POSE_MATCH_LED_IDS : 0));
	bool was_strong = POSE_HAS_FLAGS(&score, POSE_MATCH_STRONG);

	if (was_good || was_strong) {
		this->pushPose(               //
		    sample,                   //
		    device_state,             //
		    device,                   //
		    score,                    //
		    Tcv_cam_device_candidate, //
		    false,                    // was_optimized
		    solve_type);              //
		return true;
	}

	return false;
}

/*!
 * The prior is usually a few degrees / cm off when the fast path fails (median 5 deg / 2 cm, 12-25 px, at any speed on
 * the 23:01 run replay), and in about half of those frames one image shift lines most of its LEDs up with blobs. Find
 * the shift with the most LEDs on a blob, label those blobs and let the blob recovery (RANSAC-PnP from the prior, then
 * the usual pose checks) solve from them. Labels it set are removed again if that fails.
 */
bool
Camera::tryDevicePriorSnap(Device *device, CameraSample &sample, DeviceState &device_state, const xrt_space_relation &prior)
{
	pose_metrics_blob_match_info info;
	pose_metrics_match_pose_to_blobs_ranked(&prior.pose, sample.blobs, sample.blob_count, &device->params.led_model,
	                                 device->id, sample.nearRanking(), &this->model, &info);
	if (info.num_visible_leds < 4) {
		return false;
	}

	const float radius = debug_get_float_option_constellation_tracker_prior_snap_radius_px();
	// Candidate blobs: not claimed by another device.
	std::array<int, XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME> cand{};
	int nc = 0;
	for (uint32_t b = 0; b < sample.blob_count && nc < (int)cand.size(); b++) {
		const t_blob &blob = sample.blobs[b];
		if (blob.matched_device_id == XRT_CONSTELLATION_INVALID_DEVICE_ID || blob.matched_device_id == device->id) {
			cand[nc++] = (int)b;
		}
	}
	if (nc < 4) {
		return false;
	}

	// Shift votes: every (LED, blob) pair within the radius proposes blob - LED; count LEDs with a blob near each.
	// Shift candidates with their support, to pick the best and check it's unambiguous.
	struct cand_shift
	{
		xrt_vec2 shift;
		int support;
	};
	std::vector<cand_shift> shifts;
	int best_support = 0;
	xrt_vec2 best_shift = {0, 0};
	for (int l = 0; l < info.num_visible_leds; l++) {
		const xrt_vec2 lp = info.visible_leds[l].pos_px_undistorted;
		for (int c = 0; c < nc; c++) {
			const xrt_vec2 bp = sample.blobs[cand[c]].center_undistorted;
			xrt_vec2 shift = {bp.x - lp.x, bp.y - lp.y};
			if (shift.x * shift.x + shift.y * shift.y > radius * radius) {
				continue;
			}
			int support = 0;
			for (int l2 = 0; l2 < info.num_visible_leds; l2++) {
				const xrt_vec2 q = {info.visible_leds[l2].pos_px_undistorted.x + shift.x,
				                    info.visible_leds[l2].pos_px_undistorted.y + shift.y};
				float tol = fmaxf(4.0f, (float)info.visible_leds[l2].led_radius_px_undistorted * 1.5f);
				for (int c2 = 0; c2 < nc; c2++) {
					const xrt_vec2 b2 = sample.blobs[cand[c2]].center_undistorted;
					if ((b2.x - q.x) * (b2.x - q.x) + (b2.y - q.y) * (b2.y - q.y) <= tol * tol) {
						support++;
						break;
					}
				}
			}
			shifts.push_back({shift, support});
			if (support > best_support) {
				best_support = support;
				best_shift = shift;
			}
		}
	}
	/*
	 * Unambiguous only: a shift one LED spacing off can line up nearly as many LEDs (the ring is regular), and solving
	 * from it gave single-frame 9-16 cm spikes that pass every pose check. Require 5 LEDs and 2 more than any clearly
	 * different shift.
	 */
	const bool strict = debug_get_num_option_constellation_tracker_prior_snap_mode() == 2;
	if (best_support < (strict ? 5 : 4)) {
		return false;
	}
	int second = 0;
	for (const auto &cs : shifts) {
		float dx = cs.shift.x - best_shift.x, dy = cs.shift.y - best_shift.y;
		if (dx * dx + dy * dy > 8.0f * 8.0f && cs.support > second) {
			second = cs.support;
		}
	}
	if (strict && best_support - second < 2) {
		return false;
	}

	// Label: each LED takes the nearest free blob within its tolerance after the shift.
	for (int c = 0; c < nc; c++) {
		t_blob &blob = sample.blobs[cand[c]];
		blob.matched_device_id = XRT_CONSTELLATION_INVALID_DEVICE_ID;
		blob.matched_device_led_id = XRT_CONSTELLATION_INVALID_LED_ID;
	}
	int labelled = 0;
	for (int l = 0; l < info.num_visible_leds; l++) {
		const xrt_vec2 q = {info.visible_leds[l].pos_px_undistorted.x + best_shift.x,
		                    info.visible_leds[l].pos_px_undistorted.y + best_shift.y};
		float tol = fmaxf(4.0f, (float)info.visible_leds[l].led_radius_px_undistorted * 1.5f);
		int best = -1;
		float best_d = tol * tol;
		for (int c = 0; c < nc; c++) {
			const t_blob &blob = sample.blobs[cand[c]];
			if (blob.matched_device_id != XRT_CONSTELLATION_INVALID_DEVICE_ID) {
				continue;
			}
			float d = (blob.center_undistorted.x - q.x) * (blob.center_undistorted.x - q.x) +
			          (blob.center_undistorted.y - q.y) * (blob.center_undistorted.y - q.y);
			if (d <= best_d) {
				best_d = d;
				best = cand[c];
			}
		}
		if (best >= 0) {
			sample.blobs[best].matched_device_id = device->id;
			sample.blobs[best].matched_device_led_id = info.visible_leds[l].led->id;
			labelled++;
		}
	}

	if (!strict && labelled >= 4) {
		/*
		 * As the blob recovery (RANSAC-PnP from the prior, trusted with over 4 blobs or a good match), plus a limit
		 * on how far the solve may move from the prior: the replays' good snaps stayed within 2 cm / 6.7 deg (p90),
		 * the rare single-frame spikes landed 9-16 cm from the previous fix.
		 */
		xrt_pose solved;
		if (optimizePose(this->tracker->log_level, this->tracker->deterministic, this->model, prior.pose,
		                 sample.blobs, sample.blob_count, &device->params.led_model, device->id, solved)) {
			xrt_vec3 d = solved.position;
			math_vec3_subtract(&prior.pose.position, &d);
			xrt_quat inv, dq;
			math_quat_invert(&prior.pose.orientation, &inv);
			math_quat_rotate(&inv, &solved.orientation, &dq);
			float rot_deg = RAD_TO_DEG(2.0f * acosf(fminf(1.0f, fabsf(dq.w))));
			pose_metrics score;
			bool ok = pose_metrics_evaluate_pose_with_prior_ranked(&score, &solved, true, &prior.pose,
			                                                &device->prior_pos_error, &device->prior_rot_error,
			                                                sample.blobs, sample.blob_count,
			                                                &device->params.led_model, device->id, sample.nearRanking(), &this->model,
			                                                POSE_FIT_BY_PIXELS, NULL);
			if (ok && (score.matched_blobs > 4 || POSE_HAS_FLAGS(&score, POSE_MATCH_GOOD)) &&
			    m_vec3_len(d) <= debug_get_float_option_constellation_tracker_prior_snap_max_m() &&
			    rot_deg <= debug_get_float_option_constellation_tracker_prior_snap_max_deg()) {
				this->pushPose(sample, device_state, device, score, solved, true,
				               CONSTELLATION_SOLVE_TYPE_BLOB_LABELS);
				if (device_state.found_pose.has_value()) {
					CT_DEBUG(this->tracker,
					         "Prior snap for device %d: shift (%.0f, %.0f) px, %d labelled, %.3f m %.1f deg "
					         "from the prior, solved",
					         device->id, best_shift.x, best_shift.y, labelled, m_vec3_len(d), rot_deg);
					return true;
				}
			}
		}
	}
	if (strict && labelled >= 4) {
		/*
		 * Solve from the labels, but unlike the blob recovery (which trusts any RANSAC solve with more than 4 blobs)
		 * require a good match against the prior: a shift one LED spacing off still RANSACs cleanly onto the wrong
		 * LEDs, and trusting that gave single-frame 9-16 cm spikes on the replays (10 in 2 sessions).
		 */
		xrt_pose solved;
		if (optimizePose(this->tracker->log_level, this->tracker->deterministic, this->model, prior.pose,
		                 sample.blobs, sample.blob_count, &device->params.led_model, device->id, solved)) {
			pose_metrics score;
			// The fit alone: the prior's own error is what the snap bridges, so its agreement test can't be used.
			bool ok = pose_metrics_evaluate_pose_ranked(&score, &solved, sample.blobs, sample.blob_count,
			                                     &device->params.led_model, device->id, sample.nearRanking(), &this->model, NULL);
			if (ok && POSE_HAS_FLAGS(&score, POSE_MATCH_GOOD)) {
				this->pushPose(sample, device_state, device, score, solved, true,
				               CONSTELLATION_SOLVE_TYPE_BLOB_LABELS);
				if (device_state.found_pose.has_value()) {
					xrt_vec3 d = solved.position;
					math_vec3_subtract(&prior.pose.position, &d);
					xrt_quat inv, dq;
					math_quat_invert(&prior.pose.orientation, &inv);
					math_quat_rotate(&inv, &solved.orientation, &dq);
					CT_DEBUG(this->tracker,
					         "Prior snap t %" PRId64 " device %d: shift (%.0f, %.0f) px, support %d vs %d, %d "
					         "labelled, %u matched of %u visible, reproj %.2f, from prior %.3f m %.1f deg, z %.2f",
					         sample.timestamp_ns, device->id, best_shift.x, best_shift.y, best_support, second,
					         labelled, score.matched_blobs, score.visible_leds, score.reprojection_error,
					         m_vec3_len(d), RAD_TO_DEG(2.0f * acosf(fminf(1.0f, fabsf(dq.w)))), solved.position.z);
					return true;
				}
			}
		}
	}

	for (int c = 0; c < nc; c++) {
		t_blob &blob = sample.blobs[cand[c]];
		if (blob.matched_device_id == device->id) {
			blob.matched_device_id = XRT_CONSTELLATION_INVALID_DEVICE_ID;
			blob.matched_device_led_id = XRT_CONSTELLATION_INVALID_LED_ID;
		}
	}
	return false;
}

bool
Camera::tryDeviceBlobRecovery(Device *device,
                              CameraSample &sample,
                              DeviceState &device_state,
                              const std::optional<xrt_space_relation> &Tcv_cam_device_prior)
{
	auto tracker = this->tracker;

	const uint32_t needed_blobs = 4;
	uint32_t num_blobs = 0;
	for (uint32_t index = 0; index < sample.blob_count; index++) {
		t_blob &b = sample.blobs[index];
		if (b.matched_device_id == device->id) {
			num_blobs++;

			if (num_blobs >= needed_blobs) {
				break;
			}
		}
	}
	if (num_blobs < needed_blobs) {
		return false;
	}

	// RANSAC-PnP with the matched blobs
	// The optimization should still be able to run with an identity pose.
	xrt_pose Tcv_cam_device =
	    Tcv_cam_device_prior
	        .value_or(xrt_space_relation{
	            .relation_flags = static_cast<xrt_space_relation_flags>(0),
	            .pose =
	                {
	                    .orientation = {.x = 0, .y = 1, .z = 0, .w = 0}, // 180 around Y, facing the camera
	                    .position = {0, 0, 1},
	                },
	            .linear_velocity = {},
	            .angular_velocity = {},
	        })
	        .pose;
	xrt_pose Tcv_cam_device_optimized;
	bool success = optimizePose(   //
	    tracker->log_level,        //
	    tracker->deterministic,    //
	    this->model,               //
	    Tcv_cam_device,            //
	    sample.blobs,              //
	    sample.blob_count,         //
	    &device->params.led_model, //
	    device->id,                //
	    Tcv_cam_device_optimized); //
	if (!success) {
		CT_DEBUG(tracker, "Camera %p RANSAC-PnP blob recovery for device %d from %u blobs failed", (void *)this,
		         device->id, sample.blob_count);
		return false;
	}

	CT_DEBUG(tracker, "Camera %p RANSAC-PnP blob recovery for device %d from %u blobs succeeded", (void *)this,
	         device->id, sample.blob_count);
	Tcv_cam_device = Tcv_cam_device_optimized;

	pose_metrics score;
	// Evaluate the pose, using the prior if available
	if (Tcv_cam_device_prior.has_value()) {
		success = pose_metrics_evaluate_pose_with_prior_ranked( //
		    &score,                                      //
		    &Tcv_cam_device,                             //
		    true,                                        //
		    &Tcv_cam_device_prior.value().pose,          //
		    &device->prior_pos_error,                    //
		    &device->prior_rot_error,                    //
		    sample.blobs,                                //
		    sample.blob_count,                           //
		    &device->params.led_model,                   //
		    device->id, sample.nearRanking(),                                  //
		    &this->model,                                //
		    POSE_FIT_BY_PIXELS, NULL);
	} else {
		success = pose_metrics_evaluate_pose_ranked(&score, &Tcv_cam_device, sample.blobs, sample.blob_count,
		                                     &device->params.led_model, device->id, sample.nearRanking(), &this->model, NULL);
	}

	// If the evaluate failed entirely, this isn't a success.
	if (!success) {
		return false;
	}

	/*
	 * @note I saw some cases where an otherwise valid solve was dropped because we didn't trust the RANSAC solve.
	 *       I don't think this will make things *worse*, but it seems to at least get some more valid solves
	 *       through, so this is fine for now, set as a constexpr bool for easy tweaking purposes.
	 *       Since a RANSAC has already made an assessment over the validity of the pose, and we already trust that
	 *       assessment, this shouldn't cause many problems. RANSAC is also only meaningful if more than 4 blobs
	 *       were matched in the RANSAC run, otherwise RANSAC did not even run.
	 */
	constexpr bool kAlwaysTrustRansac = true;

	/*
	 * Labels carried from earlier frames (or set by the prior snap) are occasionally wrong, and RANSAC fits them
	 * cleanly: with the snap on, all of the replays' single-frame 9-16 cm spikes were blob-label solves. A solve that
	 * far from the prior isn't the device moving.
	 */
	if (debug_get_bool_option_constellation_tracker_blob_recovery_prior_gate() && Tcv_cam_device_prior.has_value()) {
		const xrt_pose &pr = Tcv_cam_device_prior->pose;
		xrt_vec3 d = Tcv_cam_device.position;
		math_vec3_subtract(&pr.position, &d);
		xrt_quat inv, dq;
		math_quat_invert(&pr.orientation, &inv);
		math_quat_rotate(&inv, &Tcv_cam_device.orientation, &dq);
		float rot_deg = RAD_TO_DEG(2.0f * acosf(fminf(1.0f, fabsf(dq.w))));
		if (m_vec3_len(d) > debug_get_float_option_constellation_tracker_prior_snap_max_m() ||
		    rot_deg > debug_get_float_option_constellation_tracker_prior_snap_max_deg()) {
			CT_DEBUG(tracker, "Blob recovery for device %d rejected: %.3f m / %.1f deg from the prior", device->id,
			         m_vec3_len(d), rot_deg);
			return false;
		}
	}

	if ((kAlwaysTrustRansac && score.matched_blobs > 4) || POSE_HAS_FLAGS(&score, POSE_MATCH_GOOD)) {
		CT_DEBUG(tracker, "Camera %p RANSAC-PnP recovered pose was good enough for device %d from %u blobs",
		         (void *)this, device->id, sample.blob_count);

		this->pushPose(                            //
		    sample,                                //
		    device_state,                          //
		    device,                                //
		    score,                                 //
		    Tcv_cam_device,                        //
		    true,                                  // was_optimized
		    CONSTELLATION_SOLVE_TYPE_BLOB_LABELS); //

		return true;
	} else {
		CT_DEBUG(tracker, "Camera %p RANSAC-PnP recovered pose for device %d from %u blobs was not good enough",
		         (void *)this, device->id, sample.blob_count);
	}

	return false;
}

void
Camera::handleStepComplete(CameraSample &sample)
{
	auto tracker = this->tracker;

#ifdef XRT_FEATURE_RERUN
	if (tracker->rerun_stream) {
		tracker->rerun_stream->logSample(*tracker, sample);
	}
#endif

	// Both callers hold `tracker->device_lock`, which is what lets this resolve the sample's devices.
	tracker->headRigCollect(sample);
	tracker->rig_calibration->pushCameraSample(tracker, sample);

	if (!tracker->checkSensorCalibration()) {
		CT_ERROR(tracker, "Sensor tried to do calibration but it failed.");
	}

	for (uint32_t i = 0; i < sample.device_count; i++) {
		auto &sample_device = sample.device_states[i];
		auto device_iter = std::find_if(
		    tracker->devices.begin(), tracker->devices.end(),
		    [&sample_device](const auto &device) { return sample_device.device_id == device->id; });
		// Skip removed devices
		if (device_iter == tracker->devices.end()) {
			continue;
		}
		auto &device = *device_iter;

		// Mark the device's found pose as handled.
		if (auto &found_pose = sample_device.found_pose) {
			if (!found_pose->handled) {
				device->sensor_fusion->pushCameraSample(tracker, sample);
			}

			found_pose->handled = true;
		}
	}
}

void
Camera::handleProcessingComplete(CameraSample &sample)
{
	if (sample.trace_log) {
		struct t_constellation_tracker_trace_log_matched_device devices[XRT_CONSTELLATION_MAX_DEVICES] = {};
		for (auto &trace_device : devices) {
			trace_device.device_id = XRT_CONSTELLATION_INVALID_DEVICE_ID;
		}

		for (uint32_t i = 0; i < sample.device_count; i++) {
			const auto &device_state = sample.device_states[i];
			auto &trace_device = devices[i];
			trace_device.device_id = device_state.device_id;
			trace_device.device_solve_type = device_state.solve_type;
		}

		t_constellation_tracker_trace_log_entry entry{
		    .type = CONSTELLATION_TRACE_LOG_ENTRY_MATCHING,
		    .matching =
		        {
		            .pipeline_latency_ns = sample.pipeline_latency_ns,
		            .fast_taken = sample.fast_duration_ns.has_value(),
		            .fast_duration_ns = sample.fast_duration_ns.value_or(-1),
		            .slow_taken = sample.slow_duration_ns.has_value(),
		            .slow_duration_ns = sample.slow_duration_ns.value_or(-1),
		            .devices = {},
		        },
		};
#ifdef XRT_OS_OSX
		// macOS has no mempcpy; the return value went unused anyway.
		memcpy(&entry.matching.devices, devices, sizeof(devices));
#else
		mempcpy(&entry.matching.devices, devices, sizeof(devices));
#endif
		t_constellation_tracker_trace_log_push_entry(sample.trace_log.get(), &entry);
	}
}

void
Camera::processSampleSlow(CameraSample &sample)
{
	ConstellationTracker *tracker = this->tracker;

	auto &data = this->slow_processing_thread_data;

	CT_TRACE(tracker, "Starting slow processing for camera %p with %u blobs", (void *)this, sample.blob_count);
	const auto process_start_ns = os_monotonic_get_ns();

	correspondence_search_set_blobs(data.cs, sample.blobs, sample.blob_count);
	data.cs->ranking_valid = sample.have_ranking;
	std::memcpy(data.cs->device_ids_by_distance, sample.device_ids_by_distance.data(),
	            sizeof(data.cs->device_ids_by_distance));

	std::shared_ptr<CameraMosaic> mosaic = this->mosaic.lock();
	U_ASSERT_WEAK_PTR_RET(mosaic,
	                      "Camera mosaic was destroyed while processing a sample, this should never happen since "
	                      "the mosaic owns the camera");

	std::shared_lock lock(tracker->device_lock);

	auto Txr_world_cam = sample.Txr_world_cam;

	// Borrowed pointers, only valid while we hold the device lock taken above.
	std::array<Device *, XRT_CONSTELLATION_MAX_DEVICES> devices{};
	const uint32_t device_count = collect_devices_nearest_first(tracker, sample, devices);

	bool any_shallow_failed = false;
	const uint64_t slow_n = this->slow_samples++;
	const int64_t lost_every = debug_get_num_option_constellation_tracker_lost_search_every();

	for (int pass = 0; pass < 2; pass++) {
		for (uint32_t device_iter = 0; device_iter < device_count; device_iter++) {
			Device *device = devices[device_iter];

			// Device is not enabled.
			if (!device->enabled.load()) {
				continue;
			}
			// LEDs not synchronised to the exposures: a search can't find them, see is_led_synced.
			if (device->device->is_led_synced != NULL && !device->device->is_led_synced(device->device)) {
				if (pass == 0) {
					loss_note_unsynced(tracker, device, sample);
				}
				continue;
			}
			bool shallow = pass == 0;

			// Do a shallow search first go around
			correspondence_search_flags search_flags =
			    shallow ? CS_FLAG_SHALLOW_SEARCH : CS_FLAG_DEEP_SEARCH;

			search_flags = (correspondence_search_flags)(search_flags | CS_FLAG_STOP_FOR_STRONG_MATCH);

			DeviceState *device_state_ptr = sample.getDeviceState(device->id).value_or(nullptr);
			// If there was no device state in the sample, that means this device appeared after the
			// constellation tracker started this sample, so we need to fill out the device state here.
			if (device_state_ptr == nullptr) {
				device_state_ptr = &sample.putDeviceState(device->id);

				// we need to do a slow process for this device since it wasn't present in the fast
				// processing
				device_state_ptr->needs_slow_processing = true;
			}
			DeviceState &device_state = *device_state_ptr;

			if (!device_state.needs_slow_processing) {
				// we already did a fast process for this device and it succeeded, so there is no need
				// to do a slow search
				continue;
			}

			// Check if there's some global reason we should skip slow processing
			{
				std::lock_guard<os::Mutex> lock(device->data_lock);

				bool enable_slow_skip =
				    device->locked_data.last_known_pose.has_value() && // device has been seen
				    Txr_world_cam.has_value();                         // we have a pose

				if (enable_slow_skip) {
					const auto &last_known_pose = *device->locked_data.last_known_pose;

					time_duration_ns time_since_solve_ns =
					    sample.timestamp_ns - last_known_pose.timestamp_ns;

					if (time_since_solve_ns <
					    (U_TIME_1MS_IN_NS * debug_get_num_option_constellation_tracker_slow_skip_ms())) {
						// If the device has been seen in the last 150ms, don't try to brute
						// force search it, hope that it will be seen by a fast solve in that
						// time period.
						device_state.solve_type =
						    CONSTELLATION_SOLVE_TYPE_NO_SOLVE_FAST_SOLVED_RECENTLY;
						continue;
					} else if (debug_get_num_option_constellation_tracker_deep_delay_ms() > 0 &&
					           (time_since_solve_ns <
					                (U_TIME_1MS_IN_NS *
					                 debug_get_num_option_constellation_tracker_deep_delay_ms()) ||
					            this->shallow_searches_failed.load() < 10) &&
					           (search_flags & CS_FLAG_DEEP_SEARCH)) {
						// Don't do a deep search until a shallow search has failed for one full
						// second, or we've failed less than 10 shallow searches for any device.
						device_state.solve_type =
						    CONSTELLATION_SOLVE_TYPE_NO_SOLVE_DELAYED_DEEP;
						continue;
					}
				}
			}


			// A lost device: this camera searches for it only every lost_every-th sample, in turn with the others,
			// and not again in the same blobs (lost_search_blobs_same); the more searches it has failed, the less
			// often it searches (T_CONSTELLATION_LOST_BACKOFF_MAX_SHIFT), see the option's comment.
			LostSearchMemo &memo = this->lost_memo[(size_t)device->id % this->lost_memo.size()];
			{
				bool lost = true;
				{
					std::lock_guard<os::Mutex> lock(device->data_lock);
					if (device->locked_data.last_known_pose.has_value()) {
						const time_duration_ns since =
						    sample.timestamp_ns - device->locked_data.last_known_pose->timestamp_ns;
						lost = since >
						       (time_duration_ns)(U_TIME_1MS_IN_NS *
						                          debug_get_num_option_constellation_tracker_lost_ms());
					}
				}
				if (!lost) {
					memo.valid = false;
					memo.fail_streak = 0;
				} else {
					const int64_t backoff_max =
					    debug_get_num_option_constellation_tracker_lost_backoff_max_shift();
					const uint64_t shift = backoff_max > 0 ?
					                            std::min<uint64_t>(memo.fail_streak, (uint64_t)backoff_max) :
					                            0;
					const uint64_t eff_every = (uint64_t)lost_every << shift;
					if (eff_every > 1 &&
					    ((slow_n + this->index + (uint64_t)device->id) % eff_every) != 0) {
						device_state.solve_type = CONSTELLATION_SOLVE_TYPE_NO_SOLVE_DELAYED_DEEP;
						continue;
					}
					// An earlier sample's search (both passes of one sample are one search).
					const bool earlier = memo.valid && memo.timestamp_ns != sample.timestamp_ns;
					if (earlier && sample.timestamp_ns - memo.timestamp_ns < kLostSameRecheckNs &&
					    lost_search_blobs_same(memo.blobs, sample.blobs, sample.blob_count)) {
						device_state.solve_type = CONSTELLATION_SOLVE_TYPE_NO_SOLVE_DELAYED_DEEP;
						continue;
					}
					if (!memo.valid || memo.timestamp_ns != sample.timestamp_ns) {
						memo.valid = true;
						memo.timestamp_ns = sample.timestamp_ns;
						lost_search_blobs_keep(memo.blobs, sample.blobs, sample.blob_count);
					}
				}
			}

			xrt_pose Tcv_cam_device = XRT_POSE_IDENTITY;
			if (device_state.Txr_world_device_prior.has_value() && Txr_world_cam.has_value()) {
				xrt_pose Txr_cam_world;
				math_pose_invert(&Txr_world_cam.value(), &Txr_cam_world);

				xrt_pose Txr_cam_device;
				math_pose_transform(&Txr_cam_world, &device_state.Txr_world_device_prior.value(),
				                    &Txr_cam_device);

				math_pose_convert_from_opencv(&Txr_cam_device, &Tcv_cam_device);

				search_flags = (correspondence_search_flags)(search_flags | CS_FLAG_HAVE_POSE_PRIOR);
			}

			/*
			 * Gravity reaches the search as the IMU's up below (gravity_gate_deg). The search's older gravity check
			 * (CS_FLAG_MATCH_GRAVITY) needed a gravity error under 25 deg the tracker never had (it stayed at
			 * MIN_ROT_ERROR, 30 deg), so it never ran: not set anymore, and its inputs are placeholders.
			 */
			const xrt_vec3 cv_camera_gravity_vector = {0.0, 1.0, 0.0};

			/*
			 * The device IMU's up, for the search's own check of every candidate (see correspondence_search.c):
			 * needs the camera's pose for its up direction, and works without a pose prior.
			 */
			xrt_vec3 imu_up_in_device, up_in_camera = {0, 1, 0};
			bool have_imu_up = false;
			xrt_quat q_imu;
			bool up_known = false;
			if (tracker->gravity_gate_deg > 0.0f && Txr_world_cam.has_value() &&
			    device->device->get_imu_orientation != NULL &&
			    device->device->get_imu_orientation(device->device, sample.timestamp_ns, &q_imu, &up_known) &&
			    up_known) {
				xrt_pose Tcv_world_cam;
				math_pose_convert_from_opencv(&Txr_world_cam.value(), &Tcv_world_cam);
				get_pose_gravity_vector(Tcv_world_cam, up_in_camera);
				imu_up_in_device = device->imuUpInDevice(q_imu);
				have_imu_up = true;
			}

			pose_metrics score;
			diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::slow_searches);
			bool found_pose = correspondence_search_find_one_pose( //
			    data.cs,                                           //
			    device->search_model,                              //
			    search_flags,                                      //
			    &Tcv_cam_device,                                   //
			    &device->prior_pos_error,                          //
			    &device->prior_rot_error,                          //
			    &cv_camera_gravity_vector,                         //
			    (float)M_PI,                                       //
			    have_imu_up ? &imu_up_in_device : NULL,            //
			    have_imu_up ? &up_in_camera : NULL,                //
			    DEG_TO_RAD(tracker->gravity_gate_deg),             //
			    &score);                                           //
			if (!found_pose) {
				memo.fail_streak++;
				loss_note_search(tracker, device, this->index, sample, data.cs,
				                 (search_flags & CS_FLAG_HAVE_POSE_PRIOR) != 0);
			}
			if (found_pose) {
				memo.fail_streak = 0;
				diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::slow_found);
				if (data.cs->diag.unique_accepted > 0) {
					diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::slow_unique);
				}
				const auto solve_type = shallow ? CONSTELLATION_SOLVE_TYPE_SHALLOW_CORRESPONDENCE_SEARCH
				                                : CONSTELLATION_SOLVE_TYPE_DEEP_CORRESPONDENCE_SEARCH;

				this->pushPose(     //
				    sample,         //
				    device_state,   //
				    device,         //
				    score,          //
				    Tcv_cam_device, //
				    false,          // was_optimized
				    solve_type);    //

				// We found a pose for this device in this sample
				device_state.needs_slow_processing = false;
			} else {
				CT_TRACE(tracker, "Camera %p slow processing for device %d failed to find a pose",
				         (void *)this, device->id);

				if (shallow) {
					any_shallow_failed = true;
				}

				// No solve was found. May get overwritten by the next iteration
				device_state.solve_type = CONSTELLATION_SOLVE_TYPE_NO_SOLVE;
			}
		}
	}

	if (any_shallow_failed) {
		this->shallow_searches_failed.fetch_add(1);
	} else {
		this->shallow_searches_failed.store(0);
	}

	for (uint32_t i = 0; i < sample.device_count; i++) {
		auto &device = sample.device_states[i];

		device.needs_slow_processing = false;
	}

	this->debugScribbleSample(sample, false);

	this->handleStepComplete(sample);

	sample.slow_duration_ns = os_monotonic_get_ns() - process_start_ns;
	this->handleProcessingComplete(sample);
}

/*!
 * Lost for longer than this, a device's predicted rotation comes from its gyro since its last accepted pose (see
 * Camera::processSampleFast). Before it the fusion's is as good (1.3-1.8 deg median, p90 3.4-3.5, in the first 0.1 s
 * of losses in the replays) and carries the fast path from frame to frame.
 */
constexpr time_duration_ns kGyroRotationWhenLostNs = 100 * U_TIME_1MS_IN_NS;

bool
Camera::processSampleFast(CameraSample &sample)
{
	ConstellationTracker *tracker = this->tracker;

	CT_TRACE(tracker, "Starting fast processing for camera %p with %u blobs", (void *)this, sample.blob_count);
	const auto process_start_ns = os_monotonic_get_ns();

	std::shared_ptr<CameraMosaic> mosaic = this->mosaic.lock();
	U_ASSERT_WEAK_PTR_RET(mosaic,
	                      "Camera mosaic was destroyed while processing a sample, this should never happen since "
	                      "the mosaic owns the camera",
	                      false);

	auto Txr_world_cam = sample.Txr_world_cam;
	auto Tcv_world_cam = Txr_world_cam;
	auto Tcv_cam_world = Txr_world_cam;
	if (Txr_world_cam.has_value()) {
		math_pose_convert_from_opencv(&Txr_world_cam.value(), &Tcv_world_cam.value());
		math_pose_invert(&Tcv_world_cam.value(), &Tcv_cam_world.value());
	}

	std::shared_lock lock(tracker->device_lock);

	// Figure out where all the devices are first, so we can then sort it.
	for (std::unique_ptr<Device> &device : tracker->devices) {
		xrt_space_relation device_predicted_relation = XRT_SPACE_RELATION_ZERO; //< AKA "the prior"
		const bool joint_leads_flag = joint_leads(*device);
		const bool from_model =
		    joint_leads_flag && joint_relation(*device->joint, sample.timestamp_ns, device_predicted_relation);
		if (!from_model) {
			device->sensor_fusion->getKeyframeTrackedPose(sample.timestamp_ns, device_predicted_relation);
		}
		// Whatever produced it (joint model or fusion), bound the predicted speed to what a controller physically
		// reaches; this is the prior, the loss diagnostics and the blob-recovery gate's velocity.
		clampReportedVelocity(device_predicted_relation);
		dumpJointForBench(*device, sample.timestamp_ns, joint_leads_flag, from_model, device_predicted_relation);

		bool prior_pose_valid =
		    (device_predicted_relation.relation_flags &
		     (XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT)) ==
		    (XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT);

		/*
		 * While the device is lost, its rotation from its own gyro since the last accepted pose. The fusion's rotation,
		 * with no camera pose to hold it, wandered: replaying the 2026-11-19 recordings (grip emulation, 8 runs), it was
		 * 4.9 deg off (median) but 51.9 deg (p90) after 1-2 s lost, where the last pose turned by the controller's gyro
		 * (its 3DoF orientation) was 5.1 / 11.4 deg off; 0.3-1 s lost 5.1 / 16.1 against 4.4 / 12.2. The searches
		 * check candidates against this rotation (the multi-camera search's turn limit, the prior in the single-camera
		 * ones), so a wandered one turned down right poses and let wrong ones through.
		 */
		if (prior_pose_valid && device->device->get_imu_orientation != NULL && !from_model) {
			std::optional<DeviceLastPose> last;
			{
				std::lock_guard<os::Mutex> lock(device->data_lock);
				last = device->locked_data.last_known_pose;
			}
			xrt_quat q_then, q_now;
			bool up_then = false, up_now = false;
			if (last.has_value() && sample.timestamp_ns - last->timestamp_ns > kGyroRotationWhenLostNs &&
			    device->device->get_imu_orientation(device->device, last->timestamp_ns, &q_then, &up_then) &&
			    device->device->get_imu_orientation(device->device, sample.timestamp_ns, &q_now, &up_now)) {
				/*
				 * The device's turn since then, in its own frame, applied to the fusion's rotation at that pose (it
				 * had the camera poses up to there: within 3.4 deg p90 in the replays, where the single last pose,
				 * often a few-LED one when the device is being lost, put the 20:58 replay at 10-13 deg p90).
				 */
				xrt_space_relation then_rel = XRT_SPACE_RELATION_ZERO;
				device->sensor_fusion->getKeyframeTrackedPose(last->timestamp_ns, then_rel);
				const xrt_quat anchor = (then_rel.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) != 0
				                            ? then_rel.pose.orientation
				                            : last->Txr_world_device.orientation;
				xrt_quat inv_then, turn;
				math_quat_invert(&q_then, &inv_then);
				math_quat_rotate(&inv_then, &q_now, &turn);
				math_quat_rotate(&anchor, &turn, &device_predicted_relation.pose.orientation);
				math_quat_normalize(&device_predicted_relation.pose.orientation);
			}
		}

		std::optional<xrt_space_relation> Tcv_cam_device_predicted = std::nullopt; //< AKA "the prior"
		// Whether the prior pose is actually valid and we have a pose for the camera
		if (Tcv_cam_world.has_value() && prior_pose_valid) {
			xrt_space_relation Tcv_world_device_predicted = device_predicted_relation;
			math_space_relation_convert_from_opencv(&device_predicted_relation,
			                                        &Tcv_world_device_predicted);

			Tcv_cam_device_predicted.emplace(Tcv_world_device_predicted); // initialize it to a value
			math_pose_transform(&Tcv_cam_world.value(), &Tcv_world_device_predicted.pose,
			                    &Tcv_cam_device_predicted.value().pose);
			// @note technically we need to transform the velocities here but we aren't actually reading the
			//       values, just the magnitude rn so its fine.
		}

		auto &device_state = sample.putDeviceState(device->id);
		device_state.Txr_world_device_prior =
		    prior_pose_valid ? std::optional<xrt_pose>(device_predicted_relation.pose) : std::nullopt;
		device_state.Tcv_cam_device_predicted = Tcv_cam_device_predicted;
	}

	// Borrowed pointers, only valid while we hold the device lock taken above.
	std::array<Device *, XRT_CONSTELLATION_MAX_DEVICES> devices{};
	const uint32_t device_count = collect_devices_nearest_first(tracker, sample, devices);

	/*
	 * The devices the model over all cameras has: their blobs, around where it expects the LEDs, are theirs before
	 * another device is looked for, or a hidden one is found on the LEDs of the one that isn't.
	 */
	for (uint32_t i = 0; i < device_count; i++) {
		Device *device = devices[i];
		if (!device->enabled.load() || !device->joint || !device->joint->holds(sample.timestamp_ns)) {
			continue;
		}
		const auto &predicted = sample.getDeviceState(device->id).value()->Tcv_cam_device_predicted;
		pose_metrics_blob_match_info info;
		if (predicted.has_value() &&
		    pose_metrics_match_pose_to_blobs(&predicted->pose, sample.blobs, sample.blob_count,
		                                     &device->params.led_model, device->id, &this->model, &info)) {
			sample.markMatchingBlobs(tracker, device->params.led_model, device->id, info);
		}
	}

	bool need_slow_search = false;
	for (uint32_t device_iter = 0; device_iter < device_count; device_iter++) {
		Device *device = devices[device_iter];

		// Device is not enabled.
		if (!device->enabled.load()) {
			continue;
		}

		// The first pass above put a state in the sample for every device we are about to walk.
		DeviceState &device_state = *sample.getDeviceState(device->id).value();

		// The model over all cameras has it: the exposure goes there once every camera's view is in.
		if (device->joint && device->joint->holds(sample.timestamp_ns)) {
			continue;
		}

		const auto Tcv_cam_device_predicted = device_state.Tcv_cam_device_predicted; //< AKA "the prior"

		bool do_blob_recovery = true;
		if (Tcv_cam_device_predicted.has_value()) {
			// If the device is moving more than 5 meters per second, or it's rotating at more than one
			// rotation every second, then skip blob recovery, and also wipe associations, that's too fast
			// to keep sane blob associations.
			if (m_vec3_len(Tcv_cam_device_predicted->linear_velocity) > 5 ||
			    m_vec3_len(Tcv_cam_device_predicted->angular_velocity) >
			        DEG_TO_RAD(debug_get_float_option_constellation_tracker_blob_recovery_max_dps())) {
				do_blob_recovery = false;
			}
		}

		// if we have a valid prior pose, try to use it for fast matching
		if (Tcv_cam_device_predicted.has_value() &&                    //
		    this->tryDevicePose(device,                                //
		                        sample,                                //
		                        device_state,                          //
		                        false,                                 //
		                        std::nullopt,                          //
		                        Tcv_cam_device_predicted.value().pose, //
		                        CONSTELLATION_SOLVE_TYPE_PREDICTED_PRIOR)) {
			diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::fast_found);
			CT_DEBUG(tracker, "Fast processing for device %d succeeded with predicted pose", device->id);
			continue; // try the next device, we found a pose!
		}

		// Try to use blobs after we've checked the prior itself
		bool wipe_blob_associations = false;
		if (do_blob_recovery &&                       //
		    this->tryDeviceBlobRecovery(device,       //
		                                sample,       //
		                                device_state, //
		                                Tcv_cam_device_predicted)) {
			diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::fast_found);
			CT_DEBUG(tracker, "Fast processing for device %d succeeded with blob recovery", device->id);
			continue; // try the next device, we found a pose!
		} else {
			wipe_blob_associations = true;
		}

		if (debug_get_bool_option_constellation_tracker_prior_snap() && Tcv_cam_device_predicted.has_value() &&
		    this->tryDevicePriorSnap(device, sample, device_state, Tcv_cam_device_predicted.value())) {
			diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::fast_found);
			CT_DEBUG(tracker, "Fast processing for device %d succeeded with a prior snap", device->id);
			continue;
		}

		// Try to get a last known pose
		std::optional<xrt_pose> Tcv_cam_device_last_known = std::nullopt;
		{
			std::unique_lock<os::Mutex> lock(device->data_lock);

			const auto &last_known_pose = device->locked_data.last_known_pose;

			// If we know where the camera is, we found any pose, and that pose had a valid world-space
			// pose.
			if (last_known_pose.has_value() && Tcv_cam_world.has_value()) {
				xrt_pose Tcv_world_device;
				math_pose_convert_from_opencv(          //
				    &last_known_pose->Txr_world_device, //
				    &Tcv_world_device);                 //

				Tcv_cam_device_last_known = xrt_pose{};
				math_pose_transform(                     //
				    &Tcv_cam_world.value(),              //
				    &Tcv_world_device,                   //
				    &Tcv_cam_device_last_known.value()); //
			}
		}

		if (Tcv_cam_device_last_known.has_value() &&               //
		    this->tryDevicePose(device,                            //
		                        sample,                            //
		                        device_state,                      //
		                        true,                              //
		                        Tcv_cam_device_predicted,          //
		                        Tcv_cam_device_last_known.value(), //
		                        CONSTELLATION_SOLVE_TYPE_LAST_KNOWN_POSE)) {
			diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::fast_found);
			CT_DEBUG(tracker, "Fast processing for device %d succeeded with last known pose", device->id);

			continue; // try the next device, we found a pose!
		}

		if (wipe_blob_associations) {
			// Blob-based recovery failed, unmark all blobs for this device.
			for (uint32_t i = 0; i < sample.blob_count; i++) {
				t_blob &b = sample.blobs[i];
				if (b.matched_device_id == device->id) {
					b.matched_device_led_id = XRT_CONSTELLATION_INVALID_LED_ID;
					b.matched_device_id = XRT_CONSTELLATION_INVALID_DEVICE_ID;
				}
			}
		}

		/*
		 * The prior didn't match directly, but it's usually close: when the slow search found these, the prior was
		 * a median 5 deg / 2 cm off (12-25 px) at any speed (23:01 run replay). The slow search's prior-seeded
		 * shallow search finds them; doing it here doesn't wait for the slow thread, which drops frames when busy.
		 */
		if (debug_get_bool_option_constellation_tracker_fast_prior_search() && Tcv_cam_device_predicted.has_value()) {
			auto &cs = this->fast_processing_thread_data.cs;
			correspondence_search_set_blobs(cs, sample.blobs, sample.blob_count);
			cs->ranking_valid = sample.have_ranking;
			std::memcpy(cs->device_ids_by_distance, sample.device_ids_by_distance.data(),
			            sizeof(cs->device_ids_by_distance));
			xrt_pose Tcv_cam_device = Tcv_cam_device_predicted->pose;
			correspondence_search_flags flags = (correspondence_search_flags)(
			    CS_FLAG_SHALLOW_SEARCH | CS_FLAG_HAVE_POSE_PRIOR | CS_FLAG_STOP_FOR_STRONG_MATCH);
			const xrt_vec3 cv_gravity = {0.0, 1.0, 0.0}; // unused: see the slow search's note on gravity
			xrt_vec3 up_in_camera = {0, 1, 0}, imu_up_in_device = {0, 1, 0};
			bool have_imu_up = false;
			if (Tcv_world_cam.has_value()) {
				xrt_pose Tcv_world_cam_v = Tcv_world_cam.value();
				xrt_quat q_imu;
				bool up_known = false;
				if (tracker->gravity_gate_deg > 0.0f && device->device->get_imu_orientation != NULL &&
				    device->device->get_imu_orientation(device->device, sample.timestamp_ns, &q_imu, &up_known) &&
				    up_known) {
					get_pose_gravity_vector(Tcv_world_cam_v, up_in_camera);
					imu_up_in_device = device->imuUpInDevice(q_imu);
					have_imu_up = true;
				}
			}
			pose_metrics score;
			if (correspondence_search_find_one_pose(cs, device->search_model, flags, &Tcv_cam_device,
			                                        &device->prior_pos_error, &device->prior_rot_error,
			                                        &cv_gravity, (float)M_PI,
			                                        have_imu_up ? &imu_up_in_device : NULL,
			                                        have_imu_up ? &up_in_camera : NULL,
			                                        DEG_TO_RAD(tracker->gravity_gate_deg), &score)) {
				this->pushPose(sample, device_state, device, score, Tcv_cam_device, false,
				               CONSTELLATION_SOLVE_TYPE_SHALLOW_CORRESPONDENCE_SEARCH);
				if (device_state.found_pose.has_value()) {
					diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::fast_found);
					CT_DEBUG(tracker, "Fast processing for device %d succeeded with a prior-seeded search",
					         device->id);
					continue;
				}
			}
		}

		device_state.needs_slow_processing = true;

		need_slow_search = true;
	}

	if (debug_get_bool_option_constellation_tracker_multi_camera()) {
		tracker->multiCameraDeposit(this, sample);
	}

	this->debugScribbleSample(sample, true);

	// Only save samples on the fast processing thread, since the slow processing thread is *triggered* by the fast
	// processing thread.
	if (tracker->data_recorder) {
		tracker->data_recorder->recordSample(sample);
	}

	/*
	 * Handle any poses that this sample may now have, it's okay if this is called again in the slow thread, that's
	 * what @ref FoundDevicePose::handled is for.
	 */
	this->handleStepComplete(sample);

	sample.fast_duration_ns = os_monotonic_get_ns() - process_start_ns;
	if (!need_slow_search) {
		this->handleProcessingComplete(sample);
	}

	return need_slow_search;
}

void
Camera::pushPose(CameraSample &camera_sample,
                 DeviceState &device_state,
                 Device *device,
                 pose_metrics &score,
                 const xrt_pose &Tcv_cam_device_initial,
                 bool was_optimized,
                 t_constellation_tracker_trace_log_solve_type solve_type)
{
	// We should never find two poses for the same device in a single frame
	assert(device_state.found_pose.has_value() == false);

	ConstellationTracker *tracker = this->tracker;

	uint32_t blobs_marked_before_update = num_blobs_for_device(camera_sample, device->id);

	// Diagnostics: when the slow search had to find it, how far off was the prior the fast path tried?
	if ((solve_type == CONSTELLATION_SOLVE_TYPE_SHALLOW_CORRESPONDENCE_SEARCH ||
	     solve_type == CONSTELLATION_SOLVE_TYPE_DEEP_CORRESPONDENCE_SEARCH) &&
	    device_state.Tcv_cam_device_predicted.has_value()) {
		const xrt_pose &pr = device_state.Tcv_cam_device_predicted->pose;
		xrt_quat inv, dq;
		math_quat_invert(&pr.orientation, &inv);
		math_quat_rotate(&inv, &Tcv_cam_device_initial.orientation, &dq);
		float rot_deg = RAD_TO_DEG(2.0f * acosf(fminf(1.0f, fabsf(dq.w))));
		xrt_vec3 d = Tcv_cam_device_initial.position;
		math_vec3_subtract(&pr.position, &d);
		// Image shift of the device centre between prior and solve, in focal lengths (x by f for pixels).
		float z = fmaxf(0.05f, Tcv_cam_device_initial.position.z);
		float shift = sqrtf((pr.position.x / fmaxf(0.05f, pr.position.z) - Tcv_cam_device_initial.position.x / z) *
		                        (pr.position.x / fmaxf(0.05f, pr.position.z) - Tcv_cam_device_initial.position.x / z) +
		                    (pr.position.y / fmaxf(0.05f, pr.position.z) - Tcv_cam_device_initial.position.y / z) *
		                        (pr.position.y / fmaxf(0.05f, pr.position.z) - Tcv_cam_device_initial.position.y / z));
		CT_DEBUG(tracker,
		         "Prior vs slow solve for device %d: rot %.1f deg, pos %.3f m, image shift %.3f, prior speed %.2f m/s "
		         "%.0f deg/s",
		         device->id, rot_deg, m_vec3_len(d), shift,
		         m_vec3_len(device_state.Tcv_cam_device_predicted->linear_velocity),
		         RAD_TO_DEG(m_vec3_len(device_state.Tcv_cam_device_predicted->angular_velocity)));
	}

	// Match visible blobs to the pose we found
	pose_metrics_blob_match_info blob_match_info;
	pose_metrics_match_pose_to_blobs_ranked(&Tcv_cam_device_initial, camera_sample.blobs, camera_sample.blob_count,
	                                 &device->params.led_model, device->id, camera_sample.nearRanking(), &this->model, &blob_match_info);

	// Mark all the new blobs using the match info
	camera_sample.markMatchingBlobs(tracker, device->params.led_model, device->id, blob_match_info);

	xrt_pose Tcv_cam_device = Tcv_cam_device_initial;

	// Only do an optimization if we haven't already optimized, or we marked new blobs.
	// This prevents us from optimizing a pose multiple times in a single frame.
	if (!was_optimized || num_blobs_for_device(camera_sample, device->id) > blobs_marked_before_update) {
		// Try to optimize the pose again, unmarking outliers
		xrt_pose Tcv_cam_device_optimized;
		bool success = optimizePose(   //
		    tracker->log_level,        //
		    tracker->deterministic,    //
		    this->model,               //
		    Tcv_cam_device,            //
		    camera_sample.blobs,       //
		    camera_sample.blob_count,  //
		    &device->params.led_model, //
		    device->id,                //
		    Tcv_cam_device_optimized); //

		if (!success) {
			diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::refine_failed);
			CT_DEBUG(tracker,
			         "Camera %d (group %d) RANSAC-PnP refinement for device %d from %u "
			         "blobs failed",
			         0, 0, device->id, camera_sample.blob_count);
		} else {
			Tcv_cam_device = Tcv_cam_device_optimized;

			CT_DEBUG(tracker,
			         "Camera %d (group %d) RANSAC-PnP refinement for device %d from %u "
			         "blobs. Produced pose %f,%f,%f,%f pos %f,%f,%f",
			         0, 0, device->id, camera_sample.blob_count, Tcv_cam_device.orientation.x,
			         Tcv_cam_device.orientation.y, Tcv_cam_device.orientation.z,
			         Tcv_cam_device.orientation.w, Tcv_cam_device.position.x, Tcv_cam_device.position.y,
			         Tcv_cam_device.position.z);

			// Now that we've optimized the pose, we gotta update the match info
			pose_metrics_match_pose_to_blobs_ranked(&Tcv_cam_device, camera_sample.blobs, camera_sample.blob_count,
			                                 &device->params.led_model, device->id, camera_sample.nearRanking(), &this->model,
			                                 &blob_match_info);

			// Unmark any other blobs
			camera_sample.markMatchingBlobs(tracker, device->params.led_model, device->id, blob_match_info);
		}

		// If after RANSAC and optimization no blobs remain, skip, so that we aren't putting an invalid pose
		// into the fusion/latest field.
		if (num_blobs_for_device(camera_sample, device->id) == 0) {
			device_state.solve_type = CONSTELLATION_SOLVE_NO_BLOBS_AFTER_RANSAC;
			return;
		}

		// We need to re-evaluate the pose after optimization, since the reprojection error may have changed.
		pose_metrics_evaluate_pose_ranked(    //
		    &score,                    //
		    &Tcv_cam_device,           //
		    camera_sample.blobs,       //
		    camera_sample.blob_count,  //
		    &device->params.led_model, //
		    device->id, camera_sample.nearRanking(),                //
		    &this->model,              //
		    NULL);                     //
	}

	// Move to OpenXR space
	xrt_pose Txr_cam_device;
	math_pose_convert_from_opencv(&Tcv_cam_device, &Txr_cam_device);

	CT_DEBUG(tracker, "Pose: orient %f %f %f %f pos %f %f %f", Txr_cam_device.orientation.x,
	         Txr_cam_device.orientation.y, Txr_cam_device.orientation.z, Txr_cam_device.orientation.w,
	         Txr_cam_device.position.x, Txr_cam_device.position.y, Txr_cam_device.position.z);

	std::shared_ptr<CameraMosaic> mosaic = this->mosaic.lock();
	U_ASSERT_WEAK_PTR_RET(mosaic,
	                      "Camera mosaic was destroyed while processing a sample, this should never happen since "
	                      "the mosaic owns the camera");

	float average_brightness = 0.0f;
	uint32_t used_blobs = 0;
	for (uint32_t i = 0; i < camera_sample.blob_count; i++) {
		struct t_blob &b = camera_sample.blobs[i];
		if (b.matched_device_id == device->id) {
			average_brightness += b.brightness;
			used_blobs++;
		}
	}
	if (used_blobs > 0) {
		average_brightness /= used_blobs;
	}

	// Mark that we found a pose
	device_state.found_pose = {
	    .Tcv_cam_device = Tcv_cam_device,
	    .average_blob_brightness = average_brightness,
	};
	device_state.solve_type = solve_type;

	auto Txr_world_cam = camera_sample.Txr_world_cam;

	std::optional<xrt_pose> Txr_world_device = Txr_world_cam;
	if (Txr_world_cam.has_value()) {
		math_pose_transform(&Txr_world_cam.value(), &Txr_cam_device, &Txr_world_device.value());
	}

	/*
	 * Gravity gate: a correspondence off by one step of a symmetric LED pattern still fits the blobs well, but the
	 * pose is rotated by that step. On PS VR2 (01:05 run) such solves were off from the controller's own IMU up
	 * direction by 50-70 deg, every one of a controller's > 10cm position jumps coincided with one, and they made up
	 * half of one controller's solves, while correct ones agreed to a median 5-6 deg with almost nothing between 20
	 * and 50. The IMU up is independent of the optical solution, so reject such a pose before it reaches the fusion
	 * and the next frame's prior. Replayed on that run with a 35 deg gate: > 10cm consecutive jumps 53.6% -> 0.3%.
	 */
	if (Txr_world_device.has_value() &&
	    !tracker->passesImuChecks(device, camera_sample.timestamp_ns, Txr_world_device.value().orientation)) {
		device_state.found_pose.reset();
		device_state.solve_type = CONSTELLATION_SOLVE_NO_BLOBS_AFTER_RANSAC;
		return;
	}

	t_constellation_tracker_sample_metrics metrics = {
	    .matched_blob_count = score.matched_blobs,
	    .visible_led_count = score.visible_leds,
	    .reprojection_error = score.matched_blobs > 0 ? sqrtf(score.reprojection_error / score.matched_blobs) : 0.0,
	};

	// Push the sample to the device
	t_constellation_tracker_sample sample = {
	    .timestamp_ns = camera_sample.timestamp_ns,
	    .sequence_id = camera_sample.sequence_id,
	    .has_world_pose = Txr_world_device.has_value(),
	    .world_pose = XRT_POSE_IDENTITY,
	    .mosaic_index = mosaic->index,
	    .camera_index = this->index,
	    .average_brightness = average_brightness,
	    .metrics = metrics,
	    .leds = {},
	};
	if (Txr_world_device.has_value()) {
		sample.world_pose = Txr_world_device.value();
	}

	for (int i = 0; i < blob_match_info.num_visible_leds; i++) {
		const auto &visible_led = blob_match_info.visible_leds[i];

		// Skip visible LEDs that have no matched blob
		if (visible_led.matched_blob == nullptr) {
			continue;
		}

		// Assert the IDs are valid indices into the array.
		assert(visible_led.led->id >= 0);
		assert((size_t)visible_led.led->id < ARRAY_SIZE(sample.leds));

		// Mark the LED as observed
		sample.leds[visible_led.led->id] = {
		    .observed = true,
		    .brightness = visible_led.matched_blob->brightness,
		    .greysum = visible_led.matched_blob->greysum,
		    .facing_dot = static_cast<float>(visible_led.facing_dot),
		};
	}

	// Push the sample now that the data is filled out.
	t_constellation_tracker_device_push_sample(device->device, &sample);

	if (Txr_world_device.has_value()) {
		std::unique_lock<os::Mutex> lock(device->data_lock);

		// If we already found a pose in the future, then don't mark blobs, since the device has definitely
		// moved.
		if (!device->locked_data.last_known_pose.has_value() ||
		    device->locked_data.last_known_pose->timestamp_ns <= camera_sample.timestamp_ns) {
			// Call back to the blobwatch to update the blobs for this device. Done after pose optimization
			// since the RANSAC process will unlabel any outliers.
			auto tbo = camera_sample.toBlobObservation();
			t_blobwatch_mark_blob_device(camera_sample.source, &tbo, device->id);

			device->locked_data.last_known_pose =
			    DeviceLastPose(Txr_world_device.value(), Tcv_cam_device, camera_sample.timestamp_ns);
		}
		if (device->joint && score.matched_blobs >= 5) {
			joint_start(tracker, *device, camera_sample.timestamp_ns, Txr_world_device.value());
		}
		joint_note_other_fix(*device, camera_sample.timestamp_ns);
		const bool fast = solve_type != CONSTELLATION_SOLVE_TYPE_SHALLOW_CORRESPONDENCE_SEARCH &&
		                  solve_type != CONSTELLATION_SOLVE_TYPE_DEEP_CORRESPONDENCE_SEARCH;
		loss_note_accepted(tracker, device, this->index, score, fast, camera_sample.timestamp_ns,
		                   fast ? "the per-camera tracking" : "the per-camera search");
	}
	if (Txr_world_device.has_value()) {
		fit_diag_maybe_sample(tracker, this->model, this->index, device, camera_sample, Tcv_cam_device);
	}

	diag_dev_inc(tracker, device->id, &TrackerDiag::Dev::accepted);
	CT_DEBUG(tracker, "Found pose for device %d", device->id);
}

/*
 *
 * CameraMosaic implementations
 *
 */

CameraMosaic::CameraMosaic(ConstellationTracker *tracker,
                           const t_constellation_tracker_camera_mosaic &mosaic_params,
                           uint32_t index)
    : index(index)
{
	this->tracking_origin = mosaic_params.tracking_origin;

	// NOTE: the stability of this vector is important since we're passing to C callbacks and APIs!
	this->cameras.reserve(mosaic_params.num_cameras);
}

std::optional<xrt_pose>
CameraMosaic::getTrackingOriginPose(timepoint_ns when_ns)
{
	if (this->tracking_origin) {
		xrt_space_relation relation;
		t_constellation_tracker_tracking_source_get_tracked_pose(this->tracking_origin, when_ns, &relation);

		// If the tracking source has a valid position, grab it
		if ((relation.relation_flags & XRT_SPACE_RELATION_POSITION_VALID_BIT) != 0 &&
		    (relation.relation_flags & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) != 0) {
			return relation.pose;
		} else {
			return std::nullopt;
		}
	}

	return std::optional<xrt_pose>(XRT_POSE_IDENTITY);
}

bool
ConstellationTracker::passesImuChecks(Device *device, int64_t timestamp_ns, const xrt_quat &Txr_world_device_orientation)
{
	xrt_quat q_imu;
	bool up_known = false;
	if (device->device->get_imu_orientation != NULL &&
	    device->device->get_imu_orientation(device->device, timestamp_ns, &q_imu, &up_known)) {
		const xrt_quat &q_opt = Txr_world_device_orientation;

		if (this->gravity_gate_deg > 0.0f && up_known) {
			xrt_vec3 world_up = XRT_VEC3_UNIT_Y, optical_up, imu_up;
			xrt_quat q_inv;
			math_quat_invert(&q_opt, &q_inv);
			math_quat_rotate_vec3(&q_inv, &world_up, &optical_up);
			imu_up = device->imuUpInDevice(q_imu);
			float angle_deg = RAD_TO_DEG(acosf(CLAMP(m_vec3_dot(optical_up, imu_up), -1.0f, 1.0f)));
			if (angle_deg > this->gravity_gate_deg) {
				diag_dev_inc(this, device->id, &TrackerDiag::Dev::rejected_up);
				CT_DEBUG(this,
				         "Rejecting pose for device %d: up direction %.1f deg from its IMU (gate %.1f deg)",
				         device->id, angle_deg, this->gravity_gate_deg);
				return false;
			}
		}

		/*
		 * Gyro gate: a flip about the vertical axis keeps the up direction, so compare the rotation since the last
		 * accepted pose with the IMU's over the same time (body frame, so the IMU's arbitrary yaw cancels). On the
		 * 01:05 run, consecutive accepted solves agreed with the IMU to a median 0.4-0.6 deg (p95 < 2.5), the flips
		 * the gravity gate misses were off by a ring step (60-72 deg); replayed, a 15 deg gate left 0 flips. Over
		 * more than 0.25s the reference is too old to compare. After 5 rejections in a row the new pose becomes the
		 * reference, so a reference that was itself a missed flip can't lock the device out (never needed in the
		 * replay).
		 */
		if (this->gyro_gate_deg > 0.0f) {
			std::lock_guard<std::mutex> guard(device->gyro_gate_lock);
			bool reject = false;
			if (device->gyro_ref_valid && timestamp_ns > device->gyro_ref_ts &&
			    timestamp_ns - device->gyro_ref_ts < 250 * U_TIME_1MS_IN_NS) {
				xrt_quat inv_ref, d_opt, d_imu, d_imu_inv, err;
				math_quat_invert(&device->gyro_ref_optical, &inv_ref);
				math_quat_rotate(&inv_ref, &q_opt, &d_opt);
				math_quat_invert(&device->gyro_ref_imu, &inv_ref);
				math_quat_rotate(&inv_ref, &q_imu, &d_imu);
				math_quat_invert(&d_imu, &d_imu_inv);
				math_quat_rotate(&d_imu_inv, &d_opt, &err);
				float err_deg = RAD_TO_DEG(2.0f * acosf(CLAMP(fabsf(err.w), 0.0f, 1.0f)));
				if (err_deg > this->gyro_gate_deg) {
					if (++device->gyro_rejects_in_a_row < 5) {
						reject = true;
						diag_dev_inc(this, device->id, &TrackerDiag::Dev::rejected_gyro);
						CT_DEBUG(this,
						         "Rejecting pose for device %d: rotated %.1f deg differently from its "
						         "IMU since the last accepted pose (gate %.1f deg)",
						         device->id, err_deg, this->gyro_gate_deg);
					} else {
						CT_DEBUG(this,
						         "Device %d: %u poses in a row disagree with the gyro reference, taking "
						         "the new one as the reference",
						         device->id, device->gyro_rejects_in_a_row);
					}
				}
			}
			if (reject) {
				return false;
			}
			device->gyro_rejects_in_a_row = 0;
			device->gyro_ref_valid = true;
			device->gyro_ref_ts = timestamp_ns;
			device->gyro_ref_optical = q_opt;
			device->gyro_ref_imu = q_imu;
		}
	}

	// Compute the metrics
	return true;
}

/*
 *
 * Multi-camera solve
 *
 */

namespace {

/*
 * The multi-camera solve's acceptance (px). Matches over kMultiCameraOutlierPx after the second solve are dropped;
 * what's left must fit to kMultiCameraMaxRmsPx RMS (the single-camera "good" match is 1.4-1.7 px RMS, the cameras'
 * relative poses add their own error here) with none over kMultiCameraMaxResidualPx.
 */
constexpr float kMultiCameraOutlierPx = 3.0f;
constexpr float kMultiCameraMaxResidualPx = 5.0f;
constexpr float kMultiCameraMaxRmsPx = 2.0f;
/*
 * An exposure is solved once every camera of the mosaic has added its view, or, when one hasn't (a busy camera thread
 * drops frames: in the 2026-11-19 21:18 replay 284 exposures had only 1-3 of 4 cameras, mostly 3), with the cameras
 * that did once an exposure this much newer has arrived (two frames at 60 Hz).
 */
constexpr int64_t kMultiCameraWaitNs = 33 * U_TIME_1MS_IN_NS;
//! Exposures already solved, per tracker: a late camera's view of one of them is dropped.
constexpr size_t kMultiCameraSolvedHistory = 16;

struct MultiCameraMatch
{
	int blob;
	int led;
	float dist;
};

/*!
 * The device's LEDs visible from one camera at @p Tcv_cam_device, each paired with the nearest free blob (not
 * another device's) within max(@p tol_min, @p tol_scale x the LED's size), one blob per LED and one LED per blob.
 */
void
multi_camera_match(Camera *camera,
                   std::vector<t_blob> &blobs,
                   Device *device,
                   const xrt_pose &Tcv_cam_device,
                   float tol_scale,
                   float tol_min,
                   std::vector<MultiCameraMatch> &out)
{
	out.clear();
	pose_metrics_blob_match_info info;
	pose_metrics_match_pose_to_blobs(&Tcv_cam_device, blobs.data(), (int)blobs.size(), &device->params.led_model,
	                                 device->id, &camera->model, &info);
	std::vector<MultiCameraMatch> all;
	for (int l = 0; l < info.num_visible_leds; l++) {
		const auto &v = info.visible_leds[l];
		const float r = (float)v.led_radius_px_undistorted;
		const float tol = fmaxf(tol_min, tol_scale * r);
		for (size_t b = 0; b < blobs.size(); b++) {
			const t_blob &blob = blobs[b];
			if (blob.matched_device_id != XRT_CONSTELLATION_INVALID_DEVICE_ID && blob.matched_device_id != device->id) {
				continue;
			}
			// A blob much larger than the LED is something else (as find_best_matching_led).
			if (blob.size.x > r * 4 || blob.size.y > r * 4) {
				continue;
			}
			const float dx = blob.center_undistorted.x - v.pos_px_undistorted.x;
			const float dy = blob.center_undistorted.y - v.pos_px_undistorted.y;
			const float d = sqrtf(dx * dx + dy * dy);
			if (d <= tol) {
				all.push_back({(int)b, (int)(v.led - device->params.led_model.leds), d});
			}
		}
	}
	std::sort(all.begin(), all.end(), [](const MultiCameraMatch &a, const MultiCameraMatch &b) { return a.dist < b.dist; });
	std::vector<bool> blob_used(blobs.size(), false);
	std::vector<bool> led_used(device->params.led_model.led_count, false);
	for (const auto &m : all) {
		if (blob_used[m.blob] || led_used[m.led]) {
			continue;
		}
		blob_used[m.blob] = true;
		led_used[m.led] = true;
		out.push_back(m);
	}
}

/*
 * The multi-camera search (multi_camera_search), for a device the prediction can't place: replaying the 2026-11-19
 * 21:18 run with each camera left 3 of the right controller's LEDs, the prediction had drifted a median 1.7 m (p90
 * 7 m) from the controller when it matched none of its LEDs (1018 of 1306 failed solves); once one exposure was missed
 * the solve from the prediction never caught up. The search instead takes 3 free blobs near each other in one camera,
 * solves the pose for every LED triplet that could be them (P3P, as the single-camera search does with a 4th LED to
 * check), and keeps the poses whose other LEDs land on blobs of the other cameras.
 */
//! Cameras with more free blobs than this aren't used as the anchor (the search grows with the blobs' cube).
constexpr size_t kMultiCameraSearchMaxBlobs = 12;
/*
 * Each anchor blob is tried with pairs of its nearest free blobs, and each LED with pairs of its nearest LEDs (the
 * LEDs a camera sees together are neighbours on the ring). Replayed, 3 and 4 tracked as many frames in the emulated
 * grip as 4 and 5 (8 cases, -4 to +32 frames each) for about a third of the P3P solves: the 21:18 run's slowest
 * frames were 13 ms with 4 and 5, 4 ms with 3 and 4 (4.3 ms before the search).
 */
constexpr int kMultiCameraSearchBlobNeighbours = 3;
constexpr int kMultiCameraSearchLedNeighbours = 4;
/*
 * A pose from the search needs this many matched LEDs, this many of them in other cameras than the anchor: the anchor's
 * 3 fit any P3P solution exactly, so only the others check it. 5 LEDs are a weaker fit than 6 or more, see
 * kMultiCameraSearchMaxTurnFewDeg.
 */
constexpr int kMultiCameraSearchMinLeds = 5;
constexpr int kMultiCameraSearchMinOtherLeds = 2;
//! Two of the search's poses closer than this are the same pose; a different one with as many LEDs makes it ambiguous.
constexpr float kMultiCameraSearchSamePoseM = 0.03f;
constexpr float kMultiCameraSearchSamePoseDeg = 10.0f;
//! How many of the search's best distinct candidates are refined (see ConstellationTracker::multiCameraSolve).
constexpr size_t kMultiCameraSearchRefine = 4;
/*
 * A pose from the search must turn no more than this from the prediction's orientation. While the device is lost
 * that orientation comes from its gyro (kGyroRotationWhenLostNs): in the replays with the right gravity it was 2.8 deg
 * off (median), p90 8.8, p99 17 deg after 0.1 s lost. Searched poses (limits lifted, 8 grip runs) that turned 30-45 deg
 * from it were wrong in 11 of 24; a wrong lock in the 20:58 replay started from poses turned 36-38 deg from a
 * prediction 2 deg off the true orientation (the accelerometer agreed with the reference, 1.8 deg, not with them,
 * 7.9). The left and right controllers' LEDs are mirror images and the ring repeats, so a well fitting pose can be
 * the device turned. 25 deg covers the gyro's p99 plus the searched pose's own error.
 */
constexpr float kMultiCameraSearchMaxTurnDeg = 25.0f;
/*
 * ... and with only kMultiCameraSearchMinLeds LEDs, no more than this: 5-LED poses are a weaker fit (limits lifted:
 * 0 of 26 wrong within 10 deg, 2 of 8 at 10-20, 12 of 13 beyond 20). Within 10 deg turned down a right one turned
 * 17.7 deg from a 9-deg-off prediction, and the controller stayed lost: 240 right poses fewer (21:18 replay).
 */
constexpr float kMultiCameraSearchMaxTurnFewDeg = 20.0f;
/*
 * The search's cost, from the prediction's orientation (the search runs only with one): in the 21:18 replay one
 * exposure took up to 77,000 P3P solves (17 LEDs, 7-12 free blobs per camera), 20-40 ms. An LED can only be one of the
 * anchor's blobs if it faces that blob's ray at a pose within kMultiCameraSearchMaxTurnDeg of the prediction: its
 * normal within 90 deg (the P3P facing check) + that of the ray at the prediction's orientation. And a P3P candidate
 * further than kMultiCameraSearchMaxTurnDeg + kMultiCameraSearchTurnSlackDeg from it isn't checked further: 3 close
 * LEDs give a rough orientation, which the refinement corrects.
 */
constexpr float kMultiCameraSearchTurnSlackDeg = 30.0f;
/*
 * The search stops at a candidate this strong (as the single-camera search stops at a strong match): with many of the
 * device's own LEDs free every triplet of them gives a good candidate, and the slowest searches in the 21:18 replay
 * were those, 10-20 ms. No wrong pose there matched 8 LEDs or more — but in 2026-12-13's 215431 clutter, wrong
 * 10+-LED ring steps did match, and stopping at them cut the search short of the true pose 70 times in one replay
 * (see the stop's check); the stop now also requires the candidate to be near the prediction's orientation.
 */
constexpr int kMultiCameraSearchStrongLeds = 10;
constexpr int kMultiCameraSearchStrongOtherLeds = 4;

struct MultiCameraHypothesis
{
	xrt_pose Tcv_world_device;
	int leds;
	int other_leds;
	float sq;
};

bool
multi_camera_same_pose(const xrt_pose &a, const xrt_pose &b)
{
	xrt_vec3 d = a.position;
	math_vec3_subtract(&b.position, &d);
	const float dot = fabsf(a.orientation.x * b.orientation.x + a.orientation.y * b.orientation.y +
	                        a.orientation.z * b.orientation.z + a.orientation.w * b.orientation.w);
	return m_vec3_len(d) < kMultiCameraSearchSamePoseM &&
	       RAD_TO_DEG(2.0f * acosf(fminf(1.0f, dot))) < kMultiCameraSearchSamePoseDeg;
}

/*!
 * Searches @p device's pose (world -> device, OpenCV axes) in one exposure's cameras without a prediction: @p out gets
 * the distinct candidate poses, most matched LEDs first. With @p imu_up_in_device, candidates whose up disagrees with
 * the IMU's by more than @p up_tol_rad are skipped (as in the single-camera search). The prediction
 * @p Tcv_world_device_prior is used only for its orientation, see kMultiCameraSearchMaxTurnDeg.
 */
bool
multi_camera_search(std::vector<MultiCameraEntry> &entries,
                    const std::vector<xrt_pose> &Tcv_cam_world,
                    Device *device,
                    const xrt_pose &Tcv_world_device_prior,
                    const xrt_vec3 *imu_up_in_device,
                    float up_tol_rad,
                    std::vector<MultiCameraHypothesis> &out,
                    uint32_t &out_candidates,
                    const char *&out_why)
{
	out_why = "";
	out.clear();
	const size_t ncam = entries.size();
	const t_constellation_search_model *model = device->search_model;
	out_candidates = 0;
	if (model == nullptr) {
		out_why = "no search model";
		return false;
	}

	// Free blobs per camera: not another device's.
	std::vector<std::vector<int>> free_blobs(ncam);
	size_t cams_with_blobs = 0;
	for (size_t c = 0; c < ncam; c++) {
		for (size_t b = 0; b < entries[c].blobs.size(); b++) {
			const t_blob &blob = entries[c].blobs[b];
			if (blob.matched_device_id == XRT_CONSTELLATION_INVALID_DEVICE_ID || blob.matched_device_id == device->id) {
				free_blobs[c].push_back((int)b);
			}
		}
		cams_with_blobs += free_blobs[c].empty() ? 0 : 1;
	}
	if (cams_with_blobs < 2) {
		out_why = "free blobs on fewer than 2 cameras";
		return false;
	}

	std::vector<xrt_pose> Tcv_world_cam(ncam);
	std::vector<xrt_vec3> up_in_camera(ncam);
	for (size_t c = 0; c < ncam; c++) {
		math_pose_invert(&Tcv_cam_world[c], &Tcv_world_cam[c]);
		get_pose_gravity_vector(Tcv_world_cam[c], up_in_camera[c]);
	}
	const float up_cos = cosf(up_tol_rad);

	std::vector<MultiCameraHypothesis> found; // one per distinct pose
	std::vector<MultiCameraMatch> m;

	/*
	 * The pre-check of a candidate against the other cameras (see below): per camera, anchor camera -> camera, the
	 * free blobs' normalized positions, and the tolerance's bounds.
	 */
	struct PreCam
	{
		size_t c;
		xrt_matrix_3x3 M;
		xrt_vec3 t;
		float min_f, max_f;
		std::vector<xrt_vec2> blobs;
	};
	const t_constellation_tracker_led_model &leds = device->params.led_model;
	std::vector<xrt_vec3> led_cam(leds.led_count), normal_cam(leds.led_count);

	const float facing_cos = cosf(DEG_TO_RAD(90.0f + kMultiCameraSearchMaxTurnDeg));
	const double turn_cos =
	    cos(DEG_TO_RAD((double)(kMultiCameraSearchMaxTurnDeg + kMultiCameraSearchTurnSlackDeg)));

	bool strong = false;
	for (size_t a = 0; a < ncam && !strong; a++) {
		const std::vector<int> &fa = free_blobs[a];
		if (fa.size() < 3 || fa.size() > kMultiCameraSearchMaxBlobs) {
			continue;
		}
		// The prediction's orientation in this camera (device -> camera), and which LED can be which blob.
		xrt_quat q_prior_a;
		math_quat_rotate(&Tcv_cam_world[a].orientation, &Tcv_world_device_prior.orientation, &q_prior_a);
		xrt_matrix_3x3 R0;
		math_matrix_3x3_from_quat(&q_prior_a, &R0);
		std::vector<std::vector<bool>> can_be(entries[a].blobs.size(), std::vector<bool>(leds.led_count, false));
		for (int b : fa) {
			const t_blob &blob = entries[a].blobs[b];
			xrt_vec3 ray = {blob.center_homogenized.x, blob.center_homogenized.y, blob.center_homogenized.z};
			math_vec3_normalize(&ray);
			for (uint32_t li = 0; li < leds.led_count; li++) {
				xrt_vec3 n;
				math_matrix_3x3_transform_vec3(&R0, &leds.leds[li].normal, &n);
				can_be[b][li] = -m_vec3_dot(n, ray) >= facing_cos;
			}
		}
		/*
		 * Correspondence triplets already solved: the same 3 blob <-> LED pairs come up once per blob as the anchor
		 * when each of them has the others among its nearest (about 3 in 10 of all solves in the 21:18 replay).
		 */
		std::unordered_set<uint64_t> tried;
		tried.reserve(4096);
		std::vector<PreCam> pre;
		for (size_t c = 0; c < ncam; c++) {
			if (c == a || free_blobs[c].empty()) {
				continue;
			}
			PreCam pc;
			pc.c = c;
			xrt_matrix_3x3 r_cw, r_wa;
			math_matrix_3x3_from_quat(&Tcv_cam_world[c].orientation, &r_cw);
			math_matrix_3x3_from_quat(&Tcv_world_cam[a].orientation, &r_wa);
			math_matrix_3x3_multiply(&r_cw, &r_wa, &pc.M);
			math_matrix_3x3_transform_vec3(&r_cw, &Tcv_world_cam[a].position, &pc.t);
			math_vec3_accum(&Tcv_cam_world[c].position, &pc.t);
			const t_camera_model_params &pin = entries[c].camera->model.calib_pinhole;
			pc.min_f = fminf(pin.fx, pin.fy);
			pc.max_f = fmaxf(pin.fx, pin.fy);
			for (int b : free_blobs[c]) {
				const t_blob &blob = entries[c].blobs[b];
				pc.blobs.push_back({blob.center_homogenized.x / blob.center_homogenized.z,
				                    blob.center_homogenized.y / blob.center_homogenized.z});
			}
			pre.push_back(std::move(pc));
		}
		for (size_t i = 0; i < fa.size() && !strong; i++) {
			const t_blob &bi = entries[a].blobs[fa[i]];
			// Its nearest free blobs.
			std::vector<std::pair<float, int>> near;
			for (size_t j = 0; j < fa.size(); j++) {
				if (j == i) {
					continue;
				}
				const t_blob &bj = entries[a].blobs[fa[j]];
				const float dx = bj.center_undistorted.x - bi.center_undistorted.x;
				const float dy = bj.center_undistorted.y - bi.center_undistorted.y;
				near.push_back({dx * dx + dy * dy, fa[j]});
			}
			std::sort(near.begin(), near.end());
			const int nn = std::min<int>((int)near.size(), kMultiCameraSearchBlobNeighbours);
			for (int j = 0; j < nn && !strong; j++) {
				for (int k = j + 1; k < nn && !strong; k++) {
					const t_blob &bj = entries[a].blobs[near[j].second];
					const t_blob &bk = entries[a].blobs[near[k].second];
					const double y[3][3] = {
					    {bi.center_homogenized.x, bi.center_homogenized.y, bi.center_homogenized.z},
					    {bj.center_homogenized.x, bj.center_homogenized.y, bj.center_homogenized.z},
					    {bk.center_homogenized.x, bk.center_homogenized.y, bk.center_homogenized.z},
					};
					for (int l = 0; l < model->num_points && !strong; l++) {
						const t_constellation_search_led_candidate *cand = model->points[l];
						const int ln = std::min<int>(cand->num_neighbours, kMultiCameraSearchLedNeighbours);
						for (int p = 0; p < ln && !strong; p++) {
							for (int q = 0; q < ln && !strong; q++) {
								if (p == q) {
									continue;
								}
								const t_constellation_tracker_led *L[3] = {cand->led, cand->neighbours[p],
								                                           cand->neighbours[q]};
								if (!can_be[fa[i]][L[0] - leds.leds] || !can_be[near[j].second][L[1] - leds.leds] ||
								    !can_be[near[k].second][L[2] - leds.leds]) {
									continue;
								}
								uint64_t pair_keys[3] = {
								    ((uint64_t)fa[i] << 8) | (uint64_t)(L[0] - leds.leds),
								    ((uint64_t)near[j].second << 8) | (uint64_t)(L[1] - leds.leds),
								    ((uint64_t)near[k].second << 8) | (uint64_t)(L[2] - leds.leds),
								};
								std::sort(pair_keys, pair_keys + 3);
								if (!tried.insert(pair_keys[0] << 42 | pair_keys[1] << 21 | pair_keys[2]).second) {
									continue;
								}
								double x[3][3];
								for (int t = 0; t < 3; t++) {
									x[t][0] = L[t]->position.x;
									x[t][1] = L[t]->position.y;
									x[t][2] = L[t]->position.z;
								}
								double Rs[4][9], Ts[4][3];
								const int valid = lambdatwist_p3p(y[0], y[1], y[2], x[0], x[1], x[2], Rs, Ts);
								for (int v = 0; v < valid; v++) {
									const double *R = Rs[v];
									const double *T = Ts[v];
									if (T[2] < CLOSEST_ACCEPTABLE_POSE_M || T[2] > FARTHEST_ACCEPTABLE_POSE_M) {
										continue;
									}
									// All three LEDs facing the camera.
									bool facing = true;
									for (int t = 0; t < 3 && facing; t++) {
										const xrt_vec3 &P = L[t]->position;
										const xrt_vec3 &N = L[t]->normal;
										const double cx = R[0] * P.x + R[1] * P.y + R[2] * P.z + T[0];
										const double cy = R[3] * P.x + R[4] * P.y + R[5] * P.z + T[1];
										const double cz = R[6] * P.x + R[7] * P.y + R[8] * P.z + T[2];
										const double nx = R[0] * N.x + R[1] * N.y + R[2] * N.z;
										const double ny = R[3] * N.x + R[4] * N.y + R[5] * N.z;
										const double nz = R[6] * N.x + R[7] * N.y + R[8] * N.z;
										facing = cz > 0.0 && cx * nx + cy * ny + cz * nz <= 0.0;
									}
									if (!facing) {
										continue;
									}
									if (imu_up_in_device != nullptr) {
										/*
										 * The device-frame up check passesImuChecks applies at acceptance, in the
										 * search's variables: -(R^T @ up_in_camera[a]) dotted with the IMU's up, the
										 * OpenCV/OpenXR axis flip F = diag(1,-1,-1) accounted for exactly once
										 * (R^T @ up_in_camera is the world's up in the candidate's device frame; the
										 * IMU's up crosses the flip on the other side). The camera-frame form this
										 * replaces, dot(R @ imu_up, up_in_camera), applied the flip inconsistently:
										 * replaying 2026-12-13's 220450 it turned true poses down — at the exposure
										 * where the search first diverged from the gate-disabled build, the accepted
										 * fix sat 7.5 deg from the IMU's up by the acceptance gate's own measure
										 * while 13 of the 19 near-fix solutions died here — and a 180-deg flip still
										 * dies (-0.83), so the upside-down protection is unchanged.
										 */
										const xrt_vec3 &u = *imu_up_in_device;
										const xrt_vec3 &g = up_in_camera[a];
										const double tx = R[0] * g.x + R[3] * g.y + R[6] * g.z;
										const double ty = R[1] * g.x + R[4] * g.y + R[7] * g.z;
										const double tz = R[2] * g.x + R[5] * g.y + R[8] * g.z;
										const double updot = -(tx * u.x - ty * u.y - tz * u.z);
										if (updot < up_cos) {
											continue;
										}
									}
									// Near enough the prediction's orientation: trace(R0^T R) = 1 + 2 cos(angle).
									double tr = 0.0;
									for (int t = 0; t < 9; t++) {
										tr += (double)R0.v[t] * R[t];
									}
									if ((tr - 1.0) * 0.5 < turn_cos) {
										continue;
									}
									/*
									 * Pre-check: the LEDs facing each other camera that land near one of
									 * its free blobs. Looser than multi_camera_match in every respect
									 * (no frame bounds, no self-occlusion, the larger tolerance of the
									 * two focal lengths, LEDs not paired one to one), so it never drops
									 * a candidate the full check would keep; it costs a fraction of it
									 * (in the 21:18 replay the full check of 700-6000 candidates in one
									 * exposure took 20-40 ms).
									 */
									for (uint32_t li = 0; li < leds.led_count; li++) {
										const xrt_vec3 &P = leds.leds[li].position;
										const xrt_vec3 &N = leds.leds[li].normal;
										led_cam[li] = {(float)(R[0] * P.x + R[1] * P.y + R[2] * P.z + T[0]),
										               (float)(R[3] * P.x + R[4] * P.y + R[5] * P.z + T[1]),
										               (float)(R[6] * P.x + R[7] * P.y + R[8] * P.z + T[2])};
										normal_cam[li] = {(float)(R[0] * N.x + R[1] * N.y + R[2] * N.z),
										                  (float)(R[3] * N.x + R[4] * N.y + R[5] * N.z),
										                  (float)(R[6] * N.x + R[7] * N.y + R[8] * N.z)};
									}
									int pre_hits = 0;
									for (const PreCam &pc : pre) {
										for (uint32_t li = 0; li < leds.led_count && pre_hits < kMultiCameraSearchMinOtherLeds; li++) {
											xrt_vec3 q, n;
											math_matrix_3x3_transform_vec3(&pc.M, &led_cam[li], &q);
											math_vec3_accum(&pc.t, &q);
											if (q.z <= 0.0f) {
												continue;
											}
											math_matrix_3x3_transform_vec3(&pc.M, &normal_cam[li], &n);
											const float facing = m_vec3_dot(q, n) / m_vec3_len(q);
											if (facing > cosf((float)M_PI - leds.leds[li].visibility_angle)) {
												continue;
											}
											const float u = q.x / q.z, w = q.y / q.z;
											const float tol_px = fmaxf(4.0f, 1.5f * pc.max_f * leds.leds[li].radius_m / q.z);
											const float tol = tol_px / pc.min_f;
											for (const xrt_vec2 &bp : pc.blobs) {
												const float du = bp.x - u, dv = bp.y - w;
												if (du * du + dv * dv <= tol * tol) {
													pre_hits++;
													break;
												}
											}
										}
										if (pre_hits >= kMultiCameraSearchMinOtherLeds) {
											break;
										}
									}
									if (pre_hits < kMultiCameraSearchMinOtherLeds) {
										continue;
									}
									xrt_matrix_3x3 mat;
									for (int t = 0; t < 9; t++) {
										mat.v[t] = (float)R[t];
									}
									xrt_pose Tcv_cam_device;
									math_quat_from_matrix_3x3(&mat, &Tcv_cam_device.orientation);
									math_quat_normalize(&Tcv_cam_device.orientation);
									Tcv_cam_device.position = {(float)T[0], (float)T[1], (float)T[2]};
									xrt_pose Tcv_world_device;
									math_pose_transform(&Tcv_world_cam[a], &Tcv_cam_device, &Tcv_world_device);

									// Check it against the other cameras first: most candidates match nothing there.
									out_candidates++;
									MultiCameraHypothesis h = {Tcv_world_device, 0, 0, 0.0f};
									for (size_t c = 0; c < ncam; c++) {
										if (c == a || free_blobs[c].empty()) {
											continue;
										}
										xrt_pose Tcv_c_device;
										math_pose_transform(&Tcv_cam_world[c], &Tcv_world_device, &Tcv_c_device);
										multi_camera_match(entries[c].camera, entries[c].blobs, device,
										                   Tcv_c_device, 1.5f, 4.0f, m);
										h.other_leds += (int)m.size();
										for (const auto &mm : m) {
											h.sq += mm.dist * mm.dist;
										}
									}
									if (h.other_leds < kMultiCameraSearchMinOtherLeds) {
										continue;
									}
									multi_camera_match(entries[a].camera, entries[a].blobs, device,
									                   Tcv_cam_device, 1.5f, 4.0f, m);
									h.leds = h.other_leds + (int)m.size();
									for (const auto &mm : m) {
										h.sq += mm.dist * mm.dist;
									}
									if (h.leds < kMultiCameraSearchMinLeds) {
										continue;
									}
									bool merged = false;
									for (auto &f : found) {
										if (multi_camera_same_pose(f.Tcv_world_device, h.Tcv_world_device)) {
											if (h.leds > f.leds || (h.leds == f.leds && h.sq < f.sq)) {
												f = h;
											}
											merged = true;
											break;
										}
									}
									if (!merged) {
										found.push_back(h);
									}
									if (h.leds >= kMultiCameraSearchStrongLeds &&
									    h.other_leds >= kMultiCameraSearchStrongOtherLeds) {
										/*
										 * A strong candidate stops the search only within the refine's turn limit
										 * (kMultiCameraSearchMaxTurnDeg): replaying 2026-12-13's 215431, the search was
										 * cut short 70 times by wrong 10+-LED candidates — ring steps on the device's own
										 * free LEDs, 20-45 deg from the prediction — and the true pose was never tried
										 * (the refine then turned the wrong one down and the device stayed lost; all 70).
										 * Stopping only where the refine would accept the orientation keeps the cost
										 * saving for right candidates (the prediction's own error is 5.7 deg median /
										 * 9.3 deg p90 while lost, gyro-corrected since the last pose) and lets a wrong
										 * one's search continue to the true pose; a tighter limit turned right candidates
										 * of long losses (prediction drifted past it) into ambiguity rejections.
										 */
										xrt_quat q_inv_strong, q_turn_strong;
										math_quat_invert(&Tcv_world_device_prior.orientation, &q_inv_strong);
										math_quat_rotate(&q_inv_strong, &h.Tcv_world_device.orientation,
										                 &q_turn_strong);
										const float strong_turn_deg =
										    RAD_TO_DEG(2.0f * acosf(fminf(1.0f, fabsf(q_turn_strong.w))));
										if (strong_turn_deg <= kMultiCameraSearchMaxTurnDeg) {
											strong = true;
											break;
										}
									}
								}
							}
						}
					}
				}
			}
		}
	}
	if (found.empty()) {
		out_why = out_candidates == 0 ? "no candidate (no camera with 3-12 free blobs, or none facing / upright)"
		                              : "no candidate matched enough LEDs";
		return false;
	}
	std::sort(found.begin(), found.end(), [](const MultiCameraHypothesis &x, const MultiCameraHypothesis &y) {
		return x.leds != y.leds ? x.leds > y.leds : x.sq < y.sq;
	});
	out = std::move(found);
	return true;
}

/*
 * The 2-3 light search, for a lost device whose cameras each see too few of its LEDs for the searches above (they
 * start from 3 free blobs in one camera). As the Quest/Rift S trackers' P2P solver: the rotation is the prediction's,
 * and 2 blob <-> LED matches then give the position (each says the LED lies on its blob's ray: linear in the
 * position), checked by at least one more matched LED. With fewer than 4 LEDs only the position is refined, the
 * rotation stays the prediction's (3 LEDs under-constrain it). Meta: "both P2P and P1P solvers require very accurate
 * prior information ... as they rely on the predicted pose as a hard constraint"; here the refined fit (the
 * multi-camera limits, kMultiCameraMaxRmsPx / kMultiCameraMaxResidualPx) only passes with a rotation that close.
 * User sessions 2026-12-06: with 2-3 free blobs in the best camera, the left controller was lost 5.6 s / 17.1 s and
 * the right 31.3 s / 18.8 s (19:24 / 20:35 sessions), the largest share of lost time where the cameras saw it at all.
 */
//! Matched LEDs a pose from the 2-3 light search needs: the 2 it's solved from and at least 1 to check them.
constexpr size_t kTwoLightMinLeds = 3;
//! Cameras with more free blobs than this aren't used as the anchor (more blobs: the searches above apply).
constexpr size_t kTwoLightMaxBlobs = 12;
//! Each anchor blob is paired with its nearest free blobs, and each LED with its nearest LEDs.
constexpr int kTwoLightBlobNeighbours = 3;
constexpr int kTwoLightLedNeighbours = 4;
/*
 * Only this soon after the device's last accepted pose, and within T_CONSTELLATION_PRIOR_SNAP_MAX_M (5 cm) of the
 * predicted position: the prediction as a hard constraint, as Meta's P1P/P2P need ("very accurate prior information").
 * Its position was 0.6 cm off (median, p99 3.5 cm) in the first 50 ms of a loss in the replays (correct gravity, the
 * gyro rotation), 1.4 cm (p99 22 cm) at 50-100 ms, 4.1 cm (p99 50 cm) at 0.1-0.2 s. Searched from scratch further
 * from it (within 50 cm of where the device was last seen), 26 of 366 poses were > 5 cm off.
 * 100 ms, not 50 (2026-12-07): measured again on the current code (21:18 grip runs) the prediction was 0.7 cm off
 * (median, p90 3.1) at 0-50 ms and 1.3 cm (p90 8.3) at 50-100 ms, 4.6 cm (p90 13) at 0.1-0.2 s, then ran away; the 5 cm
 * gate drops its tail. Grip emulation, 2 lights: 20:58 left 60 -> 69 %, right 84 -> 93 %, 21:18 within +-2; the
 * extra poses > 5 cm from the reference were 4 at 5.6-5.8 cm (worst still 6.1 cm, 20:58's 2-3 cm reference offset).
 */
constexpr time_duration_ns kTwoLightMaxLostNs = 100 * U_TIME_1MS_IN_NS;

/*
 * The same search after that, around where the device was last seen instead of the prediction, which has run away by
 * then; the rotation is still the prediction's. With so little to go on it needs two cameras with 2 LEDs each, no other
 * position with as many, and with 4 LEDs the next exposure to find it again within what a hand moves meanwhile.
 *
 * Replays with hidden lights, then 2 LEDs per camera: returns over 0.3 s late 114 -> 32 of 177. Of the positions it
 * found 204 were right and 18 over 5 cm or 15 deg off; without the confirmation 263 and 53, with 5 LEDs only 133 and 4
 * (59 late). 0.25 ms an exposure, only while a device is lost.
 */
constexpr size_t kFarFewLightMinLeds = 4;
//! From this many on at once, without the next exposure.
constexpr size_t kFarFewLightSureLeds = 5;
constexpr float kFarFewLightMaxFromLastM = 0.5f;
constexpr time_duration_ns kFarFewLightMaxLostNs = 5 * (time_duration_ns)U_TIME_1S_IN_NS;
constexpr time_duration_ns kFarFewLightConfirmNs = 40 * U_TIME_1MS_IN_NS;
constexpr float kFarFewLightConfirmMps = 2.0f;
constexpr float kFarFewLightConfirmSlackM = 0.01f;

struct TwoLightResult
{
	xrt_pose Tcv_world_device;
	std::vector<std::vector<MultiCameraMatch>> matches;
	size_t leds = 0;
	size_t cams_used = 0;
	float sq = 0.0f;
	float rms = 0.0f;
	float worst = 0.0f;
};

//! One blob <-> LED match for two_light_position: the camera (world -> camera), the blob's ray, the LED's rotated
//! offset in the world (R_world_device x LED).
struct TwoLightRay
{
	double Rc[9]; // row major
	double tc[3];
	double d[3]; // unit, camera frame
	double p[3];
};

/*!
 * The device position (world) for which every match's LED lies on its blob's ray, least squares, the rotation known:
 * per match [d]x (Rc (t + p) + tc) = 0, i.e. [d]x Rc t = -[d]x (Rc p + tc). False when the rays don't fix it.
 */
bool
two_light_position(const std::vector<TwoLightRay> &rays, xrt_vec3 &out)
{
	double N[9] = {0}, v[3] = {0};
	for (const TwoLightRay &r : rays) {
		const double *d = r.d;
		const double D[9] = {0, -d[2], d[1], d[2], 0, -d[0], -d[1], d[0], 0}; // [d]x
		double A[9];
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				A[i * 3 + j] = D[i * 3 + 0] * r.Rc[0 * 3 + j] + D[i * 3 + 1] * r.Rc[1 * 3 + j] +
				               D[i * 3 + 2] * r.Rc[2 * 3 + j];
			}
		}
		double q[3];
		for (int i = 0; i < 3; i++) {
			q[i] = r.Rc[i * 3 + 0] * r.p[0] + r.Rc[i * 3 + 1] * r.p[1] + r.Rc[i * 3 + 2] * r.p[2] + r.tc[i];
		}
		double b[3];
		for (int i = 0; i < 3; i++) {
			b[i] = -(D[i * 3 + 0] * q[0] + D[i * 3 + 1] * q[1] + D[i * 3 + 2] * q[2]);
		}
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				N[i * 3 + j] += A[0 * 3 + i] * A[0 * 3 + j] + A[1 * 3 + i] * A[1 * 3 + j] + A[2 * 3 + i] * A[2 * 3 + j];
			}
			v[i] += A[0 * 3 + i] * b[0] + A[1 * 3 + i] * b[1] + A[2 * 3 + i] * b[2];
		}
	}
	const double c00 = N[4] * N[8] - N[5] * N[7], c01 = N[5] * N[6] - N[3] * N[8], c02 = N[3] * N[7] - N[4] * N[6];
	const double det = N[0] * c00 + N[1] * c01 + N[2] * c02;
	const double tr = (N[0] + N[4] + N[8]) / 3.0;
	// Two rays from one camera at a few cm apart fix the depth only weakly; this refuses (near-)parallel ones.
	if (!(tr > 0.0) || det < 1e-9 * tr * tr * tr) {
		return false;
	}
	const double inv[9] = {c00, N[2] * N[7] - N[1] * N[8], N[1] * N[5] - N[2] * N[4],
	                       c01, N[0] * N[8] - N[2] * N[6], N[2] * N[3] - N[0] * N[5],
	                       c02, N[1] * N[6] - N[0] * N[7], N[0] * N[4] - N[1] * N[3]};
	out.x = (float)((inv[0] * v[0] + inv[1] * v[1] + inv[2] * v[2]) / det);
	out.y = (float)((inv[3] * v[0] + inv[4] * v[1] + inv[5] * v[2]) / det);
	out.z = (float)((inv[6] * v[0] + inv[7] * v[1] + inv[8] * v[2]) / det);
	return true;
}

/*!
 * The 2-3 light search (see kTwoLightMinLeds): @p out gets the distinct poses that pass, most matched LEDs first, at
 * the rotation @p q_world_device (world <- device, OpenCV axes) within @p max_from_m of @p center.
 */
void
two_light_search(std::vector<MultiCameraEntry> &entries,
                 const std::vector<xrt_pose> &Tcv_cam_world,
                 Device *device,
                 const xrt_quat &q_world_device,
                 const xrt_vec3 &center,
                 float max_from_m,
                 std::vector<TwoLightResult> &out,
                 uint32_t &out_candidates)
{
	out.clear();
	out_candidates = 0;
	const size_t ncam = entries.size();
	const t_constellation_search_model *model = device->search_model;
	if (model == nullptr) {
		return;
	}
	const t_constellation_tracker_led_model &leds = device->params.led_model;

	std::vector<std::vector<int>> free_blobs(ncam);
	for (size_t c = 0; c < ncam; c++) {
		for (size_t b = 0; b < entries[c].blobs.size(); b++) {
			const t_blob &blob = entries[c].blobs[b];
			if (blob.matched_device_id == XRT_CONSTELLATION_INVALID_DEVICE_ID || blob.matched_device_id == device->id) {
				free_blobs[c].push_back((int)b);
			}
		}
	}

	// Per camera: world -> camera as doubles; the LEDs rotated into the world (offsets from the device's position).
	struct Cam
	{
		double Rc[9];
		double tc[3];
	};
	std::vector<Cam> cams(ncam);
	for (size_t c = 0; c < ncam; c++) {
		xrt_matrix_3x3 m;
		math_matrix_3x3_from_quat(&Tcv_cam_world[c].orientation, &m);
		for (int i = 0; i < 9; i++) {
			cams[c].Rc[i] = m.v[i];
		}
		cams[c].tc[0] = Tcv_cam_world[c].position.x;
		cams[c].tc[1] = Tcv_cam_world[c].position.y;
		cams[c].tc[2] = Tcv_cam_world[c].position.z;
	}
	std::vector<xrt_vec3> led_world(leds.led_count), normal_world(leds.led_count);
	for (uint32_t l = 0; l < leds.led_count; l++) {
		math_quat_rotate_vec3(&q_world_device, &leds.leds[l].position, &led_world[l]);
		math_quat_rotate_vec3(&q_world_device, &leds.leds[l].normal, &normal_world[l]);
	}
	const auto make_ray = [&](size_t c, const t_blob &blob, uint32_t l) {
		TwoLightRay r;
		std::memcpy(r.Rc, cams[c].Rc, sizeof(r.Rc));
		std::memcpy(r.tc, cams[c].tc, sizeof(r.tc));
		const double n = sqrt((double)blob.center_homogenized.x * blob.center_homogenized.x +
		                      (double)blob.center_homogenized.y * blob.center_homogenized.y +
		                      (double)blob.center_homogenized.z * blob.center_homogenized.z);
		r.d[0] = blob.center_homogenized.x / n;
		r.d[1] = blob.center_homogenized.y / n;
		r.d[2] = blob.center_homogenized.z / n;
		r.p[0] = led_world[l].x;
		r.p[1] = led_world[l].y;
		r.p[2] = led_world[l].z;
		return r;
	};
	// Whether LED l, at device position t, is in front of camera c, in range and facing it.
	const auto faces = [&](size_t c, uint32_t l, const xrt_vec3 &t) {
		const double w[3] = {t.x + led_world[l].x, t.y + led_world[l].y, t.z + led_world[l].z};
		const double *R = cams[c].Rc;
		const double cx = R[0] * w[0] + R[1] * w[1] + R[2] * w[2] + cams[c].tc[0];
		const double cy = R[3] * w[0] + R[4] * w[1] + R[5] * w[2] + cams[c].tc[1];
		const double cz = R[6] * w[0] + R[7] * w[1] + R[8] * w[2] + cams[c].tc[2];
		const xrt_vec3 &nw = normal_world[l];
		const double nx = R[0] * nw.x + R[1] * nw.y + R[2] * nw.z;
		const double ny = R[3] * nw.x + R[4] * nw.y + R[5] * nw.z;
		const double nz = R[6] * nw.x + R[7] * nw.y + R[8] * nw.z;
		return cz >= CLOSEST_ACCEPTABLE_POSE_M && cz <= FARTHEST_ACCEPTABLE_POSE_M && cx * nx + cy * ny + cz * nz <= 0.0;
	};

	// Matches at a pose in every camera, and the position refined from them (rotation fixed), twice.
	const auto refine = [&](xrt_pose pose, TwoLightResult &r) {
		r.matches.assign(ncam, {});
		for (int pass = 0; pass < 3; pass++) {
			std::vector<TwoLightRay> rays;
			for (size_t c = 0; c < ncam; c++) {
				xrt_pose Tcv_cam_device;
				math_pose_transform(&Tcv_cam_world[c], &pose, &Tcv_cam_device);
				multi_camera_match(entries[c].camera, entries[c].blobs, device, Tcv_cam_device, 1.5f, 4.0f,
				                   r.matches[c]);
				/*
				 * A camera counts only with 2 or more of the device's LEDs: with the position free, a lone LED
				 * lands on some blob near it whichever LED it is, so it checks nothing (correct replays, gyro
				 * rotation: 3 LEDs as 2+1 over two cameras were > 5 cm off in 118 of 151 poses, 4 as 2+1+1 in 15 of
				 * 15; 3 in one camera in 1 of 27, 2+2 in 2 of 66, 2+2+2 in 1 of 118).
				 */
				if (r.matches[c].size() < 2) {
					r.matches[c].clear();
				}
				for (const auto &m : r.matches[c]) {
					rays.push_back(make_ray(c, entries[c].blobs[m.blob], (uint32_t)m.led));
				}
			}
			if (rays.size() < kTwoLightMinLeds || pass == 2) {
				break;
			}
			xrt_vec3 t;
			if (!two_light_position(rays, t)) {
				r.matches.assign(ncam, {});
				return false;
			}
			pose.position = t;
		}
		r.Tcv_world_device = pose;
		r.leds = 0;
		r.cams_used = 0;
		r.sq = 0.0f;
		r.worst = 0.0f;
		for (size_t c = 0; c < ncam; c++) {
			for (const auto &m : r.matches[c]) {
				r.sq += m.dist * m.dist;
				r.worst = fmaxf(r.worst, m.dist);
			}
			r.leds += r.matches[c].size();
			r.cams_used += r.matches[c].empty() ? 0 : 1;
		}
		if (r.leds < kTwoLightMinLeds) {
			return false;
		}
		r.rms = sqrtf(r.sq / (float)r.leds);
		return r.rms <= kMultiCameraMaxRmsPx && r.worst <= kMultiCameraMaxResidualPx;
	};

	std::unordered_set<uint64_t> tried;
	for (size_t a = 0; a < ncam; a++) {
		const std::vector<int> &fa = free_blobs[a];
		if (fa.size() < 2 || fa.size() > kTwoLightMaxBlobs) {
			continue;
		}
		for (size_t i = 0; i < fa.size(); i++) {
			const t_blob &bi = entries[a].blobs[fa[i]];
			std::vector<std::pair<float, int>> near;
			for (size_t j = 0; j < fa.size(); j++) {
				if (j == i) {
					continue;
				}
				const t_blob &bj = entries[a].blobs[fa[j]];
				const float dx = bj.center_undistorted.x - bi.center_undistorted.x;
				const float dy = bj.center_undistorted.y - bi.center_undistorted.y;
				near.push_back({dx * dx + dy * dy, fa[j]});
			}
			std::sort(near.begin(), near.end());
			const int nn = std::min<int>((int)near.size(), kTwoLightBlobNeighbours);
			for (int j = 0; j < nn; j++) {
				const int bj_idx = near[j].second;
				const t_blob &bj = entries[a].blobs[bj_idx];
				for (int l = 0; l < model->num_points; l++) {
					const t_constellation_search_led_candidate *cand = model->points[l];
					const uint32_t l1 = (uint32_t)(cand->led - leds.leds);
					const int ln = std::min<int>(cand->num_neighbours, kTwoLightLedNeighbours);
					for (int p = 0; p < ln; p++) {
						const uint32_t l2 = (uint32_t)(cand->neighbours[p] - leds.leds);
						// The same two blob <-> LED pairs, whichever blob came first.
						uint64_t k1 = ((uint64_t)a << 40) | ((uint64_t)fa[i] << 8) | l1;
						uint64_t k2 = ((uint64_t)a << 40) | ((uint64_t)bj_idx << 8) | l2;
						if (k1 > k2) {
							std::swap(k1, k2);
						}
						if (!tried.insert(k1 * 1000003ULL ^ k2).second) {
							continue;
						}
						const std::vector<TwoLightRay> rays = {make_ray(a, bi, l1), make_ray(a, bj, l2)};
						xrt_vec3 t;
						if (!two_light_position(rays, t)) {
							continue;
						}
						xrt_vec3 from_near = t;
						math_vec3_subtract(&center, &from_near);
						if (m_vec3_len(from_near) > max_from_m || !faces(a, l1, t) ||
						    !faces(a, l2, t)) {
							continue;
						}
						out_candidates++;
						TwoLightResult r;
						if (!refine(xrt_pose{q_world_device, t}, r)) {
							continue;
						}
						xrt_vec3 refined_from_near = r.Tcv_world_device.position;
						math_vec3_subtract(&center, &refined_from_near);
						if (m_vec3_len(refined_from_near) > max_from_m) {
							continue;
						}
						bool same = false;
						for (auto &o : out) {
							xrt_vec3 d = o.Tcv_world_device.position;
							math_vec3_subtract(&r.Tcv_world_device.position, &d);
							if (m_vec3_len(d) < kMultiCameraSearchSamePoseM) {
								if (r.leds > o.leds || (r.leds == o.leds && r.rms < o.rms)) {
									o = std::move(r);
								}
								same = true;
								break;
							}
						}
						if (!same) {
							out.push_back(std::move(r));
						}
					}
				}
			}
		}
	}
	std::sort(out.begin(), out.end(), [](const TwoLightResult &x, const TwoLightResult &y) {
		return x.leds != y.leds ? x.leds > y.leds : x.rms < y.rms;
	});
}

} // namespace

void
ConstellationTracker::multiCameraDeposit(Camera *camera, const CameraSample &sample)
{
	if (!sample.Txr_world_cam.has_value()) {
		return;
	}
	std::shared_ptr<CameraMosaic> mosaic = camera->mosaic.lock();
	if (!mosaic || mosaic->cameras.size() < 2) {
		return;
	}

	MultiCameraEntry e;
	e.camera = camera;
	e.source = sample.source;
	e.id = sample.id;
	e.sequence_id = sample.sequence_id;
	e.mosaic_index = sample.mosaic_index;
	e.camera_index = sample.camera_index;
	e.Txr_world_cam = sample.Txr_world_cam.value();
	e.lens_scale = sample.lens_scale;
	e.blobs.assign(sample.blobs, sample.blobs + sample.blob_count);
	for (uint32_t i = 0; i < sample.device_count; i++) {
		const DeviceState &ds = sample.device_states[i];
		std::optional<xrt_pose> found_world;
		if (ds.found_pose.has_value()) {
			xrt_pose Tcv_world_cam, Tcv_world_device;
			math_pose_convert_from_opencv(&e.Txr_world_cam, &Tcv_world_cam);
			math_pose_transform(&Tcv_world_cam, &ds.found_pose->Tcv_cam_device, &Tcv_world_device);
			found_world = Tcv_world_device;
		}
		e.devices.push_back({ds.device_id, ds.found_pose.has_value(), ds.Txr_world_device_prior, found_world});
	}

	/*
	 * For the model every exposure counts, at once and in order: the cameras that saw nothing aren't waited for, one
	 * camera alone is an exposure too, and one that misses a picture goes before the next whole one.
	 */
	const bool for_model = joint_wanted(this);
	const size_t expected = for_model && sample.exposure_cameras > 0
	                            ? std::min<size_t>(sample.exposure_cameras, mosaic->cameras.size())
	                            : mosaic->cameras.size();
	std::vector<MultiCameraSlot> ready;
	{
		std::lock_guard<std::mutex> g(this->multi_camera_lock);
		auto &slots = this->multi_camera_slots;
		auto &solved = this->multi_camera_solved;
		const auto same = [&](const MultiCameraSlot &s) {
			return s.timestamp_ns == sample.timestamp_ns && s.entries.front().mosaic_index == sample.mosaic_index;
		};
		const bool already = std::find(solved.begin(), solved.end(),
		                               std::make_pair(sample.mosaic_index, sample.timestamp_ns)) != solved.end();
		if (!already) {
			auto it = std::find_if(slots.begin(), slots.end(), same);
			if (it == slots.end()) {
				slots.push_back({sample.timestamp_ns, expected, {}});
				it = slots.end() - 1;
			}
			it->entries.push_back(std::move(e));
		}
		// Complete exposures, and older ones whose missing cameras won't come any more.
		int64_t newest_whole = INT64_MIN;
		for (const auto &s : slots) {
			if (for_model && s.entries.size() >= s.expected) {
				newest_whole = std::max(newest_whole, s.timestamp_ns);
			}
		}
		for (auto it = slots.begin(); it != slots.end();) {
			const bool complete = it->entries.size() >= it->expected;
			const bool waited = it->timestamp_ns < sample.timestamp_ns - kMultiCameraWaitNs ||
			                    it->timestamp_ns < newest_whole;
			if (complete || waited) {
				if (it->entries.size() >= 2 || for_model) {
					solved.push_back({it->entries.front().mosaic_index, it->timestamp_ns});
					if (solved.size() > kMultiCameraSolvedHistory) {
						solved.erase(solved.begin());
					}
					ready.push_back(std::move(*it));
				}
				it = slots.erase(it);
			} else {
				++it;
			}
		}
	}
	if (for_model) {
		std::stable_sort(ready.begin(), ready.end(), [](const MultiCameraSlot &a, const MultiCameraSlot &b) {
			return a.timestamp_ns < b.timestamp_ns;
		});
	}
	for (auto &slot : ready) {
		this->jointPush(slot);
		if (slot.entries.size() >= 2) {
			this->multiCameraSolve(slot);
		}
	}
}

/*
 *
 * The model over all cameras (joint_estimator.hpp)
 *
 */

void
ConstellationTracker::jointPush(const MultiCameraSlot &slot)
{
	if (debug_get_num_option_constellation_joint() <= 0) {
		return;
	}
	std::lock_guard<std::mutex> g(this->joint_lock);
	/*
	 * Two cameras' threads can finish two exposures the wrong way round, and one that waited for a missing picture comes
	 * after newer ones. Older than the last done it is too late: the state is past it.
	 */
	if (slot.timestamp_ns < this->joint_done_ns) {
		return;
	}
	auto at = std::find_if(this->joint_queue.begin(), this->joint_queue.end(),
	                       [&](const MultiCameraSlot &s) { return s.timestamp_ns > slot.timestamp_ns; });
	this->joint_queue.insert(at, slot);
	while (!this->joint_queue.empty()) {
		MultiCameraSlot &front = this->joint_queue.front();
		bool covered = true;
		for (const auto &device : this->devices) {
			if (device->joint && device->joint->running()) {
				covered = covered && device->joint->imu_covers(front.timestamp_ns);
			}
		}
		// The IMU's samples usually arrive first. At the latest the next exposure does this one.
		if (!covered && this->joint_queue.size() < 2) {
			break;
		}
		this->jointProcess(front);
		this->joint_done_ns = front.timestamp_ns;
		this->joint_queue.pop_front();
	}
}

void
ConstellationTracker::jointProcess(MultiCameraSlot &slot)
{
	const int64_t ts = slot.timestamp_ns;
	std::vector<Device *> order;
	for (const auto &device : this->devices) {
		if (device->enabled.load() && device->joint && device->joint->running()) {
			order.push_back(device.get());
		}
	}
	if (order.empty()) {
		return;
	}
	std::stable_sort(order.begin(), order.end(), [](const Device *a, const Device *b) {
		return a->joint->uncertainty() < b->joint->uncertainty();
	});

	std::vector<joint::View> views(slot.entries.size());
	for (size_t c = 0; c < slot.entries.size(); c++) {
		const MultiCameraEntry &e = slot.entries[c];
		const xrt_pose &T = e.Txr_world_cam;
		views[c].p = {T.position.x, T.position.y, T.position.z};
		views[c].R = Eigen::Quaterniond(T.orientation.w, T.orientation.x, T.orientation.y, T.orientation.z)
		                 .normalized()
		                 .toRotationMatrix();
		for (const t_blob &b : e.blobs) {
			views[c].rays.push_back(
			    Eigen::Vector3d(b.center_homogenized.x, -b.center_homogenized.y, -b.center_homogenized.z).normalized());
		}
		views[c].used.assign(e.blobs.size(), false);
	}

	for (Device *device : order) {
		joint::Result r;
		std::vector<Eigen::Vector3d> others;
		std::vector<joint::OtherDevice> other_models;
		for (Device *o : order) {
			Eigen::Vector3d at, v, w;
			Eigen::Quaterniond q;
			if (o != device && o->joint->holds(ts) && o->joint->pose_at(ts, at, v, q, w)) {
				others.push_back(at);
				joint::OtherDevice om;
				om.p = at;
				om.R = q.toRotationMatrix();
				om.leds = o->joint->corrected_within(ts, joint::kLostS) ? &o->joint->led_model() : nullptr;
				other_models.push_back(om);
			}
		}
		xrt_space_relation before = XRT_SPACE_RELATION_ZERO;
		std::optional<xrt_pose> prior;
		if (joint_relation(*device->joint, ts, before)) {
			prior = before.pose;
		}
		const bool found = device->joint->update(ts, views, others, r, &other_models);
		joint_log_exposure(this, *device, ts, found);
		if (!found) {
			continue;
		}

		const Eigen::Vector3f at = r.position.cast<float>();
		const Eigen::Quaternionf turned = r.orientation.cast<float>();
		xrt_pose Txr_world_device = {{turned.x(), turned.y(), turned.z(), turned.w()}, {at.x(), at.y(), at.z()}};

		std::vector<int> count(slot.entries.size(), 0);
		for (const auto &m : r.matches) {
			count[m.view]++;
		}
		const size_t primary = (size_t)(std::max_element(count.begin(), count.end()) - count.begin());

		t_constellation_tracker_sample out = {};
		out.timestamp_ns = ts;
		out.sequence_id = slot.entries[primary].sequence_id;
		out.has_world_pose = true;
		out.world_pose = Txr_world_device;
		out.mosaic_index = slot.entries[primary].mosaic_index;
		out.camera_index = slot.entries[primary].camera_index;
		float brightness = 0.0f, sq = 0.0f;
		for (size_t c = 0; c < slot.entries.size(); c++) {
			MultiCameraEntry &e = slot.entries[c];
			auto sample = std::make_unique<CameraSample>();
			CameraSample &cs = *sample;
			cs.source = e.source;
			cs.id = e.id;
			cs.sequence_id = e.sequence_id;
			cs.timestamp_ns = ts;
			cs.mosaic_index = e.mosaic_index;
			cs.camera_index = e.camera_index;
			cs.Txr_world_cam = e.Txr_world_cam;
			cs.lens_scale = e.lens_scale;
			float cam_bright = 0.0f;
			cs.blob_count = (uint32_t)std::min<size_t>(e.blobs.size(), XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME);
			for (t_blob &b : e.blobs) {
				if (b.matched_device_id == device->id) {
					b.matched_device_id = XRT_CONSTELLATION_INVALID_DEVICE_ID;
					b.matched_device_led_id = XRT_CONSTELLATION_INVALID_LED_ID;
				}
			}
			for (const auto &m : r.matches) {
				if (m.view != (int)c) {
					continue;
				}
				t_blob &b = e.blobs[m.blob];
				const t_constellation_tracker_led &led = device->params.led_model.leds[m.led];
				b.matched_device_id = device->id;
				b.matched_device_led_id = led.id;
				brightness += b.brightness;
				cam_bright += b.brightness;
				const Eigen::Matrix3d R = r.orientation.toRotationMatrix();
				const auto &v = views[c];
				const Eigen::Vector3d ray =
				    (v.R.transpose() * (r.position + R * device->joint->led(m.led).position - v.p)).normalized();
				sq += (float)((ray - v.rays[m.blob]).squaredNorm() * joint::kFocalPx * joint::kFocalPx);
				if (led.id >= 0 && (size_t)led.id < ARRAY_SIZE(out.leds)) {
					const Eigen::Vector3d n = R * device->joint->led(m.led).normal;
					out.leds[led.id].observed = true;
					out.leds[led.id].brightness = b.brightness;
					out.leds[led.id].greysum = b.greysum;
					out.leds[led.id].facing_dot = (float)(v.R * ray).dot(n);
				}
			}
			std::copy(e.blobs.begin(), e.blobs.begin() + cs.blob_count, cs.blobs);
			/*
			 * The sensor fusion goes on with what is found here, as with the other solves' poses: it is what the device
			 * is shown and searched by when the model has given up, and went stale without (2026-12-13).
			 */
			if (count[c] > 0) {
				xrt_pose Txr_cam_world, Txr_cam_device, Tcv_cam_device;
				math_pose_invert(&e.Txr_world_cam, &Txr_cam_world);
				math_pose_transform(&Txr_cam_world, &Txr_world_device, &Txr_cam_device);
				math_pose_convert_from_opencv(&Txr_cam_device, &Tcv_cam_device);
				DeviceState &ds = cs.putDeviceState(device->id);
				ds.Txr_world_device_prior = prior;
				ds.found_pose = FoundDevicePose{
				    .Tcv_cam_device = Tcv_cam_device,
				    .average_blob_brightness = cam_bright / (float)count[c],
				};
				ds.solve_type = CONSTELLATION_SOLVE_TYPE_MULTI_CAMERA;
				// The head cameras' calibration and its check see this device's LEDs here, as from a camera's own pose.
				this->headRigCollect(cs);
				device->sensor_fusion->pushCameraSample(this, cs);
			}
			// The labels for the per-camera tracker's next pictures: what is taken, and by which LED.
			auto tbo = cs.toBlobObservation();
			t_blobwatch_mark_blob_device(e.source, &tbo, device->id);
		}
		const float n = (float)r.matches.size();
		out.average_brightness = brightness / n;
		out.metrics = {
		    .matched_blob_count = (uint32_t)r.matches.size(),
		    .visible_led_count = (uint32_t)r.expected,
		    .reprojection_error = sqrtf(sq / n),
		};
		t_constellation_tracker_device_push_sample(device->device, &out);

		xrt_pose Txr_cam_world, Txr_cam_device, Tcv_cam_device;
		math_pose_invert(&slot.entries[primary].Txr_world_cam, &Txr_cam_world);
		math_pose_transform(&Txr_cam_world, &Txr_world_device, &Txr_cam_device);
		math_pose_convert_from_opencv(&Txr_cam_device, &Tcv_cam_device);
		{
			std::unique_lock<os::Mutex> lock(device->data_lock);
			device->locked_data.last_known_pose = DeviceLastPose(Txr_world_device, Tcv_cam_device, ts);
			pose_metrics score = {};
			score.matched_blobs = (uint32_t)r.matches.size();
			score.visible_leds = (uint32_t)r.expected;
			score.reprojection_error = sq;
			score.fit_error = sq;
			loss_note_accepted(this, device, slot.entries[primary].camera_index, score, true, ts,
			                   "the one-model tracker");
		}
		diag_dev_inc(this, device->id, &TrackerDiag::Dev::accepted);
		diag_dev_inc(this, device->id, &TrackerDiag::Dev::multi_camera);
	}
}

void
ConstellationTracker::multiCameraSolve(MultiCameraSlot &slot)
{
	const int64_t ts = slot.timestamp_ns;
	const size_t ncam = slot.entries.size();

	// Each camera's pose, world -> camera, OpenCV axes.
	std::vector<xrt_pose> Tcv_cam_world(ncam);
	for (size_t c = 0; c < ncam; c++) {
		xrt_pose Tcv_world_cam;
		math_pose_convert_from_opencv(&slot.entries[c].Txr_world_cam, &Tcv_world_cam);
		math_pose_invert(&Tcv_world_cam, &Tcv_cam_world[c]);
	}

	/*
	 * The LEDs of the devices a camera found at this exposure, in every camera: a camera that didn't find the device
	 * itself leaves them free, and to the search they're blobs like any other (in the 21:18 replay its slowest
	 * exposures had 7-12 free blobs per camera, the user's two-handed-grip session 0.1-6.5 not the other device's).
	 * Claimed in the slot's copies only; the samples pushed on acceptance get the cameras' own blobs.
	 */
	std::vector<std::vector<t_blob>> camera_blobs(ncam);
	for (size_t c = 0; c < ncam; c++) {
		camera_blobs[c] = slot.entries[c].blobs;
	}
	{
		std::vector<MultiCameraMatch> claim;
		for (std::unique_ptr<Device> &device_ptr : this->devices) {
			Device *other = device_ptr.get();
			if (!other->enabled.load()) {
				continue;
			}
			std::optional<xrt_pose> found_at;
			for (const auto &e : slot.entries) {
				for (const auto &d : e.devices) {
					if (d.id == other->id && d.Tcv_world_device_found.has_value() && !found_at.has_value()) {
						found_at = d.Tcv_world_device_found;
					}
				}
			}
			if (!found_at.has_value()) {
				continue;
			}
			for (size_t c = 0; c < ncam; c++) {
				xrt_pose Tcv_cam_device;
				math_pose_transform(&Tcv_cam_world[c], &found_at.value(), &Tcv_cam_device);
				multi_camera_match(slot.entries[c].camera, slot.entries[c].blobs, other, Tcv_cam_device, 1.5f, 4.0f,
				                   claim);
				for (const auto &m : claim) {
					slot.entries[c].blobs[m.blob].matched_device_id = other->id;
				}
			}
		}
	}

	for (std::unique_ptr<Device> &device_ptr : this->devices) {
		Device *device = device_ptr.get();
		if (!device->enabled.load()) {
			continue;
		}
		// Only devices no camera found, with a prediction.
		bool found = false;
		std::optional<xrt_pose> prior;
		for (const auto &e : slot.entries) {
			for (const auto &d : e.devices) {
				if (d.id != device->id) {
					continue;
				}
				found |= d.found;
				if (!prior.has_value() && d.Txr_world_device_prior.has_value()) {
					prior = d.Txr_world_device_prior;
				}
			}
		}
		if (found || (device->joint && device->joint->holds(ts))) {
			continue;
		}
		xrt_pose Tcv_world_device = XRT_POSE_IDENTITY;
		xrt_pose Tcv_world_device_prior = XRT_POSE_IDENTITY;
		if (prior.has_value()) {
			math_pose_convert_from_opencv(&prior.value(), &Tcv_world_device);
			Tcv_world_device_prior = Tcv_world_device;
		}

		/*
		 * One refinement from a start pose: match (loose from the prediction, which can be a few pixels off; tight
		 * from a search pose, which puts its LEDs within that already), solve from all cameras, match again from the
		 * solved pose (tight, as the single-camera matching), solve again; then drop what still doesn't fit and solve
		 * once more. Then the acceptance: the fit, and from the prediction the prior snap's limits (good snaps stayed
		 * within 2 cm / 6.7 deg, p90); a pose from the search doesn't come from the prediction, the other cameras' LEDs
		 * check it instead, and it needs kMultiCameraSearchMinLeds of them.
		 */
		struct Refined
		{
			bool ok = false;
			xrt_pose Tcv_world_device = XRT_POSE_IDENTITY;
			std::vector<std::vector<MultiCameraMatch>> matches;
			size_t leds = 0;
			size_t cams_used = 0;
			float sq = 0.0f;
			float rms = 0.0f;
			float rot_deg = 0.0f;
		};
		const auto refine = [&](const xrt_pose &start, bool from_search) {
			Refined r;
			r.Tcv_world_device = start;
			r.matches.resize(ncam);
			std::vector<optimizer::MultiCameraObservation> obs;
			std::vector<std::pair<size_t, size_t>> obs_src; // camera, index into its matches
			std::vector<float> residuals;
			for (int pass = 0; pass < 3; pass++) {
				obs.clear();
				obs_src.clear();
				r.cams_used = 0;
				for (size_t c = 0; c < ncam; c++) {
					xrt_pose Tcv_cam_device;
					math_pose_transform(&Tcv_cam_world[c], &r.Tcv_world_device, &Tcv_cam_device);
					if (pass == 0 && !from_search) {
						multi_camera_match(slot.entries[c].camera, slot.entries[c].blobs, device,
						                   Tcv_cam_device, 2.0f, 8.0f, r.matches[c]);
					} else if (pass < 2) {
						multi_camera_match(slot.entries[c].camera, slot.entries[c].blobs, device,
						                   Tcv_cam_device, 1.5f, 4.0f, r.matches[c]);
					}
					for (size_t m = 0; m < r.matches[c].size(); m++) {
						const t_blob &b = slot.entries[c].blobs[r.matches[c][m].blob];
						const t_constellation_tracker_led &led =
						    device->params.led_model.leds[r.matches[c][m].led];
						obs.push_back({&slot.entries[c].camera->model,
						               Tcv_cam_world[c],
						               {b.center_undistorted.x, b.center_undistorted.y},
						               {led.position.x, led.position.y, led.position.z}});
						obs_src.push_back({c, m});
					}
					r.cams_used += r.matches[c].empty() ? 0 : 1;
				}
				if (obs.size() < 4 || r.cams_used < 2) {
					CT_DEBUG(this, "Multi-camera: device %d pass %d: %zu LEDs on %zu cameras, too few%s",
					         device->id, pass, obs.size(), r.cams_used, from_search ? " (searched)" : "");
					return r;
				}
				xrt_pose solved;
				if (!optimizer::optimizePoseMultiCamera(this->log_level, obs, r.Tcv_world_device, solved,
				                                        residuals)) {
					return r;
				}
				r.Tcv_world_device = solved;
				if (pass == 1) {
					// Drop the matches that don't fit the solved pose before the last solve.
					std::vector<std::vector<MultiCameraMatch>> kept(ncam);
					for (size_t i = 0; i < obs.size(); i++) {
						if (residuals[i] <= kMultiCameraOutlierPx) {
							kept[obs_src[i].first].push_back(
							    r.matches[obs_src[i].first][obs_src[i].second]);
						}
					}
					r.matches = std::move(kept);
				}
			}
			float worst = 0.0f;
			for (float res : residuals) {
				r.sq += res * res;
				worst = fmaxf(worst, res);
			}
			r.leds = obs.size();
			r.rms = sqrtf(r.sq / (float)residuals.size());
			xrt_vec3 d = r.Tcv_world_device.position;
			math_vec3_subtract(&Tcv_world_device_prior.position, &d);
			xrt_quat inv, dq;
			math_quat_invert(&Tcv_world_device_prior.orientation, &inv);
			math_quat_rotate(&inv, &r.Tcv_world_device.orientation, &dq);
			const float rot_deg = RAD_TO_DEG(2.0f * acosf(fminf(1.0f, fabsf(dq.w))));
			r.rot_deg = rot_deg;
			const bool off_prior =
			    from_search
			        ? rot_deg > (obs.size() > (size_t)kMultiCameraSearchMinLeds ? kMultiCameraSearchMaxTurnDeg
			                                                                         : kMultiCameraSearchMaxTurnFewDeg)
			        : (m_vec3_len(d) > debug_get_float_option_constellation_tracker_prior_snap_max_m() ||
			           rot_deg > debug_get_float_option_constellation_tracker_prior_snap_max_deg());
			if (worst > kMultiCameraMaxResidualPx || r.rms > kMultiCameraMaxRmsPx || off_prior ||
			    (from_search && r.leds < (size_t)kMultiCameraSearchMinLeds)) {
				CT_DEBUG(this,
				         "Multi-camera solve for device %d at %" PRId64 " turned down: %zu LEDs on %zu cameras, "
				         "rms %.2f px, worst %.2f px, %.3f m %.1f deg from the prediction%s",
				         device->id, ts, r.leds, r.cams_used, r.rms, worst, m_vec3_len(d), rot_deg,
				         from_search ? " (searched)" : "");
				return r;
			}
			r.ok = true;
			return r;
		};

		/*
		 * From the prediction first; from the search (multi_camera_search) when that fails. Not without a
		 * prediction: the search's poses are checked against its orientation, and without that the mirror-image
		 * fit onto the other controller's LEDs gets through (the 2026-11-19 replays, before either controller's
		 * first fix: the left controller put onto the right one at 1 cm, and the right onto the left).
		 */
		if (!prior.has_value()) {
			continue;
		}
		Refined best = refine(Tcv_world_device_prior, false);
		bool from_search = false;
		/*
		 * The search for a lost device (no solve for T_CONSTELLATION_LOST_MS): not again in the same blobs
		 * (lost_search_blobs_same). Every exposure otherwise: it finds lost controllers the single cameras don't, and
		 * paced like the single-camera search (every 4th exposure) the 21:18 replay's right controller lost fixes
		 * (42 -> 39%, gaps over 1 s 3 -> 7); every 2nd was mixed (45%, but 5 gaps over 1 s).
		 */
		bool search_now = true;
		if (!best.ok) {
			bool lost = true;
			{
				std::lock_guard<os::Mutex> lock(device->data_lock);
				if (device->locked_data.last_known_pose.has_value()) {
					lost = ts - device->locked_data.last_known_pose->timestamp_ns >
					       (int64_t)U_TIME_1MS_IN_NS * debug_get_num_option_constellation_tracker_lost_ms();
				}
			}
			const size_t di = (size_t)device->id % this->multi_search_blobs.size();
			std::lock_guard<std::mutex> g(this->multi_search_lock);
			if (lost) {
				auto &then = this->multi_search_blobs[di];
				bool same = then.size() == ncam && ts != this->multi_search_ns[di] &&
				            ts - this->multi_search_ns[di] < kLostSameRecheckNs;
				for (size_t c = 0; same && c < ncam; c++) {
					same = lost_search_blobs_same(then[c], slot.entries[c].blobs.data(),
					                              (uint32_t)slot.entries[c].blobs.size());
				}
				if (same) {
					search_now = false;
				} else {
					then.resize(ncam);
					for (size_t c = 0; c < ncam; c++) {
						lost_search_blobs_keep(then[c], slot.entries[c].blobs.data(),
						                       (uint32_t)slot.entries[c].blobs.size());
					}
					this->multi_search_ns[di] = ts;
				}
			} else {
				this->multi_search_blobs[di].clear();
			}
		}
		if (!best.ok && search_now) {
			xrt_quat q_imu;
			bool up_known = false;
			xrt_vec3 imu_up_in_device;
			const bool have_up = this->gravity_gate_deg > 0.0f && device->device->get_imu_orientation != NULL &&
			                     device->device->get_imu_orientation(device->device, ts, &q_imu, &up_known) &&
			                     up_known;
			if (have_up) {
				imu_up_in_device = device->imuUpInDevice(q_imu);
			}
			const int64_t search_start_ns = os_monotonic_get_ns();
			std::vector<MultiCameraHypothesis> hyps;
			uint32_t candidates = 0;
			const char *why = "";
			multi_camera_search(slot.entries, Tcv_cam_world, device, Tcv_world_device_prior,
			                    have_up ? &imu_up_in_device : nullptr,
			                    DEG_TO_RAD(this->gravity_gate_deg), hyps, candidates, why);
			const int64_t searched_ns = os_monotonic_get_ns();
			/*
			 * The search scores its candidates by a loose match (the single-camera tolerance, up to 1.5x an LED's
			 * size), which a wrong pose passes too: in the 21:18 replay most of its best candidates left the anchor's
			 * LEDs at ~1 px and the other cameras' at 5-15 px once solved together. So the best few distinct ones are
			 * refined, and the best that passes is taken, unless a different pose passes as well.
			 */
			std::vector<Refined> passed;
			for (size_t h = 0; h < hyps.size() && h < kMultiCameraSearchRefine; h++) {
				Refined r = refine(hyps[h].Tcv_world_device, true);
				if (!r.ok) {
					continue;
				}
				bool same = false;
				for (auto &p : passed) {
					if (multi_camera_same_pose(p.Tcv_world_device, r.Tcv_world_device)) {
						if (r.leds > p.leds || (r.leds == p.leds && r.rms < p.rms)) {
							p = std::move(r);
						}
						same = true;
						break;
					}
				}
				if (!same) {
					passed.push_back(std::move(r));
				}
			}
			std::sort(passed.begin(), passed.end(), [](const Refined &x, const Refined &y) {
				return x.leds != y.leds ? x.leds > y.leds : x.rms < y.rms;
			});
			const bool ambiguous = passed.size() > 1 && passed[1].leds >= passed[0].leds;
			CT_DEBUG(this,
			         "Multi-camera search for device %d at %" PRId64 ": %u candidates, %zu distinct, %zu refined "
			         "passed%s (%" PRId64 " + %" PRId64 " us)%s%s",
			         device->id, ts, candidates, hyps.size(), passed.size(), ambiguous ? ", ambiguous" : "",
			         (searched_ns - search_start_ns) / 1000, (os_monotonic_get_ns() - searched_ns) / 1000,
			         hyps.empty() ? ": " : "", why);
			if (!passed.empty() && !ambiguous) {
				best = std::move(passed[0]);
				from_search = true;
			}
		}
		bool from_two_light = false;
		if (!best.ok) {
			// Too few LEDs for the searches above: the 2-3 light search, right after a pose, at the prediction.
			std::optional<DeviceLastPose> last;
			{
				std::lock_guard<os::Mutex> lock(device->data_lock);
				last = device->locked_data.last_known_pose;
			}
			bool recent = last.has_value() && ts - last->timestamp_ns <= kTwoLightMaxLostNs;
			/*
			 * ... and only once the fusion has taken that pose in: its pose at that time within the same 5 cm of it.
			 * Just after a loss the prediction still comes from the state before it (the first 50 ms after a loss
			 * over 1 s: p90 58 cm off, against 1.5 cm 50-150 ms later); a 2-3 LED pose matched to it then was 57 cm
			 * off (20:58 replay).
			 */
			if (recent) {
				xrt_space_relation then = XRT_SPACE_RELATION_ZERO;
				device->sensor_fusion->getKeyframeTrackedPose(last->timestamp_ns, then);
				xrt_vec3 d = then.pose.position;
				math_vec3_subtract(&last->Txr_world_device.position, &d);
				recent = (then.relation_flags & XRT_SPACE_RELATION_POSITION_VALID_BIT) != 0 &&
				         m_vec3_len(d) <= debug_get_float_option_constellation_tracker_prior_snap_max_m();
			}
			if (recent) {
				const int64_t start_ns = os_monotonic_get_ns();
				std::vector<TwoLightResult> results;
				uint32_t candidates = 0;
				two_light_search(slot.entries, Tcv_cam_world, device, Tcv_world_device_prior.orientation,
				                 Tcv_world_device_prior.position,
				                 debug_get_float_option_constellation_tracker_prior_snap_max_m(), results, candidates);
				const bool ambiguous = results.size() > 1 && results[1].leds >= results[0].leds;
				CT_DEBUG(this,
				         "2-3 light search for device %d at %" PRId64 ": %u candidates, %zu passed%s (%" PRId64
				         " us)",
				         device->id, ts, candidates, results.size(), ambiguous ? ", ambiguous" : "",
				         (os_monotonic_get_ns() - start_ns) / 1000);
				if (!results.empty() && !ambiguous) {
					TwoLightResult &r = results[0];
					best.ok = true;
					best.Tcv_world_device = r.Tcv_world_device;
					best.matches = std::move(r.matches);
					best.leds = r.leds;
					best.cams_used = r.cams_used;
					best.sq = r.sq;
					best.rms = r.rms;
					best.rot_deg = 0.0f;
					from_two_light = true;
				}
			}
		}
		if (!best.ok && search_now && debug_get_bool_option_constellation_far_few_light()) {
			// Lost for longer: 2 LEDs each in two cameras, around where it was last seen (kFarFewLightMinLeds).
			std::optional<DeviceLastPose> last;
			{
				std::lock_guard<os::Mutex> lock(device->data_lock);
				last = device->locked_data.last_known_pose;
			}
			const int64_t since = last.has_value() ? ts - last->timestamp_ns : 0;
			if (since > kTwoLightMaxLostNs && since < kFarFewLightMaxLostNs) {
				xrt_pose Tcv_last;
				math_pose_convert_from_opencv(&last->Txr_world_device, &Tcv_last);
				std::vector<TwoLightResult> results;
				uint32_t candidates = 0;
				two_light_search(slot.entries, Tcv_cam_world, device, Tcv_world_device_prior.orientation,
				                 Tcv_last.position, kFarFewLightMaxFromLastM, results, candidates);
				std::erase_if(results, [](const TwoLightResult &r) {
					return r.cams_used < 2 || r.leds < kFarFewLightMinLeds;
				});
				// Sorted by LEDs: none other with as many.
				bool sure = !results.empty() && !(results.size() > 1 && results[1].leds >= results[0].leds);
				if (sure && results[0].leds < kFarFewLightSureLeds) {
					std::lock_guard<std::mutex> g(this->multi_search_lock);
					auto &seen = this->few_light_seen[(size_t)device->id % this->few_light_seen.size()];
					const xrt_vec3 now = results[0].Tcv_world_device.position;
					const int64_t dt = ts - seen.timestamp_ns;
					sure = dt > 0 && dt < kFarFewLightConfirmNs &&
					       m_vec3_len(m_vec3_sub(now, seen.Tcv_world_device)) <
					           kFarFewLightConfirmSlackM + kFarFewLightConfirmMps * (float)time_ns_to_s(dt);
					seen = {ts, now};
				}
				CT_DEBUG(this, "Far few-light search for device %d at %" PRId64 ": %u candidates, %zu passed%s",
				         device->id, ts, candidates, results.size(), sure ? ", taken" : "");
				if (sure) {
					TwoLightResult &r = results[0];
					best.ok = true;
					best.Tcv_world_device = r.Tcv_world_device;
					best.matches = std::move(r.matches);
					best.leds = r.leds;
					best.cams_used = r.cams_used;
					best.sq = r.sq;
					best.rms = r.rms;
					best.rot_deg = 0.0f;
					from_two_light = true;
				}
			}
		}
		if (!best.ok) {
			continue;
		}
		Tcv_world_device = best.Tcv_world_device;
		std::vector<std::vector<MultiCameraMatch>> &matches = best.matches;
		const size_t cams_used = best.cams_used;
		const float sq = best.sq;
		const float rms = best.rms;
		const size_t nleds = best.leds;

		xrt_pose Txr_world_device;
		math_pose_convert_from_opencv(&Tcv_world_device, &Txr_world_device);
		if (!this->passesImuChecks(device, ts, Txr_world_device.orientation)) {
			continue;
		}

		// Accepted: each camera's matched LEDs to the fusion (it combines a keyframe's cameras), once to the device.
		size_t primary = 0;
		for (size_t c = 0; c < ncam; c++) {
			if (matches[c].size() > matches[primary].size()) {
				primary = c;
			}
		}
		t_constellation_tracker_sample out = {};
		out.timestamp_ns = ts;
		out.sequence_id = slot.entries[primary].sequence_id;
		out.has_world_pose = true;
		out.world_pose = Txr_world_device;
		out.mosaic_index = slot.entries[primary].mosaic_index;
		out.camera_index = slot.entries[primary].camera_index;
		float brightness = 0.0f;
		uint32_t nbright = 0;
		xrt_pose Tcv_cam_device_primary = XRT_POSE_IDENTITY;
		for (size_t c = 0; c < ncam; c++) {
			if (matches[c].empty()) {
				continue;
			}
			MultiCameraEntry &e = slot.entries[c];
			auto cs = std::make_unique<CameraSample>();
			cs->source = e.source;
			cs->id = e.id;
			cs->sequence_id = e.sequence_id;
			cs->timestamp_ns = ts;
			cs->blob_count = (uint32_t)std::min<size_t>(camera_blobs[c].size(), XRT_CONSTELLATION_MAX_BLOBS_PER_FRAME);
			std::copy(camera_blobs[c].begin(), camera_blobs[c].begin() + cs->blob_count, cs->blobs);
			for (uint32_t b = 0; b < cs->blob_count; b++) {
				if (cs->blobs[b].matched_device_id == device->id) {
					cs->blobs[b].matched_device_id = XRT_CONSTELLATION_INVALID_DEVICE_ID;
					cs->blobs[b].matched_device_led_id = XRT_CONSTELLATION_INVALID_LED_ID;
				}
			}
			float cam_bright = 0.0f;
			for (const auto &m : matches[c]) {
				if ((uint32_t)m.blob >= cs->blob_count) {
					continue;
				}
				t_blob &b = cs->blobs[m.blob];
				const t_constellation_tracker_led &led = device->params.led_model.leds[m.led];
				b.matched_device_id = device->id;
				b.matched_device_led_id = led.id;
				cam_bright += b.brightness;
				brightness += b.brightness;
				nbright++;
				if (led.id >= 0 && (size_t)led.id < ARRAY_SIZE(out.leds)) {
					out.leds[led.id].observed = true;
					out.leds[led.id].brightness = b.brightness;
					out.leds[led.id].greysum = b.greysum;
				}
			}
			cs->Txr_world_cam = e.Txr_world_cam;
			cs->mosaic_index = e.mosaic_index;
			cs->camera_index = e.camera_index;
			xrt_pose Tcv_cam_device;
			math_pose_transform(&Tcv_cam_world[c], &Tcv_world_device, &Tcv_cam_device);
			if (c == primary) {
				Tcv_cam_device_primary = Tcv_cam_device;
			}
			// The LEDs are this device's for the rest of this exposure: another device's solve can't take them.
			for (const auto &m : matches[c]) {
				e.blobs[m.blob].matched_device_id = device->id;
			}
			DeviceState &ds = cs->putDeviceState(device->id);
			ds.Txr_world_device_prior = prior;
			ds.found_pose = FoundDevicePose{
			    .Tcv_cam_device = Tcv_cam_device,
			    .average_blob_brightness = cam_bright / (float)matches[c].size(),
			};
			ds.solve_type = CONSTELLATION_SOLVE_TYPE_MULTI_CAMERA;
			device->sensor_fusion->pushCameraSample(this, *cs);
			// Carry the labels to this camera's next frame, as an accepted single-camera pose does.
			auto tbo = cs->toBlobObservation();
			t_blobwatch_mark_blob_device(e.source, &tbo, device->id);
		}
		out.average_brightness = nbright > 0 ? brightness / (float)nbright : 0.0f;
		out.metrics = {
		    .matched_blob_count = (uint32_t)nleds,
		    .visible_led_count = (uint32_t)nleds,
		    .reprojection_error = rms,
		};
		t_constellation_tracker_device_push_sample(device->device, &out);

		{
			std::unique_lock<os::Mutex> lock(device->data_lock);
			device->locked_data.last_known_pose = DeviceLastPose(Txr_world_device, Tcv_cam_device_primary, ts);
		}
		if (device->joint && nleds >= 5) {
			joint_start(this, *device, ts, Txr_world_device);
		}
		joint_note_other_fix(*device, ts);
		pose_metrics score = {};
		score.matched_blobs = (uint32_t)nleds;
		score.visible_leds = (uint32_t)nleds;
		score.reprojection_error = sq;
		score.fit_error = sq;
		loss_note_accepted(this, device, slot.entries[primary].camera_index, score, true, ts,
		                   "the multi-camera fit");
		diag_dev_inc(this, device->id, &TrackerDiag::Dev::accepted);
		diag_dev_inc(this, device->id, &TrackerDiag::Dev::multi_camera);
		if (from_search) {
			diag_dev_inc(this, device->id, &TrackerDiag::Dev::multi_camera_search);
		}
		if (from_two_light) {
			diag_dev_inc(this, device->id, &TrackerDiag::Dev::multi_camera_two_light);
		}
		CT_DEBUG(this,
		         "Multi-camera solve for device %d at %" PRId64 ": %zu LEDs on %zu cameras, rms %.2f px, %.1f deg from "
		         "the prediction%s",
		         device->id, ts, nleds, cams_used, rms, best.rot_deg,
		         from_search ? " (searched)" : (from_two_light ? " (2-3 lights)" : ""));
	}
}

/*
 *
 * DeviceLastPose implementations
 *
 */

DeviceLastPose::DeviceLastPose(xrt_pose Txr_world_device, xrt_pose Tcv_cam_device, timepoint_ns timestamp_ns)
    : Txr_world_device(Txr_world_device), Tcv_cam_device(Tcv_cam_device), timestamp_ns(timestamp_ns)
{}

/*
 *
 * Device implementations
 *
 */

/*
 * The device's up (gravity's) in its own frame, from its IMU orientation. The IMU checks compare it with each
 * candidate's up. It used to be a learned up (T_CONSTELLATION_IMU_UP_LEARN, a mitigation) that absorbed the IMU's
 * tilt drift; the drift is now corrected in the device's own fusion from the accepted optical poses
 * (pssense_optical_tilt.h), so the IMU's up is gravity's.
 */
xrt_vec3
Device::imuUpInDevice(const xrt_quat &q_imu)
{
	const xrt_vec3 up = XRT_VEC3_UNIT_Y;
	xrt_quat inv;
	math_quat_invert(&q_imu, &inv);
	xrt_vec3 out;
	math_quat_rotate_vec3(&inv, &up, &out);
	return out;
}

Device::Device(ConstellationTracker *tracker,
               t_constellation_tracker_device_params *params,
               t_constellation_tracker_device *device,
               t_constellation_device_id_t id)
    : params(*params), original_led_model(params->led_model), device(device), id(id), tracker(tracker), data_lock(),
      locked_data({.last_known_pose = std::nullopt})
{
	this->imu_sink = {
	    .push_imu =
	        [](xrt_imu_sink *ptr, xrt_imu_sample *sample) {
		        auto self = Device::fromXrtImuSink(ptr);
		        self->pushImuSample(*sample);
	        },
	};
	params->imu_sink = &this->imu_sink;

	// Copy the LED model leds into safe memory, since we want to mutate it into OpenCV space
	this->params.led_model.leds = new t_constellation_tracker_led[this->params.led_model.led_count];
	memcpy(this->params.led_model.leds, params->led_model.leds,
	       sizeof(t_constellation_tracker_led) * this->params.led_model.led_count);

	// flip all LEDs from OpenXR -> OpenCV coordinate space, since the tracker works in OpenCV space
	for (uint32_t i = 0; i < this->params.led_model.led_count; i++) {
		t_constellation_tracker_led &dst = this->params.led_model.leds[i];
		const t_constellation_tracker_led &src = params->led_model.leds[i];

		dst = src;
		math_vec3_convert_from_opencv(&src.position, &dst.position);
		math_vec3_convert_from_opencv(&src.normal, &dst.normal);
	}

	this->search_model = t_constellation_search_model_new(this->id, &this->params.led_model);

	if (debug_get_num_option_constellation_joint() > 0) {
		this->joint = std::make_unique<joint::Estimator>();
		this->joint->degraded_enabled = debug_get_bool_option_constellation_degraded();
		this->joint->agree_enabled = debug_get_bool_option_constellation_agree();
		std::vector<joint::Led> leds;
		for (size_t i = 0; i < this->params.led_model.led_count; i++) {
			// The model's LEDs were turned to OpenCV axes; the estimator works in OpenXR's.
			xrt_vec3 at, normal;
			math_vec3_convert_from_opencv(&this->params.led_model.leds[i].position, &at);
			math_vec3_convert_from_opencv(&this->params.led_model.leds[i].normal, &normal);
			leds.push_back({{at.x, at.y, at.z}, {normal.x, normal.y, normal.z}});
		}
		this->joint->set_leds(std::move(leds));
		this->joint->set_trace_id((int)this->id);
	}
}

Device::~Device()
{
	// Clear the sensor fusion so it gets destructed.
	this->sensor_fusion.reset();

	if (this->search_model) {
		t_constellation_search_model_free(this->search_model);
		this->search_model = nullptr;
	}

	if (this->params.led_model.leds) {
		delete[] this->params.led_model.leds;
		this->params.led_model.leds = nullptr;
	}
}

void
Device::pushImuSample(xrt_imu_sample &sample)
{
	this->tracker->rig_calibration->pushImuSample(this->id, sample);

	if (this->joint) {
		this->joint->push_imu(sample.timestamp_ns,
		                      {sample.gyro_rad_secs.x, sample.gyro_rad_secs.y, sample.gyro_rad_secs.z},
		                      {sample.accel_m_s2.x, sample.accel_m_s2.y, sample.accel_m_s2.z});
	}

	this->sensor_fusion->pushImuSample(sample);

	// The recorder's IMU sink for this device, if a recorder exists.
	xrt_tracking_sinks *euroc_sinks = this->tracker->euroc_sinks.load();
	int32_t euroc_idx = this->euroc_imu_index.load();
	xrt_imu_sink *euroc_imu_sink =
	    (euroc_sinks != nullptr && euroc_idx >= 0) ? euroc_sinks->imus[euroc_idx] : nullptr;

	if (euroc_imu_sink != nullptr) {
		xrt_sink_push_imu(euroc_imu_sink, &sample);
	}
}

/*
 *
 * ConstellationTracker implementations
 *
 */

ConstellationTracker::ConstellationTracker(t_constellation_tracker_params *params)
    : log_level(debug_get_log_option_constellation_tracker_log()), params(*params), rig_calibration_lock()
{
	this->ceres_context.reset(ceres::Context::Create());
	this->gravity_gate_deg = debug_get_float_option_constellation_tracker_gravity_gate_deg();
	this->gyro_gate_deg = debug_get_float_option_constellation_tracker_gyro_gate_deg();

	// If the deterministic flag is set, we enable single-threaded processing, and mark it as deterministic.
	if ((params->flags & T_CONSTELLATION_TRACKER_FLAGS_DETERMINISTIC) != 0) {
		this->deterministic = true;
	}

	this->mosaics.reserve(params->num_mosaics);

	// Fill in our internal data structures based on the provided params
	for (uint32_t mosaic_idx = 0; mosaic_idx < params->num_mosaics; mosaic_idx++) {
		const t_constellation_tracker_camera_mosaic &mosaic_params = params->mosaics[mosaic_idx];

		std::shared_ptr<CameraMosaic> mosaic = std::make_shared<CameraMosaic>(this, mosaic_params, mosaic_idx);

		// Assert pointer stability!
		assert(mosaic->cameras.capacity() >= mosaic_params.num_cameras);

		for (uint32_t cam_idx = 0; cam_idx < mosaic_params.num_cameras; cam_idx++) {
			const t_constellation_tracker_camera &camera_params = mosaic_params.cameras[cam_idx];

			// This can't be in the constructor since the `shared_ptr` of the `mosaic` isn't formed
			// yet, but the camera needs to own a weak_ptr to it's mosaic.
			mosaic->cameras.push_back(
			    std::make_unique<Camera>(this, mosaic, camera_params, &this->log_level, cam_idx));
		}

		this->mosaics.push_back(mosaic);
	}

	// Fill in the blob sinks for each camera
	for (size_t i = 0; i < this->mosaics.size(); i++) {
		std::shared_ptr<CameraMosaic> &mosaic = this->mosaics[i];

		for (size_t j = 0; j < mosaic->cameras.size(); j++) {
			Camera *camera = mosaic->cameras[j].get();

			params->mosaics[i].cameras[j].blob_sink = &camera->base;
		}
	}

	std::string data_recorder_output = debug_get_option_constellation_tracker_data_recorder_output();
	if (!data_recorder_output.empty()) {
		this->data_recorder = std::make_unique<DataRecorder>(this, data_recorder_output);
		CT_INFO(this, "Constellation tracker data recorder enabled, outputting to %s",
		        data_recorder_output.c_str());
	}

	if (debug_get_bool_option_constellation_tracker_enable_rerun()) {
#ifdef XRT_FEATURE_RERUN
		this->rerun_stream = std::make_unique<RerunContext>();
		CT_INFO(this, "Constellation tracker Rerun stream enabled, outputting to constellation_tracker.rerun");

		if (debug_get_bool_option_constellation_tracker_rerun_spawn()) {
			this->rerun_stream->spawnViewer();
		} else {
			this->rerun_stream->stream->connect_grpc().exit_on_failure();
		}
#else
		CT_ERROR(this, "Rerun stream requested but XRT_FEATURE_RERUN is not enabled");
#endif
	}

	this->rig_calibration = std::make_unique<rig_calibration::RigCalibration>();

	for (auto &mosaic : this->mosaics) {
		for (auto &camera : mosaic->cameras) {
			// The solve works in OpenCV space, and its world is the tracking origin: that is the frame the
			// solved poses are written back into below in checkSensorCalibration.
			xrt_pose Tcv_origin_cam;
			math_pose_convert_from_opencv(&camera->locked_data.Txr_origin_cam, &Tcv_origin_cam);

			// Add the camera to the sensor calibration job
			this->rig_calibration->addCamera({
			    .mosaic_idx = mosaic->index,
			    .camera_idx = camera->index,
			    .params = camera->model,
			    .Tcv_world_cam = Tcv_origin_cam,
			    .has_concrete_pose = camera->locked_data.has_concrete_pose,
			});
		}
	}

	/*
	 * Head camera calibration: the first mosaic, if its cameras ride on a moving origin with concrete poses (a
	 * headset's), calibrated against each other. A correction saved for this unit applies from the start.
	 */
	if (debug_get_bool_option_constellation_tracker_head_calib() && !this->mosaics.empty() &&
	    this->mosaics[0]->cameras.size() >= 2 && this->mosaics[0]->cameras.size() <= head_rig::kMaxCameras) {
		auto &mosaic = this->mosaics[0];
		bool concrete = true;
		for (auto &camera : mosaic->cameras) {
			concrete = concrete && camera->locked_data.has_concrete_pose;
		}
		if (concrete) {
			xrt_pose Tcv_origin_cam0, inv0;
			math_pose_convert_from_opencv(&mosaic->cameras[0]->Txr_origin_cam_factory, &Tcv_origin_cam0);
			math_pose_invert(&Tcv_origin_cam0, &inv0);
			std::vector<xrt_pose> factory;
			std::vector<head_rig::CameraIntrinsics> intr;
			for (auto &camera : mosaic->cameras) {
				xrt_pose Tcv_origin_cam, T0c;
				math_pose_convert_from_opencv(&camera->Txr_origin_cam_factory, &Tcv_origin_cam);
				math_pose_transform(&inv0, &Tcv_origin_cam, &T0c);
				factory.push_back(T0c);
				const auto &k = camera->model.calib_pinhole;
				intr.push_back({k.fx, k.fy, k.cx, k.cy});
			}
			std::string dir = debug_get_option_constellation_tracker_head_calib_dir();
			if (dir.empty()) {
				char buf[1024];
				u_file_get_config_dir(buf, sizeof(buf));
				dir = buf;
			}
			this->head_rig_mosaic = mosaic;
			this->head_rig = std::make_unique<head_rig::HeadRigCalibration>(
			    factory, intr, dir,
			    (int64_t)debug_get_num_option_constellation_tracker_head_calib_min_s() * U_TIME_1S_IN_NS,
			    this->log_level, debug_get_bool_option_constellation_tracker_head_calib_recalibrate());
			for (size_t i = 0; i < factory.size(); i++) {
				const xrt_pose &p = factory[i];
				CT_INFO(this,
				        "Head camera calibration: headset's camera %zu in camera 0 (factory): %.2f %.2f %.2f cm, "
				        "quat %.5f %.5f %.5f %.5f, fx %.3f",
				        i, p.position.x * 100.0, p.position.y * 100.0, p.position.z * 100.0, p.orientation.x,
				        p.orientation.y, p.orientation.z, p.orientation.w, intr[i].fx);
			}
			const head_rig::Correction c = this->head_rig->current();
			if (c.valid) {
				this->applyHeadRig(c);
			}
		}
	}

	CT_DEBUG(this, "Created constellation tracker with %zu mosaics", this->mosaics.size());
}

void
ConstellationTracker::applyHeadRig(const head_rig::Correction &c)
{
	if (!this->head_rig_mosaic) {
		return;
	}
	auto &cameras = this->head_rig_mosaic->cameras;
	xrt_pose Tcv_origin_cam0, inv0;
	math_pose_convert_from_opencv(&cameras[0]->Txr_origin_cam_factory, &Tcv_origin_cam0);
	math_pose_invert(&Tcv_origin_cam0, &inv0);
	for (size_t i = 0; i < cameras.size(); i++) {
		auto &camera = cameras[i];
		xrt_pose Tcv_origin_cam, T0c, Tcv_new, Txr_new;
		math_pose_convert_from_opencv(&camera->Txr_origin_cam_factory, &Tcv_origin_cam);
		math_pose_transform(&inv0, &Tcv_origin_cam, &T0c);
		const xrt_pose T0c_new = head_rig::corrected_cam0_cam(c, i, T0c);
		math_pose_transform(&Tcv_origin_cam0, &T0c_new, &Tcv_new);
		math_pose_convert_from_opencv(&Tcv_new, &Txr_new); // its own inverse: back to OpenXR axes
		{
			std::unique_lock<os::Mutex> lock(camera->processing_lock);
			camera->locked_data.Txr_origin_cam = Txr_new;
		}
		camera->lens_scale.store(c.valid ? (float)c.lens[i] : 1.0f, std::memory_order_relaxed);
		CT_INFO(this, "Head camera calibration: camera %zu turn %.2f %.2f %.2f deg, shift %.1f %.1f %.1f mm, lens %.4f",
		        i, c.turn[i].x * 180.0 / M_PI, c.turn[i].y * 180.0 / M_PI, c.turn[i].z * 180.0 / M_PI,
		        c.shift[i].x * 1000.0, c.shift[i].y * 1000.0, c.shift[i].z * 1000.0, c.valid ? c.lens[i] : 1.0);
	}
}

void
ConstellationTracker::headRigCollect(const CameraSample &sample)
{
	if (!this->head_rig || sample.mosaic_index != this->head_rig_mosaic->index ||
	    sample.camera_index >= this->head_rig_mosaic->cameras.size() ||
	    !this->head_rig->wants(sample.timestamp_ns)) {
		return;
	}
	const Camera &camera = *this->head_rig_mosaic->cameras[sample.camera_index];
	const float cx = camera.model.calib_pinhole.cx, cy = camera.model.calib_pinhole.cy;
	for (uint32_t i = 0; i < sample.device_count; i++) {
		const DeviceState &state = sample.device_states[i];
		if (!state.found_pose.has_value() || state.found_pose->handled) {
			continue;
		}
		const Device *device = nullptr;
		for (const auto &d : this->devices) {
			if (d->id == state.device_id) {
				device = d.get();
			}
		}
		if (device == nullptr || device->search_model == nullptr) {
			continue;
		}
		const t_constellation_tracker_led_model *leds = device->search_model->led_model;
		std::vector<head_rig::Observation> obs;
		for (uint32_t b = 0; b < sample.blob_count; b++) {
			const t_blob &blob = sample.blobs[b];
			if (blob.matched_device_id != state.device_id ||
			    blob.matched_device_led_id == XRT_CONSTELLATION_INVALID_LED_ID) {
				continue;
			}
			for (uint32_t l = 0; l < leds->led_count; l++) {
				if (leds->leds[l].id == blob.matched_device_led_id) {
					// Raw pixels: the lens scale this sample's blobs got undone.
					obs.push_back({(uint8_t)sample.camera_index,
					               (blob.center_undistorted.x - cx) * sample.lens_scale + cx,
					               (blob.center_undistorted.y - cy) * sample.lens_scale + cy,
					               leds->leds[l].position});
					break;
				}
			}
		}
		this->head_rig->push(sample.timestamp_ns, (uint8_t)sample.camera_index, (uint8_t)state.device_id,
		                     state.found_pose->Tcv_cam_device, obs);
	}
	head_rig::Correction accepted;
	if (this->head_rig->takeAccepted(accepted)) {
		this->applyHeadRig(accepted);
	}
}

ConstellationTracker::~ConstellationTracker()
{
	if (this->rig_calibration_thread.initialized) {
		os_thread_helper_destroy(&this->rig_calibration_thread);
	}

	CT_DEBUG(this, "Destroying constellation tracker");
}

bool
ConstellationTracker::needSensorCalibration()
{
	bool need_sensor_calibration = false;

	// Check if any cameras need calibration.
	for (const auto &mosaic : this->mosaics) {
		for (const auto &camera : mosaic->cameras) {
			if (!camera->locked_data.has_concrete_pose) {
				need_sensor_calibration = true;
			}
		}
	}

	return need_sensor_calibration;
}

bool
ConstellationTracker::checkSensorCalibration()
{
	std::unique_lock<os::Mutex> lock(this->rig_calibration_lock);

	if (this->running_calibration) {
		return true;
	}

	uint32_t num_cameras = 0;
	for (const auto &mosaic : this->mosaics) {
		num_cameras += mosaic->cameras.size();
	}

	// No calibration needed
	if (!this->needSensorCalibration()) {
		return true;
	}

	auto &calib = this->rig_calibration;

	// Start collecting data if we haven't
	if (!calib->isCollectingData()) {
		calib->beginCollectingData();

		// Enable the first device, disable all others, for the purposes of clean data.
		bool is_first = true;
		for (auto &device : this->devices) {
			device->enabled.store(is_first);
			is_first = false;
		}
	}

	size_t num_samples;
	if (!calib->numSamplesForBestDevice(num_samples)) {
		// Nothing yet
		return true;
	}

	// @todo Figure out a good number for this, it probably is going to depend on time, "seen by multiple cameras at
	//       once", and other factors rather than pure sample count?
	if (num_samples < (num_cameras * 1500)) {
		return true;
	}

	// Stop collecting data
	calib->endCollectingData();

	if (!this->rig_calibration_thread.initialized) {
		os_thread_helper_init(&this->rig_calibration_thread);
	}

	// If one was already running, wait for it to stop.
	os_thread_helper_stop_and_wait(&this->rig_calibration_thread);

	// Mark that we're now going to be running one
	this->running_calibration = true;

	// Try to start the new thread
	os_thread_helper_start(&this->rig_calibration_thread, run_room_calibration_func, this);

	return true;
}

void
ConstellationTracker::setupVariableTracking()
{
	u_var_add_root(this, "Constellation Tracker", true);
	u_var_add_log_level(this, &this->log_level, "Log Level");

	this->euroc_toggle_btn.cb = [](void *ptr) {
		auto *self = static_cast<ConstellationTracker *>(ptr);

		// This runs from the GUI with the u_var lock held, so we can't add/remove u_var roots here. Hand the
		// work to a thread, and drop the click if the previous one hasn't finished.
		if (self->euroc_toggle_pending.exchange(true)) {
			return;
		}
		if (self->euroc_toggle_thread.joinable()) {
			self->euroc_toggle_thread.join();
		}

		self->euroc_session_wanted = !self->euroc_session_wanted;
		bool wanted = self->euroc_session_wanted;
		snprintf(self->euroc_toggle_btn.label, sizeof(self->euroc_toggle_btn.label), "%s",
		         wanted ? "Destroy EuRoC recorder" : "Create EuRoC recorder");

		self->euroc_toggle_thread = std::thread([self, wanted]() {
			os_thread_name_self("CT euroc");
			self->setEurocRecorderSession(wanted);
			self->euroc_toggle_pending = false;
		});
	};
	this->euroc_toggle_btn.ptr = this;
	snprintf(this->euroc_toggle_btn.label, sizeof(this->euroc_toggle_btn.label), "Create EuRoC recorder");
	u_var_add_button(this, &this->euroc_toggle_btn, "EuRoC Recorder");

	uint32_t mosaic_idx = 0;
	for (auto &mosaic : this->mosaics) {
		uint32_t camera_idx = 0;
		for (auto &camera : mosaic->cameras) {
			auto str =
			    "Camera " + std::to_string(camera_idx) + " (Mosaic " + std::to_string(mosaic_idx) + ")";
			u_var_add_gui_header(this, nullptr, str.c_str());

			u_var_add_sink_debug(this, &camera->fast_processing_thread_data.debug_sink,
			                     "Blob Debug Sink (Fast)");
			u_var_add_sink_debug(this, &camera->slow_processing_thread_data.debug_sink,
			                     "Blob Debug Sink (Slow)");

			u_var_add_pose(this, &camera->locked_data.Txr_origin_cam, "Camera Origin Pose");
			u_var_add_bool(this, &camera->locked_data.has_concrete_pose, "Has Concrete Pose");

			camera->scribble_settings.setupDebugTracking(this);

			camera_idx++;
		}
		mosaic_idx++;
	}
}

EurocRecorderSession::~EurocRecorderSession()
{
	// Remove the root first so the GUI can't touch the recorder while its nodes are destroyed.
	u_var_remove_root(this);
	xrt_frame_context_destroy_nodes(&this->xfctx);
}

void
ConstellationTracker::shutdownEurocRecorderSession()
{
	if (this->euroc_toggle_thread.joinable()) {
		this->euroc_toggle_thread.join();
	}
	this->setEurocRecorderSession(false);
}

void
ConstellationTracker::setEurocRecorderSession(bool enabled)
{
	if (!enabled) {
		if (!this->euroc_session) {
			return;
		}

		this->euroc_sinks.store(nullptr);

		{
			std::shared_lock lock(this->device_lock);
			for (auto &device : this->devices) {
				device->euroc_imu_index = -1;
			}
			for (auto &mosaic : this->mosaics) {
				for (auto &camera : mosaic->cameras) {
					camera->euroc_cam_index = -1;
				}
			}
		}

		this->euroc_session.reset();
		return;
	}

	if (this->euroc_session) {
		return;
	}

	auto session = std::make_unique<EurocRecorderSession>();

	euroc_recorder_settings settings;
	U_ZERO(&settings);
	settings.record_from_start = false;
	settings.constellation_recording = true;
	settings.camera_model_valid = true;

	{
		std::shared_lock lock(this->device_lock);

		if (this->devices.size() > XRT_TRACKING_MAX_IMUS) {
			CT_ERROR(this, "Too many devices (%zu) for a EuRoC recorder, max is %d", this->devices.size(),
			         XRT_TRACKING_MAX_IMUS);
			return;
		}

		// Flatten the mosaics into a single list of cameras
		timepoint_ns now_ns = os_monotonic_get_ns();
		uint32_t cam_count = 0;
		for (auto &mosaic : this->mosaics) {
			for (auto &camera : mosaic->cameras) {
				if (cam_count >= XRT_TRACKING_MAX_CAMS) {
					CT_ERROR(this, "Too many cameras for a EuRoC recorder, max is %d",
					         XRT_TRACKING_MAX_CAMS);
					return;
				}

				// Map (mosaic, camera) -> recorder camera index
				camera->euroc_cam_index = (int32_t)cam_count;
				settings.camera_model.intrinsics[cam_count] = camera->calibration;
				settings.camera_model.poses[cam_count] =
				    camera->getWorldPose(now_ns).value_or(xrt_pose XRT_POSE_IDENTITY);
				cam_count++;
			}
		}
		settings.cam_count = cam_count;

		// Hand the recorder the original (OpenXR frame) LED models, the tracker's own are in OpenCV space.
		uint32_t imu_count = 0;
		for (auto &device : this->devices) {
			// Map device ID -> recorder IMU index
			device->euroc_imu_index = (int32_t)imu_count;
			settings.constellation.led_models[imu_count] = &device->original_led_model;
			settings.constellation.imu_calibrations[imu_count] = &device->params.imu_calibration;
			imu_count++;
		}
		settings.imu_count = imu_count;
	}

	session->sinks = euroc_recorder_create(&session->xfctx, &settings);

	snprintf(session->camera_info, sizeof(session->camera_info), "%u", settings.cam_count);
	snprintf(session->device_info, sizeof(session->device_info), "%u", settings.imu_count);

	EurocRecorderSession *raw = session.get();
	u_var_add_root(raw, "Constellation EuRoC Recorder", true);
	u_var_add_ro_text(raw, raw->camera_info, "Cameras");
	u_var_add_ro_text(raw, raw->device_info, "Devices");
	euroc_recorder_add_ui(raw->sinks, raw, "");

	this->euroc_session = std::move(session);

	// Everything is set up, let the push paths see the sinks.
	this->euroc_sinks.store(this->euroc_session->sinks);
}

t_constellation_device_id_t
ConstellationTracker::addDevice(t_constellation_tracker_device_params *params, t_constellation_tracker_device *device)
{
	if (params->led_model.led_count > XRT_CONSTELLATION_MAX_LEDS_PER_DEVICE) {
		throw std::runtime_error("Device has too many LEDs, maximum is " +
		                         std::to_string(XRT_CONSTELLATION_MAX_LEDS_PER_DEVICE));
	}

	std::unique_lock lock(this->device_lock);

	if (this->devices.size() >= XRT_CONSTELLATION_MAX_DEVICES) {
		throw std::runtime_error("Maximum number of devices already added to constellation tracker");
	}

	t_constellation_device_id_t id = this->next_device_id++;

	this->devices.push_back(std::make_unique<Device>(this, params, device, id));

	CT_DEBUG(this, "Added device with ID %d to constellation tracker", id);

	const auto &new_device = this->devices.back();

	// Enable the device if there's no calibration needed or this is the only device
	if (!this->needSensorCalibration() || this->devices.size() == 1) {
		new_device->enabled.store(true);
	}

	if (this->data_recorder) {
		this->data_recorder->recordDeviceInfo(*new_device);
	}

	new_device->sensor_fusion = std::make_unique<sensor_fusion::SensorFusion>( //
	    this->ceres_context.get(),                                             //
	    this->deterministic,                                                   //
	    id,                                                                    //
	    new_device->search_model->led_model,                                   //
	    new_device->params.imu_calibration);                                   //

	this->rig_calibration->addDevice(id, new_device->params.imu_calibration);

	for (auto &mosaic : this->mosaics) {
		for (auto &camera : mosaic->cameras) {
			// Add the camera to the sensor fusion job
			new_device->sensor_fusion->addCamera({
			    .mosaic_idx = mosaic->index,
			    .camera_idx = camera->index,
			    .params = camera->model,
			});
		}
	}

	return id;
}

void
ConstellationTracker::removeDevice(t_constellation_device_id_t device_id)
{
	std::unique_lock lock(this->device_lock);

	size_t index = 0;
	for (auto &device : this->devices) {
		if (device->id == device_id) {
			break;
		}
		index++;
	}

	if (index == this->devices.size()) {
		throw std::invalid_argument("The device ID is not present in the device list.");
	}

	// Remove the device
	this->devices.erase(this->devices.begin() + index);

	this->rig_calibration->removeDevice(device_id);
}

void
ConstellationTracker::getTrackedPose(t_constellation_device_id_t device_id,
                                     timepoint_ns when_ns,
                                     xrt_space_relation &out_relation)
{
	out_relation = XRT_SPACE_RELATION_ZERO;

	std::shared_lock lock(this->device_lock);
	for (const auto &device : this->devices) {
		if (device->id != device_id) {
			continue;
		}

		if (!(joint_leads(*device) && joint_relation(*device->joint, when_ns, out_relation))) {
			device->sensor_fusion->getTrackedPose(when_ns, out_relation);
		}
		// The driver's display path: bound the predicted speed here too, so an impossible one is never shown.
		clampReportedVelocity(out_relation);

		return;
	}

	throw std::runtime_error("Device missing, failed to get tracked pose.");
}

}; // namespace xrt::tracking::constellation

using namespace xrt::tracking::constellation;

void *
constellation_tracker_camera_slow_thread(void *ptr)
{
	Camera *camera = (Camera *)ptr;
	{
		char name[16];
		snprintf(name, sizeof(name), "CT cam%u slow", (unsigned)camera->index);
		os_thread_name_self(name);
	}

	os_thread_helper_lock(&camera->slow_processing_thread);
	while (os_thread_helper_is_running_locked(&camera->slow_processing_thread)) {
		os_thread_helper_wait_locked(&camera->slow_processing_thread);

		std::optional<CameraSample> maybe_sample = camera->slow_processing_thread_data.sample;
		camera->slow_processing_thread_data.sample.reset();

		os_thread_helper_unlock(&camera->slow_processing_thread);

		if (auto sample = maybe_sample) {
			camera->processSampleSlow(*sample);
		}

		os_thread_helper_lock(&camera->slow_processing_thread);
	}
	os_thread_helper_unlock(&camera->slow_processing_thread);

	return NULL;
}

void *
constellation_tracker_camera_fast_thread(void *ptr)
{
	Camera *camera = (Camera *)ptr;
	{
		char name[16];
		snprintf(name, sizeof(name), "CT cam%u fast", (unsigned)camera->index);
		os_thread_name_self(name);
	}

	os_thread_helper_lock(&camera->fast_processing_thread);
	while (os_thread_helper_is_running_locked(&camera->fast_processing_thread)) {
		os_thread_helper_wait_locked(&camera->fast_processing_thread);

		std::optional<CameraSample> maybe_sample = camera->fast_processing_thread_data.sample;
		camera->fast_processing_thread_data.sample.reset();

		os_thread_helper_unlock(&camera->fast_processing_thread);

		if (auto sample = maybe_sample) {
			if (camera->processSampleFast(*sample)) {
				CT_TRACE(camera->tracker,
				         "Fast processing for camera %p failed, deferring to slow thread",
				         (void *)camera);
				camera->deferSampleToSlowThread(*sample);
			}
		}

		os_thread_helper_lock(&camera->fast_processing_thread);
	}
	os_thread_helper_unlock(&camera->fast_processing_thread);

	return NULL;
}

//! Whether a controller's last pose (CT_NEAR_BLOB_POSE_NS at most before @p ts) is within CT_NEAR_BLOB_DEVICE_M of the camera.
static bool
camera_has_device_near(ConstellationTracker *tracker, Camera *camera, timepoint_ns ts)
{
	const std::optional<xrt_pose> cam = camera->getWorldPose(ts);
	if (!cam.has_value()) {
		return false;
	}
	std::shared_lock devices_lock(tracker->device_lock);
	for (const std::unique_ptr<Device> &device : tracker->devices) {
		std::lock_guard<os::Mutex> lock(device->data_lock);
		const auto &last = device->locked_data.last_known_pose;
		if (!last.has_value() || ts - last->timestamp_ns > (int64_t)CT_NEAR_BLOB_POSE_NS) {
			continue;
		}
		if (m_vec3_len(m_vec3_sub(last->Txr_world_device.position, cam->position)) < CT_NEAR_BLOB_DEVICE_M) {
			return true;
		}
	}
	return false;
}

void
constellation_tracker_camera_push_blobs(t_blob_sink *tbs, t_blob_observation *tbo)
{
	Camera *camera = Camera::Get(tbs);
	ConstellationTracker *tracker = camera->tracker;

	CT_TRACE(tracker, "Received blob observation at %" PRIi64 " with %u blobs", tbo->timestamp_ns, tbo->num_blobs);

#ifdef XRT_FEATURE_RERUN
	if (tracker->rerun_stream && tbo->frame != nullptr) {
		auto mosaic = camera->mosaic.lock();
		if (mosaic) {
			tracker->rerun_stream->logImageFrame(*tracker, mosaic->index, camera->index, *tbo->frame);
		}
	}
#endif

	// The recorder's camera sink for this camera, if a recorder exists.
	xrt_tracking_sinks *euroc_sinks = tracker->euroc_sinks.load();
	int32_t euroc_idx = camera->euroc_cam_index.load();
	xrt_frame_sink *euroc_cam_sink =
	    (euroc_sinks != nullptr && euroc_idx >= 0) ? euroc_sinks->cams[euroc_idx] : nullptr;
	if (euroc_cam_sink) {
		xrt_sink_push_frame(euroc_cam_sink, tbo->frame);
	}

	// We own the frame reference, and don't need it past this point.
	xrt_frame_reference(&tbo->frame, nullptr);

	std::vector<t_blob> kept_blobs;
	t_blob_observation filtered_tbo;
	const int64_t max_blob_px = debug_get_num_option_constellation_tracker_max_blob_px();
	if (max_blob_px > 0 && tbo->num_blobs > 0) {
		kept_blobs.reserve(tbo->num_blobs);
		// Only with a blob over the limit: is a controller close to this camera (CT_NEAR_BLOB_DEVICE_M)?
		int near = -1;
		for (uint32_t i = 0; i < tbo->num_blobs; i++) {
			const t_blob &b = tbo->blobs[i];
			const float size = std::max(b.size.x, b.size.y);
			if (size > (float)max_blob_px && near < 0) {
				near = camera_has_device_near(tracker, camera, tbo->timestamp_ns) ? 1 : 0;
			}
			if (size <= (float)max_blob_px || (near == 1 && size <= (float)CT_NEAR_MAX_BLOB_PX)) {
				kept_blobs.push_back(b);
				if (size > (float)max_blob_px) {
					tracker->diag.big_kept.fetch_add(1, std::memory_order_relaxed);
				}
			} else {
				tracker->diag.big_dropped.fetch_add(1, std::memory_order_relaxed);
			}
		}
		if (kept_blobs.size() != tbo->num_blobs) {
			filtered_tbo = *tbo;
			filtered_tbo.blobs = kept_blobs.data();
			filtered_tbo.num_blobs = (uint32_t)kept_blobs.size();
			tbo = &filtered_tbo;
		}
	}

	diag_maybe_report(tracker);
	diag_count_observation(tracker, tbo->num_blobs);
	if (tbo->num_blobs == 0) {
		CT_TRACE(tracker, "No blobs in observation, skipping processing");
		// We own the trace log reference, release it.
		t_constellation_tracker_trace_log_ref(&tbo->trace_log, nullptr);
		return;
	}

	if (tracker->deterministic) {
		auto sample = CameraSample(*tbo, camera);

		// If we're in single-threaded mode, just process the sample immediately on the fast thread
		if (camera->processSampleFast(sample)) {
			CT_TRACE(tracker,
			         "Fast processing for camera %p failed in single-threaded mode, doing slow processing",
			         (void *)camera);

			camera->processSampleSlow(sample);
		}
	} else {
		// Send to the fast thread
		os_thread_helper_lock(&camera->fast_processing_thread);
		{
			if (camera->fast_processing_thread_data.sample.has_value()) {
				// Warn that we're dropping a frame
				tracker->diag.fast_drops.fetch_add(1, std::memory_order_relaxed);
				CT_WARN(tracker,
				        "Dropping fast sample %" PRIu64 " at ts %" PRIi64
				        ". Tracker is likely running slow.",
				        camera->fast_processing_thread_data.sample->id,
				        camera->fast_processing_thread_data.sample->timestamp_ns);
			}

			camera->fast_processing_thread_data.sample = CameraSample(*tbo, camera);
			os_thread_helper_signal_locked(&camera->fast_processing_thread);
		}
		os_thread_helper_unlock(&camera->fast_processing_thread);
	}

	// We own the trace log reference, the sample(s) have taken their own, so release ours.
	t_constellation_tracker_trace_log_ref(&tbo->trace_log, nullptr);
}

void
constellation_tracker_camera_destroy(t_blob_sink *tbs)
{
	// do nothing, the constellation tracker will clean up the blob sinks when it is destroyed.
}

void
constellation_tracker_node_break_apart(xrt_frame_node *node)
{
	ConstellationTracker *tracker = ConstellationTracker::Get(node);

	tracker->running = false;

	// Stop all the threads
	for (auto &mosaic : tracker->mosaics) {
		for (auto &camera : mosaic->cameras) {
			if (camera->slow_processing_thread.initialized) {
				os_thread_helper_stop_and_wait(&camera->slow_processing_thread);
			}

			if (camera->fast_processing_thread.initialized) {
				os_thread_helper_stop_and_wait(&camera->fast_processing_thread);
			}
		}
	}
}

void
constellation_tracker_node_destroy(xrt_frame_node *node)
{
	ConstellationTracker *tracker = ConstellationTracker::Get(node);

	tracker->shutdownEurocRecorderSession();

	u_var_remove_root(tracker);

	delete tracker;
}

int
t_constellation_tracker_create(xrt_frame_context *xfctx,
                               t_constellation_tracker_params *params,
                               t_constellation_tracker **out_tracker)
{
	try {
		ConstellationTracker *tracker = new ConstellationTracker(params);

		// Add us to the frame context
		xrt_frame_context_add(xfctx, &tracker->node);

		*out_tracker = (t_constellation_tracker *)tracker;

		tracker->setupVariableTracking();
	} catch (const std::exception &e) {
		U_LOG_E("Failed to create constellation tracker: %s", e.what());
		return -1;
	}

	return 0;
}

int
t_constellation_tracker_add_device(t_constellation_tracker *raw_tracker,
                                   t_constellation_tracker_device_params *params,
                                   t_constellation_tracker_device *device,
                                   t_constellation_device_id_t *out_device_id)
{
	ConstellationTracker *tracker = ConstellationTracker::Get(raw_tracker);

	try {
		t_constellation_device_id_t device_id = tracker->addDevice(params, device);
		*out_device_id = device_id;
	} catch (const std::exception &e) {
		CT_ERROR(tracker, "Failed to add device to constellation tracker: %s", e.what());
		return -1;
	}

	return 0;
}

int
t_constellation_tracker_remove_device(t_constellation_tracker *raw_tracker, t_constellation_device_id_t device)
{
	ConstellationTracker *tracker = ConstellationTracker::Get(raw_tracker);

	try {
		tracker->removeDevice(device);
	} catch (const std::exception &e) {
		CT_ERROR(tracker, "Failed to remove device from constellation tracker: %s", e.what());
		return -1;
	}

	return 0;
}

xrt_tracking_origin *
t_constellation_tracker_get_tracking_origin(t_constellation_tracker *raw_tracker)
{
	ConstellationTracker *tracker = ConstellationTracker::Get(raw_tracker);

	return &tracker->tracking_origin;
}

void
t_constellation_tracker_restart_fusion(struct t_constellation_tracker *raw_tracker, t_constellation_device_id_t device)
{
	if (raw_tracker == nullptr) {
		return;
	}
	ConstellationTracker *tracker = ConstellationTracker::Get(raw_tracker);

	std::shared_lock lock(tracker->device_lock);
	for (auto &d : tracker->devices) {
		if (d->id == device) {
			d->sensor_fusion->requestRestart();
			if (d->joint) {
				d->joint->stop();
			}
		}
	}
}

bool
t_constellation_tracker_pose_is_model(struct t_constellation_tracker *raw_tracker, t_constellation_device_id_t device)
{
	if (raw_tracker == nullptr) {
		return false;
	}
	ConstellationTracker *tracker = ConstellationTracker::Get(raw_tracker);

	std::shared_lock lock(tracker->device_lock);
	for (const auto &d : tracker->devices) {
		if (d->id == device) {
			return joint_leads(*d);
		}
	}
	return false;
}

int
t_constellation_tracker_get_tracked_pose(struct t_constellation_tracker *raw_tracker,
                                         t_constellation_device_id_t device,
                                         timepoint_ns when_ns,
                                         struct xrt_space_relation *out_relation)
{
	ConstellationTracker *tracker = ConstellationTracker::Get(raw_tracker);

	try {
		tracker->getTrackedPose(device, when_ns, *out_relation);
	} catch (const std::exception &e) {
		CT_ERROR(tracker, "Failed to get the tracked pose for a device from constellation tracker: %s",
		         e.what());
		return -1;
	}

	return 0;
}
