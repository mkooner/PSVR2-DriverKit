// Copyright 2026, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief PS Sense LED sync calibration by counting the blobs the cameras see.
 *
 * Follows PSVR2Toolkit's custom-controller-sync latency calibration (libpad_hooks.cpp, MIT): blink all LEDs every
 * frame and binary search, by whether the blob count rises when they're on, the earliest and latest blink offsets that
 * the exposure still sees, confirm both edges, and centre the blink between them.
 *
 * The count is of everything all cameras see, so lamps and reflections are in it and change as the head moves (on
 * hardware 0 to 70 blobs between runs, 70 -> 10 within one calibration). So unlike the Toolkit's one baseline at the
 * start, every step measures the LEDs at the test offset and then off right after, and only the difference counts. Unlike the edge searches, no step needs a solved pose, which on PS VR2 is often
 * missing even with the LEDs in view.
 *
 * Only one controller calibrates at a time, the others keep their LEDs off until their turn, so the counts are of
 * one controller.
 *
 * @ingroup aux_tracking
 */

#pragma once

#include "led_sync_internal.h"

#include <stdatomic.h>


//! Frames of blob counts averaged per decision, once the LED change settled (counts are clean: 0 off, 15-30 on).
#ifndef COUNT_FRAMES_PER_STEP
#define COUNT_FRAMES_PER_STEP 2
#endif
//! Frames of blob counts for the LEDs-off baseline.
#define COUNT_BASELINE_FRAMES 10
//! Blobs above the baseline that mean the LEDs are visible, PSVR2Toolkit uses 3. The least threshold, see below.
#define COUNT_THRESHOLD_MARGIN 3.0f
/*!
 * Noise-aware decisions. A step reads the LEDs on, then off, and the difference d of the two means is the LEDs plus
 * noise. In a calm room the noise is under a blob and d is either ~0 or >= 10 (11:45: 61% within 3, 35% >= 10, 4%
 * between); in a bright one the background changes from frame to frame (12:59: sd 5.9 blobs, 44% of steps between 3
 * and 10, 8% at <= -10, which LEDs can't cause), and a fixed 3 blob threshold made those steps coin flips: wrong edges,
 * wrong windows accepted, holds lost.
 *
 * The noise is measured from what can't contain the LEDs: the spread between frames of one phase (the LEDs don't
 * change within it) and negative differences. "On" needs d above COUNT_NOISE_SIGMAS noise standard deviations (and the
 * old 3 blobs); a d in between, or impossibly negative, repeats the step and averages, up to COUNT_MAX_REPEATS times,
 * which shrinks the noise. A calm room keeps its threshold of 3 and its speed.
 */
#define COUNT_NOISE_SIGMAS 3.0f
/*!
 * The tracker's view as evidence: a step is "on" when the tracker matched at least this many of this controller's
 * blobs in one of the frames with the LEDs at the test offset. Its matches are blobs on this controller's LED model
 * (with the IMU checks), which a sunlit floor's spots don't make, unlike the blob count: in direct sun the count
 * swung 30-80 blobs between a step's two halves while one controller held its window and tracked (12:59, 14:31). The
 * count still decides when the tracker has nothing to say (before it first sees the controller, in a calm room).
 */
#define COUNT_TRACKER_MIN_LEDS 4
/*!
 * Frames each phase counts: enough that the difference of the two phase means varies by about COUNT_TARGET_SD blobs
 * from frame noise, 2 in a calm room (frame sd ~1.5) up to COUNT_MAX_FRAMES_PER_PHASE in a bright one (12:59: ~6-8).
 * A frame costs 17ms, repeating a step ~180ms (two LED changes and settles), so averaging within the phase is cheaper.
 */
#define COUNT_TARGET_SD 3.0f
#define COUNT_MAX_FRAMES_PER_PHASE 10
#define COUNT_MAX_REPEATS 3
//! Noise variance (blobs^2) assumed before any is measured, and how fast the estimate follows.
#define COUNT_NOISE_INITIAL_VAR 1.0f
#define COUNT_NOISE_GAIN 0.2f
/*!
 * Edge search resolution. PSVR2Toolkit uses 25us; the window has 300-500us of room on each side of the 1.5ms blink and
 * the hold centres it in 100us steps within seconds. The two edge searches were ~85% of a calibration (~1 s each at
 * 100us, calib_sim SIM_BREAKDOWN=1), and the second controller waits for the first's. 100 -> 300us (calib_sim, 100
 * starts per case, time until both controllers hold): normal 4.8 -> 3.6 s, exposure 290us 4.8 -> 3.6 s (worst 8.5 ->
 * 4.2), exposure 1150us 4.8 -> 3.6 s, flickering background blobs 6.6 -> 4.8 s, wandering 5.0 -> 3.7 s; none failed;
 * held centre error mean 13-30 -> 28-52us, worst about the same. 250us gives the same; 400us 3.2 s, but at 500us the
 * 290 and 1150us exposures took 7.6 and 9.7 s (searches failing and starting again), so 300 keeps the margin.
 * One frame per step instead of two (COUNT_FRAMES_PER_STEP) locked onto wrong windows with flickering blobs.
 */
#ifndef COUNT_EDGE_RESOLUTION_NS
#define COUNT_EDGE_RESOLUTION_NS (U_TIME_1US_IN_NS * 300)
#endif
/*!
 * Where the window's right edge can be: the blink plus the camera's exposure, which the PS VR2 doesn't report (it sends a
 * fixed setting) and which moved 606-1000us between and within sessions. The searches used to assume the setting
 * (0.9-1.1x of blink + 840us): a 2106us window sat on that limit, and in simulation an exposure of 1150us never
 * finished (psvr2-test/ledsync/calib_sim).
 */
#define COUNT_MAX_EXPOSURE_NS (U_TIME_1US_IN_NS * 1400)
/*!
 * Edge confirmation distance. PSVR2Toolkit uses 50us, but on hardware the window drifted more than that between the
 * search and the confirmation (15-30us/s); the 1.5ms blink has ~500us of room in the ~2.5ms window anyway.
 */
#define COUNT_CONFIRM_NS (U_TIME_1US_IN_NS * 200)
//! Hold: how often to probe both window edges, and sooner when the controller isn't seen.
#define COUNT_HOLD_PROBE_NS (U_TIME_1S_IN_NS * 3)
#define COUNT_HOLD_PROBE_UNSEEN_NS (U_TIME_1S_IN_NS * 1)
/*!
 * Corrections grow while the probes keep pointing the same way, one COUNT_HOLD_STEP_NS more each up to this many
 * (100, 200, 300us): the
 * drift outruns the 100us steps at the 3 s interval (~33us/s) while the trim is still learning it (it starts at 0,
 * from 10 s, capped at COUNT_HOLD_DRIFT_MAX until high drift is confirmed). With a 60 ppm drift faked on hardware
 * (PSSENSE_TEST_HOST_SLEW_PPM, 2026-11-27) every probe for 25 s read "moved later" and tracking was clearly worse;
 * 300us steps follow up to 100us/s. Probing more often instead (1 s) followed it too but its extra LED moves cost
 * normal drift and partly hidden controllers pictures (calib_sim: 15/47 ppm and random hides worse). A reading the
 * other way starts again at one step, so a wrong one moves 100us as before.
 */
#define COUNT_HOLD_CHASE_MAX_STEPS 3
/*!
 * From the second correction the same way. Waiting for the third (100, 100, 200, 300us) changed nothing at normal
 * drift in calib_sim and cost the large ones (80 ppm: 96.5 vs 97.8% tracked, one 120 ppm run 8% tracked).
 */
#define COUNT_HOLD_CHASE_AFTER 2
//! Longest probe interval once the blink stays centred.
#define COUNT_HOLD_PROBE_MAX_NS (U_TIME_1S_IN_NS * 30)
/*!
 * Longest until the hold has run COUNT_HOLD_EARLY_NS, while the drift isn't known yet: at 30 s the blink of a controller
 * drifting at 15 ppm went out of its window between two probes (a user's session, 2026-12-14: twice in the first 80 s).
 * calib_sim with that window (1568us) and a drift from the start, losses over 0.3 s in the first 2 minutes per controller:
 * 2.6 -> 1.6 at -15 ppm, 4.0 -> 2.2 at -25, 1.7 -> 0.1 at -5 (with COUNT_HOLD_DRIFT_SURE_NS 30 s).
 */
#ifndef COUNT_HOLD_PROBE_EARLY_MAX_NS
#define COUNT_HOLD_PROBE_EARLY_MAX_NS (U_TIME_1S_IN_NS * 6)
#endif
#ifndef COUNT_HOLD_EARLY_NS
#define COUNT_HOLD_EARLY_NS (U_TIME_1S_IN_NS * 120)
#endif
//! Hold: how far inside each window edge the probes go, and the correction step.
#define COUNT_HOLD_PROBE_MARGIN_NS (U_TIME_1US_IN_NS * 100)
#define COUNT_HOLD_STEP_NS (U_TIME_1US_IN_NS * 100)
//! Largest move back to the middle of the window (see count_hold_recentre_ns).
#define COUNT_HOLD_RECENTRE_MAX_NS (U_TIME_1US_IN_NS * 700)
//! Hold: how often the drift estimate moves the centre.
#define COUNT_HOLD_APPLY_NS (U_TIME_1MS_IN_NS * 500)
//! Exposure to assume when the source doesn't report one.
#define COUNT_DEFAULT_EXPOSURE_NS (U_TIME_1US_IN_NS * 1000)

enum count_calib_state
{
	COUNT_CALIB_WAIT_TOKEN = 0,
	COUNT_CALIB_BASELINE,
	COUNT_CALIB_FIND_ON,
	COUNT_CALIB_LEFT_EDGE,
	COUNT_CALIB_RIGHT_EDGE,
	COUNT_CALIB_CONFIRM_LEFT_OUTER,
	COUNT_CALIB_CONFIRM_LEFT_INNER,
	COUNT_CALIB_CONFIRM_RIGHT_OUTER,
	COUNT_CALIB_CONFIRM_RIGHT_INNER,
	//! Visibility check with the LEDs lit regardless of timing, after sweeps that saw nothing.
	COUNT_CALIB_DIAG_ON,
};

//! Give up confirming and use the best window found after this long, the hold's probes centre it from there.
#define COUNT_CALIB_TIME_LIMIT_NS (U_TIME_1S_IN_NS * 20)
//! Empty sweeps in a row before the LEDs-always-on visibility check.
#define COUNT_CALIB_EMPTY_SWEEPS_DIAG 2

/*!
 * Pause after a sweep that saw no LEDs, before sweeping again. Was 3s: at startup the controller often isn't in view
 * yet when the first sweep runs (02:54, 01:45: the first sweep saw nothing), and the wait then delayed the first
 * controller's calibration by the whole 3s. A sweep takes ~2.7s, so retrying sooner costs nothing but some LED
 * flashing while the controller is out of view.
 */
#define COUNT_CALIB_EMPTY_RETRY_NS (U_TIME_1S_IN_NS)

/*!
 * The quick recalibration (after a lost hold) skips the confirmation only with a strong signal: an on - off blob count
 * difference of at least this much somewhere in the pass. On hardware (11:50) one was accepted on 4 vs 0.5 blobs, just
 * over the 3 blob threshold, and lost again.
 */
#define COUNT_QUICK_MIN_DELTA 8.0f


//! The refinement currently calibrating, only one may at a time.
static _Atomic(struct t_led_sync_refinement *) count_calib_owner = NULL;
/*!
 * A holding refinement that needs to probe while another calibrates. The calibration yields between steps: on
 * hardware the second controller's calibration held the token for 40s+, the first's hold couldn't probe, and its lock
 * drifted out.
 */
static _Atomic(struct t_led_sync_refinement *) count_probe_wanted = NULL;
/*!
 * A calibration waiting for the token, and when it last asked (it asks every frame while it waits, so a stale entry from
 * a calibration that was reset expires). A lost recovery search yields to it between steps and doesn't start a new
 * search while it waits: the search is for a controller nobody sees, the calibration for one that is about to be
 * tracked. Without this a search held the token for its whole run (up to the whole frame): calib_sim with searches on
 * unconfirmed windows, start-up hidden 20% of the time took 10.3 s mean instead of 5.9.
 */
static _Atomic(struct t_led_sync_refinement *) count_calib_waiting = NULL;
static _Atomic(int64_t) count_calib_waiting_ns = 0;
#define COUNT_CALIB_WAITING_FRESH_NS (U_TIME_1MS_IN_NS * 100)

static void
count_calib_wait_ask(struct t_led_sync_refinement *refinement)
{
	atomic_store(&count_calib_waiting, refinement);
	atomic_store(&count_calib_waiting_ns, (int64_t)os_monotonic_get_ns());
}

static void
count_calib_wait_done(struct t_led_sync_refinement *refinement)
{
	struct t_led_sync_refinement *self = refinement;
	atomic_compare_exchange_strong(&count_calib_waiting, &self, NULL);
}

//! Another controller's calibration is waiting for the token right now.
static bool
count_calib_other_waiting(struct t_led_sync_refinement *refinement)
{
	struct t_led_sync_refinement *w = atomic_load(&count_calib_waiting);
	return w != NULL && w != refinement &&
	       (int64_t)os_monotonic_get_ns() - atomic_load(&count_calib_waiting_ns) < COUNT_CALIB_WAITING_FRESH_NS;
}


static bool
count_calib_take_token(struct t_led_sync_refinement *refinement)
{
	if (refinement->count_calib.owns_token) {
		return true;
	}
	struct t_led_sync_refinement *expected = NULL;
	if (atomic_compare_exchange_strong(&count_calib_owner, &expected, refinement)) {
		refinement->count_calib.owns_token = true;
	}
	return refinement->count_calib.owns_token;
}

static void
count_calib_release_token(struct t_led_sync_refinement *refinement)
{
	if (!refinement->count_calib.owns_token) {
		return;
	}
	struct t_led_sync_refinement *expected = refinement;
	atomic_compare_exchange_strong(&count_calib_owner, &expected, NULL);
	refinement->count_calib.owns_token = false;
}

//! The controller's cycle period carries the measured drift trim (see @ref count_calib.skew).
static void
count_calib_apply_trim(struct t_led_sync_refinement *refinement)
{
	refinement->delta_sync.base_period_ns = frame_period_ns(refinement);
	refinement->delta_sync.skew = refinement->count_calib.skew;
}

//! All LEDs off, for the baseline and while waiting for the token. A delta of 0, so the cycle keeps its place.
static void
count_calib_set_leds_off(struct t_led_sync_refinement *refinement)
{
	struct t_led_sync_sample_pssense_data data = {
	    .base_time_offset_ns = 0,
	    .leds = {0xFF, 0xFF, 0xFF, 0xFF},
	};
	count_calib_apply_trim(refinement);
	set_offset_duration_pssense(refinement, 0, refinement->current_blink_fudge_ns,
	                            refinement->current_blink_duration_ns, T_LED_SYNC_SAMPLE_PSSENSE_MODE_LED_ALL_OFF,
	                            data);
	// Keep the driver's mapping advancing at the measured drift while the LEDs are off.
	refinement->sample_for_driver.clock_skew = refinement->count_calib.skew;
}

/*!
 * All LEDs blinking every frame, @p offset_ns after the exposure start, as an absolute (PRESCAN) position. The driver
 * maps it with a host -> controller offset that is latched once and only advanced by the drift rate measured here
 * (clock_skew), so the Bluetooth clock estimate doesn't move the LEDs. (Placing once and moving by relative deltas in
 * STABLE mode was tried: the cameras then never saw the LEDs.)
 */
static void
count_calib_set_offset(struct t_led_sync_refinement *refinement, time_duration_ns offset_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	cc->offset_ns = offset_ns;
	cc->frames = 0;
	cc->sum = 0;
	cc->sum_sq = 0;
	cc->off_phase = false;

	count_calib_apply_trim(refinement);
	set_offset_duration(refinement, 0, offset_ns, refinement->current_blink_duration_ns);
	refinement->sample_for_driver.clock_skew = cc->skew;
}


static void
count_calib_set_offset(struct t_led_sync_refinement *refinement, time_duration_ns offset_ns);

static void
count_calib_restart(struct t_led_sync_refinement *refinement, const char *why);

static void
count_calib_finish(struct t_led_sync_refinement *refinement);

/*!
 * A confirmation failed: the window was found moments ago, so search again just before it instead of sweeping the
 * whole frame and handing over the token. Falls back to a full restart after a few tries.
 */
static void
count_calib_research(struct t_led_sync_refinement *refinement, const char *why)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	/*
	 * The edges were found and the window is as wide as it should be: rather than chase the confirmations while it
	 * drifts, accept it after one retry. The hold's probes correct the centre within seconds.
	 */
	if (cc->pass_plausible && cc->local_retries >= 1) {
		LOG_INFO(refinement, "Count calibration accepting the window without confirmation (%s)", why);
		count_calib_finish(refinement);
		return;
	}
	if (++cc->local_retries > 3) {
		count_calib_restart(refinement, why);
		return;
	}
	cc->pass_plausible = false;
	LOG_DEBUG(refinement, "Count calibration searching again near the window (%s), retry %u", why,
	          cc->local_retries);
	/*
	 * Offsets are positions in a periodic blink cycle and may be negative (the left edge search goes below 0 whenever
	 * the sweep found the window at its first step). Clamping this to 0 started the sweep after the window instead of
	 * before it, so it went round the whole frame: 14 steps in the 10:58 run (left edge at -1773us).
	 */
	time_duration_ns start_ns = cc->left_ns - cc->full_window_ns;
	cc->state = COUNT_CALIB_FIND_ON;
	cc->swept_ns = 0;
	cc->pass_max_delta = 0;
	cc->repeats = 0;
	cc->repeat_sum = 0.0f;
	count_calib_set_offset(refinement, start_ns);
}

static void
count_calib_restart(struct t_led_sync_refinement *refinement, const char *why)
{
	refinement->count_calib.local_retries = 0;
	refinement->count_calib.paused = false;
	LOG_DEBUG(refinement, "Count calibration restarting (%s), attempt %u", why, refinement->count_calib.attempts);
	refinement->count_calib.attempts++;
	// Give the other controller a turn, and place the cycle afresh next time.
	count_calib_release_token(refinement);
	refinement->count_calib.anchored = false;
	refinement->count_calib.have_prev_left = false;
	refinement->count_calib.state = COUNT_CALIB_WAIT_TOKEN;
	refinement->count_calib.frames = 0;
	refinement->count_calib.sum = 0;
	refinement->count_calib.sum_sq = 0;
	count_calib_set_leds_off(refinement);
}

//! Called when entering @ref T_LED_SYNC_PHASE_COUNT_CALIBRATE.
static void
count_calib_enter(struct t_led_sync_refinement *refinement)
{
	time_duration_ns exposure_ns =
	    refinement->has_exposure_time ? refinement->exposure_time_ns : COUNT_DEFAULT_EXPOSURE_NS;
	refinement->count_calib.full_window_ns = refinement->current_blink_duration_ns + exposure_ns;
	refinement->count_calib.state = COUNT_CALIB_WAIT_TOKEN;
	refinement->count_calib.paused = false;
	refinement->count_calib.anchored = false;
	refinement->count_calib.have_prev_left = false;
	refinement->count_calib.started_ns = 0;
	// A lost recovery running when the resync started (its token, if any, carries over to the calibration).
	refinement->count_calib.rec_active = false;
	refinement->count_calib.rec_paused = false;
	refinement->count_calib.rec_confirm = false;
	{
		struct t_led_sync_refinement *self = refinement;
		atomic_compare_exchange_strong(&count_probe_wanted, &self, NULL);
	}
	refinement->count_calib.have_plausible = false;
	refinement->count_calib.pass_plausible = false;
	refinement->count_calib.empty_sweeps = 0;
	refinement->count_calib.frames = 0;
	refinement->count_calib.sum = 0;
	refinement->count_calib.sum_sq = 0;
	count_calib_set_leds_off(refinement);
}

//! Called with every timing event, before the settle checks, so counts are always recorded.
static void
count_calib_push_count(struct t_led_sync_refinement *refinement,
                       const struct t_timing_event_camera_exposure_start *event)
{
	if (!event->has_blob_count) {
		return;
	}
	refinement->count_calib.has_count = true;
	refinement->count_calib.last_count = event->blob_count;
	refinement->count_calib.count_sequence_id = event->sequence_id;
}

/*!
 * Adds this frame's count, true once @p needed frames were added since the last LED change settled. Only called
 * from the tick, which runs once the change applied and settled.
 */
static bool
count_calib_accumulate(struct t_led_sync_refinement *refinement, uint32_t needed, float *out_mean)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;

	if (!cc->has_count || cc->count_sequence_id != refinement->last_exposure_sequence_id ||
	    cc->count_sequence_id == cc->last_counted_sequence_id) {
		return false;
	}
	cc->last_counted_sequence_id = cc->count_sequence_id;
	cc->sum += cc->last_count;
	cc->sum_sq += (uint64_t)cc->last_count * cc->last_count;
	cc->frames++;

	// The frames the tracker's matches count for (the LEDs are at the test offset in the on phase).
	if (!cc->off_phase) {
		if (cc->frames == 1) {
			cc->on_from_seq = cc->count_sequence_id;
		}
		cc->on_to_seq = cc->count_sequence_id;
		if (cc->rec_active && cc->rec_x_ns == cc->hold_centre_ns) {
			if (cc->count_sequence_id > cc->rec_centre_to + 1) {
				cc->rec_centre_from = cc->count_sequence_id;
			}
			cc->rec_centre_to = cc->count_sequence_id;
		}
	}

	if (cc->frames < needed) {
		return false;
	}
	*out_mean = (float)cc->sum / (float)cc->frames;
	return true;
}

//! A tracker sample for this controller while calibrating, see COUNT_TRACKER_MIN_LEDS.
static void
count_calib_push_sample(struct t_led_sync_refinement *refinement, const struct t_constellation_tracker_sample *sample)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	if (sample->has_world_pose && cc->rec_active && cc->rec_centre_to != 0 &&
	    sample->sequence_id >= cc->rec_centre_from && sample->sequence_id <= cc->rec_centre_to &&
	    sample->metrics.matched_blob_count > cc->rec_centre_leds) {
		cc->rec_centre_leds = sample->metrics.matched_blob_count;
	}
	if (!sample->has_world_pose || cc->on_from_seq == 0 || sample->sequence_id < cc->on_from_seq ||
	    sample->sequence_id > cc->on_to_seq) {
		return;
	}
	if (sample->metrics.matched_blob_count > cc->trk_leds_max) {
		cc->trk_leds_max = sample->metrics.matched_blob_count;
	}
}

static void
count_calib_finish(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;

	time_duration_ns centre_ns = cc->left_ns + (cc->right_ns - cc->left_ns) / 2;
	time_duration_ns window_ns = cc->right_ns - cc->left_ns;
	LOG_INFO(refinement,
	         "Count calibration done: visible from %" PRId64 "us to %" PRId64 "us (window %" PRId64
	         "us, blink %" PRId64 "us, so exposure ~%" PRId64 "us), holding at %" PRId64 "us, took %.1fs",
	         (int64_t)(cc->left_ns / U_TIME_1US_IN_NS), (int64_t)(cc->right_ns / U_TIME_1US_IN_NS),
	         (int64_t)(window_ns / U_TIME_1US_IN_NS),
	         (int64_t)(refinement->current_blink_duration_ns / U_TIME_1US_IN_NS),
	         (int64_t)((window_ns - refinement->current_blink_duration_ns) / U_TIME_1US_IN_NS),
	         (int64_t)(centre_ns / U_TIME_1US_IN_NS),
	         cc->started_ns != 0 ? (double)(os_monotonic_get_ns() - cc->started_ns) / 1e9 : 0.0);

	if (!cc->startup_marked) {
		cc->startup_marked = true;
		u_startup_mark("[%s] controller: LED timing found", LED_SYNC_NAME(refinement));
	}
	cc->local_retries = 0;
	cc->quick = false;
	cc->started_ns = 0;
	cc->have_plausible = false;
	cc->pass_plausible = false;
	cc->have_known_left = true;
	cc->known_left_ns = cc->left_ns;
	cc->hold_centre_ns = centre_ns;
	cc->hold_window_ns = window_ns;
	cc->hold_sub = 0;
	cc->hold_last_probe_ns = os_monotonic_get_ns();
	cc->hold_last_apply_ns = cc->hold_last_probe_ns;
	cc->hold_drift_ns_per_s = 0;
	cc->hold_corrections = 0;
	cc->hold_in_view = true;
	cc->hold_start_ns = cc->hold_last_probe_ns;
	cc->hold_empty_side = 0;
	cc->hold_proven_ns = 0;
	cc->hold_trim_last_ns = cc->hold_last_probe_ns;
	cc->hold_trim_integral_ns = 0;
	cc->hold_moves_sum_ns = 0;
	cc->hold_phase_count = 0;
	cc->hold_seg_start_ns = 0;
	cc->hold_have_seg_rate = false;
	cc->hold_unseen_probes = 0;
	cc->hold_seen_since_calib = false;
	cc->hold_interval_ns = COUNT_HOLD_PROBE_NS;
	cc->hold_centred_streak = 0;
	cc->hold_dir_streak = 0;
	cc->rec_active = false;
	cc->rec_paused = false;
	cc->rec_confirm = false;
	cc->rec_next_ns = 0;
	cc->rec_backoff_ns = 0;
	cc->rec_attempt = 0;
	cc->rec_loss_ns = 0;
	cc->rec_searches = 0;
	cc->rec_result = NULL;
	cc->rec_last_move_at_ns = 0;
	cc->rec_last_move_counted = false;
	// The window was just measured with the current clock offset: that's the reference to follow it from.
	cc->bt_have_ref = cc->bt_valid;
	cc->bt_ref_ns = cc->bt_smooth_ns;
	cc->bt_centre_ref_ns = centre_ns;
	cc->bt_trim_ref_ns = 0; // hold_trim_integral_ns starts again too
	cc->bt_jump_pending = false;
	cc->hold_have_fast_rate = false;
	count_calib_set_offset(refinement, centre_ns);
	refinement->frames_since_last_visually_seen = 0;
	set_phase_locked(refinement, T_LED_SYNC_PHASE_COUNT_HOLD);
}

static void
count_calib_start_sweep(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	// Start just before where the window was last time, it's usually found within a step or two.
	time_duration_ns start_ns = cc->have_known_left ? cc->known_left_ns - cc->full_window_ns : 0;
	LOG_DEBUG(refinement, "Count calibration starting, sweeping from %" PRId64 "us",
	          (int64_t)(start_ns / U_TIME_1US_IN_NS));
	cc->state = COUNT_CALIB_FIND_ON;
	cc->swept_ns = 0;
	cc->pass_plausible = false;
	cc->pass_max_delta = 0;
	cc->repeats = 0;
	cc->repeat_sum = 0.0f;
	cc->trk_leds_max = 0;
	cc->on_from_seq = 0;
	count_calib_set_offset(refinement, start_ns);
}

//! One reading with the LEDs always on, then off.
static void
count_calib_start_diag_on(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	cc->state = COUNT_CALIB_DIAG_ON;
	cc->frames = 0;
	cc->sum = 0;
	cc->sum_sq = 0;
	cc->off_phase = false;
	struct t_led_sync_sample_pssense_data data = {.leds = {0xFF, 0xFF, 0xFF, 0xFF}};
	set_offset_duration_pssense(refinement, 0, cc->offset_ns, refinement->current_blink_duration_ns,
	                            T_LED_SYNC_SAMPLE_PSSENSE_MODE_LED_ALL_ON, data);
}

/*!
 * A confirmation step read wrong. One reading can be a frame where a hand or the controller itself hid the LEDs
 * (01:47: the window 4680-6800us was found, then one confirmation read 0 blobs and ~30 more steps followed), so read
 * it once more, one step, before searching again. A real timing error reads wrong again.
 */
static void
count_calib_confirm_failed(struct t_led_sync_refinement *refinement, const char *why)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	if (!cc->confirm_reread) {
		cc->confirm_reread = true;
		LOG_DEBUG(refinement, "Count calibration reading the confirmation again (%s)", why);
		count_calib_set_offset(refinement, cc->offset_ns);
		return;
	}
	cc->confirm_reread = false;
	count_calib_research(refinement, why);
}

static void
handle_count_calibrate(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	const time_duration_ns fw = cc->full_window_ns;

	if (cc->paused) {
		if (!count_calib_take_token(refinement)) {
			count_calib_wait_ask(refinement);
			return;
		}
		count_calib_wait_done(refinement);
		cc->paused = false;
		// Measure this step again, the other controller's probe ran in between.
		count_calib_set_offset(refinement, cc->offset_ns);
		return;
	}
	struct t_led_sync_refinement *wanted = atomic_load(&count_probe_wanted);
	if (cc->owns_token && wanted != NULL && wanted != refinement && cc->state >= COUNT_CALIB_FIND_ON &&
	    cc->state != COUNT_CALIB_DIAG_ON && cc->frames == 0 && !cc->off_phase) {
		LOG_DEBUG(refinement, "Count calibration pausing for the other controller's hold probe");
		count_calib_release_token(refinement);
		cc->paused = true;
		return;
	}

	if (cc->state == COUNT_CALIB_WAIT_TOKEN) {
		if (os_monotonic_get_ns() < cc->retry_after_ns) {
			return;
		}
		if (!count_calib_take_token(refinement)) {
			count_calib_wait_ask(refinement);
			return;
		}
		count_calib_wait_done(refinement);
		if (cc->started_ns == 0) {
			cc->started_ns = os_monotonic_get_ns();
		}
		cc->confirm_reread = false;
		/*
		 * No always-on visibility check first: on hardware (02:03) the LEDs read 0 blobs always on while a sweep
		 * found them moments later (16.5 blobs), so the check only cost ~2s.
		 */
		count_calib_start_sweep(refinement);
		return;
	}

	// Time limit: finish with the best window seen rather than keep the controller untracked.
	if (cc->have_plausible && os_monotonic_get_ns() - cc->started_ns > COUNT_CALIB_TIME_LIMIT_NS &&
	    cc->frames == 0 && !cc->off_phase) {
		LOG_INFO(refinement, "Count calibration time limit reached, using the best window found");
		cc->left_ns = cc->plausible_left_ns;
		cc->right_ns = cc->plausible_right_ns;
		count_calib_finish(refinement);
		return;
	}

	if (cc->phase_frames < COUNT_FRAMES_PER_STEP) {
		cc->phase_frames = COUNT_FRAMES_PER_STEP;
	}
	float mean = 0;
	if (!count_calib_accumulate(refinement, cc->phase_frames, &mean)) {
		return;
	}

	// Variance between this phase's frames (no LED change within a phase).
	float phase_var = 0.0f;
	if (cc->frames >= 2) {
		double n = cc->frames;
		phase_var = (float)(((double)cc->sum_sq - (double)cc->sum * (double)cc->sum / n) / (n - 1.0));
		if (phase_var < 0.0f) {
			phase_var = 0.0f;
		}
	}
	cc->sum_sq = 0;

	if (!cc->off_phase) {
		/*
		 * Measured the LEDs at the test offset, now the same with them off. Every step: the background moved
		 * 25 -> 125 blobs within seconds on hardware (12:52), so an earlier off count can't stand in for it.
		 */
		cc->on_mean = mean;
		cc->on_var = phase_var;
		cc->off_phase = true;
		cc->frames = 0;
		cc->sum = 0;
		cc->sum_sq = 0;
		count_calib_set_leds_off(refinement);
		return;
	}

	if (cc->noise_var <= 0.0f) {
		cc->noise_var = COUNT_NOISE_INITIAL_VAR;
	}
	if (cc->frame_var <= 0.0f) {
		cc->frame_var = COUNT_NOISE_INITIAL_VAR;
	}
	cc->frame_var += COUNT_NOISE_GAIN * ((cc->on_var + phase_var) / 2.0f - cc->frame_var);
	/*
	 * The difference of two means of n frames each varies by (var_on + var_off) / n from frame noise alone, and a
	 * negative difference is all noise (frame noise and the background changing between the phases).
	 */
	float n_frames = (float)cc->phase_frames;
	float d = cc->on_mean - mean;
	float sample_var = (cc->on_var + phase_var) / n_frames;
	if (d < 0.0f) {
		sample_var = fmaxf(sample_var, d * d);
	}
	cc->noise_var += COUNT_NOISE_GAIN * (sample_var - cc->noise_var);

	// Frames for the next phases: 2 * frame_var / n <= COUNT_TARGET_SD^2.
	{
		float want = ceilf(2.0f * cc->frame_var / (COUNT_TARGET_SD * COUNT_TARGET_SD));
		if (want < COUNT_FRAMES_PER_STEP) {
			want = COUNT_FRAMES_PER_STEP;
		}
		if (want > COUNT_MAX_FRAMES_PER_PHASE) {
			want = COUNT_MAX_FRAMES_PER_PHASE;
		}
		cc->phase_frames = (uint32_t)want;
	}

	cc->repeats++;
	cc->repeat_sum += d;
	float mean_d = cc->repeat_sum / (float)cc->repeats;
	float sigma = sqrtf(cc->noise_var / (float)cc->repeats);
	float threshold = fmaxf(COUNT_THRESHOLD_MARGIN, COUNT_NOISE_SIGMAS * sigma);
	bool tracker_on = cc->trk_leds_max >= COUNT_TRACKER_MIN_LEDS;
	bool unclear = mean_d > COUNT_THRESHOLD_MARGIN && mean_d <= threshold;
	bool impossible = mean_d < -threshold;
	if (!tracker_on && (unclear || impossible) && cc->repeats < COUNT_MAX_REPEATS) {
		LOG_DEBUG(refinement,
		          "Count calibration state %d offset %" PRId64
		          "us: %.1f blobs with LEDs, %.1f without, difference %.1f vs threshold %.1f, measuring again",
		          cc->state, (int64_t)(cc->offset_ns / U_TIME_1US_IN_NS), cc->on_mean, mean, mean_d, threshold);
		count_calib_set_offset(refinement, cc->offset_ns);
		return;
	}
	cc->repeats = 0;
	cc->repeat_sum = 0.0f;
	uint32_t trk_leds = cc->trk_leds_max;
	cc->trk_leds_max = 0;
	cc->on_from_seq = 0;

	cc->baseline = mean;
	cc->threshold = mean + threshold;
	bool on = tracker_on || mean_d > threshold;
	// The strength check (skipping confirmation) compares against the noise as well; the tracker's view is strong.
	if (mean_d - (threshold - COUNT_THRESHOLD_MARGIN) > cc->pass_max_delta) {
		cc->pass_max_delta = mean_d - (threshold - COUNT_THRESHOLD_MARGIN);
	}
	if (tracker_on && cc->pass_max_delta < COUNT_QUICK_MIN_DELTA) {
		cc->pass_max_delta = COUNT_QUICK_MIN_DELTA;
	}

	LOG_DEBUG(refinement,
	          "Count calibration state %d offset %" PRId64
	          "us: %.1f blobs with LEDs, %.1f without (difference %.1f, threshold %.1f), tracker matched %u -> %s",
	          cc->state, (int64_t)(cc->offset_ns / U_TIME_1US_IN_NS), cc->on_mean, mean, mean_d, threshold, trk_leds,
	          on ? "on" : "off");

	switch (cc->state) {

	case COUNT_CALIB_FIND_ON:
		if (on) {
			cc->empty_sweeps = 0;
			cc->upper_ns = cc->offset_ns;
			cc->lower_ns = cc->offset_ns - (refinement->current_blink_duration_ns + COUNT_MAX_EXPOSURE_NS);
			cc->edge_seen_off = false;
			cc->state = COUNT_CALIB_LEFT_EDGE;
			count_calib_set_offset(refinement, (cc->lower_ns + cc->upper_ns) / 2);
		} else if ((cc->swept_ns += fw / 2) >= refinement->exposure_interval_ns) {
			if (++cc->empty_sweeps >= COUNT_CALIB_EMPTY_SWEEPS_DIAG) {
				// Are the LEDs visible at all? Light them regardless of timing and compare with off.
				cc->empty_sweeps = 0;
				count_calib_start_diag_on(refinement);
				break;
			}
			// Out of view most likely: pause before sweeping again, see COUNT_CALIB_EMPTY_RETRY_NS.
			cc->retry_after_ns = os_monotonic_get_ns() + COUNT_CALIB_EMPTY_RETRY_NS;
			count_calib_restart(refinement, "LEDs not seen at any offset, controller out of view?");
		} else {
			// Half window steps overlap, so a little clock drift during the sweep can't skip the window.
			count_calib_set_offset(refinement, cc->offset_ns + fw / 2);
		}
		break;

	case COUNT_CALIB_LEFT_EDGE:
		if (on) {
			cc->upper_ns = cc->offset_ns;
		} else {
			cc->lower_ns = cc->offset_ns;
			cc->edge_seen_off = true;
		}
		if (cc->upper_ns - cc->lower_ns < COUNT_EDGE_RESOLUTION_NS) {
			cc->left_ns = cc->upper_ns;
			cc->left_seen_off = cc->edge_seen_off;
			cc->edge_seen_off = false;
			/*
			 * No drift is learned here: two searches can land a whole sweep step (blink + exposure) apart, which
			 * on hardware read as +2340us in 3.5s (662ppm, against a real few ppm) and pushed the trim to its
			 * limit, walking that controller's LEDs out of the window. Drift comes only from the hold.
			 */
			/*
			 * From inside any real window: it is the blink plus the exposure, so 3/4 of the blink after the left
			 * edge is always still lit. Starting at blink + 300us (as before) missed short exposures: with Sony's
			 * LED detector settings the window measured 1868us (exposure ~370us), the search began 70us before
			 * its right edge where the LEDs are barely exposed, and the left controller's calibration failed for
			 * the whole 15:38 session ("right edge search never saw the LEDs"; calib_sim at 368us: 90/100 never
			 * finished, now 0).
			 */
			cc->lower_ns = cc->left_ns + (refinement->current_blink_duration_ns * 3) / 4;
			cc->upper_ns = cc->left_ns + refinement->current_blink_duration_ns + COUNT_MAX_EXPOSURE_NS;
			cc->edge_seen_on = false;
			cc->state = COUNT_CALIB_RIGHT_EDGE;
		}
		count_calib_set_offset(refinement, (cc->lower_ns + cc->upper_ns) / 2);
		break;

	case COUNT_CALIB_RIGHT_EDGE:
		if (on) {
			cc->lower_ns = cc->offset_ns;
			cc->edge_seen_on = true;
		} else {
			cc->upper_ns = cc->offset_ns;
			cc->edge_seen_off = true;
		}
		if (cc->upper_ns - cc->lower_ns < COUNT_EDGE_RESOLUTION_NS) {
			cc->right_ns = cc->lower_ns;
			time_duration_ns width_ns = cc->right_ns - cc->left_ns;
			/*
			 * Both edges must have been seen: a search that only ever reads "on" ends at its limit, which is the
			 * expected width, so the width alone looked plausible. On hardware (02:03) such a window
			 * (12577-15136us, the right edge never seen) was accepted unconfirmed and lost within 5s; the real
			 * one was 16087-18632us.
			 */
			/*
			 * The right search starts inside any real window, so it must read "on" too: all "off" means the
			 * controller left the view, and its edge is just the search's lower limit (11:45: 237-2343us, every
			 * right probe 1-2 blobs).
			 */
			bool edges_seen = cc->left_seen_off && cc->edge_seen_off && cc->edge_seen_on;
			cc->pass_plausible =
			    edges_seen && width_ns > (refinement->current_blink_duration_ns * 4) / 5 &&
			    width_ns < refinement->current_blink_duration_ns + COUNT_MAX_EXPOSURE_NS;
			if (!edges_seen) {
				count_calib_research(refinement, !cc->left_seen_off ? "left edge not seen"
				                                 : !cc->edge_seen_on ? "right edge search never saw the LEDs"
				                                                     : "right edge not seen");
				break;
			}
			if (cc->pass_plausible) {
				cc->have_plausible = true;
				cc->plausible_left_ns = cc->left_ns;
				cc->plausible_right_ns = cc->right_ns;
			}
			if (cc->pass_plausible && cc->pass_max_delta >= COUNT_QUICK_MIN_DELTA) {
				/*
				 * Both edges seen, a plausible width and a strong on/off difference: the hold's edge probes centre
				 * the window within seconds, so skip the four confirmation steps (and the re-searches a failed one
				 * starts). Across the logs, 3 of 5 failed confirmations were false (final window within 0-256us of
				 * the rejected one), and the 2 real ones had 0 blobs throughout, which the strength check rejects.
				 * In psvr2-test/ledsync/calib_sim confirming every calibration was slower (5.0 vs 3.7s in view,
				 * 10-12 vs 3.7s with the controller out of view a fifth of the time) and no more accurate, also with
				 * a wandering background (SIM_AMBIENT_WALK): a failed confirmation retries once, then accepts.
				 */
				LOG_INFO(refinement, "Count calibration: window plausible with a strong signal, skipping confirmation");
				count_calib_finish(refinement);
				break;
			}
			cc->state = COUNT_CALIB_CONFIRM_LEFT_OUTER;
			count_calib_set_offset(refinement, cc->left_ns - COUNT_CONFIRM_NS);
		} else {
			count_calib_set_offset(refinement, (cc->lower_ns + cc->upper_ns) / 2);
		}
		break;

	case COUNT_CALIB_CONFIRM_LEFT_OUTER:
		if (on) {
			count_calib_confirm_failed(refinement, "left edge confirmation: on just before it");
			break;
		}
		cc->confirm_reread = false;
		cc->state = COUNT_CALIB_CONFIRM_LEFT_INNER;
		count_calib_set_offset(refinement, cc->left_ns + COUNT_CONFIRM_NS);
		break;

	case COUNT_CALIB_CONFIRM_LEFT_INNER:
		if (!on) {
			count_calib_confirm_failed(refinement, "left edge confirmation: off just after it");
			break;
		}
		cc->confirm_reread = false;
		cc->state = COUNT_CALIB_CONFIRM_RIGHT_OUTER;
		count_calib_set_offset(refinement, cc->right_ns + COUNT_CONFIRM_NS);
		break;

	case COUNT_CALIB_CONFIRM_RIGHT_OUTER:
		if (on) {
			count_calib_confirm_failed(refinement, "right edge confirmation: on just after it");
			break;
		}
		cc->confirm_reread = false;
		cc->state = COUNT_CALIB_CONFIRM_RIGHT_INNER;
		count_calib_set_offset(refinement, cc->right_ns - COUNT_CONFIRM_NS);
		break;

	case COUNT_CALIB_CONFIRM_RIGHT_INNER:
		if (!on) {
			count_calib_confirm_failed(refinement, "right edge confirmation: off just before it");
			break;
		}
		cc->confirm_reread = false;
		count_calib_finish(refinement);
		break;

	case COUNT_CALIB_DIAG_ON:
		if (on) {
			// Visible, so the timing is what's wrong: re-latch the driver's mapping and sweep again.
			LOG_INFO(refinement,
			         "Count calibration: LEDs visible when always on (%.1f vs %.1f blobs) but not at any "
			         "timing, re-latching the clock mapping",
			         cc->on_mean, cc->baseline);
			cc->have_known_left = false;
			count_calib_restart(refinement, "re-latching the clock mapping");
			// Windows found so far were in the old mapping.
			cc->have_plausible = false;
			cc->started_ns = 0;
			refinement->sample_for_driver.reset_clock_map = true;
		} else {
			LOG_INFO(refinement,
			         "Count calibration: LEDs not visible even always on (%.1f vs %.1f blobs), controller out "
			         "of the cameras' view or covered",
			         cc->on_mean, cc->baseline);
			cc->retry_after_ns = os_monotonic_get_ns() + COUNT_CALIB_EMPTY_RETRY_NS;
			count_calib_restart(refinement, "controller not visible");
		}
		break;

	default: count_calib_restart(refinement, "bad state"); break;
	}
}

/*!
 * Keeps the blink centred in the window, measuring only this controller's LEDs.
 *
 * Geometry, blink B (1500us) and exposure E (~1060us measured): with o the blink start relative to the exposure start,
 * the LEDs show for o in (-B, E), the window W = B + E (2559us measured), and they're fully exposed only for o within
 * +-(B - E)/2 (~220us) of the centre. A probe tests the visibility at centre +- (W/2 - margin), just inside each
 * measured edge: while the centre is right within the margin both sides are visible, and once it's off by more, the
 * side it moved away from goes dark. (Probing at centre +- ((W - B)/2 - 100us), as before, sat where ~80% of the
 * exposure is still lit, so it only noticed ~0.5-0.85ms of error, close to losing the LEDs at W/2 ~1280us.)
 *
 * Each probe reads the count at the centre, at both sides, and with this controller's LEDs off, and judges each by its
 * difference from the off reading, the same "more than 3 blobs" the calibration's edges were found with. The probe holds
 * the calibration token, so the other controller's LEDs don't change meanwhile and cancel out with lamps and
 * reflections. (Comparing raw counts let the other controller's lit LEDs make a controller whose LEDs had drifted out
 * look centred.)
 *
 * Drift: if the window moves at rate r against the untrimmed mapping, the phase applied over the hold, the sum of the
 * corrections plus the integral of the trim, is P(t) ~= r t, so r = P / T with an error under step / T. It is only
 * used once T >= 10s (error <= 10ppm). Up to 50ppm it is used at once: the controller clocks measure -3 to +47ppm
 * against the host. Faster drift happens too, from a clock all the controllers share (the host's or the headset's):
 * on two users' PCs (2026-11-21/22) both controllers' windows moved together at ~75-100ppm, the trim stayed at its
 * limit and the hold lost the LEDs. So a rate up to COUNT_HOLD_DRIFT_FAST_MAX (the most Linux's time sync slews the
 * clock by) is used too, but only when an estimate at least COUNT_HOLD_DRIFT_FAST_AGREE_NS older agreed (same sign,
 * within COUNT_HOLD_DRIFT_FAST_TOL or a quarter): a single misreading, as the 662ppm read from two calibration
 * searches 3.5s apart, isn't taken.
 */
#define COUNT_HOLD_EDGE_MARGIN_NS (U_TIME_1US_IN_NS * 150)
#define COUNT_HOLD_DRIFT_MIN_T_NS (U_TIME_1S_IN_NS * 10)
//! The drift is what it was over this long (see count_hold_drift_rate).
#ifndef COUNT_HOLD_DRIFT_WINDOW_NS
#define COUNT_HOLD_DRIFT_WINDOW_NS (U_TIME_1S_IN_NS * 120)
#endif
//! (60 s learnt a drift present from the start too slowly: see COUNT_HOLD_PROBE_EARLY_MAX_NS.)
#ifndef COUNT_HOLD_DRIFT_SURE_NS
#define COUNT_HOLD_DRIFT_SURE_NS (U_TIME_1S_IN_NS * 30)
#endif
#define COUNT_HOLD_DRIFT_MAX (50e-6)
#ifndef COUNT_HOLD_DRIFT_FAST_MAX
#define COUNT_HOLD_DRIFT_FAST_MAX (500e-6)
#endif
#define COUNT_HOLD_DRIFT_FAST_AGREE_NS (U_TIME_1S_IN_NS * 3)
#define COUNT_HOLD_DRIFT_FAST_TOL (20e-6)
/*!
 * High drift is detected when the hold's applied phase moved over COUNT_HOLD_FAST_DETECT in two COUNT_HOLD_FAST_SEG_NS
 * stretches in a row, the same way. Normal drift (-3 to +47ppm measured) never gets there; a one-off shift falls in
 * one stretch. Until then the hold runs as it did before 2026-11-22 (calib_sim: identical results at 0-47ppm).
 */
#ifndef COUNT_HOLD_FAST_SEG_NS
#define COUNT_HOLD_FAST_SEG_NS (U_TIME_1S_IN_NS * 10)
#endif
#ifndef COUNT_HOLD_FAST_DETECT
#define COUNT_HOLD_FAST_DETECT (60e-6)
#endif
/*
 * Unseen windows. A holding controller the tracker doesn't see is never calibrated again for being unseen; the lost
 * recovery (count_hold_rec_*) searches for its LEDs by blob count, keeps the window while they show nowhere and moves
 * it when they show elsewhere. History:
 *  - Unconfirmed windows (the tracker hasn't found the controller since the calibration) were calibrated again after
 *    COUNT_HOLD_UNSEEN_PROBES (3, later 8) probes, because the nudge probe reads the tracker's brightness, which is 0
 *    before the tracker finds it, right window or not. A cluttered room (2026-11-21, 50-150 background blobs) took 5
 *    calibrations and 60 s, all finding the same window; and a controller that left the view right after calibrating
 *    was calibrated again while out of view (samuel's 2026-12-06 logs: 4-8 a session, "window never confirmed").
 *    calib_sim, the recovery instead: SIM_ACQUIRE_S 5/10/20 s tracked after 7.9/14.8/29.8 s mean (8 probes:
 *    7.9/14.3/30.2), worst 21/70/106 s (28/91/150), calibrations max 1 (2/6/10); SIM_OUTAGE_EARLY 20/40 s back after
 *    0.2/0.3 s (4.4/3.5 s, one recalibration each).
 *  - Confirmed windows were kept COUNT_HOLD_UNSEEN_KEEP_NS (20 s) and then the 15 s not-seen resync calibrated them
 *    again. On hardware (11:50) calibrating after ~5 s threw away good windows: both controllers left the view for ~17 s,
 *    the windows found afterwards were within 550-650us of the held ones, and the recalibrations, with the controllers
 *    out of view or half visible, looped (calibrate, lose, calibrate) so tracking only fully returned ~15 s after they
 *    were back. calib_sim SIM_OUTAGE_FOR 17/30/60/120 s: back after 4.8/4.3/3.6/3.6 s with the 20 s rule,
 *    0.15/0.15/0.36/2.9 s with the recovery alone.
 */

/*!
 * Bluetooth clock follow. The driver holds its host -> controller LED clock mapping fixed (only trimmed by the drift
 * rate the hold measures), because following the Bluetooth clock estimate moved the LEDs out of the window: its errors
 * were 0-330us/s of drift or ~0.5ms steps. But the controller's clock relation can also really change: in a user's
 * session (2026-11-20 23:26, firmware 06000102) the Bluetooth offset of each controller moved ~1.2ms within ~40s, one
 * after the other, after minutes of < 2ppm, and each controller's window then moved the same way (+0.7 / +0.4ms by the
 * end, still moving), which the hold chased in 100us steps at up to 30s probe intervals.
 *
 * So the hold follows a Bluetooth change only when its own optical probe confirms it: once the smoothed offset has
 * moved COUNT_HOLD_BT_TRIGGER_NS from its value at the last centred probe, it probes at once (not up to 30s later),
 * and if that probe sees the blink off centre in the same direction, it moves the centre by the whole Bluetooth change
 * instead of one 100us step. The probe after (COUNT_HOLD_BT_VERIFY_NS later) has to see the LEDs again, or the move is
 * undone. A Bluetooth error with the LEDs still centred moves nothing.
 */
#define COUNT_HOLD_BT_TRIGGER_NS (U_TIME_1US_IN_NS * 300)
//! Compile-time switch for the simulator's before/after comparison (psvr2-test/ledsync/calib_sim).
#ifndef COUNT_HOLD_BT_FOLLOW
#define COUNT_HOLD_BT_FOLLOW 1
#endif
//! Largest move taken from the Bluetooth change, beyond that it's a clock reset, not a shift.
#define COUNT_HOLD_BT_MAX_NS (U_TIME_1MS_IN_NS * 3)
#define COUNT_HOLD_BT_VERIFY_NS (U_TIME_1S_IN_NS * 1)
//! Smoothing of the offset per report (~250 reports/s: ~0.4s).
#define COUNT_HOLD_BT_ALPHA 0.01

static void
count_hold_push_clock_offset(struct t_led_sync_refinement *refinement, time_duration_ns offset_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	if (!cc->bt_valid || fabs((double)offset_ns - cc->bt_smooth_ns) > 50e6) {
		// First value, or a clock reset (reconnect): start over, and drop a reference from the old clock.
		cc->bt_smooth_ns = (double)offset_ns;
		cc->bt_have_ref = false;
		cc->bt_valid = true;
		return;
	}
	cc->bt_smooth_ns += COUNT_HOLD_BT_ALPHA * ((double)offset_ns - cc->bt_smooth_ns);
}

/*!
 * The Bluetooth offset's change since the last centred probe that the trim hasn't already moved the LEDs by, 0 without a
 * reference. A steady drift shows in the Bluetooth clock too: with the trim left in, a drift that was trimmed perfectly
 * still asked for a probe every COUNT_HOLD_BT_TRIGGER_NS of it (15 s at 20 ppm) and was then followed a second time.
 */
static double
count_hold_bt_change_ns(const struct t_led_sync_refinement *refinement, timepoint_ns now_ns)
{
	const __typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	if (!COUNT_HOLD_BT_FOLLOW || !cc->bt_have_ref) {
		return 0.0;
	}
	const double trim_ns = cc->hold_trim_integral_ns + cc->skew * (double)(now_ns - cc->hold_trim_last_ns);
	return cc->bt_smooth_ns - cc->bt_ref_ns - (trim_ns - cc->bt_trim_ref_ns);
}

//! A check's proof of the held timing stands this long (the longest probe interval and a little), see count_hold_timing_proven.
#ifndef COUNT_HOLD_PROVEN_FOR_NS
#define COUNT_HOLD_PROVEN_FOR_NS (U_TIME_1S_IN_NS * 40)
#endif

/*!
 * Whether the held timing was proven right a moment ago and nothing says it changed since: a check found both sides
 * lit, or a search the LEDs at the held timing, and the Bluetooth clock stayed where it was.
 */
static bool
count_hold_timing_proven(const struct t_led_sync_refinement *refinement, timepoint_ns now_ns)
{
	const __typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	return cc->hold_proven_ns != 0 && now_ns - cc->hold_proven_ns <= COUNT_HOLD_PROVEN_FOR_NS && !cc->bt_jump_pending &&
	       !cc->high_drift && fabs(count_hold_bt_change_ns(refinement, now_ns)) < (double)COUNT_HOLD_BT_TRIGGER_NS;
}

/*!
 * How far to move the centre when the probe COUNT_HOLD_NUDGE_NS to one side is dimmer, @p ratio (0 to 1) of the other.
 *
 * The blink (1.5 ms) is far longer than the exposure (0.3-0.5 ms with the headset's LED detector settings), so the
 * brightness stays the same over most of the window and a side only dims next to the edge: there the blink has the
 * window's edge that far outside, and half the window less that brings it back to the middle. With 100us steps instead
 * the hold stayed beside the edge for good: in a user's session (2026-12-14, 28 min) 289 of 349 logged probes had the
 * same side dark, one every few seconds, and each cost the tracker the controller for a third of a second.
 */
static time_duration_ns
count_hold_recentre_ns(const struct t_led_sync_refinement *refinement, double ratio, time_duration_ns nudge_ns)
{
	const __typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	const double window_ns = (double)cc->hold_window_ns;
	const double exposure_ns = fmax(window_ns - (double)refinement->current_blink_duration_ns, 0.0);
	const double move_ns = window_ns / 2.0 - (double)nudge_ns - fmin(fmax(ratio, 0.0), 1.0) * exposure_ns;
	// Never past the middle by a window that was measured too wide.
	return (time_duration_ns)fmin(fmax(move_ns, (double)COUNT_HOLD_STEP_NS), (double)COUNT_HOLD_RECENTRE_MAX_NS);
}

static void
count_hold_integrate_trim(struct t_led_sync_refinement *refinement, timepoint_ns now_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	cc->hold_trim_integral_ns += cc->skew * (double)(now_ns - cc->hold_trim_last_ns);
	cc->hold_trim_last_ns = now_ns;
}

/*!
 * The drift over the last COUNT_HOLD_DRIFT_WINDOW_NS of the hold from the phase applied so far, @p phase_ns. The phase is
 * only known to within where the blink may sit without a probe telling, so over less than COUNT_HOLD_DRIFT_SURE_NS it is
 * taken for less (high drift excepted: there it has to follow at once).
 */
static double
count_hold_drift_rate(struct t_led_sync_refinement *refinement, timepoint_ns now_ns, double phase_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	const int max = (int)ARRAY_SIZE(cc->hold_phases);

	// The newest entry at least a window old is where it starts, the ones before it aren't needed again.
	int from = 0;
	while (from + 1 < cc->hold_phase_count &&
	       now_ns - cc->hold_phases[from + 1].ts_ns >= COUNT_HOLD_DRIFT_WINDOW_NS) {
		from++;
	}
	for (int i = from; from > 0 && i < cc->hold_phase_count; i++) {
		cc->hold_phases[i - from] = cc->hold_phases[i];
	}
	cc->hold_phase_count -= from;

	// Without entries the hold's start, where the phase was 0.
	const timepoint_ns t0_ns = cc->hold_phase_count > 0 ? cc->hold_phases[0].ts_ns : cc->hold_start_ns;
	const double phase0_ns = cc->hold_phase_count > 0 ? cc->hold_phases[0].phase_ns : 0.0;
	const time_duration_ns over_ns = cc->high_drift ? now_ns - t0_ns : MAX(now_ns - t0_ns, COUNT_HOLD_DRIFT_SURE_NS);

	if (cc->hold_phase_count == 0) {
		cc->hold_phases[cc->hold_phase_count++] = (__typeof__(cc->hold_phases[0])){cc->hold_start_ns, 0.0};
	}
	if (!cc->bt_jump_pending && cc->hold_phase_count < max &&
	    now_ns - cc->hold_phases[cc->hold_phase_count - 1].ts_ns >= COUNT_HOLD_DRIFT_WINDOW_NS / (max - 4)) {
		cc->hold_phases[cc->hold_phase_count++] = (__typeof__(cc->hold_phases[0])){now_ns, phase_ns};
	}
	return (phase_ns - phase0_ns) / (double)MAX(over_ns, 1);
}

/*!
 * The result of a hold probe, whichever kind: correction, drift estimate, probe interval, loss. @p e is the way the
 * centre has to move (0: centred), @p recentre_ns how far that is, if the probe can tell (else 0: a step).
 */
static void
count_hold_apply(struct t_led_sync_refinement *refinement,
                 timepoint_ns now_ns,
                 bool in_view,
                 int e,
                 time_duration_ns recentre_ns,
                 const char *verdict,
                 const char *detail)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;

	count_hold_integrate_trim(refinement, now_ns);
	/*
	 * Only once high drift is detected (see COUNT_HOLD_FAST_*) does it measure each Bluetooth move from the last
	 * confirmed one and use drift rates over COUNT_HOLD_DRIFT_MAX. Counting the Bluetooth moves in the drift estimate and
	 * taking the trim off them was for high drift only too until 2026-12-14; see below.
	 */
	const bool fast = cc->high_drift;
	const time_duration_ns centre_before_ns = cc->hold_centre_ns;
	bool bt_moved = false;
	if (cc->bt_jump_pending) {
		cc->bt_jump_pending = false;
		const int dir = cc->hold_centre_ns > cc->bt_pre_jump_centre_ns ? 1 : -1;
		/*
		 * LEDs gone, or the blink now off centre the other way: the move overshot, so the Bluetooth change wasn't
		 * (all) the LEDs'. Go back to where the hold was, plus the one step its probe asked for. In simulation a
		 * Bluetooth-only error otherwise made ~1 wrong move per run whenever the normal drift corrections happened
		 * to point the same way.
		 */
		if (!in_view || e == -dir) {
			LOG_INFO(refinement,
			         "Count hold: the Bluetooth clock move %s, back to %" PRId64 "us",
			         in_view ? "overshot" : "lost the LEDs",
			         (int64_t)((cc->bt_pre_jump_centre_ns + dir * COUNT_HOLD_STEP_NS) / U_TIME_1US_IN_NS));
			cc->hold_centre_ns = cc->bt_pre_jump_centre_ns + dir * COUNT_HOLD_STEP_NS;
			cc->bt_jumps_undone++;
			// Don't take the same change again: the next reference is set from a centred probe.
			cc->bt_have_ref = false;
			e = 0;
		} else if (fast && cc->bt_have_ref) {
			/*
			 * High drift, confirmed: the next move is measured from this one. Measured from the last centred probe,
			 * a steady drift (a user's 2026-11-22 session: ~100 ppm on both controllers, the probes never centred
			 * again) added up to COUNT_HOLD_BT_MAX_NS within ~30 s, the hold stopped following and lost the LEDs.
			 */
			cc->bt_ref_ns = cc->bt_jump_smooth_ns;
			cc->bt_centre_ref_ns = cc->hold_centre_ns;
			cc->bt_trim_ref_ns = cc->bt_jump_trim_ns;
		}
	}
	if (in_view && e != 0 && cc->bt_have_ref) {
		const double bt_ns = count_hold_bt_change_ns(refinement, now_ns);
		const double done_ns = (double)(cc->hold_centre_ns - cc->bt_centre_ref_ns);
		// The blink sits off centre the way the clock moved (the window moves later as the offset grows).
		if ((bt_ns > 0) == (e > 0) && fabs(bt_ns) >= (double)COUNT_HOLD_BT_TRIGGER_NS &&
		    fabs(bt_ns) <= (double)COUNT_HOLD_BT_MAX_NS && fabs(bt_ns - done_ns) >= (double)COUNT_HOLD_STEP_NS) {
			cc->bt_pre_jump_centre_ns = cc->hold_centre_ns;
			cc->hold_centre_ns = cc->bt_centre_ref_ns + (time_duration_ns)bt_ns;
			cc->bt_jump_smooth_ns = cc->bt_smooth_ns;
			cc->bt_jump_trim_ns = cc->hold_trim_integral_ns;
			cc->bt_jump_pending = true;
			cc->bt_jumps++;
			bt_moved = true;
			LOG_INFO(refinement,
			         "Count hold: following the Bluetooth clock, it moved %+.0fus and the probe agrees, centre %" PRId64
			         "us -> %" PRId64 "us",
			         bt_ns / 1e3, (int64_t)(cc->bt_pre_jump_centre_ns / U_TIME_1US_IN_NS),
			         (int64_t)(cc->hold_centre_ns / U_TIME_1US_IN_NS));
		}
	}
	if (in_view && e != 0 && !bt_moved) {
		cc->hold_dir_streak = cc->hold_dir_streak != 0 && (cc->hold_dir_streak > 0) == (e > 0)
		                          ? cc->hold_dir_streak + e
		                          : e;
	} else if (in_view) {
		cc->hold_dir_streak = 0;
	}
	if (e != 0 && !bt_moved) {
		const int run = abs(cc->hold_dir_streak);
		const int steps = run >= COUNT_HOLD_CHASE_AFTER ? MIN(run - COUNT_HOLD_CHASE_AFTER + 2, COUNT_HOLD_CHASE_MAX_STEPS) : 1;
		const time_duration_ns step_ns = MAX((time_duration_ns)steps * COUNT_HOLD_STEP_NS, recentre_ns);
		cc->hold_centre_ns += e * step_ns;
		cc->hold_corrections++;
	}
	// Every move of the centre (step, Bluetooth move, undo): what the drift is estimated and high drift detected from.
	cc->hold_moves_sum_ns += (double)(cc->hold_centre_ns - centre_before_ns);
	if (in_view && e == 0 && !cc->bt_jump_pending && cc->bt_valid) {
		// Centred: the clock offset now belongs to this centre.
		cc->bt_have_ref = true;
		cc->bt_ref_ns = cc->bt_smooth_ns;
		cc->bt_centre_ref_ns = cc->hold_centre_ns;
		cc->bt_trim_ref_ns = cc->hold_trim_integral_ns;
	}

	time_duration_ns t_ns = now_ns - cc->hold_start_ns;
	if (in_view && t_ns >= COUNT_HOLD_DRIFT_MIN_T_NS) {
		/*
		 * Every move counts, the Bluetooth ones too: they carry a good part of a drift (one to be checked by the next
		 * probe not yet, it may be undone). And only the last COUNT_HOLD_DRIFT_WINDOW_NS: the drift changes. In a user's
		 * session (2026-12-14) both controllers' was about 0 for 12 minutes and then -25 ppm for the next 15. Averaged
		 * from the start of the hold, as before, the trim had only reached -8 ppm at the end, so the probes never found
		 * the blink centred and kept running every few seconds.
		 */
		const double pending_ns = cc->bt_jump_pending ? (double)(cc->hold_centre_ns - centre_before_ns) : 0.0;
		double rate = count_hold_drift_rate(
		    refinement, now_ns, cc->hold_moves_sum_ns + cc->hold_trim_integral_ns - pending_ns);
		const double fast_tol = fmax(COUNT_HOLD_DRIFT_FAST_TOL, 0.25 * fabs(rate));
		/*
		 * Over COUNT_HOLD_DRIFT_MAX only when an estimate COUNT_HOLD_DRIFT_FAST_AGREE_NS older agrees, whether high
		 * drift was detected or not. Before, normal mode dropped such estimates as implausible, so a 50-60 ppm drift
		 * could never be trimmed fully (the high-drift detection needs > 60 ppm stretches) and the probes chased the
		 * rest for good: a 60 ppm drift faked on hardware (2026-11-27) had the trim at +32.6 ppm after 33 s.
		 */
		if (rate >= -COUNT_HOLD_DRIFT_MAX && rate <= COUNT_HOLD_DRIFT_MAX) {
			cc->skew = rate;
			cc->hold_have_fast_rate = false;
		} else if (fabs(rate) <= COUNT_HOLD_DRIFT_FAST_MAX && cc->hold_have_fast_rate &&
		           now_ns - cc->hold_fast_rate_ns >= COUNT_HOLD_DRIFT_FAST_AGREE_NS &&
		           (rate > 0) == (cc->hold_fast_rate > 0) && fabs(rate - cc->hold_fast_rate) <= fast_tol) {
			if (fabs(cc->skew) <= COUNT_HOLD_DRIFT_MAX) {
				LOG_INFO(refinement, "Count hold: the LEDs drift %+.0fppm (measured over %.0fs), trimming it",
				         rate * 1e6, (double)t_ns / U_TIME_1S_IN_NS);
			}
			cc->skew = rate;
		} else {
			// The first estimate over the limit, or one that disagreed: a later one has to agree with this one.
			if (fabs(rate) <= COUNT_HOLD_DRIFT_FAST_MAX &&
			    (!cc->hold_have_fast_rate || now_ns - cc->hold_fast_rate_ns >= COUNT_HOLD_DRIFT_FAST_AGREE_NS)) {
				cc->hold_fast_rate = rate;
				cc->hold_fast_rate_ns = now_ns;
				cc->hold_have_fast_rate = true;
			}
			LOG_DEBUG(refinement, "Count hold drift estimate %+.1fppm not used yet, trim left at %+.1fppm",
			          rate * 1e6, cc->skew * 1e6);
		}
	}

	/*
	 * High-drift detection: the phase applied (every move plus the trim) per 10 s stretch. Two stretches in a row
	 * over COUNT_HOLD_FAST_DETECT in the same direction is a drift, not a one-off shift (that lands in one stretch).
	 */
	const double phase_ns = cc->hold_moves_sum_ns + cc->hold_trim_integral_ns;
	if (cc->hold_seg_start_ns == 0) {
		cc->hold_seg_start_ns = now_ns;
		cc->hold_seg_start_phase_ns = phase_ns;
	} else if (now_ns - cc->hold_seg_start_ns >= COUNT_HOLD_FAST_SEG_NS) {
		const double seg_rate = (phase_ns - cc->hold_seg_start_phase_ns) / (double)(now_ns - cc->hold_seg_start_ns);
		if (!cc->high_drift && cc->hold_have_seg_rate && fabs(seg_rate) > COUNT_HOLD_FAST_DETECT &&
		    fabs(cc->hold_seg_prev_rate) > COUNT_HOLD_FAST_DETECT && (seg_rate > 0) == (cc->hold_seg_prev_rate > 0)) {
			cc->high_drift = true;
			LOG_INFO(refinement,
			         "Count hold: high LED drift (%+.0f then %+.0fppm over 10 s), following it from now on",
			         cc->hold_seg_prev_rate * 1e6, seg_rate * 1e6);
		}
		cc->hold_seg_prev_rate = seg_rate;
		cc->hold_have_seg_rate = true;
		cc->hold_seg_start_ns = now_ns;
		cc->hold_seg_start_phase_ns = phase_ns;
	}

	if (in_view) {
		cc->hold_unseen_probes = 0;
		cc->hold_seen_since_calib = true;
	} else {
		if (cc->hold_unseen_probes == 0) {
			cc->hold_unseen_since_ns = now_ns;
		}
		cc->hold_unseen_probes++;
	}

	/*
	 * Each probe dims and briefly turns off this controller's LEDs, and on hardware (01:28 run) 12 of the 22
	 * outages over 0.3s had a probe in them: the tracker needs 0.4-1.2s to find the controller again. While the
	 * probes keep finding the blink centred, double the interval up to 30s; any correction or loss goes back to 3s.
	 * Simulated with the measured numbers (analysis/hold_sim.py): 19.8 -> 3.8-6.2 probes/min, never lost at +-47ppm
	 * drift or after a sudden 300/600us shift, max error 255-457us against the 1280us loss point.
	 */
	if (in_view && e == 0) {
		if (++cc->hold_centred_streak >= 3) {
			cc->hold_interval_ns = MIN(cc->hold_interval_ns * 2, COUNT_HOLD_PROBE_MAX_NS);
			if (COUNT_HOLD_PROBE_EARLY_MAX_NS > 0 && now_ns - cc->hold_start_ns < COUNT_HOLD_EARLY_NS) {
				cc->hold_interval_ns = MIN(cc->hold_interval_ns, COUNT_HOLD_PROBE_EARLY_MAX_NS);
			}
		}
	} else {
		cc->hold_centred_streak = 0;
		cc->hold_interval_ns = COUNT_HOLD_PROBE_NS;
	}
	if (cc->bt_jump_pending) {
		cc->hold_interval_ns = COUNT_HOLD_BT_VERIFY_NS;
	}
	cc->hold_in_view = in_view;

	/*
	 * At info when it moves the centre or first loses the LEDs (a user's log, 2026-11-27, showed two 15 s losses but
	 * not what the probes saw before them); centred and repeated "not in view" probes stay at debug.
	 */
	const bool probe_news = (in_view && e != 0) || (!in_view && cc->hold_unseen_probes == 1);
	const enum u_logging_level probe_level = probe_news ? U_LOGGING_INFO : U_LOGGING_DEBUG;
	U_LOG_IFL(probe_level, refinement->log_level,
	          "[%s] Count hold probe: %s -> %s, centre %" PRId64
	          "us, cycle trim %+.1fppm, %u corrections in %.0fs, next in %.0fs",
	          LED_SYNC_NAME(refinement), detail, verdict, (int64_t)(cc->hold_centre_ns / U_TIME_1US_IN_NS),
	          cc->skew * 1e6, cc->hold_corrections, (double)t_ns / U_TIME_1S_IN_NS,
	          (double)cc->hold_interval_ns / U_TIME_1S_IN_NS);

	count_calib_release_token(refinement);
	cc->hold_last_probe_ns = now_ns;
	cc->hold_last_apply_ns = now_ns;
	cc->hold_sub = 0;

	// Unseen, the window stays: see "Unseen windows" above, the lost recovery takes it from here.
	count_calib_set_offset(refinement, cc->hold_centre_ns);
}

static void
handle_count_hold_edges(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	timepoint_ns now_ns = os_monotonic_get_ns();

	time_duration_ns probe_ns = cc->hold_window_ns / 2 - COUNT_HOLD_EDGE_MARGIN_NS;
	if (probe_ns < COUNT_HOLD_EDGE_MARGIN_NS) {
		probe_ns = COUNT_HOLD_EDGE_MARGIN_NS;
	}

	if (cc->hold_sub == 0) {
		bool unseen = refinement->frames_since_last_visually_seen > 60;
		time_duration_ns since_probe_ns = now_ns - cc->hold_last_probe_ns;
		// The clock moved by Bluetooth: check now whether the LEDs moved with it.
		bool bt_trigger = fabs(count_hold_bt_change_ns(refinement, now_ns)) >= (double)COUNT_HOLD_BT_TRIGGER_NS;
		if (since_probe_ns >= cc->hold_interval_ns || (unseen && since_probe_ns >= COUNT_HOLD_PROBE_UNSEEN_NS) ||
		    (bt_trigger && since_probe_ns >= COUNT_HOLD_BT_VERIFY_NS)) {
			if (!count_calib_take_token(refinement)) {
				// The other controller is calibrating or probing, ask it to yield between steps.
				atomic_store(&count_probe_wanted, refinement);
				return;
			}
			struct t_led_sync_refinement *self = refinement;
			atomic_compare_exchange_strong(&count_probe_wanted, &self, NULL);
			// First the count at the centre, where the blink already is.
			cc->hold_sub = 1;
			cc->frames = 0;
			cc->sum = 0;
			cc->sum_sq = 0;
		}
		return;
	}

	float mean = 0;
	if (!count_calib_accumulate(refinement, COUNT_FRAMES_PER_STEP, &mean)) {
		return;
	}

	switch (cc->hold_sub) {
	case 1:
		cc->hold_centre_mean = mean;
		cc->hold_sub = 2;
		count_calib_set_offset(refinement, cc->hold_centre_ns - probe_ns);
		return;
	case 2:
		cc->hold_left_mean = mean;
		cc->hold_sub = 3;
		count_calib_set_offset(refinement, cc->hold_centre_ns + probe_ns);
		return;
	case 3:
		cc->hold_right_mean_tmp = mean;
		cc->hold_sub = 4;
		count_calib_set_leds_off(refinement);
		cc->frames = 0;
		cc->sum = 0;
		cc->sum_sq = 0;
		return;
	default: break;
	}

	// Sub 4: this controller's LEDs off.
	cc->hold_off_mean = mean;
	const float off = mean;
	const float c = cc->hold_centre_mean - off;
	const float l = cc->hold_left_mean - off;
	const float r = cc->hold_right_mean_tmp - off;
	const bool in_view = c > COUNT_THRESHOLD_MARGIN;
	const bool left_on = l > COUNT_THRESHOLD_MARGIN;
	const bool right_on = r > COUNT_THRESHOLD_MARGIN;

	int e = 0;
	const char *verdict = "not in view";
	if (in_view) {
		if (left_on && right_on) {
			verdict = "centred";
		} else if (!left_on && right_on) {
			e = 1; // The left edge passed the left probe: the window moved later.
			verdict = "moved later";
		} else if (left_on && !right_on) {
			e = -1; // The window moved earlier.
			verdict = "moved earlier";
		} else {
			verdict = "both edges dark"; // Narrower than measured (partly covered?), no correction.
		}
	}

	char detail[128];
	snprintf(detail, sizeof(detail), "centre %+.1f left %+.1f right %+.1f blobs over %.1f off", c, l, r, off);
	count_hold_apply(refinement, now_ns, in_view, e, 0, verdict, detail);
}

/*!
 * Nudge check: move the blink +-COUNT_HOLD_NUDGE_NS around the centre, one latch each, and compare the brightness of
 * this controller's matched LEDs (from the tracker's samples) at the two sides. While centred, the exposure stays
 * fully or mostly lit (83% at +-300us), so the tracker keeps the controller; once the blink sits off centre, the side
 * it moved toward dims. Uses only this device's LEDs, so no LEDs-off reference and no token.
 *
 * Simulated (analysis/dither_sim.py: brightness with 15% per-frame noise and slow +-30% changes from motion, +-47ppm
 * drift, +-400us starting offsets, 120 runs): never lost, worst error 666us of the 1280us loss point; checks leaving the
 * LEDs < 50% exposed 1.1% (the edge check: all of them, plus the LEDs-off frames); 7.7% of corrections in the wrong
 * direction, one 100us step, undone at the next check.
 */
#define COUNT_HOLD_NUDGE_NS (U_TIME_1US_IN_NS * 300)
//! One side is dimmer if under this fraction of the other.
#define COUNT_HOLD_NUDGE_RATIO 0.80f
//! Samples per side, or how long to collect them (about one latch).
#define COUNT_HOLD_NUDGE_SAMPLES 6
#define COUNT_HOLD_NUDGE_WINDOW_NS (U_TIME_1MS_IN_NS * 250)
/*!
 * A side without any sample this many exposures after the latest the tracker's samples usually come has its LEDs dark:
 * the check goes on at once. It used to wait COUNT_HOLD_NUDGE_WINDOW_NS for samples that can't come, so each such
 * check, and the one a second later that confirms it, took a controller in plain view from the tracker for 0.32 s
 * (a 2 minute session of 2026-12-17: six of those).
 *
 * calib_sim with the movements of three recordings: blackouts of 18 to 23 exposures 0.61-0.97 -> 0.08-0.16 a minute,
 * dark in view no higher in any of five cases (samples 0, 1 or 3 exposures later, 0 to 0.5 tracker misses/s). The
 * samples' own delay has to be in it: after a fixed 4 exposures, samples 2 late read as dark LEDs (dark in view 1.2 ->
 * 6.5%). 2 took misses for dark LEDs, 5 to 8 were no better.
 */
#define COUNT_HOLD_NUDGE_DARK_EXPOSURES 4
//! A nudge reading with one side unmatched is checked again this much later (see handle_count_hold_nudge).
#ifndef COUNT_HOLD_EMPTY_RETRY_NS
#define COUNT_HOLD_EMPTY_RETRY_NS (U_TIME_1S_IN_NS)
#endif

static void
count_hold_push_sample(struct t_led_sync_refinement *refinement, const struct t_constellation_tracker_sample *sample)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	if (cc->rec_active) {
		// Lost recovery: the tracker matching the LEDs at the offset under test (see handle_count_hold_recover).
		count_calib_push_sample(refinement, sample);
		return;
	}
	if (refinement->last_exposure_sequence_id >= sample->sequence_id) {
		const uint64_t late = refinement->last_exposure_sequence_id - sample->sequence_id + 1;
		cc->hold_late_seen = MAX(cc->hold_late_seen, (uint32_t)MIN(late, 100));
	}
	if (!cc->hold_measuring || sample->sequence_id < cc->hold_meas_from_seq) {
		return;
	}
	cc->hold_bright_sum += sample->average_brightness;
	cc->hold_bright_n++;
}

static void
handle_count_hold_nudge(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	timepoint_ns now_ns = os_monotonic_get_ns();

	if (cc->hold_sub == 0) {
		bool unseen = refinement->frames_since_last_visually_seen > 60;
		time_duration_ns since_probe_ns = now_ns - cc->hold_last_probe_ns;
		// The clock moved by Bluetooth: check now whether the LEDs moved with it.
		bool bt_trigger = fabs(count_hold_bt_change_ns(refinement, now_ns)) >= (double)COUNT_HOLD_BT_TRIGGER_NS;
		if (since_probe_ns >= cc->hold_interval_ns || (unseen && since_probe_ns >= COUNT_HOLD_PROBE_UNSEEN_NS) ||
		    (bt_trigger && since_probe_ns >= COUNT_HOLD_BT_VERIFY_NS)) {
			cc->hold_sub = 1;
			cc->hold_measuring = false;
			cc->hold_late = unseen ? 0 : cc->hold_late_seen;
			cc->hold_late_seen = 0;
			count_calib_set_offset(refinement, cc->hold_centre_ns - COUNT_HOLD_NUDGE_NS);
		}
		return;
	}

	// The tick runs once the nudge applied and settled: start collecting from this frame.
	if (!cc->hold_measuring) {
		cc->hold_measuring = true;
		cc->hold_meas_from_seq = refinement->last_exposure_sequence_id;
		cc->hold_meas_start_ns = now_ns;
		cc->hold_bright_sum = 0;
		cc->hold_bright_n = 0;
		return;
	}
	const bool dark = cc->hold_late > 0 && cc->hold_bright_n == 0 &&
	                  refinement->last_exposure_sequence_id >=
	                      cc->hold_meas_from_seq + cc->hold_late - 1 + COUNT_HOLD_NUDGE_DARK_EXPOSURES;
	if (!dark && cc->hold_bright_n < COUNT_HOLD_NUDGE_SAMPLES &&
	    now_ns - cc->hold_meas_start_ns < COUNT_HOLD_NUDGE_WINDOW_NS) {
		return;
	}
	float mean = cc->hold_bright_n > 0 ? (float)(cc->hold_bright_sum / cc->hold_bright_n) : 0.0f;
	uint32_t n = cc->hold_bright_n;
	cc->hold_measuring = false;

	if (cc->hold_sub == 1) {
		cc->hold_minus_mean = mean;
		cc->hold_minus_n = n;
		cc->hold_sub = 2;
		count_calib_set_offset(refinement, cc->hold_centre_ns + COUNT_HOLD_NUDGE_NS);
		return;
	}

	const float bm = cc->hold_minus_n >= 2 ? cc->hold_minus_mean : 0.0f;
	const float bp = n >= 2 ? mean : 0.0f;
	const bool in_view = bm > 0.0f || bp > 0.0f;
	int e = 0;
	const char *verdict = "not in view";
	if (in_view) {
		verdict = "centred";
		if (bm < COUNT_HOLD_NUDGE_RATIO * bp) {
			e = 1; // The early side is dimmer: the blink sits early, move it later.
			verdict = "moved later";
		} else if (bp < COUNT_HOLD_NUDGE_RATIO * bm) {
			e = -1;
			verdict = "moved earlier";
		}
	}
	/*
	 * One side without tracker samples while the other has them: usually the tracker missed the controller during
	 * that side's latch, not the LEDs going dark (300us off centre still leaves most of the exposure lit). In a user's
	 * cluttered room (samuel 2026-12-02, 10-19 background blobs) such readings ("-300us 0.000 (0) +300us 0.291 (6)")
	 * moved the right controller's centre +600us in three probes, chased and trimmed, until it lost the LEDs and the
	 * recovery found them at -976us from there. calib_sim with 13 background blobs and 0.5 tracker misses/s: centre
	 * error up to 1645us. So such a reading is checked again COUNT_HOLD_EMPTY_RETRY_NS later and only taken when the
	 * second one points the same way (a real drift still does; two misses on the same side in a row are rare).
	 */
	const bool one_empty = (cc->hold_minus_n < 2) != (n < 2);
	/*
	 * Only when nothing backs the move: under a real fast drift nearly every reading has a side dark, and checking
	 * each again cost calib_sim at 100 ppm (worst centre error 328 -> 429us on average, even re-checking at once). So
	 * not when the last correction already went the same way (a drift being followed) or high drift is confirmed. In
	 * samuel's log the first wrong move had none before it.
	 */
	const bool backed = cc->high_drift || (cc->hold_dir_streak != 0 && (cc->hold_dir_streak > 0) == (e > 0));
	if (in_view && e != 0 && one_empty && !backed && cc->hold_empty_side != e) {
		cc->hold_empty_side = e;
		LOG_INFO(refinement,
		         "[%s] Count hold probe: brightness -%dus %.3f (%u) +%dus %.3f (%u), one side without tracker samples:"
		         " checking again in %.0fs before moving the centre",
		         LED_SYNC_NAME(refinement), (int)(COUNT_HOLD_NUDGE_NS / U_TIME_1US_IN_NS), bm, cc->hold_minus_n,
		         (int)(COUNT_HOLD_NUDGE_NS / U_TIME_1US_IN_NS), bp, n,
		         (double)COUNT_HOLD_EMPTY_RETRY_NS / U_TIME_1S_IN_NS);
		count_calib_set_offset(refinement, cc->hold_centre_ns);
		cc->hold_sub = 0;
		cc->hold_last_probe_ns = now_ns - cc->hold_interval_ns + COUNT_HOLD_EMPTY_RETRY_NS;
		return;
	}
	cc->hold_empty_side = 0;

	char detail[128];
	snprintf(detail, sizeof(detail), "brightness -%dus %.3f (%u) +%dus %.3f (%u)",
	         (int)(COUNT_HOLD_NUDGE_NS / U_TIME_1US_IN_NS), bm, cc->hold_minus_n,
	         (int)(COUNT_HOLD_NUDGE_NS / U_TIME_1US_IN_NS), bp, n);
	const float bright = MAX(bm, bp);
	const double ratio = bright > 0.0f ? (double)(MIN(bm, bp) / bright) : 1.0;
	const time_duration_ns recentre_ns = e != 0 ? count_hold_recentre_ns(refinement, ratio, COUNT_HOLD_NUDGE_NS) : 0;
	if (in_view && !one_empty) {
		cc->hold_proven_ns = now_ns; // lit on both sides
	}
	count_hold_apply(refinement, now_ns, in_view, e, recentre_ns, verdict, detail);
}

/*!
 * Lost recovery. When the tracker loses a holding controller, "not seen" used to mean "out of view": the hold kept its
 * timing and only the 15 s resync (STABLE_NOT_SEEN_TIMEOUT_NS) calibrated again. But the timing can also slip with the
 * controller in front of the cameras: in a user's game session (2026-11-27 10:58) each controller once went 15 s
 * untracked with the other one tracked and ~12 blobs per picture, and each time the recalibration found its window
 * 1.3-1.9 s later and tracking came back at once. The nudge check can't tell the two apart (it reads the tracker's
 * brightness, which is 0 for both), so this counts blobs, as the calibration does.
 *
 * After COUNT_HOLD_REC_AFTER_NS unseen it measures the LEDs off, then lit at offsets around the held centre, nearest
 * first, both ways, re-testing the centre every third step: centre, +1, -1, centre, +2, -2, ... steps of
 * COUNT_HOLD_REC_STEP_FRAC of the held window, over the whole frame. A positive (an on - off difference over the
 * noise threshold, read against a fresh off count too, or the tracker matching the LEDs) at:
 *  - the centre: the timing is right and the controller only hidden, nothing changes;
 *  - k steps out: the timing slipped, if the step one nearer the centre reads off right then. It is tested again
 *    first: the earlier reading may be from while the controller was hidden, and a step is under half a window,
 *    so +-1 is still inside a window that didn't move (in calib_sim with the controller hidden at random, taking
 *    the earlier reading moved 51 unmoved windows by ~1.1 ms, and the next search moved them back). Reads on: the
 *    positive moves one step in and is checked again, down to the centre (nothing slipped). Reads off: the
 *    window's near edge lies within a step before the positive, and the centre goes half a window minus half a
 *    step past it (error <= (1/2 - FRAC/2) of the window, inside the part where the blink covers the whole
 *    exposure), once the positive itself reads on once more: the other controller coming into view during a
 *    reading and leaving before the off count looks like a positive (calib_sim, both hidden at random: +3 steps,
 *    2.1 ms, "found" on a window that hadn't moved), and doesn't repeat.
 * A search that found the LEDs at the held timing proved it right: the next one in the same loss waits
 * COUNT_HOLD_REC_BACKOFF_MAX_NS. In calib_sim with the controller hidden at random, losses where the tracker was slow to
 * find a controller back in view ran 2-4 searches (one 9.8 s loss: 4, the last "LEDs visible at the held timing"),
 * each taking lit pictures from the tracker with its LEDs-off reading.
 *
 * Every search reads the LEDs off fresh. Judging a lit reading against an older off count instead (to skip the off
 * reading for a controller only hidden) was tried in calib_sim: the other controller's 15-30 blobs, there in one
 * count and not the other, made lit readings at a slipped timing look clear, and slips took 4.4-4.8 s instead of
 * 2.2-2.8 s.
 *
 * The first search after losing it covers +-2 steps, the second +-4, the third the whole frame and then every
 * COUNT_HOLD_REC_WHOLE_EVERY-th one, those between +-2 again, the LEDs back at the held centre in between: a hidden controller comes back with its LEDs at the timing it holds most of the time (the
 * search costs one that was only hidden ~0.1 s per loss in calib_sim), and the slips in the 2026-11-27 log were
 * ~0.5-1.5 ms, within the first. Nothing at any offset: out of view or covered, the held centre stays (calibrating then threw away a good window:
 * the 11:50 run in "Unseen windows"). Searches repeat while it stays unseen, COUNT_HOLD_REC_BACKOFF_NS apart,
 * doubling up to COUNT_HOLD_REC_BACKOFF_MAX_NS. The re-tested centre finds a controller back in view within ~3 steps
 * instead of after the search. A slip is a one-off move, so it's not counted in the drift estimate.
 */
#define COUNT_HOLD_REC_AFTER_NS (U_TIME_1MS_IN_NS * 500)
/*!
 * The same while the timing is known to be right (count_hold_timing_proven): the search takes the LEDs off that timing,
 * just as a controller that was only out of view comes back. Replays of three sessions of fast swings (2026-12-13): 19
 * of 110 losses had the controller in plain view with every LED dark. calib_sim, hidden 12% of the time for ~0.5 s: the
 * searches were 71% of the pictures with a controller in view and dark, and 99% of the blackouts of 3 pictures or more.
 * With the wait: dark in view 4.3-7.7% -> 0.9-1.7%, blackouts 15-25 -> 0.5-1.8 a minute, back after a short stay out of
 * view in 0.08 instead of 0.26 s. The price is a timing that slipped by a whole window (1.5 ms) during a short loss with
 * the Bluetooth clock still: 1.9-2.2 instead of 1.3 s. 1.0 s left more blackouts, 2.5 s was slower after such a slip.
 */
#ifndef COUNT_HOLD_REC_AFTER_PROVEN_NS
#define COUNT_HOLD_REC_AFTER_PROVEN_NS (U_TIME_1MS_IN_NS * 1500)
#endif
#define COUNT_HOLD_REC_BACKOFF_NS (U_TIME_1S_IN_NS * 1)
/*
 * 2 (was 8): with a confirmed window kept while unseen, a controller back in view waits for the next search; at 8 s
 * calib_sim SIM_OUTAGE_FOR 120 s took 5.3 s mean to track again (old code, recalibrating at 15 s: 3.6), at 2 s 2.8.
 */
#define COUNT_HOLD_REC_BACKOFF_MAX_NS (U_TIME_1S_IN_NS * 2)
/*!
 * After a search found the LEDs at the held timing. calib_sim SIM_ACQUIRE_S 5/10 s (the tracker slow to find a controller
 * in view) with searches on unconfirmed windows: at the 2 s backoff tracked after 8.6/16.7 s mean (searching every 2 s
 * moved the LEDs off the timing the tracker needed), at 8 s 7.9/14.8 s (pushed code, calibrating again after 8 unseen
 * probes: 7.9/14.3 s).
 */
#define COUNT_HOLD_REC_PROVEN_WAIT_NS (U_TIME_1S_IN_NS * 8)
/*!
 * Searches from one over the whole frame to the next. That takes 4 to 5 s, with the LEDs mostly at timings a controller
 * coming back isn't seen at; with every later search one (before), 2 s apart, that was most of a long absence, and nearly
 * all blackouts of 0.4 s or longer in calib_sim. In 566 logs 5377 searches found the held timing right and 70 a slip, 67
 * of them within +-2 steps; about 1400 were whole-frame ones, for two separate slips that needed it (6 and 8.2 ms).
 *
 * calib_sim with the movements of three recordings, absences 0-20 s longer: dark in view 1.05 -> 0.76, 2.12 -> 1.63, 2.79
 * -> 1.91%. Slips of 1.1 and 1.5 ms are found as fast as before. The price: slips of 3 ms and more in an absence over 5 s
 * take 5.6-7.6 s on average instead of 3.5-4.2, 32 s at worst. Without the early one (the third) those took up to 50 s.
 */
#define COUNT_HOLD_REC_WHOLE_EVERY 3
//! Under half the window, so a window narrowed by dim or half covered LEDs isn't stepped over.
#define COUNT_HOLD_REC_STEP_FRAC 0.45
//! Steps between fresh LEDs-off counts (the background can change during a search).
#define COUNT_HOLD_REC_OFF_EVERY 6
//! A step whose LEDs-off counts disagree (the background changed across it) is read again this often, then skipped.
#define COUNT_HOLD_REC_UNSTEADY_RETRIES 2
/*!
 * Blobs showing at the held timing mean the controller is most likely back: the LEDs stay on there this many frames for
 * the tracker to find it, and only then go off for the confirming count. They went off at once, so the tracker lost
 * the pictures it needed right when the controller came back. And any pose the tracker gets from a stay at the held
 * timing ends the search, also one that arrives during the next step. calib_sim, controller hidden for a random time
 * (1000 runs each), returns that took over 0.3 s: hidden 0.5-1.5 s 57 -> 40%, 3-6 s 31 -> 21%, 6-12 s 61 -> 45%;
 * timings that slipped meanwhile were found as fast as before. Testing the held timing every second step instead of
 * every third took fewer still, but 4 ms slips 0.2-0.6 s longer.
 */
#define COUNT_HOLD_REC_LINGER_FRAMES 12
//! Off: the LEDs go off for the confirming count at once, and a late pose doesn't end the search, as before.
DEBUG_GET_ONCE_BOOL_OPTION(led_sync_stay_lit, "T_LED_SYNC_STAY_LIT", true)
/*!
 * Recovery moves the same way this close together are drift (see count_hold_rec_found): as long as the drift estimate's
 * window (COUNT_HOLD_DRIFT_WINDOW_NS). At 60 s a steady drift of 14 ppm was never learned: a user's left controller
 * (2026-12-14 19:36) slipped -1137us every 85 s, three times in four minutes, each move left out as a single slip, and
 * the trim ended at +1 ppm.
 */
#ifndef COUNT_HOLD_REC_REPEAT_NS
#define COUNT_HOLD_REC_REPEAT_NS (U_TIME_1S_IN_NS * 120)
#endif

static float
count_hold_rec_threshold(const struct t_led_sync_refinement *refinement)
{
	const float var = refinement->count_calib.noise_var > 0.0f ? refinement->count_calib.noise_var
	                                                           : COUNT_NOISE_INITIAL_VAR;
	return fmaxf(COUNT_THRESHOLD_MARGIN, COUNT_NOISE_SIGMAS * sqrtf(var));
}

//! How many steps either way the search under way covers, 0: the whole frame.
static int
count_hold_rec_range(const struct t_led_sync_refinement *refinement)
{
	const int n = (int)refinement->count_calib.rec_attempt;
	if (n == 1) {
		return 4;
	}
	return n >= 2 && (n - 2) % COUNT_HOLD_REC_WHOLE_EVERY == 0 ? 0 : 2;
}

static const char *
count_hold_rec_range_str(const struct t_led_sync_refinement *refinement)
{
	const int range = count_hold_rec_range(refinement);
	return range == 0 ? "whole frame" : range == 4 ? "+-4 steps" : "+-2 steps";
}

//! The step's distance from the centre in steps (centre every third), false once the whole frame was covered.
static bool
count_hold_rec_k(const struct t_led_sync_refinement *refinement, int step, int *out_k)
{
	const __typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	const int k = step % 3 == 0 ? 0 : (step / 3 + 1) * (step % 3 == 1 ? 1 : -1);
	const time_duration_ns half_period = refinement->exposure_interval_ns / 2;
	int k_max = (int)((half_period + cc->rec_step_ns - 1) / cc->rec_step_ns);
	const int range = count_hold_rec_range(refinement);
	if (range > 0) {
		k_max = MIN(k_max, range);
	}
	*out_k = k;
	return abs(k) <= k_max;
}

static void
count_hold_rec_measure_off(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	count_calib_set_leds_off(refinement);
	cc->off_phase = true;
	cc->frames = 0;
	cc->sum = 0;
	cc->sum_sq = 0;
}

static void
count_hold_rec_test(struct t_led_sync_refinement *refinement, time_duration_ns x_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	cc->rec_x_ns = x_ns;
	cc->trk_leds_max = 0;
	cc->on_from_seq = 0;
	count_calib_set_offset(refinement, x_ns);
}

static void
count_hold_rec_end(struct t_led_sync_refinement *refinement, timepoint_ns now_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	cc->rec_active = false;
	cc->rec_paused = false;
	cc->rec_confirm = false;
	cc->rec_verify = false;
	cc->rec_recheck = false;
	cc->rec_linger = false;
	cc->rec_attempt++;
	cc->rec_backoff_ns = cc->rec_backoff_ns <= 0 ? COUNT_HOLD_REC_BACKOFF_NS
	                                             : MIN(cc->rec_backoff_ns * 2, COUNT_HOLD_REC_BACKOFF_MAX_NS);
	cc->rec_next_ns = now_ns + cc->rec_backoff_ns;
	cc->hold_sub = 0;
	cc->hold_last_apply_ns = now_ns;
	count_calib_set_offset(refinement, cc->hold_centre_ns);
	count_calib_release_token(refinement);
	struct t_led_sync_refinement *self = refinement;
	atomic_compare_exchange_strong(&count_probe_wanted, &self, NULL);
}

/*!
 * This controller no longer waits to start a search: withdraw its request for the token. Left standing (it was found
 * again while the other one searched), the other controller's search and every calibration after it kept yielding to a
 * probe that never came, untracked for good (calib_sim, 120 ppm drift: one run 8% tracked, an 82 s blackout).
 */
static void
count_hold_rec_withdraw(struct t_led_sync_refinement *refinement)
{
	struct t_led_sync_refinement *self = refinement;
	atomic_compare_exchange_strong(&count_probe_wanted, &self, NULL);
}

//! Starts a search if the controller has been unseen long enough, true if it did (it owns the token then).
static bool
count_hold_rec_maybe_start(struct t_led_sync_refinement *refinement, timepoint_ns now_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	const time_duration_ns unseen_ns =
	    (time_duration_ns)refinement->frames_since_last_visually_seen * refinement->exposure_interval_ns;
	const bool proven = cc->rec_searches == 0 && count_hold_timing_proven(refinement, now_ns);
	if (unseen_ns < (proven ? COUNT_HOLD_REC_AFTER_PROVEN_NS : COUNT_HOLD_REC_AFTER_NS)) {
		if (cc->rec_loss_ns != 0) {
			// One line per loss that reached a search: how long losses last in play, and what the searches found.
			LOG_INFO(refinement, "Tracker has the controller again after %.1fs lost (%u searches, last: %s)",
			         (double)(now_ns - unseen_ns - cc->rec_loss_ns) / U_TIME_1S_IN_NS, cc->rec_searches,
			         cc->rec_result != NULL ? cc->rec_result : "still running");
		}
		cc->rec_loss_ns = 0;
		cc->rec_searches = 0;
		cc->rec_result = NULL;
		cc->rec_backoff_ns = 0;
		cc->rec_next_ns = 0;
		cc->rec_attempt = 0;
		count_hold_rec_withdraw(refinement);
		return false;
	}
	// An unconfirmed window (the tracker hasn't found the controller since the calibration) is searched the same way:
	// the search counts blobs, so it doesn't need the tracker.
	if (cc->hold_sub != 0 || now_ns < cc->rec_next_ns || cc->hold_window_ns <= 0 ||
	    count_calib_other_waiting(refinement)) {
		count_hold_rec_withdraw(refinement);
		return false;
	}
	if (!count_calib_take_token(refinement)) {
		atomic_store(&count_probe_wanted, refinement);
		return false;
	}
	struct t_led_sync_refinement *self = refinement;
	atomic_compare_exchange_strong(&count_probe_wanted, &self, NULL);

	cc->rec_active = true;
	cc->rec_paused = false;
	cc->rec_confirm = false;
	cc->rec_verify = false;
	cc->rec_recheck = false;
	cc->rec_linger = false;
	cc->rec_centre_from = 0;
	cc->rec_centre_to = 0;
	cc->rec_centre_leds = 0;
	cc->rec_step = 0;
	cc->rec_tests = 0;
	cc->rec_best_d = -1e9f;
	cc->rec_best_k = 0;
	cc->rec_unsteady = 0;
	cc->rec_confirm_move = false;
	if (cc->rec_loss_ns == 0) {
		cc->rec_loss_ns = now_ns - unseen_ns;
	}
	cc->rec_searches++;
	cc->rec_result = "still running";
	cc->rec_started_ns = now_ns;
	cc->rec_step_ns = (time_duration_ns)((double)cc->hold_window_ns * COUNT_HOLD_REC_STEP_FRAC);
	if (cc->rec_step_ns < COUNT_HOLD_STEP_NS) {
		cc->rec_step_ns = COUNT_HOLD_STEP_NS;
	}
	cc->hold_sub = 0;
	cc->hold_measuring = false;
	LOG_INFO(refinement,
	         "Lost by the tracker for %.1fs: checking the LED timing, search %u (%s, centre %" PRId64
	         "us, steps of %" PRId64 "us, Bluetooth clock %+.0fus since the last centred probe%s)",
	         (double)unseen_ns / U_TIME_1S_IN_NS, cc->rec_searches,
	         count_hold_rec_range_str(refinement),
	         (int64_t)(cc->hold_centre_ns / U_TIME_1US_IN_NS), (int64_t)(cc->rec_step_ns / U_TIME_1US_IN_NS),
	         count_hold_bt_change_ns(refinement, now_ns) / 1e3, cc->bt_have_ref ? "" : ", no reference");
	count_hold_rec_measure_off(refinement);
	return true;
}

//! A positive at the step under test, confirmed: keep or move the centre and end the search.
static void
count_hold_rec_found(struct t_led_sync_refinement *refinement, timepoint_ns now_ns, int k, const char *how)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	const time_duration_ns x_ns = cc->hold_centre_ns + k * cc->rec_step_ns;
	const double took_s = (double)(now_ns - cc->rec_started_ns) / U_TIME_1S_IN_NS;
	if (k == 0) {
		LOG_INFO(refinement,
		         "LEDs visible at the held timing (%s, %u tests, %.1fs): the controller was hidden, timing kept", how,
		         cc->rec_tests, took_s);
		cc->rec_result = "LEDs visible at the held timing";
		cc->hold_proven_ns = now_ns;
		// Proven right just now: the tracker only needs time (count_hold_rec_found waits COUNT_HOLD_REC_PROVEN_WAIT_NS).
		cc->rec_backoff_ns = COUNT_HOLD_REC_BACKOFF_MAX_NS;
	} else {
		cc->rec_result = "timing slipped, centre moved";
		const time_duration_ns past_ns = cc->hold_window_ns / 2 - cc->rec_step_ns / 2;
		const time_duration_ns centre_ns = x_ns + (k > 0 ? past_ns : -past_ns);
		LOG_INFO(refinement,
		         "LED timing slipped %+" PRId64 "us (%s at %+d steps, %u tests, %.1fs): centre %" PRId64 "us -> %" PRId64
		         "us",
		         (int64_t)((centre_ns - cc->hold_centre_ns) / U_TIME_1US_IN_NS), how, k, cc->rec_tests, took_s,
		         (int64_t)(cc->hold_centre_ns / U_TIME_1US_IN_NS), (int64_t)(centre_ns / U_TIME_1US_IN_NS));
		/*
		 * A second move the same way within COUNT_HOLD_REC_REPEAT_NS is drift the hold keeps falling behind, not a
		 * slip: both go into the drift estimate. On hardware (60 ppm faked, 2026-11-27 12:09) the right controller
		 * lagged, was lost, recovery moved it +1137us, and with the move left out the estimate fell from +6.2 to
		 * +1.8 ppm, so it would fall behind again. A single move stays out: counting any move the way the trim
		 * pointed took real slips for drift (calib_sim, 1.6 ms slips with the normal drift: 26 of 30, tracked
		 * 96.9 -> 96.1%).
		 */
		const time_duration_ns move_ns = centre_ns - cc->hold_centre_ns;
		const bool repeat = cc->rec_last_move_at_ns != 0 &&
		                    now_ns - cc->rec_last_move_at_ns <= COUNT_HOLD_REC_REPEAT_NS &&
		                    (move_ns > 0) == (cc->rec_last_move_ns > 0);
		if (repeat) {
			count_hold_integrate_trim(refinement, now_ns);
			const time_duration_ns add_ns = move_ns + (cc->rec_last_move_counted ? 0 : cc->rec_last_move_ns);
			cc->hold_moves_sum_ns += (double)add_ns;
			LOG_INFO(refinement, "Second move the same way within %.0fs: the LEDs drift, %+" PRId64
			                     "us counted in the drift estimate",
			         (double)(now_ns - cc->rec_last_move_at_ns) / U_TIME_1S_IN_NS,
			         (int64_t)(add_ns / U_TIME_1US_IN_NS));
		}
		cc->rec_last_move_ns = move_ns;
		cc->rec_last_move_at_ns = now_ns;
		cc->rec_last_move_counted = repeat;
		cc->hold_centre_ns = centre_ns;
		cc->hold_proven_ns = 0;
		// The Bluetooth reference belonged to the old centre; the next centred probe sets a new one.
		cc->bt_have_ref = false;
		cc->bt_jump_pending = false;
		cc->hold_unseen_probes = 0;
		cc->hold_centred_streak = 0;
		cc->hold_interval_ns = COUNT_HOLD_PROBE_NS;
		cc->hold_last_probe_ns = now_ns;
	}
	count_hold_rec_end(refinement, now_ns);
	if (k == 0) {
		// In view at the held timing, the tracker just hasn't matched it yet: searching again only takes the LEDs off
		// the timing it needs. A search that finds nothing keeps the short backoff, so out of view returns stay fast.
		cc->rec_next_ns = now_ns + COUNT_HOLD_REC_PROVEN_WAIT_NS;
	}
}

static void
count_hold_rec_next(struct t_led_sync_refinement *refinement, timepoint_ns now_ns)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	cc->rec_step++;
	int k = 0;
	if (!count_hold_rec_k(refinement, cc->rec_step, &k)) {
		LOG_INFO(refinement,
		         "LEDs not seen within %s (%u tests, %.1fs): out of view or covered, keeping centre %" PRId64
		         "us (largest lit - off %.1f blobs at %+d steps, off %.1f, threshold %.1f)",
		         count_hold_rec_range_str(refinement), cc->rec_tests,
		         (double)(now_ns - cc->rec_started_ns) / U_TIME_1S_IN_NS,
		         (int64_t)(cc->hold_centre_ns / U_TIME_1US_IN_NS), cc->rec_best_d, cc->rec_best_k, cc->rec_off_mean,
		         count_hold_rec_threshold(refinement));
		cc->rec_result = "LEDs not seen at any timing tested";
		count_hold_rec_end(refinement, now_ns);
		return;
	}
	if (cc->rec_tests % COUNT_HOLD_REC_OFF_EVERY == 0) {
		count_hold_rec_measure_off(refinement);
		return;
	}
	count_hold_rec_test(refinement, cc->hold_centre_ns + k * cc->rec_step_ns);
}

//! A positive at step k (count or tracker): done at the centre, otherwise check the step nearer the centre first.
static void
count_hold_rec_positive(struct t_led_sync_refinement *refinement, timepoint_ns now_ns, int k, const char *how)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	if (k == 0) {
		count_hold_rec_found(refinement, now_ns, 0, how);
		return;
	}
	cc->rec_verify = true;
	cc->rec_pos_k = k;
	cc->rec_verify_k = k > 0 ? k - 1 : k + 1;
	count_hold_rec_test(refinement, cc->hold_centre_ns + cc->rec_verify_k * cc->rec_step_ns);
}

static void
handle_count_hold_recover(struct t_led_sync_refinement *refinement)
{
	__typeof__(refinement->count_calib) *cc = &refinement->count_calib;
	const timepoint_ns now_ns = os_monotonic_get_ns();

	if (cc->rec_paused) {
		if (count_calib_other_waiting(refinement) || !count_calib_take_token(refinement)) {
			return;
		}
		cc->rec_paused = false;
		// Read this step again, the other controller's probe ran in between.
		if (cc->off_phase) {
			count_hold_rec_measure_off(refinement);
		} else {
			count_hold_rec_test(refinement, cc->rec_x_ns);
		}
		return;
	}
	struct t_led_sync_refinement *wanted = atomic_load(&count_probe_wanted);
	if (((wanted != NULL && wanted != refinement) || count_calib_other_waiting(refinement)) && cc->frames == 0) {
		count_calib_release_token(refinement);
		cc->rec_paused = true;
		return;
	}

	// The tracker found it in a picture taken at the held timing, see COUNT_HOLD_REC_LINGER_FRAMES.
	if (cc->rec_centre_leds >= COUNT_TRACKER_MIN_LEDS && debug_get_bool_option_led_sync_stay_lit()) {
		count_hold_rec_found(refinement, now_ns, 0, "tracker");
		return;
	}

	uint32_t frames = cc->phase_frames > COUNT_FRAMES_PER_STEP ? cc->phase_frames : COUNT_FRAMES_PER_STEP;
	if (cc->rec_linger) {
		frames = COUNT_HOLD_REC_LINGER_FRAMES;
	}
	float mean = 0;
	if (!count_calib_accumulate(refinement, frames, &mean)) {
		return;
	}
	if (cc->rec_linger) {
		// The tracker didn't find it: confirm the count with the LEDs off.
		cc->rec_linger = false;
		cc->rec_on_mean = mean;
		cc->rec_confirm = true;
		count_hold_rec_measure_off(refinement);
		return;
	}
	const float threshold = count_hold_rec_threshold(refinement);

	if (cc->off_phase) {
		const float off_before = cc->rec_off_mean;
		cc->rec_off_mean = mean;
		if (cc->rec_confirm) {
			cc->rec_confirm = false;
			/*
			 * The lit count against the LEDs-off counts on both sides of it, which must agree: a background that
			 * changed across the step (sun patches coming and going, 2026-12-08 14:52: 83-110 blobs with the LEDs
			 * off) isn't evidence either way, the step is read again. Taking a lit count over an older off count
			 * moved a lost controller's timing +5641 us the wrong way and declared it "visible at the held timing"
			 * 65 times while it stayed lost for 50 and 62 s (each such positive holds off the next search 8 s).
			 */
			if (fabsf(mean - off_before) > threshold) {
				cc->rec_unsteady++;
				// A step is read again; a move isn't retried (its step is no longer the one under test), the search goes on.
				if (!cc->rec_confirm_move && cc->rec_unsteady <= COUNT_HOLD_REC_UNSTEADY_RETRIES) {
					count_hold_rec_test(refinement, cc->rec_x_ns);
					return;
				}
				// The background never held still: the count can't tell, go on (the tracker still can).
				cc->rec_unsteady = 0;
				cc->rec_confirm_move = false;
				count_hold_rec_next(refinement, now_ns);
				return;
			}
			cc->rec_unsteady = 0;
			if (cc->rec_confirm_move) {
				cc->rec_confirm_move = false;
				if (cc->rec_on_mean - mean > threshold) {
					count_hold_rec_found(refinement, now_ns, cc->rec_pos_k, "blob count, nearer step dark");
				} else {
					count_hold_rec_next(refinement, now_ns);
				}
				return;
			}
			if (cc->rec_on_mean - mean > threshold) {
				int k = 0;
				count_hold_rec_k(refinement, cc->rec_step, &k);
				count_hold_rec_positive(refinement, now_ns, k, "blob count");
				return;
			}
			// The background rose meanwhile: this off count is the new reference, go on.
			count_hold_rec_next(refinement, now_ns);
			return;
		}
		int k = 0;
		count_hold_rec_k(refinement, cc->rec_step, &k);
		count_hold_rec_test(refinement, cc->hold_centre_ns + k * cc->rec_step_ns);
		return;
	}

	cc->rec_tests++;
	const float d = mean - cc->rec_off_mean;
	{
		int kb = 0;
		count_hold_rec_k(refinement, cc->rec_verify || cc->rec_recheck ? 0 : cc->rec_step, &kb);
		if (!cc->rec_verify && !cc->rec_recheck && d > cc->rec_best_d) {
			cc->rec_best_d = d;
			cc->rec_best_k = kb;
		}
	}
	LOG_DEBUG(refinement, "Lost check at %+" PRId64 "us: %.1f blobs, %.1f off (threshold %.1f), tracker matched %u",
	          (int64_t)((cc->rec_x_ns - cc->hold_centre_ns) / U_TIME_1US_IN_NS), mean, cc->rec_off_mean, threshold,
	          cc->trk_leds_max);
	const bool tracker = cc->trk_leds_max >= COUNT_TRACKER_MIN_LEDS;
	if (cc->rec_recheck) {
		// The positive once more: on, it stands; off, it was something else (the other controller), search on.
		cc->rec_recheck = false;
		if (tracker) {
			count_hold_rec_found(refinement, now_ns, cc->rec_pos_k, "tracker, nearer step dark");
		} else if (d > threshold) {
			// Moving the timing on the count: once more against a fresh LEDs-off count (see the confirm above).
			cc->rec_on_mean = mean;
			cc->rec_confirm = true;
			cc->rec_confirm_move = true;
			count_hold_rec_measure_off(refinement);
		} else {
			count_hold_rec_next(refinement, now_ns);
		}
		return;
	}
	if (cc->rec_verify) {
		// The step nearer the centre: on, the positive moves in; off, the positive is read once more.
		cc->rec_verify = false;
		if (tracker || d > threshold) {
			count_hold_rec_positive(refinement, now_ns, cc->rec_verify_k, tracker ? "tracker" : "blob count");
		} else {
			cc->rec_recheck = true;
			count_hold_rec_test(refinement, cc->hold_centre_ns + cc->rec_pos_k * cc->rec_step_ns);
		}
		return;
	}
	int k = 0;
	count_hold_rec_k(refinement, cc->rec_step, &k);
	if (tracker) {
		count_hold_rec_positive(refinement, now_ns, k, "tracker");
		return;
	}
	if (d > threshold && k == 0 && debug_get_bool_option_led_sync_stay_lit()) {
		// Lit as they are, counted afresh.
		cc->rec_linger = true;
		cc->frames = 0;
		cc->sum = 0;
		cc->sum_sq = 0;
		return;
	}
	if (d > threshold) {
		// Confirmed by a fresh LEDs-off count, at the centre too: a positive there holds off the next search 8 s.
		cc->rec_on_mean = mean;
		cc->rec_confirm = true;
		count_hold_rec_measure_off(refinement);
		return;
	}
	count_hold_rec_next(refinement, now_ns);
}

DEBUG_GET_ONCE_OPTION(pssense_hold_check, "PSSENSE_HOLD_CHECK", "nudge")

//! PSSENSE_HOLD_CHECK=edges selects the previous edge-and-LEDs-off check.
static void
handle_count_hold(struct t_led_sync_refinement *refinement)
{
	if (refinement->count_calib.rec_active) {
		handle_count_hold_recover(refinement);
		return;
	}
	if (count_hold_rec_maybe_start(refinement, os_monotonic_get_ns())) {
		return;
	}
	const char *mode = debug_get_option_pssense_hold_check();
	if (mode != NULL && strcmp(mode, "edges") == 0) {
		handle_count_hold_edges(refinement);
	} else {
		handle_count_hold_nudge(refinement);
	}
}
