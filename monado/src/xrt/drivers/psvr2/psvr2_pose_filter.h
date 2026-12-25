// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2 headset pose filter: blends 2kHz gyro integration with the headset's SLAM poses.
 *
 * The headset reports SLAM poses at a low rate and raw IMU at 2kHz. Snapping the prediction to every new SLAM pose,
 * and extrapolating position from a two-sample velocity, makes head motion judder at the SLAM rate. This filter
 * instead:
 *
 * - integrates the gyro continuously, and pulls the integrated orientation towards each SLAM pose by a fraction of
 *   the error measured at the SLAM pose's own timestamp (complementary filter), snapping only on large errors;
 * - tracks position and velocity with an alpha-beta filter on the SLAM positions, and extrapolates over the full
 *   horizon from the last SLAM pose.
 *
 * Self contained (only aux_math), so the same code can run in offline tests.
 *
 * @ingroup drv_psvr2
 */

#pragma once

#include "xrt/xrt_defines.h"
#include "util/u_time.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PSVR2_POSE_FILTER_HISTORY 1024

/*!
 * psvr2_pose_filter_settle. Measured on a worn headset (2026-11-17 19:12, 58 s): standing, SLAM changed the speed the motion
 * sensors give by at most 7.7 cm/s within 0.15 s; a slide of 10 cm/s or more changes it by 14 and up. The motion sensors'
 * acceleration (rms) is 0.2 m/s^2 standing and 1.9 walking.
 */
#define PSVR2_SETTLE_WINDOW 10
//! Speed (m/s) SLAM may put in within 0.15 s while the head is still; more is a slide.
#define PSVR2_SETTLE_SLIDE_M_S 0.10f
//! The head is still below this acceleration (m/s^2, rms with a time constant of 0.15 s), and really moves above the second;
//! and only below this speed (m/s) without what SLAM put in: walking steadily has little acceleration.
#define PSVR2_SETTLE_STILL_M_S2 0.6f
#define PSVR2_SETTLE_STILL_M_S 0.10f
//! Still for this long before a slide is looked for: right after a walk the motion sensors' speed is off.
#ifndef PSVR2_SETTLE_STILL_NS
#define PSVR2_SETTLE_STILL_NS (500 * U_TIME_1MS_IN_NS)
#endif
//! Nor before the accelerometer has run this long: its gravity estimate starts from one sample.
#define PSVR2_SETTLE_WARM_NS (5 * U_TIME_1S_IN_NS)
//! This long after a restart, a speed up to this (m/s) without acceleration is a slide that began while the head moved.
#ifndef PSVR2_SETTLE_AFTER_NS
#define PSVR2_SETTLE_AFTER_NS (2 * U_TIME_1S_IN_NS)
#endif
#define PSVR2_SETTLE_AFTER_M_S 0.40f
#define PSVR2_SETTLE_MOVES_M_S2 1.0f
//! SLAM is believed again once it moved with the motion sensors to this over PSVR2_SETTLE_WINDOW updates (1/6 s) ...
#define PSVR2_SETTLE_AGREE_M 0.005f
//! ... and at the latest after this long. Meanwhile the speed fades with this time constant (s): the sensors drift.
#define PSVR2_SETTLE_MAX_NS (3 * U_TIME_1S_IN_NS)
#define PSVR2_SETTLE_FADE_S 0.35f

struct psvr2_pose_filter_params
{
	/*!
	 * Time constant for pulling the gyro-integrated orientation onto SLAM. The per-update gain is
	 * 1 - exp(-dt / tau), so behaviour doesn't depend on the (unknown) SLAM rate.
	 */
	float orient_tau_s;
	//! Orientation errors above this snap straight to SLAM (relocalization, startup).
	float orient_snap_rad;
	/*!
	 * Time constant of the position alpha-beta filter: alpha = 1 - exp(-dt / tau), with the optimal
	 * (Benedict-Bordner) beta = alpha^2 / (2 - alpha). Smaller follows faster, larger smooths more.
	 */
	float pos_tau_s;
	//! Position residuals above this reset to the SLAM position.
	float pos_snap_m;
	//! A gap between SLAM poses longer than this resets position and velocity.
	time_duration_ns pos_reset_gap_ns;
	//! Never extrapolate further than this past the latest data.
	time_duration_ns max_extrapolation_ns;
	/*!
	 * Offset from a pivot (the neck) to the tracked head point, in the head frame (metres). Position is filtered as
	 * the pivot (SLAM position - R * pivot_offset), which moves slowly, and R(t) * pivot_offset is added back from
	 * the 2 kHz orientation, so head turns move the position at the gyro rate instead of in 60 Hz SLAM steps. Zero
	 * disables it.
	 */
	struct xrt_vec3 pivot_offset;
	/*!
	 * A SLAM position further than pos_snap_m from the prediction is only taken if the next one agrees with it
	 * (within 3 cm, allowing for motion); a lone jump is skipped (the prediction carries on). Off: snap at once.
	 */
	bool pos_confirm_jumps;
	/*!
	 * Blend each position correction in over this long instead of stepping at the SLAM update (0: step). The
	 * output stays continuous when a SLAM position arrives; the correction is fully in after this time.
	 */
	time_duration_ns pos_blend_ns;
	/*!
	 * With the accelerometer: bring the blended correction in at a rate that ramps smoothly (low-passed with this time
	 * constant, seconds) instead of one that jumps at every SLAM update, and report it in the velocity, so the
	 * velocity matches how the output position really moves (0: off, the old exponential blend; the velocity then
	 * trails the pose's motion, 2026-11-17 22:02 run: 38 mm/s median, 142 mm/s p90 at ~170 mm/s). Default 0.03:
	 * offline on three recordings the velocity matched the motion 4-5x better and SteamVR's prediction landed closer,
	 * with the pose itself no jerkier (tests/tests_psvr2_pose_filter.cpp checks both).
	 */
	float corr_smooth_tau_s;
	/*!
	 * Accelerometer-aided position (psvr2_pose_filter_push_accel): between SLAM poses, velocity follows the 2 kHz
	 * accelerometer (gravity and bias removed by a slow average, accel_gravity_tau_s) and SLAM only corrects drift,
	 * with alpha-beta gains from pos_tau_s. Off: the velocity comes from SLAM positions alone and steps at the SLAM
	 * rate, which SteamVR's prediction turns into position wobble while the head moves.
	 */
	bool accel_enable;
	float accel_gravity_tau_s;
	/*!
	 * Gyro bias estimation: the part of the SLAM orientation error that keeps pointing the same way is a gyro offset;
	 * it is learned with this time constant (seconds, the integral term of a Mahony-style complementary filter) and
	 * subtracted from every gyro sample. 0: off, the raw gyro is integrated and SLAM corrections undo its drift in
	 * steps at the SLAM rate.
	 */
	float gyro_bias_tau_s;
	/*!
	 * Accelerometer-aided position: don't update the gravity/bias average while turning faster than this (rad/s, 0:
	 * always update). Fast head motion disturbs the average: in replay of three 2026-11-17 recordings pausing above
	 * 30 deg/s cut the 250 ms prediction drift in fast turns from 4.8 to 2.7 mm, slow motion unchanged (0.70 mm).
	 */
	float accel_gravity_pause_rad_s;
	//! Turning speed reported with each SLAM update: max gyro rate over this long before the pose (diagnostics).
	time_duration_ns pos_rate_window_ns;
	/*!
	 * Referee (psvr2_pose_filter_push_ref, accelerometer-aided position only): a second, independent position source
	 * (Basalt VIO) used only to judge the SLAM steps, never as a position itself. At each SLAM update the SLAM step,
	 * the referee's step and the IMU-propagated step over the same interval are compared; a SLAM step that differs
	 * from the referee's by more than ref_jump_m (+ ref_jump_per_rad_s * turn rate) while the referee's agrees with
	 * the IMU is a SLAM jump: the referee's step is used instead and the difference becomes an offset on SLAM that
	 * cancels when SLAM comes back, or fades with ref_offset_tau_s. SLAM updates are applied at once; the verdict comes
	 * when the referee pose of that time arrives (Basalt: ~7 ms later, before the next SLAM pose), and a jump's
	 * correction is then undone. Verdicts not possible within ref_wait_ns are dropped. ref_jump_m 0: off.
	 */
	float ref_jump_m;
	float ref_jump_per_rad_s;
	float ref_offset_tau_s;
	time_duration_ns ref_wait_ns;
	/*!
	 * Referee rule. true (default): the IMU decides - a SLAM step is a jump only if it differs from the IMU step by
	 * more than the threshold while the referee's step is within half of it, and the IMU step replaces it (the
	 * referee only confirms, so its own step errors don't build up in the offset). false: the earlier rule (SLAM vs
	 * referee step, referee within the threshold of the IMU, referee step replaces), which made false catches and
	 * drifted from SLAM by up to cm in the 19:12 replay.
	 */
	bool ref_imu_decides;
};

//! What one SLAM update did, for logging/tuning.
struct psvr2_pose_filter_update
{
	bool orientation_snapped;
	bool position_reset;
	//! Orientation error between the filter and SLAM at the SLAM timestamp, before correcting.
	float orient_error_rad;
	//! Position residual against the filter's prediction, before correcting.
	float pos_residual_m;
	//! A lone position jump was skipped, waiting for confirmation (pos_confirm_jumps).
	bool position_skipped;
	//! Turning speed around the SLAM pose's timestamp (rad/s, max over pos_rate_window_ns).
	float rate_rad_s;
	//! Referee: SLAM step minus referee step (m), referee step minus IMU step (m), and the SLAM step was replaced.
	float ref_disagree_m;
	float ref_vs_imu_m;
	bool ref_replaced;
};

struct psvr2_pose_filter
{
	struct psvr2_pose_filter_params params;

	bool have_orientation;
	bool have_position;
	//! When the headset last gave a position (psvr2_pose_filter_position_lost).
	timepoint_ns last_position_ts;

	//! pos_blend_ns: what the output was above the new estimate when the correction started, fading to 0.
	struct xrt_vec3 blend_offset;
	timepoint_ns blend_start;

	//! A position jump waiting for the next SLAM position to confirm it (pos_confirm_jumps).
	bool have_pending;
	struct xrt_vec3 pending;
	timepoint_ns pending_ts;
	uint32_t jumps_skipped;

	//! Orientation integrated up to @ref orient_ts.
	struct xrt_quat orientation;
	timepoint_ns orient_ts;
	struct xrt_vec3 last_gyro;
	timepoint_ns last_slam_ts;
	//! Estimated gyro bias (rad/s, IMU frame), subtracted from each sample (gyro_bias_tau_s).
	struct xrt_vec3 gyro_bias;

	//! Recent integrated orientations, to compare against SLAM at its own timestamp.
	struct
	{
		timepoint_ns ts;
		struct xrt_quat orientation;
		//! Gyro rate magnitude (rad/s) of the sample that brought this state, for the SLAM noise model.
		float rate;
	} history[PSVR2_POSE_FILTER_HISTORY];
	uint32_t history_next;
	uint32_t history_count;

	//! Position/velocity at @ref pos_ts.
	struct xrt_vec3 position;
	struct xrt_vec3 velocity;
	timepoint_ns pos_ts;

	//! Accelerometer-aided position (accel_enable): the IMU point's velocity, gravity estimate, pending correction.
	bool have_accel;
	struct xrt_vec3 v_imu;
	struct xrt_vec3 gravity;
	struct xrt_vec3 pending_correction;
	//! corr_smooth_tau_s: the rate the pending correction is being brought in at (m/s).
	struct xrt_vec3 corr_rate;
	timepoint_ns last_slam_pos_ts;

	//! Referee: recent referee pivot positions, SLAM poses waiting for them, and the step-comparison state.
	struct
	{
		timepoint_ns ts;
		struct xrt_vec3 pivot;
	} ref[64];
	uint32_t ref_next;
	uint32_t ref_count;
	//! SLAM updates already applied, waiting for the referee's verdict: what each did, so a jump can be undone.
	struct
	{
		timepoint_ns ts;
		struct xrt_vec3 slam;  //!< raw SLAM pivot
		struct xrt_vec3 at_ts; //!< IMU history position at ts when applied
		float alpha, beta, dt; //!< the correction gains used (0: none applied)
		float rate;
	} pend[8];
	uint32_t pend_count;
	bool have_ref_prev;
	timepoint_ns ref_prev_ts;
	struct xrt_vec3 ref_prev_slam;
	struct xrt_vec3 ref_prev_imu;
	struct xrt_vec3 ref_offset;
	uint32_t ref_replacements;
	//! Recent pivot positions at IMU rate, to compare against SLAM at its own timestamp.
	struct
	{
		timepoint_ns ts;
		struct xrt_vec3 position;
	} pos_history[PSVR2_POSE_FILTER_HISTORY];
	uint32_t pos_history_next;
	uint32_t pos_history_count;

	//! SLAM slides while the head is still (psvr2_pose_filter_settle).
	struct
	{
		bool active;
		timepoint_ns start, prev_ts;
		//! When the acceleration was last above the still limit, and the last restart (0: none).
		timepoint_ns moved_ts, restart_ts;
		timepoint_ns accel_ts; //!< the first with the accelerometer
		//! Added to every SLAM position since: what it slid is left out for good.
		struct xrt_vec3 offset;
		struct xrt_vec3 prev_raw, prev_ours;
		//! How far SLAM moved beyond what the motion sensors say, for each of the last updates.
		struct xrt_vec3 extra[PSVR2_SETTLE_WINDOW];
		uint32_t n;
		//! Mean square of the acceleration without gravity.
		float accel_sq;
		//! The speed SLAM's last corrections put into v_imu, and when.
		struct
		{
			timepoint_ns ts;
			struct xrt_vec3 dv;
		} put_in[16];
		uint32_t put_in_next;
	} settle;
};

void
psvr2_pose_filter_default_params(struct psvr2_pose_filter_params *out_params);

void
psvr2_pose_filter_init(struct psvr2_pose_filter *f, const struct psvr2_pose_filter_params *params);

void
psvr2_pose_filter_reset(struct psvr2_pose_filter *f);

//! Push a gyro sample (body frame, rad/s), timestamps in one consistent clock.
void
psvr2_pose_filter_push_gyro(struct psvr2_pose_filter *f, timepoint_ns ts, const struct xrt_vec3 *gyro);

/*!
 * Feed the accelerometer sample (m/s^2, IMU/body frame, the same frame as the gyro) for the gyro sample just pushed
 * with the same @p ts. Only used with params.accel_enable.
 */
void
psvr2_pose_filter_push_accel(struct psvr2_pose_filter *f, timepoint_ns ts, const struct xrt_vec3 *accel);

/*!
 * Feed a referee pose (an independent tracker, e.g. Basalt VIO, in the SLAM world frame up to a slowly varying offset)
 * for the time @p ts. Only its steps are used, to judge the SLAM steps (params.ref_jump_m).
 */
void
psvr2_pose_filter_push_ref(struct psvr2_pose_filter *f, timepoint_ns ts, const struct xrt_pose *pose);

//! Push a SLAM pose taken at @p ts. @p out_update may be NULL.
void
psvr2_pose_filter_push_slam(struct psvr2_pose_filter *f,
                            timepoint_ns ts,
                            const struct xrt_pose *pose,
                            struct psvr2_pose_filter_update *out_update);

//! The same for a SLAM pose whose position can't be used (it stands still while the poses go on): the orientation only.
void
psvr2_pose_filter_push_slam_orientation(struct psvr2_pose_filter *f, timepoint_ns ts, const struct xrt_quat *orientation);

/*!
 * No position from the headset for longer than max_extrapolation_ns before the newest motion sample: the position is only
 * held from there on, while the gyro keeps turning the orientation.
 */
bool
psvr2_pose_filter_position_lost(const struct psvr2_pose_filter *f);

/*!
 * Get the filtered pose at @p at_ts. Returns false until both a SLAM pose and gyro data have arrived. While the position is
 * lost (psvr2_pose_filter_position_lost) it's the last known one: valid, but not tracked.
 */
bool
psvr2_pose_filter_get(const struct psvr2_pose_filter *f, timepoint_ns at_ts, struct xrt_space_relation *out_relation);

/*!
 * The headset's tracking (SLAM) can slide away while the head is still, most of all in the second or more after it started
 * over (2026-12-21 00:08: 11 restarts in 95 s, 16 cm in the second after one with the gyro at 2 deg/s; the view and the
 * controllers, placed from the head, went with it). Call for every SLAM pose, before psvr2_pose_filter_push_slam, with
 * @p restarted at a restart. While the motion sensors say the head is still and SLAM says it moves, @p pose gets the position
 * the motion sensors give; when the head really moves SLAM is followed again, from where the head is. The orientation is left
 * alone. Only with the accelerometer-aided position. Returns whether the position is held.
 */
bool
psvr2_pose_filter_settle(struct psvr2_pose_filter *f, timepoint_ns ts, bool restarted, struct xrt_pose *pose);

/*!
 * The positions given to the filter are @p d further on from now on, without the head having moved (the room correction,
 * psvr2_room_hold.h). Blended in like a correction, but it's no speed and no slide: put into the positions alone, settle took
 * it for one and held against it (2026-12-25 16:38: 37 cm one way, 39 cm back, held for up to 3 s). Call after
 * psvr2_pose_filter_push_slam; the next SLAM pose is the first with @p d.
 */
void
psvr2_pose_filter_shift(struct psvr2_pose_filter *f, const struct xrt_vec3 *d);

/*!
 * Carries the head position across the headset's SLAM resets (see psvr2_slam_carry_push).
 */
struct psvr2_slam_carry
{
	bool enabled;
	//! Added to the raw SLAM position so it continues across carried-over resets.
	struct xrt_vec3 rebase;
	struct xrt_vec3 raw_prev;
	//! Where this session's tracking started: the headset re-originates here.
	struct xrt_vec3 start;
	bool have_raw;
	timepoint_ns first_ts;
	timepoint_ns last_reset_ts;
	//! The last two output positions and times, newest first.
	struct xrt_vec3 pos[2];
	timepoint_ns ts[2];
	uint32_t count;
	//! The output at the last reset (or the first position), and when that was.
	struct xrt_vec3 reset_pos;
	timepoint_ns reset_ts;
	//! Resets that replaced the tracking world (not carried), and carried ones.
	uint32_t world_changes;
	uint32_t carried;
	uint32_t undone; //!< Resets that ended a slide of a headset lying still.
};

enum psvr2_slam_carry_event
{
	PSVR2_SLAM_CARRY_NONE,
	PSVR2_SLAM_CARRY_CARRIED,
	//! Carried, but less than 1 s after the previous reset: counted as a world change too.
	PSVR2_SLAM_CARRY_CARRIED_LOOP,
	PSVR2_SLAM_CARRY_NOT_CARRIED_DISABLED,
	PSVR2_SLAM_CARRY_NOT_CARRIED_SETTLING,
	//! The headset lay still: what the position moved since the last reset is taken back.
	PSVR2_SLAM_CARRY_SLIDE_UNDONE,
};

void
psvr2_slam_carry_init(struct psvr2_slam_carry *c, bool enabled);

/*!
 * One SLAM position (headset clock @p ts). A reset is a step of at least 5 cm landing within 1 cm of where this
 * session's tracking started (the headset re-originates there; orientation carries on). It is carried over, from the
 * session's start: the output continues from where the position was heading (last two outputs, speed clamped to
 * 2 m/s). Loops (under 1 s after the previous reset, carried anyway) count as world changes.
 *
 * @p lying: the headset isn't worn and has hardly turned since the last reset. Its tracking can then slide away and
 * re-originate over and over (2026-12-13 22:18: 0.36 m every 2 s for 45 s), and carrying that put the head 7.4 m from
 * the play area. A reset within 10 s of the last one takes such a slide back instead: the position where it began.
 * Returns the position to use, @p out_event says what happened.
 */
struct xrt_vec3
psvr2_slam_carry_push(struct psvr2_slam_carry *c,
                      timepoint_ns ts,
                      const struct xrt_vec3 *raw,
                      bool lying,
                      enum psvr2_slam_carry_event *out_event,
                      float *out_jump_m);

#ifdef __cplusplus
}
#endif
