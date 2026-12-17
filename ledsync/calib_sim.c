// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*
 * Drives the real LED sync refinement (t_led_sync_refinement.c with the PS Sense count calibration) for two
 * controllers against a simulated headset camera, on a simulated clock, to measure the startup calibration.
 *
 * Model (from the PS VR2 logs): 60 Hz frames, frame events processed ~7.5ms after the exposure start, the camera's
 * blob count = ambient + each controller's visible LEDs. A controller's LEDs show when the calibration offset lies in
 * its window [L, L + blink + exposure], ramping over ~150us at each edge; LEDs-all-off shows nothing. LED commands are
 * applied after a Bluetooth delay (send wait + round trip) and take effect from the next exposure after that. The
 * window drifts slowly; the controller can leave the view for stretches.
 *
 *   calib_sim [runs] [exposure_us] [dropout_share] [seed]
 *
 * SIM_DROP_AT=<s> SIM_DROP_FOR=<s>: the left controller's link drops at that time and comes back after that long, as
 * pssense_reconnect does it (t_led_sync_refinement_restart at the drop and at the reconnect). Its hold time is then
 * counted from the reconnect; the run passes when both hold.
 *
 * SIM_ACQUIRE_S=<s> (with SIM_TRACKER=1): the tracker needs on average that long, with the LEDs lit in the pictures,
 * to find a controller it doesn't have (each frame a 1 / (60 * s) chance), and loses it after 0.5 s without them;
 * reports how long after the start each controller is tracked (found, LEDs lit, 15 frames in a row) and how many
 * calibrations that took. In a user's cluttered room (2026-11-21, 50-150 background blobs) the left controller
 * wasn't found for 60 s, over 5 calibrations that each found the same window.
 *
 * SIM_SHIFT_US=<us> [SIM_SHIFT_S=<s>] (with SIM_TRACKER=1): 40 s after both hold (probe intervals grown), the left
 * controller's clock relation shifts by that much, as a ramp over SIM_SHIFT_S (0: a step); its LED window moves with
 * it and so does the Bluetooth clock offset the driver reports (with noise). SIM_BTERR_US=<us> [SIM_BTERR_S=<s>]:
 * instead (or as well) a Bluetooth-only error of that size, ramped over SIM_BTERR_S, held 10 s, then gone, while the
 * LEDs don't move. Reported for the left controller over the 90 s (SIM_EV_FOR_S) from the event: frames tracked (>= 4 LEDs in the
 * pictures), recalibrations, held centre error, and Bluetooth follow moves (made, undone).
 *
 * SIM_OUTAGE_FOR=<s> (with SIM_TRACKER=1): once both hold, the left controller holds 5 s more, then leaves every
 * camera's view for that long and comes back (its link stays up).
 * SIM_OUTAGE_EARLY=1: it leaves the moment its own hold starts instead (before the tracker found it, the window
 * not yet confirmed). Reported: how long after it is back in view until it
 * is tracked again (holding, its LEDs in the pictures for 15 frames running), and how many recalibrations that took.
 */
#include "os/os_time.h"

static int64_t g_now_ns = 1000000000LL;
static inline int64_t
sim_now_ns(void)
{
	return g_now_ns;
}
#define os_monotonic_get_ns sim_now_ns

#include "t_led_sync_refinement.c"

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#define FRAME_NS 16683000LL
//! LED change takes effect within this many frames after the echo (SIM_LED_LATENCY_FRAMES).
static double g_led_latency_frames = 1.0;
static bool g_ambient_walk = false;
static bool g_tracker = false;
static bool g_apply_trim = true;
static double g_flip_s = 0;
static double g_drift = 15e-6;
static double g_ambient_level = 2.0;
static double g_miss_rate = 0.0;
static double g_wander_ns = 0.0, g_wander_s = 10.0;
static bool g_wander_bt = false;
static int g_tracker_late = 0;
static long g_view_frames, g_view_dark, g_view_run, g_view_blackouts, g_moves, g_reversed;
static long g_dark_why[4], g_blackout_why[4], g_view_long;
/*
 * SIM_VIS_TRACE=file: both controllers' real movements instead of random hiding (ctreplay/losscheck/scenarios.py): per
 * 60 Hz picture and controller the LEDs its position lets the cameras see (-1: not known) and the scenarios it is in, as
 * bits. Each run starts somewhere else in it and goes round. Per scenario: pictures with 4 LEDs or more to see, and how
 * many of them had the LEDs dark. After g_trace_skip_s, the calibration done.
 */
struct sim_trace_row
{
	int leds[2];
	unsigned tags[2];
};
static struct sim_trace_row *g_trace;
static size_t g_trace_n, g_trace_at;
static long g_real[1][4]; // SIM_VIS_TRACE, what losscheck/realdark.py measures: 8+ LEDs to see, 2 or fewer there
static long g_real_hand[2][2]; // by controller: pictures with 8+ LEDs to see, 2 or fewer there
static long g_real_run[2], g_real_hist[3][25];
static long g_tag_view[16], g_tag_dark[16], g_tag_long[16], g_tag_run[2];
static uint32_t g_last_moves = UINT32_MAX;
static double g_last_centre, g_last_step;
static bool g_drift_no_bt = false;
// SIM_BREAKDOWN=1: time in each count calibration state until the first hold, per controller (ms, summed over runs).
static double g_state_ms[2][16];
static double g_wait_other_ms[2];
static int g_breakdown_runs;
static double g_ambient = 30.0;
static double g_flicker = 0.0;
#define PROC_DELAY_NS 7500000LL

static uint64_t rng_state = 88172645463325252ULL;
static double
urand(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return (double)(rng_state >> 11) / 9007199254740992.0;
}
static int
poisson(double lambda)
{
	double L = exp(-lambda), p = 1.0;
	int k = 0;
	do {
		k++;
		p *= urand();
	} while (p > L);
	return k - 1;
}

struct sim_ctrl
{
	struct t_led_sync_refinement r;
	int64_t miss_until_ns; // SIM_MISS_RATE: tracker misses it until then
	double window_left_ns; // true left edge, in calibration offset units
	int leds;              // LEDs seen when fully lit
	// Applied LED state
	bool on_mode;
	double offset_ns;
	/*
	 * The drift trim the driver adds on top of the offset (pssense_driver.c: the held LED clock mapping advances by the
	 * sample's clock_skew times the host time passed), and the skew of the last applied sample. SIM_NO_TRIM=1 leaves it
	 * out, as this simulator did before 2026-11-21.
	 */
	double trim_ns;
	double skew;
	// Pending command
	bool pending;
	int64_t apply_at_ns;
	struct t_led_sync_sample pending_sample;
	int64_t effective_from_ns;
	/*
	 * The setting it blinks with until then: a controller goes on with the old one (as the recordings of 2026-12-13
	 * show; with the LEDs off in between, as before, 79% of the dark stretches were one picture long, 49% in them).
	 */
	bool old_on_mode;
	double old_offset_ns;
	double wander_ns; // SIM_WANDER_US
	bool visible;
	int64_t vis_change_ns;
	// SIM_DROP_AT/SIM_DROP_FOR: this controller's Bluetooth link drops (the driver restarts its LED sync, no events
	// reach it, its LEDs aren't driven), then it reconnects (restart again) and must calibrate anew.
	bool dropped;
	int64_t reconnect_ns;
	int64_t hold_at_ns;
	// Simulated tracker: this frame's match, reported one frame later (SIM_TRACKER=1).
	int pending_match;
	uint64_t pending_seq;
	double pending_bright;
	struct
	{
		int match;
		uint64_t seq;
		double bright;
	} late[8];
	double bt_ns; // the driver's host -> controller offset estimate (true part)
	bool acquired;  // SIM_ACQUIRE_S: the tracker has found this controller
	int dark_frames; // frames in a row without enough LEDs in the pictures
	int match_streak;
	int64_t tracked_at_ns;
	int calibrations;
	int prev_phase;
	double hold_centre_err_us;
	uint32_t steps;
};

//! The setting the LEDs blink with in a picture.
static bool
led_setting(const struct sim_ctrl *c, int64_t exposure_start_ns, double *offset_ns)
{
	const bool old = exposure_start_ns < c->effective_from_ns;
	*offset_ns = old ? c->old_offset_ns : c->offset_ns;
	return c->visible && (old ? c->old_on_mode : c->on_mode);
}

/*!
 * The LEDs' brightness in a picture, 0..1: how much of the exposure the blink covers (the hold's nudge check compares
 * it at two offsets). Rises over the first exposure's worth of the window, flat while the blink covers the whole
 * exposure, falls over the last.
 */
static double
led_brightness(struct sim_ctrl *c, double exposure_ns, int64_t exposure_start_ns)
{
	double offset_ns;
	if (!led_setting(c, exposure_start_ns, &offset_ns))
		return 0;
	double blink = (double)c->r.current_blink_duration_ns;
	double L = c->window_left_ns, R = L + blink + exposure_ns;
	double off = fmod(offset_ns + c->trim_ns - L, (double)FRAME_NS);
	if (off < 0)
		off += FRAME_NS;
	off += L;
	double b = fmin(fmin(off - L, R - off), exposure_ns) / exposure_ns;
	return b < 0 ? 0 : (b > 1 ? 1 : b);
}

static int
visible_leds(struct sim_ctrl *c, double exposure_ns, int64_t exposure_start_ns)
{
	double offset_ns;
	if (!led_setting(c, exposure_start_ns, &offset_ns))
		return 0;
	double blink = (double)c->r.current_blink_duration_ns;
	double L = c->window_left_ns, R = L + blink + exposure_ns;
	// The offset is periodic in the frame.
	double off = fmod(offset_ns + c->trim_ns - L, (double)FRAME_NS);
	if (off < 0)
		off += FRAME_NS;
	off += L;
	double inside = fmin(off - L, R - off);
	double f = inside / 150000.0;
	if (f <= 0)
		return 0;
	if (f > 1)
		f = 1;
	return (int)lround(c->leds * f);
}

int
main(int argc, char **argv)
{
	int runs = argc > 1 ? atoi(argv[1]) : 50;
	double exposure_us = argc > 2 ? atof(argv[2]) : 840;
	double dropout = argc > 3 ? atof(argv[3]) : 0.0;
	rng_state ^= (uint64_t)(argc > 4 ? atoll(argv[4]) : 1) * 0x9E3779B97F4A7C15ULL;
	double exposure_ns = exposure_us * 1000.0;
	g_ambient_walk = getenv("SIM_AMBIENT_WALK") != NULL;
	if (getenv("SIM_MISS_RATE"))
		g_miss_rate = atof(getenv("SIM_MISS_RATE"));
	if (getenv("SIM_WANDER_US"))
		g_wander_ns = atof(getenv("SIM_WANDER_US")) * 1e3;
	if (getenv("SIM_WANDER_S"))
		g_wander_s = atof(getenv("SIM_WANDER_S"));
	g_wander_bt = getenv("SIM_WANDER_BT") != NULL && atoi(getenv("SIM_WANDER_BT")) != 0;
	if (getenv("SIM_TRACKER_LATE"))
		g_tracker_late = atoi(getenv("SIM_TRACKER_LATE"));
	if (getenv("SIM_VIS_TRACE")) {
		FILE *f = fopen(getenv("SIM_VIS_TRACE"), "r");
		struct sim_trace_row w;
		while (f != NULL && fscanf(f, "%d %u %d %u", &w.leds[0], &w.tags[0], &w.leds[1], &w.tags[1]) == 4) {
			g_trace = realloc(g_trace, (g_trace_n + 1) * sizeof(*g_trace));
			g_trace[g_trace_n++] = w;
		}
		if (f == NULL || g_trace_n == 0) {
			fprintf(stderr, "SIM_VIS_TRACE: nothing read\n");
			return 1;
		}
		fclose(f);
	}
	if (getenv("SIM_AMBIENT_LEVEL"))
		g_ambient_level = atof(getenv("SIM_AMBIENT_LEVEL"));
	g_tracker = getenv("SIM_TRACKER") != NULL;
	g_apply_trim = getenv("SIM_NO_TRIM") == NULL;
	g_flip_s = getenv("SIM_DRIFT_FLIP_S") ? atof(getenv("SIM_DRIFT_FLIP_S")) : 0;
	if (getenv("SIM_DRIFT_PPM"))
		g_drift = atof(getenv("SIM_DRIFT_PPM")) * 1e-6;
	g_drift_no_bt = getenv("SIM_DRIFT_NO_BT") != NULL;
	g_flicker = getenv("SIM_AMBIENT_FLICKER") ? atof(getenv("SIM_AMBIENT_FLICKER")) : 0.0;
	if (getenv("SIM_LED_LATENCY_FRAMES"))
		g_led_latency_frames = atof(getenv("SIM_LED_LATENCY_FRAMES"));

	const double drop_at = getenv("SIM_DROP_AT") ? atof(getenv("SIM_DROP_AT")) : -1;
	const double drop_for = getenv("SIM_DROP_FOR") ? atof(getenv("SIM_DROP_FOR")) : 3;
	// SIM_OUTAGE_JITTER=<s>: each run's outage lasts up to that much longer (uniform), so returns hit the searches at any
	// point. SIM_OUTAGE_SLIP_US=<us>: the left controller's window moves by that much while it's out of view.
	double outage_for = getenv("SIM_OUTAGE_FOR") ? atof(getenv("SIM_OUTAGE_FOR")) : 0;
	const double outage_base = outage_for;
	const double outage_jitter = getenv("SIM_OUTAGE_JITTER") ? atof(getenv("SIM_OUTAGE_JITTER")) : 0;
	const double outage_slip_us = getenv("SIM_OUTAGE_SLIP_US") ? atof(getenv("SIM_OUTAGE_SLIP_US")) : 0;
	static double recs[4000];
	const double shift_us = getenv("SIM_SHIFT_US") ? atof(getenv("SIM_SHIFT_US")) : 0;
	const double shift_s = getenv("SIM_SHIFT_S") ? atof(getenv("SIM_SHIFT_S")) : 0;
	const double bterr_us = getenv("SIM_BTERR_US") ? atof(getenv("SIM_BTERR_US")) : 0;
	const double bterr_s = getenv("SIM_BTERR_S") ? atof(getenv("SIM_BTERR_S")) : 0;
	const int64_t ev_for_ns = (int64_t)((getenv("SIM_EV_FOR_S") ? atof(getenv("SIM_EV_FOR_S")) : 90) * 1e9);
	const int64_t drift_late_ns =
	    (int64_t)((getenv("SIM_DRIFT_LATE_S") ? atof(getenv("SIM_DRIFT_LATE_S")) : 0) * 1e9);
	int ev_probes = 0, ev_gaps = 0, ev_losses = 0, prev_sub = 0;
	const bool shift_mode = shift_us != 0 || bterr_us != 0 || getenv("SIM_SHIFT_BASE") != NULL;
	const double acquire_s = getenv("SIM_ACQUIRE_S") ? atof(getenv("SIM_ACQUIRE_S")) : 0;
	double acq_sum = 0, acq_worst = 0, acq_cal_sum = 0;
	int acq_n = 0, acq_never = 0, acq_cal_max = 0;
	double sh_tracked = 0, sh_worst_tracked = 1, sh_err_worst = 0, sh_err_sum = 0;
	int sh_runs = 0, sh_recal = 0, sh_recal_max = 0, sh_jumps = 0, sh_undone = 0;
	// Longest stretch the left controller isn't tracked (the tracker has it and >= 4 LEDs lit), after the event.
	double sh_dark_sum = 0, sh_dark_worst = 0;
	int sh_dark_runs = 0;
	double sum_rec = 0, worst_rec = 0, sum_recal = 0;
	int n_rec = 0, n_never = 0, max_recal = 0;
	double sum_other = 0, worst_other = 0, sum_back = 0, worst_back = 0;
	double sum_both = 0, worst_both = 0, sum_err = 0, worst_err = 0;
	int failed = 0, n_ok = 0;
	double times[1000];

	for (int run = 0; run < runs; run++) {
		// SIM_PER_RUN=1: a marker on stderr (between the runs' logs) and each run's result on stdout.
		if (getenv("SIM_PER_RUN"))
			fprintf(stderr, "=== run %d\n", run);
		outage_for = outage_base + urand() * outage_jitter;
		struct sim_ctrl c[2];
		memset(c, 0, sizeof(c));
		struct t_led_sync_refinement_options opts = {
		    .flags = T_LED_SYNC_REFINEMENT_FLAGS_OPTICAL_DRIVEN_OFFSET | T_LED_SYNC_REFINEMENT_FLAGS_HAS_LATENCY_CAP |
		             T_LED_SYNC_REFINEMENT_FLAGS_PS_SENSE | T_LED_SYNC_REFINEMENT_FLAGS_COUNT_CALIBRATION,
		    .initial_blink_duration_ns = 1500000,
		    .min_blink_duration_ns = 50000,
		    .max_blink_duration_ns = 1500000,
		    .time_to_resync_ns = T_LED_SYNC_DEFAULT_RESYNC_TIME,
		    .settle_frames = getenv("SIM_SETTLE") ? (uint32_t)atoi(getenv("SIM_SETTLE")) : 3,
		    .latency_cap_ns = 8000000,
		};
		for (int i = 0; i < 2; i++) {
			t_led_sync_refinement_init(&c[i].r, &opts);
			snprintf(c[i].r.name, sizeof(c[i].r.name), "%s", i == 0 ? "left" : "right");
			// Windows seen on hardware sit 0-2.5ms into the frame, a few hundred us to 2ms apart.
			c[i].window_left_ns = (urand() * 2.5e6) - 1.2e6;
			if (g_trace_n > 0 && i == 0)
				g_trace_at = (size_t)(urand() * (double)g_trace_n) % g_trace_n;
			c[i].leds = 15 + (int)(urand() * 18);
			c[i].visible = true;
			c[i].vis_change_ns = g_now_ns + (int64_t)(1e9 * (2 + urand() * 4));
			c[i].hold_at_ns = -1;
		}
		int64_t start_ns = g_now_ns;
		uint64_t seq = 1000;
		int64_t exposure_start = g_now_ns;
		int64_t out_start = -1, out_end = -1, recovered = -1;
		int recal = 0, streak = 0, prev_phase = -1;
		int64_t ev_start = -1;
		prev_sub = 0;
		double applied_shift = 0, bt_walk = 0, run_err_worst = 0;
		long ev_frames = 0, ev_tracked = 0, dark_run = 0, dark_max = 0;
		for (int i = 0; i < 2; i++)
			c[i].bt_ns = 3e6 + urand() * 1e6;
		const int64_t run_limit = (outage_for > 0 || shift_mode || acquire_s > 0 ? 220LL : 60LL) * 1000000000LL +
		                          (shift_mode ? ev_for_ns - 90LL * 1000000000LL : 0);
		while (g_now_ns - start_ns < run_limit) {
			// Advance to this frame's processing time, applying LED commands due before it.
			exposure_start += FRAME_NS;
			int64_t proc = exposure_start + PROC_DELAY_NS;
			if (outage_for > 0) {
				if (out_start < 0 && getenv("SIM_OUTAGE_EARLY") != NULL && c[0].hold_at_ns >= 0) {
					// SIM_OUTAGE_EARLY: right as the left controller starts holding, before the tracker found it.
					out_start = proc;
				}
				if (out_start < 0 && c[0].hold_at_ns >= 0 && c[1].hold_at_ns >= 0) {
					out_start = proc + 5LL * 1000000000LL;
				}
				if (out_start >= 0 && proc >= out_start && out_end < 0) {
					c[0].visible = proc >= out_start + (int64_t)(outage_for * 1e9);
					if (c[0].visible) {
						out_end = proc;
						c[0].window_left_ns += outage_slip_us * 1000.0;
					}
				}
			}
			if (shift_mode) {
				if (ev_start < 0 && c[0].hold_at_ns >= 0 && c[1].hold_at_ns >= 0) {
					// SIM_EV_DELAY_S: the event (and the measurement) that long after both hold, 40 by default; 0 measures
					// the hold's learning from its start.
					ev_start = proc + (int64_t)((getenv("SIM_EV_DELAY_S") ? atof(getenv("SIM_EV_DELAY_S")) : 40.0) * 1e9);
				}
				double t = ev_start >= 0 ? (proc - ev_start) / 1e9 : -1;
				// Real shift: LED window and Bluetooth offset together.
				double want = t < 0 ? 0 : (shift_s <= 0 ? shift_us : shift_us * fmin(1.0, t / shift_s));
				double step = (want - applied_shift) * 1000.0;
				applied_shift = want;
				c[0].window_left_ns += step;
				c[0].bt_ns += step;
				// Bluetooth-only error: ramp in, hold 10 s, gone.
				double err = 0;
				if (t >= 0 && bterr_us != 0) {
					double up = bterr_s <= 0 ? 1.0 : fmin(1.0, t / bterr_s);
					err = t < bterr_s + 10 ? bterr_us * up : 0;
				}
				// Noise: 30 us per report and a slow random walk (logs: +-30 us per 5 s while calm).
				bt_walk += 1.0 * (urand() - 0.5) * 3.46;
				for (int i = 0; i < 2; i++) {
					if (c[i].dropped)
						continue;
					double u1 = fmax(urand(), 1e-12), u2 = urand();
					double white = 30.0 * sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
					double v = c[i].bt_ns + (white + bt_walk + (i == 0 ? err : 0)) * 1000.0;
					t_led_sync_push_host_device_clock_offset(&c[i].r, (time_duration_ns)v);
				}
			}
			if (drop_at >= 0) {
				struct sim_ctrl *d = &c[0];
				if (!d->dropped && d->reconnect_ns == 0 && proc - start_ns >= (int64_t)(drop_at * 1e9)) {
					d->dropped = true; // the read thread ends: pssense_run_thread restarts the LED sync
					d->pending = false;
					d->on_mode = false;
					d->hold_at_ns = -1;
					t_led_sync_refinement_restart(&d->r);
				} else if (d->dropped && proc - start_ns >= (int64_t)((drop_at + drop_for) * 1e9)) {
					d->dropped = false; // pssense_reconnect: restart again, a fresh link
					d->reconnect_ns = proc;
					d->on_mode = true;
					t_led_sync_refinement_restart(&d->r);
				}
			}
			for (int i = 0; i < 2; i++) {
				struct sim_ctrl *s = &c[i];
				if (s->pending && s->apply_at_ns <= proc) {
					s->pending = false;
					if (s->effective_from_ns <= proc) {
						s->old_on_mode = s->on_mode;
						s->old_offset_ns = s->offset_ns;
					}
					s->on_mode = s->pending_sample.pssense_mode != T_LED_SYNC_SAMPLE_PSSENSE_MODE_LED_ALL_OFF;
					s->offset_ns = (double)s->pending_sample.fudge_offset_ns;
					s->skew = s->pending_sample.clock_skew;
					// The controller blinks with the new settings from its next cycle.
					s->effective_from_ns = s->apply_at_ns + (int64_t)(urand() * g_led_latency_frames * FRAME_NS);
					g_now_ns = s->apply_at_ns;
					t_led_sync_mark_latest_sample_applied(&s->r, s->apply_at_ns);
				}
				// Window drift 15us/s, as measured.
				// SIM_DRIFT_FLIP_S: the drift reverses every that many seconds (x12's 2026-11-21 13:18 run: both
				// controllers' windows moved later, then earlier).
				double drift = g_drift;
				if (g_flip_s > 0 && ((int64_t)((proc - start_ns) / (g_flip_s * 1e9))) % 2 == 1)
					drift = -drift;
				// SIM_DRIFT_LATE_S: no drift until that long into the run (a user's 2026-12-14 session: 12 min).
				if (exposure_start - start_ns < drift_late_ns)
					drift = 0;
				s->window_left_ns += drift * FRAME_NS; // SIM_DRIFT_PPM, 15 as measured
				/*
				 * SIM_WANDER_US=<us> [SIM_WANDER_S=<s>]: the controller's clock also wanders about the drift, by that much
				 * (1 sigma) and over about that long; SIM_WANDER_BT=1: the Bluetooth clock shows it.
				 */
				if (g_wander_ns > 0) {
					const double k = FRAME_NS / 1e9 / g_wander_s, u1 = fmax(urand(), 1e-12), u2 = urand();
					const double step = -k * s->wander_ns + g_wander_ns * sqrt(2 * k) * sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
					s->wander_ns += step;
					s->window_left_ns += step;
					if (g_wander_bt)
						s->bt_ns += step;
				}
				// A real drift shows in the Bluetooth clock too; SIM_DRIFT_NO_BT=1: it doesn't (a host clock slew taken
				// out of one path only, as PSSENSE_TEST_HOST_SLEW_PPM fakes it)
				if (!g_drift_no_bt)
					s->bt_ns += drift * FRAME_NS;
				if (g_apply_trim)
					s->trim_ns += s->skew * FRAME_NS; // the driver's mapping advances by the trim
				if (g_trace_n > 0) {
					// Both holding first (in view meanwhile), then the recorded movements.
					const int n = g_trace[g_trace_at].leds[i];
					const bool go = c[0].hold_at_ns >= 0 && c[1].hold_at_ns >= 0;
					s->visible = !go || n > 0;
					if (go && n > 0)
						s->leds = n;
					if (go && i == 1)
					{
						/*
						 * SIM_VIS_HOLD_S=<s>: a controller out of view for half a second stays so for up to that much longer, at
						 * random. A recording has few long absences and is played over and over: without it the same return meets
						 * the same step of the search each time, and one lucky or unlucky return decides the result.
						 */
						static int hidden[2], hold;
						const struct sim_trace_row *row = &g_trace[g_trace_at];
						if (hold > 0) {
							hold--;
						} else {
							for (int k = 0; k < 2; k++) {
								hidden[k] = row->leds[k] > 0 ? 0 : hidden[k] + 1;
								if (hidden[k] == 30 && getenv("SIM_VIS_HOLD_S"))
									hold = (int)(urand() * atof(getenv("SIM_VIS_HOLD_S")) * 1e9 / FRAME_NS);
							}
							g_trace_at = (g_trace_at + 1) % g_trace_n;
						}
					}
				} else if (dropout > 0 && proc >= s->vis_change_ns) {
					s->visible = !s->visible;
					// SIM_HIDDEN_S: mean out-of-view stretch (4 s by default)
					const double hid = getenv("SIM_HIDDEN_S") ? atof(getenv("SIM_HIDDEN_S")) : 4.0;
					double mean = s->visible ? hid * (1 - dropout) / fmax(dropout, 0.01) : hid;
					if (mean > 30)
						mean = 30;
					s->vis_change_ns = proc + (int64_t)(1e9 * (0.3 + urand() * mean));
				}
			}
			g_now_ns = proc;
			// Background blobs (lamps, reflections): steady 2, or with SIM_AMBIENT_WALK a level wandering 0-120 as in
			// the 12:52 run (LEDs-off counts 25 -> 125 within seconds).
			if (g_ambient_walk) {
				g_ambient += (urand() - 0.5) * 2.0;
				if (urand() < 0.01)
					g_ambient += (urand() - 0.5) * 80.0;
				g_ambient = fmin(120.0, fmax(0.0, g_ambient));
			}
			// Background blobs are fixed lamps and reflections: their number follows the level, with a little noise.
			int vis[2];
			// SIM_AMBIENT_LEVEL=<n>: a steady level of background dots (lamps, reflections) instead of 2: a user's room
			// (samuel 2026-12-02) showed 10-19 with the LEDs off, against ~3 in ours.
			int count = g_ambient_walk ? (int)lround(g_ambient) + poisson(2.0) : poisson(g_ambient_level);
			// SIM_AMBIENT_FLICKER: reflections near the detection threshold coming and going from frame to frame
			// (12:59: total count sd 5.9 between consecutive frames).
			if (g_flicker > 0) {
				double u1 = fmax(urand(), 1e-12), u2 = urand();
				count += (int)lround(g_flicker * sqrt(-2 * log(u1)) * cos(2 * M_PI * u2));
				if (count < 0)
					count = 0;
			}
			for (int i = 0; i < 2; i++) {
				vis[i] = c[i].dropped ? 0 : visible_leds(&c[i], exposure_ns, exposure_start);
				count += vis[i];
			}

			if (g_trace_n > 0 && ev_start >= 0 && proc >= ev_start) {
				const struct sim_trace_row *w = &g_trace[(g_trace_at + g_trace_n - 1) % g_trace_n];
				for (int i = 0; i < 2; i++) {
					const bool dark = w->leds[i] >= 4 && vis[i] < 4;
					if (w->leds[i] >= 8) {
						const bool d = vis[i] <= 2;
						if (!d && g_real_run[i] > 0) {
							const int why = c[i].r.count_calib.rec_active ? 1 : c[i].r.count_calib.hold_sub != 0 ? 0 : 2;
							g_real_hist[why][g_real_run[i] > 24 ? 24 : g_real_run[i]]++;
						}
						g_real_run[i] = d ? g_real_run[i] + 1 : 0;
						if (getenv("SIM_LONG_DARK") && g_real_run[i] == 24)
							printf("LONGDARK %s at %.2f s, 0.4 s dark so far, rec_active %d hold_sub %d on_mode %d offset %.0f us\n",
							       i == 0 ? "left" : "right", (exposure_start - start_ns) / 1e9, (int)c[i].r.count_calib.rec_active,
							       (int)c[i].r.count_calib.hold_sub, (int)c[i].on_mode, c[i].offset_ns / 1e3);
						g_real[0][0]++;
						g_real[0][1] += d;
						g_real_hand[i][0]++;
						g_real_hand[i][1] += d;
						g_real[0][2] += g_real_run[i] == 3;
						g_real[0][3] += g_real_run[i] == 12;
					} else {
						g_real_run[i] = 0;
					}
					g_tag_run[i] = dark ? g_tag_run[i] + 1 : 0;
					for (int b = 0; b < 16; b++) {
						if (w->leds[i] >= 4 && (w->tags[i] & (1u << b)) != 0) {
							g_tag_view[b]++;
							g_tag_dark[b] += dark;
							g_tag_long[b] += g_tag_run[i] == 6;
						}
					}
				}
			}

			struct t_timing_event_camera_exposure_start ev = {
			    .sequence_id = seq++,
			    .timestamp_ns = exposure_start,
			    .frame_period_ns = FRAME_NS,
			    .exposure_time_ns = 840000, // what the headset reports (a setting), whatever the real exposure
			    .blob_count = (uint32_t)count,
			    .has_blob_count = true,
			};
			struct t_timing_event te = {.type = T_TIMING_EVENT_TYPE_CAMERA_EXPOSURE_START};
			te.camera_exposure_start = ev;
			for (int i = 0; i < 2; i++) {
				struct sim_ctrl *s = &c[i];
				if (s->dropped) {
					continue; // no driver thread for it
				}
				t_led_sync_push_timing_event(&s->r, &te.camera_exposure_start);
				if (g_tracker) {
					// Last frame's tracker result arrives now.
					// SIM_TRACKER_LATE=<n>: n frames later still (the model over all cameras waits for the last one).
					if (g_tracker_late > 0) {
						const int at = (int)(ev.sequence_id % 8), from = (int)((ev.sequence_id + 8 - g_tracker_late) % 8);
						s->late[at].match = s->pending_match;
						s->late[at].seq = s->pending_seq;
						s->late[at].bright = s->pending_bright;
						s->pending_match = s->late[from].match;
						s->pending_seq = s->late[from].seq;
						s->pending_bright = s->late[from].bright;
					}
					if (s->pending_match > 0) {
						struct t_constellation_tracker_sample smp2 = {0};
						smp2.sequence_id = s->pending_seq;
						smp2.timestamp_ns = exposure_start - FRAME_NS;
						smp2.has_world_pose = true;
						smp2.metrics.matched_blob_count = (uint32_t)s->pending_match;
						// 15% noise per picture (motion, angle), as analysis/dither_sim.py assumed
						smp2.average_brightness = (float)(s->pending_bright * (0.85 + 0.3 * urand()));
						t_led_sync_push_constellation_sample(&s->r, &smp2);
					}
					if (acquire_s > 0) {
						if (vis[i] >= 4) {
							s->dark_frames = 0;
							if (!s->acquired && urand() < 1.0 / (acquire_s * 60.0))
								s->acquired = true;
						} else if (++s->dark_frames > 30) {
							s->acquired = false;
						}
						s->pending_match = (s->acquired && vis[i] >= 4 && urand() < 0.7) ? vis[i] : 0;
						s->match_streak = (s->acquired && vis[i] >= 4) ? s->match_streak + 1 : 0;
						if (s->tracked_at_ns == 0 && s->match_streak >= 15)
							s->tracked_at_ns = proc - start_ns;
						const int ph = (int)s->r.phase;
						if (ph == T_LED_SYNC_PHASE_COUNT_CALIBRATE && s->prev_phase != ph)
							s->calibrations++;
						s->prev_phase = ph;
					} else {
						s->pending_match = (vis[i] >= 4 && urand() < 0.7) ? vis[i] : 0;
					}
					// SIM_MISS_RATE=<per s>: the tracker misses the controller for 0.2-0.6 s although its LEDs are lit
					// (a cluttered room: samuel 2026-12-02 lost both controllers 25 times in 100 s, the LEDs visible
					// at the held timing when checked).
					if (g_miss_rate > 0) {
						if (proc < s->miss_until_ns) {
							s->pending_match = 0;
						} else if (urand() < g_miss_rate / 60.0) {
							s->miss_until_ns = proc + (int64_t)((0.2 + 0.4 * urand()) * 1e9);
							s->pending_match = 0;
						}
					}
					s->pending_seq = ev.sequence_id;
					s->pending_bright = led_brightness(s, exposure_ns, exposure_start);
				}
				struct t_led_sync_sample smp;
				if (t_led_sync_get_sample(&s->r, &smp)) {
					s->pending = true;
					s->pending_sample = smp;
					s->steps++;
					// Driver send wait (report cadence, haptics) + round trip ~10-30ms.
					s->apply_at_ns = proc + (int64_t)(4e6 + urand() * 8e6) + (int64_t)(8e6 + urand() * 20e6);
				}
				if (getenv("SIM_BREAKDOWN") && s->hold_at_ns < 0 && s->r.phase == T_LED_SYNC_PHASE_COUNT_CALIBRATE) {
					const int st = (int)s->r.count_calib.state;
					if (st >= 0 && st < 16)
						g_state_ms[i][st] += FRAME_NS / 1e6;
					if (st == 0 && atomic_load(&count_calib_owner) != NULL &&
					    atomic_load(&count_calib_owner) != &s->r)
						g_wait_other_ms[i] += FRAME_NS / 1e6;
				}
				if (s->hold_at_ns < 0 && s->r.phase == T_LED_SYNC_PHASE_COUNT_HOLD &&
				    !(drop_at >= 0 && i == 0 && s->reconnect_ns == 0)) {
					s->hold_at_ns = proc - (s->reconnect_ns ? s->reconnect_ns : start_ns);
					double blink = (double)s->r.current_blink_duration_ns;
					double true_centre = s->window_left_ns + (blink + exposure_ns) / 2;
					double held = (double)s->r.count_calib.hold_centre_ns + s->trim_ns;
					double d = fmod(held - true_centre, (double)FRAME_NS);
					if (d > FRAME_NS / 2)
						d -= FRAME_NS;
					if (d < -FRAME_NS / 2)
						d += FRAME_NS;
					s->hold_centre_err_us = d / 1000.0;
				}
			}
			if (acquire_s > 0 && !shift_mode && outage_for <= 0) {
				if (c[0].tracked_at_ns > 0 && c[1].tracked_at_ns > 0)
					break;
				continue;
			}
			if (shift_mode && ev_start >= 0 && proc >= ev_start) {
				const int ph = (int)c[0].r.phase;
				if (ph == T_LED_SYNC_PHASE_COUNT_CALIBRATE && prev_phase != T_LED_SYNC_PHASE_COUNT_CALIBRATE &&
				    prev_phase >= 0)
					recal++;
				prev_phase = ph;
				ev_frames++;
				ev_tracked += vis[0] >= 4;
				/*
				 * In view with its LEDs not in the pictures: what the LED timing itself costs, apart from the controller
				 * being hidden. A run of 3 pictures or more is one blackout. And the held centre's moves, with those
				 * straight back after the one before (hunting between the window's edges).
				 */
				if (c[0].visible) {
					g_view_frames++;
					g_view_dark += vis[0] < 4;
					// What the hold was doing then: the timing check, the search after a loss, calibrating, or neither.
					if (vis[0] < 4) {
						const int why = ph != T_LED_SYNC_PHASE_COUNT_HOLD         ? 2
						                : c[0].r.count_calib.rec_active           ? 1
						                : c[0].r.count_calib.hold_sub != 0        ? 0
						                                                          : 3;
						g_dark_why[why]++;
						if (g_view_run == 2) {
							g_blackout_why[why]++;
						}
					}
					g_view_run = vis[0] < 4 ? g_view_run + 1 : 0;
					g_view_blackouts += g_view_run == 3;
					g_view_long += g_view_run == 12; // 0.2 s: about when the tracker counts it as lost
				} else {
					g_view_run = 0;
				}
				{
					const uint32_t moves = c[0].r.count_calib.hold_corrections;
					const double at = (double)c[0].r.count_calib.hold_centre_ns;
					if (moves != g_last_moves && g_last_moves != UINT32_MAX && moves > g_last_moves) {
						const double step = at - g_last_centre;
						g_moves++;
						g_reversed += g_last_step != 0 && step * g_last_step < 0;
						g_last_step = step;
					}
					g_last_moves = moves;
					g_last_centre = at;
				}
				{
					bool trk = vis[0] >= 4 && (acquire_s <= 0 || c[0].acquired);
					ev_gaps += trk && dark_run >= 3;
					ev_losses += trk && dark_run >= 18; // a third of a second or more: lost by the tracker
					dark_run = trk ? 0 : dark_run + 1;
					dark_max = dark_run > dark_max ? dark_run : dark_max;
				}
				if (ph == T_LED_SYNC_PHASE_COUNT_HOLD) {
					double blink = (double)c[0].r.current_blink_duration_ns;
					double tc = c[0].window_left_ns + (blink + exposure_ns) / 2;
					double d = fmod((double)c[0].r.count_calib.hold_centre_ns + c[0].trim_ns - tc,
					                (double)FRAME_NS);
					if (d > FRAME_NS / 2)
						d -= FRAME_NS;
					if (d < -FRAME_NS / 2)
						d += FRAME_NS;
					run_err_worst = fmax(run_err_worst, fabs(d) / 1000.0);
				}
				{
					const int sub = c[0].r.count_calib.hold_sub;
					ev_probes += ph == T_LED_SYNC_PHASE_COUNT_HOLD && sub != 0 && prev_sub == 0;
					prev_sub = sub;
				}
				if (proc - ev_start > ev_for_ns)
					break;
				continue;
			}
			if (shift_mode) {
				prev_phase = (int)c[0].r.phase;
				continue;
			}
			if (outage_for > 0 && out_start >= 0 && proc >= out_start) {
				const int ph = (int)c[0].r.phase;
				if (ph == T_LED_SYNC_PHASE_COUNT_CALIBRATE && prev_phase != T_LED_SYNC_PHASE_COUNT_CALIBRATE &&
				    prev_phase >= 0) {
					recal++;
				}
				prev_phase = ph;
				if (out_end >= 0 && recovered < 0) {
					streak = (ph == T_LED_SYNC_PHASE_COUNT_HOLD && vis[0] >= 4) ? streak + 1 : 0;
					if (streak >= 15) {
						recovered = proc - 14 * FRAME_NS;
					}
				}
				if (recovered >= 0 || (out_end >= 0 && proc - out_end > 60LL * 1000000000LL)) {
					break;
				}
				continue;
			}
			if (outage_for > 0 && out_start >= 0) {
				prev_phase = (int)c[0].r.phase;
				continue;
			}
			if (outage_for <= 0 && c[0].hold_at_ns >= 0 && c[1].hold_at_ns >= 0)
				break;
			if (drop_at >= 0 && c[0].reconnect_ns == 0 && proc - start_ns > (int64_t)((drop_at + drop_for + 1) * 1e9))
				break; // can't happen: guard
		}
		if (acquire_s > 0 && !shift_mode && outage_for <= 0) {
			for (int i = 0; i < 2; i++) {
				if (c[i].tracked_at_ns > 0) {
					double t = c[i].tracked_at_ns / 1e9;
					acq_sum += t;
					acq_worst = fmax(acq_worst, t);
					acq_n++;
				} else {
					acq_never++;
				}
				acq_cal_sum += c[i].calibrations;
				acq_cal_max = c[i].calibrations > acq_cal_max ? c[i].calibrations : acq_cal_max;
			}
		}
		if (shift_mode && ev_frames > 0) {
			double f = (double)ev_tracked / ev_frames;
			sh_tracked += f;
			sh_worst_tracked = fmin(sh_worst_tracked, f);
			sh_err_worst = fmax(sh_err_worst, run_err_worst);
			sh_err_sum += run_err_worst;
			sh_recal += recal;
			sh_recal_max = recal > sh_recal_max ? recal : sh_recal_max;
			sh_jumps += c[0].r.count_calib.bt_jumps;
			sh_undone += c[0].r.count_calib.bt_jumps_undone;
			sh_runs++;
			double dk = dark_max * FRAME_NS / 1e9;
			if (getenv("SIM_PER_RUN"))
				printf("run %d: tracked %.1f%%, longest blackout %.2fs\n", run, 100 * f, dk);
			sh_dark_sum += dk;
			sh_dark_worst = fmax(sh_dark_worst, dk);
			sh_dark_runs++;
		}
		if (outage_for > 0 && out_end >= 0) {
			sum_recal += recal;
			max_recal = recal > max_recal ? recal : max_recal;
			if (recovered >= 0) {
				const double r = (recovered - out_end) / 1e9;
				recs[n_rec] = r;
				sum_rec += r;
				worst_rec = fmax(worst_rec, r);
				n_rec++;
			} else {
				n_never++;
			}
		}
		if (c[0].hold_at_ns < 0 || c[1].hold_at_ns < 0) {
			failed++;
		} else {
			if (drop_at >= 0) {
				double other = c[1].hold_at_ns / 1e9, back = c[0].hold_at_ns / 1e9;
				sum_other += other;
				worst_other = fmax(worst_other, other);
				sum_back += back;
				worst_back = fmax(worst_back, back);
			}
			double both = fmax(c[0].hold_at_ns, c[1].hold_at_ns) / 1e9;
			times[n_ok++] = both;
			sum_both += both;
			worst_both = fmax(worst_both, both);
			for (int i = 0; i < 2; i++) {
				double e = fabs(c[i].hold_centre_err_us);
				if (getenv("SIM_PER_RUN"))
					printf("run %d ctrl %d: held centre error %.0fus, holding at %.1fs\n", run, i, e, c[i].hold_at_ns / 1e9);
				sum_err += e;
				worst_err = fmax(worst_err, e);
			}
		}
		for (int i = 0; i < 2; i++) {
			count_calib_release_token(&c[i].r);
			t_led_sync_refinement_destroy(&c[i].r);
		}
		atomic_store(&count_calib_owner, NULL);
		atomic_store(&count_probe_wanted, NULL);
		g_now_ns += 10LL * 1000000000LL;
	}
	// median
	for (int i = 0; i < n_ok; i++)
		for (int j = i + 1; j < n_ok; j++)
			if (times[j] < times[i]) {
				double t = times[i];
				times[i] = times[j];
				times[j] = t;
			}
	if (getenv("SIM_BREAKDOWN")) {
		static const char *names[] = {"wait token", "baseline", "find on (sweep)", "left edge", "right edge",
		                              "confirm left outer", "confirm left inner", "confirm right outer",
		                              "confirm right inner", "(9)", "diag on"};
		for (int i = 0; i < 2; i++) {
			double tot = 0;
			for (int k = 0; k < 16; k++)
				tot += g_state_ms[i][k];
			printf("controller %d until first hold: %.0f ms on average; of it waiting for the other %.0f ms\n", i,
			       tot / runs, g_wait_other_ms[i] / runs);
			for (int k = 0; k < 11; k++)
				if (g_state_ms[i][k] > 0)
					printf("  %-20s %6.0f ms (%4.1f%%)\n", names[k], g_state_ms[i][k] / runs, 100 * g_state_ms[i][k] / tot);
		}
	}
	printf("exposure %4.0fus dropout %.2f: both holding after median %.1fs, mean %.1fs, worst %.1fs; "
	       "held centre error mean %.0fus worst %.0fus (half room %.0fus); %d/%d never finished\n",
	       exposure_us, dropout, n_ok ? times[n_ok / 2] : 0, n_ok ? sum_both / n_ok : 0, worst_both,
	       n_ok ? sum_err / (2 * n_ok) : 0, worst_err, exposure_us / 2, failed, runs);
	if (acquire_s > 0 && (acq_n + acq_never) > 0) {
		printf("acquire mean %.0fs: controller tracked after mean %.1fs worst %.1fs, never within 220s %d of %d; "
		       "calibrations mean %.1f max %d\n",
		       acquire_s, acq_n ? acq_sum / acq_n : 0, acq_worst, acq_never, acq_n + acq_never,
		       acq_cal_sum / (acq_n + acq_never), acq_cal_max);
	}
	if (shift_mode && sh_runs > 0) {
		printf("shift %+.0fus over %.0fs, BT error %+.0fus over %.0fs: tracked %.1f%% (worst run %.1f%%), "
		       "recalibrations %.2f/run (max %d), worst centre error mean %.0fus max %.0fus, BT moves %.2f/run "
		       "(%d undone), %d runs\n",
		       shift_us, shift_s, bterr_us, bterr_s, 100 * sh_tracked / sh_runs, 100 * sh_worst_tracked,
		       (double)sh_recal / sh_runs, sh_recal_max, sh_err_sum / sh_runs, sh_err_worst,
		       (double)sh_jumps / sh_runs, sh_undone, sh_runs);
		printf("  probes %.1f/min, %.1f/min left it dark for 50 ms or more, %.2f/run for a third of a second or more\n",
		       ev_probes / (sh_runs * ev_for_ns / 60e9), ev_gaps / (sh_runs * ev_for_ns / 60e9), (double)ev_losses / sh_runs);
		printf("  longest blackout of the left controller after the shift: mean %.2fs worst %.2fs\n",
		       sh_dark_sum / sh_dark_runs, sh_dark_worst);
		printf("  in view with the LEDs dark: %.2f%% of the pictures, %.2f blackouts/min (3 pictures or more); centre moves "
		       "%.2f/min, %ld of %ld straight back\n",
		       100.0 * (double)g_view_dark / (double)(g_view_frames > 0 ? g_view_frames : 1),
		       (double)g_view_blackouts / ((double)(g_view_frames > 0 ? g_view_frames : 1) * FRAME_NS / 60e9),
		       (double)g_moves / ((double)(g_view_frames > 0 ? g_view_frames : 1) * FRAME_NS / 60e9), g_reversed, g_moves);
		printf("  blackouts in view of 0.2 s or more: %.3f/min\n",
		       (double)g_view_long / ((double)(g_view_frames > 0 ? g_view_frames : 1) * FRAME_NS / 60e9));
		if (g_trace_n > 0) {
			printf("REAL %ld %ld %ld %ld\n", g_real[0][0], g_real[0][1], g_real[0][2], g_real[0][3]);
			printf("HAND %ld %ld %ld %ld\n", g_real_hand[0][0], g_real_hand[0][1], g_real_hand[1][0], g_real_hand[1][1]);
			for (int w = 0; w < 3; w++) {
				printf("HIST %d", w);
				for (int n = 1; n < 25; n++)
					printf(" %ld", g_real_hist[w][n]);
				printf("\n");
			}
		}
		for (int b = 0; b < 16 && g_trace_n > 0; b++) {
			printf("TAG %d %ld %ld %ld\n", b, g_tag_view[b], g_tag_dark[b], g_tag_long[b]);
		}
		printf("  dark while (pictures / blackouts): timing check %ld / %ld, search after a loss %ld / %ld, calibrating %ld / %ld, "
		       "otherwise %ld / %ld\n",
		       g_dark_why[0], g_blackout_why[0], g_dark_why[1], g_blackout_why[1], g_dark_why[2], g_blackout_why[2],
		       g_dark_why[3], g_blackout_why[3]);

	}
	if (outage_for > 0) {
		printf("left out of view %.0fs after holding: tracked again after mean %.2fs worst %.2fs (%d runs), "
		       "never within 60s %d; recalibrations mean %.2f max %d\n",
		       outage_for, n_rec ? sum_rec / n_rec : 0, worst_rec, n_rec, n_never,
		       (n_rec + n_never) ? sum_recal / (n_rec + n_never) : 0, max_recal);
		for (int i = 0; i < n_rec; i++)
			for (int j = i + 1; j < n_rec; j++)
				if (recs[j] < recs[i]) {
					double t = recs[i];
					recs[i] = recs[j];
					recs[j] = t;
				}
		int o3 = 0, o10 = 0;
		for (int i = 0; i < n_rec; i++)
			o3 += recs[i] > 0.3, o10 += recs[i] > 1.0;
		printf("RET mean %.3f p50 %.2f p90 %.2f p99 %.2f worst %.2f over0.3 %.1f%% over1 %.1f%% never %d n %d\n", sum_rec / n_rec,
		       recs[n_rec / 2], recs[n_rec * 9 / 10], recs[n_rec * 99 / 100], worst_rec, 100.0 * o3 / n_rec, 100.0 * o10 / n_rec,
		       n_never, n_rec);
	}
	if (drop_at >= 0 && n_ok > 0) {
		printf("left drops at %.1fs for %.1fs: right holding after mean %.1fs worst %.1fs; left holding again "
		       "after reconnecting mean %.1fs worst %.1fs\n",
		       drop_at, drop_for, sum_other / n_ok, worst_other, sum_back / n_ok, worst_back);
	}
	return 0;
}
