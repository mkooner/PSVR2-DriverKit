// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  WP-10: head motion from SIMULATED USB data — the PSVR2 driver's own decoding checked against
 *         known synthetic motion. SIMULATED ONLY: no headset, no USB, no hardware claim anywhere.
 *
 * The synthetic packets (sim_headset.h) are built from a known head motion, fed into the driver's real
 * decode path (psvr2.c: process_status_report -> process_imu_record, and process_slam_record, through the
 * macOS-guarded psvr2_sim_* seams), and the decoded poses are compared against the motion that was
 * encoded. The cases, per WORK_PACKAGES.md's WP-10:
 *
 *   - still head:      the pose stays put, no drift beyond tolerance, every decoded field exact;
 *   - turning left /
 *     turning right:   the orientation tracks the synthetic rotation with the right axis convention and
 *                      sign, the quaternion double cover stays continuous, the filter predicts ahead;
 *   - lost tracking:   an untracked state, a stopped stream and a frozen position are all detected, the
 *                      position is held (no garbage), the orientation stays live, recovery is continuous;
 *   - clock wrap:      the headset's u32 VTS counters (both streams) and the u16 IMU timestamp are
 *                      crossed and the driver's accumulation stays exact against an independent clock.
 *
 * Ground truth is built by inverting the driver's documented packet mappings (the inverse of each is
 * written out in sim_headset.h with the psvr2.c line it inverts), so these tests pin the driver's
 * decoding to its documented convention and catch any change to it. Whether that convention matches the
 * physical headset is a confirm-on-hardware item (see docs/macos-port/reports/WP-10.md).
 *
 * The feed order is the headset's: IMU records stream in 41-record status reports (1016 of the 1024
 * byte transfer), and a SLAM record is delivered about 8 ms after its own timestamp — "SLAM poses come
 * ~8 ms after their own timestamp" (psvr2_pose_filter.c:680) — so the IMU frontier has passed it when
 * it is processed, which is the regime the pose filter's history interpolation is built for. Pump
 * below models exactly that (kSlamLatencySamples).
 *
 * Tolerances, and why:
 *   - The raw decode (last_slam_pose, the IMU fields) gets float-rounding-tight bounds (2e-5 m / 1e-3
 *     deg) or exact integer equality: the packets carry those very values, so byte order, axis mapping
 *     and the timestamp accumulations must come back unchanged.
 *   - hmd->pose.orientation is the decode composed with the correction (identity here) and
 *     re-centering: also exact.
 *   - hmd->pose.position and everything from the pose filter carries the filter's own convergence
 *     transients (alpha-beta on SLAM, accelerometer fusion, correction blending), so it gets
 *     millimetre/degree bounds, reasoned per case and in docs/macos-port/reports/WP-10.md.
 *   - These are synthetic, noiseless inputs (plus the +-10 um per-record wiggle a real still head has,
 *     so the stuck detector is not tripped by design): the tolerances check the decode and prediction
 *     mechanics, not headset accuracy.
 *
 * Evidence level: unit tested / simulated. Never hardware.
 */

#include "sim_headset.h"

#include "catch_amalgamated.hpp"
#include "math/m_relation_history.h"

using namespace sim;

namespace {

//! The SLAM grid: a record every 33 samples of the 2 kHz stream (~60.6 Hz, close to the ~60 Hz headset).
constexpr int64_t kSlamEvery = 33;
//! The real status transfer's payload: 32 header + 41 x 24 byte IMU records = 1016 <= 1024 bytes.
constexpr int kImuPerReport = 41;
//! The headset's SLAM latency in samples: a record is delivered 8 ms (16 samples) after its own
//! timestamp, once the IMU frontier has passed it (psvr2_pose_filter.c:680).
constexpr int64_t kSlamLatencySamples = 16;
//! The tracked SLAM state bytes: "3 0 0 0 while tracking" (psvr2_protocol.h:276).
constexpr uint8_t kStateTracked[4] = {3, 0, 0, 0};
//! An untracked state (psvr2_slam_tracked: none of state[0]==3, state[2]==1, state[1]==5 holds).
constexpr uint8_t kStateLost[4] = {0, 0, 0, 0};

//! One simulated stream of USB traffic on the 2 kHz / 60 Hz / 41-per-report grids.
struct Pump
{
	uint8_t status_buf[sizeof(struct status_record_hdr) + kImuPerReport * sizeof(struct imu_usb_record)];
	ImuFields imu[kImuPerReport];
	int n_imu = 0;
	//! The next SLAM grid point to encode. Set it past the end to stop the stream (the tracking-lost
	//! case does exactly that); records already encoded are still delivered (they were in flight).
	int64_t next_grid = 0;
	//! The last sample index decoded: a status report was delivered here, so every sample up to it is.
	int64_t frontier = -1;
	//! SLAM records encoded but not yet delivered — the headset's ~8 ms latency, plus the report
	//! quantisation that decides when "8 ms later" lands.
	struct Pending
	{
		uint8_t buf[USB_SLAM_XFER_SIZE];
		int64_t grid_k = -1;
		bool used = false;
	} pending[4];
	//! How many SLAM records were delivered (the driver's slam_watch counts what it processed).
	int delivered = 0;

	//! Feeds sample @p k's traffic and returns the grid point of the last SLAM record delivered this
	//! sample, or -1 if none was.
	//!
	//! Order within the sample, as on the wire: the IMU record joins the open status report (which goes
	//! out when it is full or @p flush is set, arriving at its last sample's host time, so the driver's
	//! back-dating — received - (n-1-i) * period, psvr2.c:634 — recovers each sample's own estimate
	//! exactly); then, if @p k is a SLAM grid point, that record is encoded (it describes the state at
	//! its own timestamp); then every encoded record whose 8 ms latency has elapsed (the frontier has
	//! passed grid + 16) is delivered.
	//!
	//! @p garbage         marks the SLAM record's position as the headset's untracked guess: a
	//!                    deterministic jump far from the truth (it must never reach the output).
	//! @p negated_orient  sends the same physical rotation as the other branch of the quaternion double
	//!                    cover (the headset does no continuity checking itself, psvr2.c:1200-1202).
	int64_t feed(struct psvr2_hmd *hmd,
	             const Clock &clk,
	             int64_t k,
	             const xrt_pose &truth,
	             const xrt_vec3 &w_body,
	             const xrt_vec3 &a_body,
	             const uint8_t state[4],
	             uint8_t restarts,
	             uint8_t six_dof,
	             bool garbage,
	             bool negated_orient,
	             bool flush)
	{
		// The IMU record, into the open report.
		int16_t g[3], a[3];
		encode_gyro(w_body, g);
		encode_accel(a_body, a);
		imu[n_imu++] = {.vts_us = clk.vts_field(k),
		                .accel = {a[0], a[1], a[2]},
		                .gyro = {g[0], g[1], g[2]},
		                .imu_ts = clk.imu_ts_field(k),
		                .dp_frame = (uint16_t)(k / 134),
		                .dp_line = (uint16_t)(k % 134)};
		if (n_imu == kImuPerReport || flush) {
			int len = make_status(status_buf, /*dprx=*/2, /*prox=*/1, /*button=*/0, /*ipd=*/65, imu,
			                      (size_t)n_imu);
			feed_status(hmd, status_buf, len, clk.host_ns(k));
			n_imu = 0;
			frontier = k;
		}

		// A SLAM record for grid point @p k, encoded now and delivered once its latency has elapsed.
		if (k == next_grid) {
			Pending *p = nullptr;
			for (int i = 0; i < 4; i++) {
				if (!pending[i].used) {
					p = &pending[i];
					break;
				}
			}
			if (p != nullptr) {
				SlamFields f = {};
				f.vts_us = clk.vts_field(k);
				memcpy(f.state, state, sizeof(f.state));
				f.restarts = restarts;
				f.six_dof = six_dof;
				encode_slam_pos(truth.position, f.pos);
				encode_slam_orient(truth.orientation, f.orient);
				if (garbage) {
					// The headset's untracked "guess" slides away: a deterministic jump far from the truth.
					float s = ((k / kSlamEvery) % 2) ? 0.5f : -0.5f;
					f.pos[0] += s;
					f.pos[1] -= 0.4f * s;
					f.pos[2] += 0.3f * s;
				}
				if (negated_orient) {
					for (int i = 0; i < 4; i++) {
						f.orient[i] = -f.orient[i];
					}
				}
				make_slam(p->buf, f);
				p->grid_k = k;
				p->used = true;
				next_grid += kSlamEvery;
			}
		}

		// Deliver what the latency has released, oldest first.
		int64_t last = -1;
		for (int i = 0; i < 4; i++) {
			Pending &p = pending[i];
			if (p.used && p.grid_k + kSlamLatencySamples <= frontier) {
				feed_slam(hmd, p.buf);
				p.used = false;
				delivered++;
				last = p.grid_k;
			}
		}
		return last;
	}
};

//! Prints the SIMULATED banner into the test's output.
void banner()
{
	INFO("SIMULATED headset data (WP-10) — no headset, no USB, no hardware attached");
}

//! Compares a decoded pose against the motion that was encoded.
void check_pose_near(const char *what,
                     const xrt_pose &got,
                     const xrt_pose &want,
                     double pos_tol_m,
                     double orient_tol_deg)
{
	xrt_vec3 d = m_vec3_sub(got.position, want.position);
	double pos_err = (double)sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
	double orient_err = angle_between(got.orientation, want.orientation) * 180.0 / M_PI;
	INFO(what << ": position error " << pos_err << " m (tolerance " << pos_tol_m << " m), orientation error "
	          << orient_err << " deg (tolerance " << orient_tol_deg << " deg)");
	CHECK(pos_err <= pos_tol_m);
	CHECK(orient_err <= orient_tol_deg);
}

//! Compares two orientations, in degrees (double-cover safe).
void check_quat_near(const char *what, const xrt_quat &got, const xrt_quat &want, double tol_deg)
{
	double err = angle_between(got, want) * 180.0 / M_PI;
	INFO(what << ": orientation error " << err << " deg (tolerance " << tol_deg << " deg)");
	CHECK(err <= tol_deg);
}

//! The distance between two positions, in metres.
double pos_distance(const xrt_vec3 &a, const xrt_vec3 &b)
{
	xrt_vec3 d = m_vec3_sub(a, b);
	return (double)sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
}

//! The yaw rate (deg/s) the encoded gyro packets actually carry: the ground truth must use the
//! quantised rate, not the ideal one, or the two streams would describe slightly different motions.
double quantised_yaw_rate(double omega_deg)
{
	int16_t raw[3] = {0, 0, 0};
	encode_gyro({0.0f, (float)DEG_TO_RAD(omega_deg), 0.0f}, raw);
	return RAD_TO_DEG(decode_gyro(raw).y);
}

//! The body-frame yaw rate (rad/s) the encoded gyro packets actually carry.
xrt_vec3 quantised_yaw_vec(double omega_deg)
{
	int16_t raw[3] = {0, 0, 0};
	encode_gyro({0.0f, (float)DEG_TO_RAD(omega_deg), 0.0f}, raw);
	return decode_gyro(raw);
}

} // namespace
/*
 * Case (a): still head.
 */

TEST_CASE("psvr2 simulated headset: a still head holds still and decodes exactly")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// A still head 3 cm right, 1.6 m up, 10 cm forward of the tracking origin, looking along -z — with the
	// +-10 um per-record wiggle a real still head has (byte-identical positions would trip the stuck
	// detector by design; sim_headset.h:record_jitter).
	const xrt_vec3 p0 = {0.03f, 1.60f, -0.10f};
	const xrt_quat q_ident = {0.0f, 0.0f, 0.0f, 1.0f};
	const xrt_vec3 w_zero = {0.0f, 0.0f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	auto truth_at = [&](int64_t g) -> xrt_pose {
		return {.orientation = q_ident, .position = still_position(p0, g)};
	};

	Pump pump;
	const int64_t N = 4000; // 2 s at 2 kHz
	for (int64_t k = 0; k < N; k++) {
		int64_t fed = pump.feed(hmd, clk, k, truth_at(k), w_zero, a_grav, kStateTracked, 0, 1, false, false,
		                        k == N - 1);
		if (fed >= 0) {
			// The raw decode (byte order + axis mapping + quaternion handling) must be exact: the packet
			// encoded this very pose, so every field comes back through the float mapping unchanged.
			xrt_pose fed_truth = truth_at(fed);
			check_pose_near("last_slam_pose (raw decode)", hmd->last_slam_pose, fed_truth, 2e-5, 1e-3);
			// recenter off, correction identity: the driver's orientation is the decode, exactly. Its
			// position is the filter's output (checked below), not the raw decode.
			check_quat_near("hmd->pose (decode path)", hmd->pose.orientation, fed_truth.orientation, 1e-3);
		}
		if (k >= 1000 && k % 330 == 0) {
			// After a 0.5 s settle the filter must hold the same pose: no drift, no motion from nothing.
			// 1 mm: with exact gravity and zero gyro the filter's velocity stays near zero (it only has
			// the +-10 um wiggle to chase), so this is float precision plus margin for the alpha-beta
			// transient at the start.
			xrt_space_relation rel;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &rel));
			check_pose_near("pose filter (still)", rel.pose, truth_at(k), 0.001, 0.05);
			CHECK(rel.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
			// The driver's pose position is the filter's output (process_slam_record takes it from here).
			check_pose_near("hmd->pose (filter position)", hmd->pose, truth_at(k), 0.001, 1e-3);
		}
	}

	// The IMU/SLAM timestamp accumulations, against the harness's independent int64 clock. The driver
	// adds each packet's unsigned field delta; the expected sums are built from the unbounded clock, so
	// this is exact integer equality (any signed or wrapping mistake would show up as a huge mismatch).
	int64_t expect_imu_vts_ns = (int64_t)clk.vts_field(0) * 1000 + (clk.vts_us(N - 1) - clk.vts_us(0)) * 1000;
	CHECK(hmd->last_imu_vts_ns == expect_imu_vts_ns);
	int64_t expect_imu_ns =
	    (int64_t)clk.imu_ts_field(0) * 1000 + (clk.imu_ts_abs(N - 1) - clk.imu_ts_abs(0)) * 1000;
	CHECK(hmd->last_imu_ns == expect_imu_ns);
	int64_t last_slam_k = (N - 1) / kSlamEvery * kSlamEvery;
	int64_t expect_slam_vts_ns =
	    (int64_t)clk.vts_field(0) * 1000 + (clk.vts_us(last_slam_k) - clk.vts_us(0)) * 1000;
	// (The last grid record may still be in flight when the stream ends; the accumulation below is over
	// what was delivered, which the watch count confirms.)
	if (pump.delivered > 0) {
		int64_t fed_last_k = last_slam_k;
		while (fed_last_k >= 0 && fed_last_k + kSlamLatencySamples > N - 1) {
			fed_last_k -= kSlamEvery;
		}
		int64_t delivered_slam_vts =
		    (int64_t)clk.vts_field(0) * 1000 + (clk.vts_us(fed_last_k) - clk.vts_us(0)) * 1000;
		CHECK(hmd->last_slam_vts_ns == delivered_slam_vts);
	}

	// The VTS->host clock estimate must sit exactly on the synthetic offset: every back-dated sample
	// reports the same (host - VTS) pair, so the estimator's first sample sets it and it never moves.
	// This is the mapping psvr2_hmd_get_tracked_pose uses to turn host times into headset times.
	CHECK(hmd->hw2mono_vts == clk.host_off_ns);
	int64_t expect_hw2mono_imu = clk.host_off_ns + (clk.vts_us0 - clk.imu_ts0) * 1000;
	CHECK(hmd->hw2mono_imu == expect_hw2mono_imu);

	// The decoded sensor values: zero gyro; the quantised gravity on +y (the up axis of the head frame).
	CHECK(hmd->last_gyro.x == 0.0f);
	CHECK(hmd->last_gyro.y == 0.0f);
	CHECK(hmd->last_gyro.z == 0.0f);
	int16_t a_raw[3];
	encode_accel(a_grav, a_raw);
	xrt_vec3 a_eff = decode_accel(a_raw);
	CHECK(hmd->last_accel.x == a_eff.x);
	CHECK(hmd->last_accel.y == a_eff.y);
	CHECK(hmd->last_accel.z == a_eff.z);
	CHECK(fabs((double)hmd->last_accel.y - MATH_GRAVITY_M_S2) < 0.001);

	// The watch/latch bookkeeping: every delivered record counted, none untracked, none stuck, no
	// re-latch, and the position never flagged lost. (The wiggle keeps the stuck detector quiet, as on
	// a real still head; see sim_headset.h:record_jitter.)
	CHECK(hmd->slam_watch.poses == (uint32_t)pump.delivered);
	CHECK(hmd->slam_watch.not_tracking == 0);
	CHECK(hmd->slam_watch.stuck_poses == 0);
	CHECK(hmd->slam_latch.latches == 0);
	CHECK(hmd->position_lost == false);
	CHECK(hmd->timestamp_samples == TIMESTAMP_SAMPLES); // the device path needs 100 IMU samples first

	// The status report's own fields decode (dprx, proximity, IPD): a changed IPD dial is noticed.
	hmd->ipd_updated = false;
	uint8_t buf[sizeof(struct status_record_hdr)];
	int len = make_status(buf, 2, 1, 0, 63, NULL, 0);
	feed_status(hmd, buf, len, clk.host_ns(N));
	CHECK(hmd->dprx_status == 2);
	CHECK(hmd->proximity_sensor == 1);
	CHECK(hmd->function_button == false);
	CHECK(hmd->ipd_mm == 63);
	CHECK(hmd->ipd_updated == true);
}

/*
 * Case (b): turning left / turning right — axis convention, sign, prediction.
 */

TEST_CASE("psvr2 simulated headset: turning left tracks the encoded yaw, with the right sign")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// A ~30 deg/s yaw to the LEFT (positive about +y: the forward vector moves towards -x), 1 s, the head
	// point swinging on a 10 cm arc about a fixed neck pivot — the physically consistent way to turn.
	const double omega_deg = quantised_yaw_rate(30.0);
	const xrt_vec3 w_eff = quantised_yaw_vec(30.0); // what the packets actually carry
	const xrt_vec3 neck = {0.0f, 1.6f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	auto truth_at = [&](int64_t g) -> xrt_pose {
		double t = (double)(clk.vts_us(g) - clk.vts_us(0)) * 1e-6;
		double yaw = omega_deg * t;
		return {.orientation = yaw_q(yaw), .position = head_point_about_neck(neck, yaw)};
	};

	Pump pump;
	const int64_t N = 2000;
	xrt_quat last_decoded = {0.0f, 0.0f, 0.0f, 0.0f};
	bool have_last = false;
	double end_t = 0.0;
	for (int64_t k = 0; k < N; k++) {
		double t = (double)(clk.vts_us(k) - clk.vts_us(0)) * 1e-6;
		end_t = t;
		int64_t fed = pump.feed(hmd, clk, k, truth_at(k), w_eff, a_grav, kStateTracked, 0, 1, false, false,
		                        k == N - 1);

		if (fed >= 0) {
			// The raw decode must match the encoded rotation exactly (the packet carried this pose; the
			// correction is identity), and so must the driver's orientation (the decode composed with the
			// correction). Its position is the filter's output, checked through the relation below.
			xrt_pose fed_truth = truth_at(fed);
			check_pose_near("last_slam_pose (turn decode)", hmd->last_slam_pose, fed_truth, 2e-5, 1e-3);
			check_quat_near("hmd->pose (turn decode)", hmd->pose.orientation, fed_truth.orientation, 1e-3);
			// Continuous: consecutive decoded orientations differ by the per-record yaw (~0.5 deg), never
			// a double-cover flip — and they really are turning, not standing still.
			if (have_last) {
				double step = angle_between(last_decoded, hmd->last_slam_pose.orientation) * 180.0 / M_PI;
				CHECK(step < 1.0);
				CHECK(step > 0.05);
			}
			last_decoded = hmd->last_slam_pose.orientation;
			have_last = true;
		}

		if (k % kSlamEvery == 0 && t > 0.3) {
			// After a 0.3 s settle: the filter tracks the turn, reports the right angular velocity, and
			// predicts 20 ms ahead along the same arc. The filter's bounds carry its complementary-filter
			// and alpha-beta transients (file comment + report); with noiseless, mutually consistent
			// inputs the turn is exact, so these are conservative.
			xrt_pose truth = truth_at(k);
			xrt_space_relation rel;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &rel));
			check_pose_near("pose filter (turning)", rel.pose, truth, 0.008, 0.2);
			CHECK(rel.angular_velocity.y > 0.0); // left = positive about +y
			CHECK(fabs((double)rel.angular_velocity.y - (double)w_eff.y) < 0.01 * (double)w_eff.y + 1e-6);

			xrt_space_relation ahead;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k) + 20000000, &ahead));
			xrt_pose truth_ahead = {.orientation = yaw_q(omega_deg * (t + 0.02)),
			                        .position = head_point_about_neck(neck, omega_deg * (t + 0.02))};
			check_pose_near("filter prediction +20 ms (turning)", ahead.pose, truth_ahead, 0.010, 0.3);
		}
	}

	// The sign convention, stated outright: after turning ~30 deg LEFT the forward vector points left of
	// the start (negative x) and still mostly forward (negative z).
	double end_yaw = omega_deg * end_t;
	xrt_pose end_truth = {.orientation = yaw_q(end_yaw), .position = {0.0f, 0.0f, 0.0f}};
	xrt_vec3 fwd_in = {0.0f, 0.0f, -1.0f};
	xrt_vec3 fwd;
	math_quat_rotate_vec3(&end_truth.orientation, &fwd_in, &fwd);
	INFO("forward after " << end_yaw << " deg left: (" << fwd.x << ", " << fwd.y << ", " << fwd.z << ")");
	CHECK(fwd.x < -0.4);  // sin(30 deg) = 0.5: well to the left
	CHECK(fwd.z < -0.8);  // cos(30 deg) = 0.866: still mostly forward
	CHECK(fwd.y > -0.01); // and level
	CHECK(hmd->pose.orientation.w > 0.9); // cos(15 deg): a modest, continuous turn
}

TEST_CASE("psvr2 simulated headset: turning right is the mirror image")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	const double omega_deg = -quantised_yaw_rate(30.0); // right = negative about +y
	const xrt_vec3 w_eff = quantised_yaw_vec(-30.0);
	const xrt_vec3 neck = {0.0f, 1.6f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	auto truth_at = [&](int64_t g) -> xrt_pose {
		double t = (double)(clk.vts_us(g) - clk.vts_us(0)) * 1e-6;
		double yaw = omega_deg * t;
		return {.orientation = yaw_q(yaw), .position = head_point_about_neck(neck, yaw)};
	};

	Pump pump;
	const int64_t N = 2000;
	for (int64_t k = 0; k < N; k++) {
		double t = (double)(clk.vts_us(k) - clk.vts_us(0)) * 1e-6;
		int64_t fed = pump.feed(hmd, clk, k, truth_at(k), w_eff, a_grav, kStateTracked, 0, 1, false, false,
		                        k == N - 1);

		if (fed >= 0) {
			xrt_pose fed_truth = truth_at(fed);
			check_pose_near("last_slam_pose (right turn)", hmd->last_slam_pose, fed_truth, 2e-5, 1e-3);
			check_quat_near("hmd->pose (right turn)", hmd->pose.orientation, fed_truth.orientation, 1e-3);
		}
		if (k % kSlamEvery == 0 && t > 0.3) {
			xrt_pose truth = truth_at(k);
			xrt_space_relation rel;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &rel));
			CHECK(rel.angular_velocity.y < 0.0); // right = negative about +y
			xrt_space_relation ahead;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k) + 20000000, &ahead));
			xrt_pose truth_ahead = {.orientation = yaw_q(omega_deg * (t + 0.02)),
			                        .position = head_point_about_neck(neck, omega_deg * (t + 0.02))};
			check_pose_near("filter prediction +20 ms (right turn)", ahead.pose, truth_ahead, 0.010, 0.3);
		}
	}

	double end_yaw = omega_deg * (double)(clk.vts_us(N - 1) - clk.vts_us(0)) * 1e-6;
	xrt_pose end_truth = {.orientation = yaw_q(end_yaw), .position = {0.0f, 0.0f, 0.0f}};
	xrt_vec3 fwd_in = {0.0f, 0.0f, -1.0f};
	xrt_vec3 fwd;
	math_quat_rotate_vec3(&end_truth.orientation, &fwd_in, &fwd);
	INFO("forward after " << end_yaw << " deg right: (" << fwd.x << ", " << fwd.y << ", " << fwd.z << ")");
	CHECK(fwd.x > 0.4); // well to the right
	CHECK(fwd.z < -0.8);
}

TEST_CASE("psvr2 simulated headset: the filter predicts a steady translation ahead")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// A steady 0.15 m/s walk to the right (+x), no rotation: the specific force stays gravity (a steady
	// speed needs no push), so the accelerometer adds nothing and SLAM + the filter's velocity carry it.
	const xrt_vec3 v = {0.15f, 0.0f, 0.0f};
	const xrt_vec3 w_zero = {0.0f, 0.0f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	const xrt_vec3 p0 = {0.0f, 1.6f, 0.0f};
	auto truth_at = [&](int64_t g) -> xrt_pose {
		double t = (double)(clk.vts_us(g) - clk.vts_us(0)) * 1e-6;
		return {.orientation = {0.0f, 0.0f, 0.0f, 1.0f},
		        .position = m_vec3_add(p0, m_vec3_mul_scalar(v, (float)t))};
	};

	Pump pump;
	const int64_t N = 2000;
	for (int64_t k = 0; k < N; k++) {
		double t = (double)(clk.vts_us(k) - clk.vts_us(0)) * 1e-6;
		int64_t fed = pump.feed(hmd, clk, k, truth_at(k), w_zero, a_grav, kStateTracked, 0, 1, false, false,
		                        k == N - 1);

		if (fed >= 0) {
			check_pose_near("last_slam_pose (translation)", hmd->last_slam_pose, truth_at(fed), 2e-5, 1e-3);
		}
		if (k % kSlamEvery == 0 && t > 0.5) {
			// After a 0.5 s settle the filter's velocity has converged onto the walk: its output and its
			// 20 ms prediction land on the encoded line, and the reported velocity matches it. The bounds
			// carry the alpha-beta convergence and the blended corrections (report).
			xrt_pose truth = truth_at(k);
			xrt_space_relation rel;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &rel));
			check_pose_near("pose filter (walking)", rel.pose, truth, 0.015, 0.05);
			CHECK(fabs((double)rel.linear_velocity.x - (double)v.x) < 0.25 * (double)v.x);

			xrt_space_relation ahead;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k) + 20000000, &ahead));
			xrt_vec3 p_ahead = m_vec3_add(p0, m_vec3_mul_scalar(v, (float)(t + 0.02)));
			xrt_pose truth_ahead = {.orientation = {0.0f, 0.0f, 0.0f, 1.0f}, .position = p_ahead};
			check_pose_near("filter prediction +20 ms (walking)", ahead.pose, truth_ahead, 0.015, 0.05);
		}
	}
}

TEST_CASE("psvr2 simulated headset: the quaternion double cover stays continuous")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// The headset "does not appear to do any kind of continuity checking itself" (psvr2.c:1200-1202): the
	// same physical rotation can arrive as q or as -q. Here the packet sign alternates every record while
	// the head slowly yaws left; the driver must fold each one onto the previous and stay continuous.
	const double omega_deg = quantised_yaw_rate(10.0);
	const xrt_vec3 w_eff = quantised_yaw_vec(10.0);
	const xrt_vec3 neck = {0.0f, 1.6f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	auto truth_at = [&](int64_t g) -> xrt_pose {
		double t = (double)(clk.vts_us(g) - clk.vts_us(0)) * 1e-6;
		double yaw = omega_deg * t;
		return {.orientation = yaw_q(yaw), .position = head_point_about_neck(neck, yaw)};
	};

	Pump pump;
	const int64_t N = 1000;
	xrt_quat prev_decoded = {0.0f, 0.0f, 0.0f, 0.0f};
	bool have_prev = false;
	for (int64_t k = 0; k < N; k++) {
		bool negate = (k / kSlamEvery) % 2 == 1; // alternate the packet's quaternion branch
		int64_t fed = pump.feed(hmd, clk, k, truth_at(k), w_eff, a_grav, kStateTracked, 0, 1, false, negate,
		                        k == N - 1);

		if (fed >= 0) {
			// However the packet's sign came, the decoded orientation must land on the ground-truth
			// branch (the driver folds onto the previous one, and the previous one is the truth's branch)
			// and move by only the per-record yaw (~0.17 deg at 10 deg/s).
			xrt_pose fed_truth = truth_at(fed);
			double comp = quat_component_distance(hmd->last_slam_pose.orientation, fed_truth.orientation);
			INFO("record " << (fed / kSlamEvery) << ": component distance to ground truth " << comp);
			CHECK(comp < 1e-4);
			if (have_prev) {
				double step = angle_between(prev_decoded, hmd->last_slam_pose.orientation) * 180.0 / M_PI;
				CHECK(step < 0.5); // no double-cover jumps (a flip would show ~2x the yaw per step)
			}
			prev_decoded = hmd->last_slam_pose.orientation;
			have_prev = true;
		}
	}
}

TEST_CASE("psvr2 simulated headset: re-centering puts the first pose at the origin")
{
	banner();
	Headset hs(/*recenter=*/true); // PSVR2_RECENTER's default is on (psvr2.c:116)
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// The headset starts 10 deg yawed left and turns a further 30 deg left over 1 s. Re-centering must
	// put the first pose at the origin with its yaw taken out, and preserve the turn from there.
	const double omega_deg = quantised_yaw_rate(30.0);
	const xrt_vec3 w_eff = quantised_yaw_vec(30.0);
	const xrt_vec3 neck = {0.0f, 1.6f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	const double yaw0 = 10.0;
	const xrt_pose origin = {.orientation = {0.0f, 0.0f, 0.0f, 1.0f}, .position = {0.0f, 0.0f, 0.0f}};
	auto truth_at = [&](int64_t g) -> xrt_pose {
		double t = (double)(clk.vts_us(g) - clk.vts_us(0)) * 1e-6;
		double yaw = yaw0 + omega_deg * t;
		return {.orientation = yaw_q(yaw), .position = head_point_about_neck(neck, yaw)};
	};

	Pump pump;
	const int64_t N = 2000;
	xrt_quat first_orientation = {0.0f, 0.0f, 0.0f, 0.0f};
	bool have_first = false;
	for (int64_t k = 0; k < N; k++) {
		int64_t fed = pump.feed(hmd, clk, k, truth_at(k), w_eff, a_grav, kStateTracked, 0, 1, false, false,
		                        k == N - 1);
		if (fed < 0) {
			continue;
		}
		if (!have_first) {
			// The first pose defines the origin. It goes out through the decode path (the latch takes the
			// first record, the filter has nothing to say yet): position exactly zero, yaw taken out. The
			// head was purely yawed, so the re-centered orientation is exactly identity — up to float
			// rounding.
			check_pose_near("first re-centered pose", hmd->pose, origin, 1e-4, 0.01);
			first_orientation = hmd->pose.orientation;
			have_first = true;
		}
		else {
			// The turn is preserved relative to the first pose: omega * elapsed, same sign (the
			// re-centering is a constant transform, so relative angles are untouched). hmd->pose's
			// orientation is the re-centered decode, exact.
			double t = (double)(clk.vts_us(fed) - clk.vts_us(0)) * 1e-6;
			double rel_deg = omega_deg * t;
			double rel = angle_between(first_orientation, hmd->pose.orientation) * 180.0 / M_PI;
			INFO("re-centered relative turn: " << rel << " deg (encoded " << rel_deg << " deg)");
			CHECK(fabs(rel - rel_deg) < 0.05);
			// And the position (the filter's, in the re-centered space) stays on its bounded arc: at most
			// the 10 cm lever's chord over the 30 deg turn, plus float rounding — never more than 25 cm
			// from the origin.
			CHECK(pos_distance(hmd->pose.position, origin.position) < 0.25);
		}
	}
}

TEST_CASE("psvr2 simulated headset: the IMU axes and signs decode as the driver maps them")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// One SLAM record at identity initialises the filter; then pure rates on each body axis, one after
	// the other, in both signs. The driver's mapping (psvr2.c:528-534) is:
	//   gyro:  x = -g1*S, y = +g2*S, z = -g0*S      accel:  x = -a1*S, y = +a2*S, z = -a0*S
	// Each burst's decoded rate must equal the encoded Monado-frame rate exactly, and each burst must
	// integrate into exactly rate * duration about the encoded axis — the IMU path's own convention,
	// checked independently of the SLAM byte mapping.
	const xrt_pose identity = {.orientation = {0.0f, 0.0f, 0.0f, 1.0f}, .position = {0.0f, 1.6f, 0.0f}};
	const xrt_vec3 a_grav = gravity();
	uint8_t slam_buf[USB_SLAM_XFER_SIZE];
	SlamFields f = {};
	f.vts_us = clk.vts_field(0);
	memcpy(f.state, kStateTracked, 4);
	f.six_dof = 1;
	encode_slam_pos(identity.position, f.pos);
	encode_slam_orient(identity.orientation, f.orient);
	make_slam(slam_buf, f);
	feed_slam(hmd, slam_buf);

	struct burst
	{
		xrt_vec3 rate;
		const char *name;
	} bursts[] = {{{(float)DEG_TO_RAD(90.0), 0.0f, 0.0f}, "+x (pitch up)"},
	             {{0.0f, (float)DEG_TO_RAD(90.0), 0.0f}, "+y (yaw left)"},
	             {{0.0f, 0.0f, (float)DEG_TO_RAD(90.0)}, "+z (roll)"},
	             {{-(float)DEG_TO_RAD(90.0), 0.0f, 0.0f}, "-x"},
	             {{0.0f, -(float)DEG_TO_RAD(90.0), 0.0f}, "-y (yaw right)"},
	             {{0.0f, 0.0f, -(float)DEG_TO_RAD(90.0)}, "-z"}};

	int64_t k = 1; // sample 0 was the SLAM record's
	for (const auto &b : bursts) {
		int16_t g_raw[3], a_raw[3];
		encode_gyro(b.rate, g_raw);
		xrt_vec3 w_eff = decode_gyro(g_raw); // the quantised rate the packets carry
		encode_accel(a_grav, a_raw);
		xrt_vec3 a_eff = decode_accel(a_raw);

		// The "before" query sits exactly on the filter's state time (the sample before the burst was
		// the last pushed), so no extrapolation muddies it.
		int64_t k_start = k;
		xrt_space_relation rel_before;
		REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k_start - 1), &rel_before));

		for (int j = 0; j < 200; j++, k++) { // 100 ms per burst
			uint8_t status_buf[sizeof(struct status_record_hdr) + sizeof(struct imu_usb_record)];
			ImuFields imu_rec = {.vts_us = clk.vts_field(k),
			                     .accel = {a_raw[0], a_raw[1], a_raw[2]},
			                     .gyro = {g_raw[0], g_raw[1], g_raw[2]},
			                     .imu_ts = clk.imu_ts_field(k),
			                     .dp_frame = 0,
			                     .dp_line = 0};
			int len = make_status(status_buf, 2, 1, 0, 65, &imu_rec, 1);
			feed_status(hmd, status_buf, len, clk.host_ns(k));

			// The decoded body-frame rate must equal the encoded one, exactly (float mapping).
			CHECK(hmd->last_gyro.x == w_eff.x);
			CHECK(hmd->last_gyro.y == w_eff.y);
			CHECK(hmd->last_gyro.z == w_eff.z);
			CHECK(hmd->last_accel.x == a_eff.x);
			CHECK(hmd->last_accel.y == a_eff.y);
			CHECK(hmd->last_accel.z == a_eff.z);
		}

		// The filter integrated the burst: the orientation turned by exactly rate * 100 ms about the
		// encoded axis (constant-rate integration is exact). The "after" query sits on the burst's last
		// sample's time, again with no extrapolation.
		int64_t k_end = k - 1;
		xrt_space_relation rel;
		REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k_end), &rel));
		double turned = angle_between(rel_before.pose.orientation, rel.pose.orientation) * 180.0 / M_PI;
		double expected = RAD_TO_DEG(m_vec3_len(w_eff)) * 0.1;
		INFO("burst " << b.name << ": turned " << turned << " deg (expected " << expected << " deg)");
		CHECK(fabs(turned - expected) < 0.05);
		if (fabs(w_eff.y) > 0.0) {
			// The yaw sign, outright: a left burst's world-frame angular velocity is positive about +y,
			// a right burst's negative (the reported rate is R * gyro, whose y stays > 0.9 * rate here).
			CHECK(rel.angular_velocity.y * (w_eff.y > 0.0 ? 1.0 : -1.0) > 0.9 * fabs((double)w_eff.y));
		}
	}
}

/*
 * Case (c): lost tracking — four flavours, all through the driver's own decode.
 */

TEST_CASE("psvr2 simulated headset: lost tracking — untracked state and garbage positions are held out")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// 0.5 s tracked and still, then 1 s of records whose state says "not tracking" and whose positions
	// are the headset's sliding guesses (jumps of half a metre), then tracking is back (restarts 0 -> 1).
	const xrt_vec3 p0 = {0.03f, 1.60f, -0.10f};
	const xrt_quat q_ident = {0.0f, 0.0f, 0.0f, 1.0f};
	const xrt_vec3 w_zero = {0.0f, 0.0f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	const int64_t k_lost = 1000, k_back = 3000;

	Pump pump;
	const int64_t N = 3600;
	for (int64_t k = 0; k < N; k++) {
		bool lost_phase = k >= k_lost && k < k_back;
		const uint8_t *state = lost_phase ? kStateLost : kStateTracked;
		uint8_t restarts = k >= k_back ? 1 : 0;
		// The still phases carry the sensor wiggle (a byte-identical still position would trip the stuck
		// detector by design); the lost phase's garbage jumps are the point of the case.
		xrt_pose truth = {.orientation = q_ident, .position = still_position(p0, k)};
		int64_t fed = pump.feed(hmd, clk, k, truth, w_zero, a_grav, state, restarts, 1, lost_phase, false,
		                        k == N - 1);

		if (fed >= 0 && fed >= k_lost && fed < k_back) {
			// While the headset is not tracking, its positions must never reach the output: the pose
			// holds the last tracked one (the latch refuses, the filter holds).
			CHECK(pos_distance(hmd->pose.position, p0) < 0.001);
		}
	}

	// The watch counted the untracked records ...
	CHECK(hmd->slam_watch.not_tracking > 0);
	CHECK(hmd->slam_watch.poses > 0);
	// ... the latch re-anchored exactly once on the restart (the first tracked record after a long gap
	// only re-anchors together with the next one: two tracked records at most 80 ms apart,
	// psvr2_slam_watch.h:130) ...
	CHECK(hmd->slam_latch.latches == 1);
	// ... the position is back and was never lost for good ...
	CHECK(hmd->position_lost == false);
	// ... and it continued from where the head is: no jump at the handover (the head never moved).
	INFO("recovered pose " << pos_distance(hmd->pose.position, p0) << " m from the pre-loss position");
	CHECK(pos_distance(hmd->pose.position, p0) < 0.001);

	// The relation history — what the device path serves — carries the held pose, not the garbage.
	int64_t hist_ts;
	xrt_space_relation latest;
	REQUIRE(m_relation_history_get_latest(hmd->slam_relation_history, &hist_ts, &latest));
	INFO("relation history pose " << pos_distance(latest.pose.position, p0)
	                              << " m from the pre-loss position");
	CHECK(pos_distance(latest.pose.position, p0) < 0.001);
}

TEST_CASE("psvr2 simulated headset: lost tracking — untracked state flags position_lost on time")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// The timing of the lost flag on its own: tracked and still (last usable position at the record
	// k=990), then untracked records with the IMU still arriving, so position_lost_locked keeps being
	// asked. The filter coasts up to its 100 ms max_extrapolation, then the position is lost.
	const xrt_vec3 p0 = {0.0f, 1.6f, 0.0f};
	const xrt_quat q_ident = {0.0f, 0.0f, 0.0f, 1.0f};
	const xrt_vec3 w_zero = {0.0f, 0.0f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	const int64_t k_lost = 1000;

	Pump pump;
	const int64_t N = 1400;
	for (int64_t k = 0; k < N; k++) {
		bool lost_phase = k >= k_lost;
		const uint8_t *state = lost_phase ? kStateLost : kStateTracked;
		xrt_pose truth = {.orientation = q_ident, .position = still_position(p0, k)};
		pump.feed(hmd, clk, k, truth, w_zero, a_grav, state, 0, 1, lost_phase, false, k == N - 1);
		if (k == k_lost + 100) {
			// Past the last usable position but well inside the coast: still not lost.
			CHECK(hmd->position_lost == false);
		}
		if (k == k_lost + 300) {
			// Past the 100 ms max_extrapolation: lost, and the filter's relation says so.
			CHECK(hmd->position_lost == true);
			xrt_space_relation rel;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &rel));
			CHECK_FALSE(rel.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
		}
	}
}

TEST_CASE("psvr2 simulated headset: lost tracking — the stream stops, rotation only")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// 0.5 s tracked and still; then the SLAM stream STOPS entirely (no more records at all) while the
	// IMU keeps turning the head at ~15 deg/s. The driver must report position lost, hold the position
	// (its best estimate: the neck-pivot model — "rotation only until it's back", the message of
	// position_lost_locked), and keep the orientation live.
	const xrt_vec3 p0 = {0.03f, 1.60f, -0.10f};
	const xrt_quat q_ident = {0.0f, 0.0f, 0.0f, 1.0f};
	const double omega_deg = quantised_yaw_rate(15.0);
	const xrt_vec3 w_eff = quantised_yaw_vec(15.0);
	const xrt_vec3 w_zero = {0.0f, 0.0f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	const int64_t k_stop = 1000;
	// The last SLAM record before the stop is on the 33-sample grid: k = 990 (delivered ~8 ms later,
	// still before the turn has gone far). The filter's position coast ends 100 ms (200 samples) after
	// the record's own timestamp: the accelerometer path zeroes its velocity at the first sample past
	// that (psvr2_pose_filter.c:397), k = 1191 — the pivot is held from there on.
	const int64_t k_last_slam = 990;
	const int64_t k_coast = k_last_slam + 201;

	Pump pump;
	const int64_t N = 2000;
	for (int64_t k = 0; k < N; k++) {
		if (k >= k_stop) {
			pump.next_grid = INT64_MAX; // the SLAM stream is gone (records in flight still arrive)
		}
		// Still (with the sensor wiggle) until the stop; after it the head turns (no SLAM to carry it).
		xrt_pose truth = {.orientation = q_ident, .position = still_position(p0, k)};
		pump.feed(hmd, clk, k, truth, k >= k_stop ? w_eff : w_zero, a_grav, kStateTracked, 0, 1, false,
		          false, k == N - 1);

		if (k == 1100) {
			// Before the coast ends the output holds the last head point: the pivot's drift under the
			// turn cancels the lever's turn exactly (the accelerometer sees only gravity, so the
			// IMU-propagated velocity is zero — the pivot model, psvr2_pose_filter.c:424-430).
			xrt_space_relation r;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &r));
			INFO("held-position (pre-coast) at k=1100: " << pos_distance(r.pose.position, p0) * 1000.0
			                                             << " mm off");
			CHECK(pos_distance(r.pose.position, p0) < 0.003);
		}
	}

	// Position lost (the last usable position was ~500 ms ago).
	CHECK(hmd->position_lost == true);

	// The driver's pose state is frozen at the last decoded SLAM pose (no records, no updates): exactly
	// the position the k=990 record carried, wiggle and all.
	CHECK(pos_distance(hmd->pose.position, still_position(p0, k_last_slam)) < 1e-5);

	// The orientation is live: the filter integrated the gyro the whole time — exactly rate * elapsed
	// about +y (constant-rate integration is exact; the half-sample at the turn's start is < 0.01 deg).
	double t_stop = (double)(clk.vts_us(k_stop) - clk.vts_us(0)) * 1e-6;
	double t_end = (double)(clk.vts_us(N - 1) - clk.vts_us(0)) * 1e-6;
	xrt_space_relation rel;
	REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(N - 1), &rel));
	double turned = angle_between(rel.pose.orientation, yaw_q(0.0)) * 180.0 / M_PI;
	double expected = omega_deg * (t_end - t_stop);
	INFO("rotation-only: turned " << turned << " deg in " << (t_end - t_stop) << " s (expected " << expected
	                              << " deg at " << omega_deg << " deg/s)");
	CHECK(fabs(turned - expected) < 0.1);
	CHECK(rel.angular_velocity.y > 0.0);
	CHECK_FALSE(rel.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT);

	// The held position is the neck-pivot model, exactly: after the coast ends the pivot froze at
	// p0 - R(t_coast) * pivot_offset, and the output is that plus the lever at the current orientation —
	// the head point swings on its arc while "lost". (Before the coast ends — checked above at k=1100 —
	// the output stays at the last head point.) 3 mm covers the float rounding of the exact
	// cancellation and the one-sample lag at the turn's start (it is exact to ~1e-5 m in principle).
	xrt_vec3 offset = pivot_offset(); // named: C++ will not take the address of a temporary
	xrt_quat r_coast = yaw_q(omega_deg * (double)(clk.vts_us(k_coast) - clk.vts_us(k_stop)) * 1e-6);
	xrt_vec3 lever_coast;
	math_quat_rotate_vec3(&r_coast, &offset, &lever_coast);
	xrt_vec3 pivot_held = m_vec3_sub(p0, lever_coast);
	for (int64_t k : {1500, 1999}) {
		double t = (double)(clk.vts_us(k) - clk.vts_us(0)) * 1e-6;
		xrt_space_relation r;
		REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &r));
		xrt_quat rt = yaw_q(omega_deg * (t - t_stop));
		xrt_vec3 lever;
		math_quat_rotate_vec3(&rt, &offset, &lever);
		xrt_vec3 want = m_vec3_add(pivot_held, lever);
		INFO("held-position model at k=" << k << ": " << pos_distance(r.pose.position, want) * 1000.0
	                                     << " mm off");
		CHECK(pos_distance(r.pose.position, want) < 0.003);
	}
}

TEST_CASE("psvr2 simulated headset: lost tracking — a frozen position is detected as stuck")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// 0.5 s tracked and still at p0; then the headset CLAIMS it is still tracking (state 3 0 0 0) but
	// its position stands still at a wrong place 30 cm away, byte for byte, for 0.5 s. The stuck
	// detector (PSVR2_SLAM_STUCK_COUNT identical positions, psvr2_slam_watch.h:27) must catch it, flag
	// position lost, hold the pose (no runaway), and re-anchor cleanly when tracking really comes back
	// (restarts 0 -> 1). The still and recovery phases carry the sensor wiggle — a real still head's
	// position is never byte-identical for long — so the frozen phase is the only stuck event.
	const xrt_vec3 p0 = {0.0f, 1.6f, 0.0f};
	const xrt_vec3 p_frozen = {0.3f, 1.6f, 0.0f};
	const xrt_quat q_ident = {0.0f, 0.0f, 0.0f, 1.0f};
	const xrt_vec3 w_zero = {0.0f, 0.0f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	const int64_t k_frozen = 1000, k_back = 2000;

	Pump pump;
	const int64_t N = 2400;
	for (int64_t k = 0; k < N; k++) {
		xrt_pose truth;
		const uint8_t *state = kStateTracked; // it CLAIMS to track throughout
		uint8_t restarts = 0;
		if (k >= k_frozen && k < k_back) {
			// Standing still at the wrong place: every record byte-identical — the pathology.
			truth = {.orientation = q_ident, .position = p_frozen};
		}
		else {
			truth = {.orientation = q_ident, .position = still_position(p0, k)};
			if (k >= k_back) {
				restarts = 1; // back to the real place, with a tracking restart
			}
		}
		pump.feed(hmd, clk, k, truth, w_zero, a_grav, state, restarts, 1, false, false, k == N - 1);

		if (k == 1500) {
			// Mid-frozen-phase: the stuck records are refused (the first ones were still taken — a
			// still head legitimately repeats its position for a few records), the position is lost.
			CHECK(hmd->position_lost == true);
			xrt_space_relation r;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &r));
			CHECK_FALSE(r.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
		}
	}

	// The stuck detector saw the repeated position ...
	CHECK(hmd->slam_watch.stuck_poses > 0);
	// ... the pose got to the frozen place through the records taken before the detector fired (a lone
	// still position is indistinguishable from a frozen tracker for a few records), and never ran away
	// after: it held there while lost.
	INFO("pose " << pos_distance(hmd->pose.position, p_frozen) << " m from the frozen position");
	// ... and on the real restart the latch re-anchored exactly once, continuing from where the head
	// is — no jump — and the position is tracked again.
	CHECK(hmd->slam_latch.latches == 1);
	CHECK(hmd->position_lost == false);
	INFO("recovered pose " << pos_distance(hmd->pose.position, p_frozen)
	                       << " m from the frozen position (re-anchored, not jumped)");
	CHECK(pos_distance(hmd->pose.position, p_frozen) < 0.002);
}

/*
 * Case (d): clock wrap.
 */

TEST_CASE("psvr2 simulated headset: clock wrap — the u32 VTS across both streams")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	// Start 1 s before the u32 VTS counter wraps (2^32 us = 4295 s after power-on — a real headset that
	// has been up for over an hour crosses it; the IMU stream crosses its own u16 counter every 65 ms).
	const int64_t vts0 = (int64_t)UINT32_MAX + 1 - 1000000;
	Clock clk{.vts_us0 = vts0, .imu_ts0 = 60000, .host_off_ns = 1234567890123};

	// A slow 10 deg/s yaw so the poses on both sides of the wrap differ measurably.
	const double omega_deg = quantised_yaw_rate(10.0);
	const xrt_vec3 w_eff = quantised_yaw_vec(10.0);
	const xrt_vec3 neck = {0.0f, 1.6f, 0.0f};
	const xrt_vec3 a_grav = gravity();
	auto truth_at = [&](int64_t g) -> xrt_pose {
		double t = (double)(clk.vts_us(g) - clk.vts_us(0)) * 1e-6;
		double yaw = omega_deg * t;
		return {.orientation = yaw_q(yaw), .position = head_point_about_neck(neck, yaw)};
	};

	Pump pump;
	const int64_t N = 4400; // 2.2 s: the wrap lands at sample 2000, well inside
	for (int64_t k = 0; k < N; k++) {
		double t = (double)(clk.vts_us(k) - clk.vts_us(0)) * 1e-6;
		double yaw = omega_deg * t;
		int64_t fed = pump.feed(hmd, clk, k, truth_at(k), w_eff, a_grav, kStateTracked, 0, 1, false, false,
		                        k == N - 1);

		if (fed >= 0) {
			// Every record decodes correctly on both sides of the wrap: the raw decode and the driver's
			// orientation exact (the timestamp accumulation is what the wrap attacks; the pose decode
			// rides on it).
			xrt_pose fed_truth = truth_at(fed);
			check_pose_near("wrap: last_slam_pose across the u32 wrap", hmd->last_slam_pose, fed_truth, 2e-5,
			                1e-3);
			check_quat_near("wrap: hmd->pose across the u32 wrap", hmd->pose.orientation,
			                fed_truth.orientation, 1e-3);
		}
		if (k >= 1900 && k <= 2400 && k % 330 == 0) {
			// The filter's timeline stays coherent across the wrap (k=1980 before it, k=2310 after):
			// its orientation tracks the yaw.
			xrt_space_relation r;
			REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &r));
			xrt_pose want = {.orientation = yaw_q(yaw), .position = head_point_about_neck(neck, yaw)};
			check_pose_near("wrap: filter across the u32 wrap", r.pose, want, 0.010, 0.5);
		}
	}

	// The accumulations are exact against the independent int64 clock — the u32 field deltas wrapped
	// correctly (the wrap is at sample 2000; the u16 IMU counter wrapped ~34 times besides).
	int64_t expect_imu_vts_ns = (int64_t)clk.vts_field(0) * 1000 + (clk.vts_us(N - 1) - clk.vts_us(0)) * 1000;
	CHECK(hmd->last_imu_vts_ns == expect_imu_vts_ns);
	int64_t expect_imu_ns =
	    (int64_t)clk.imu_ts_field(0) * 1000 + (clk.imu_ts_abs(N - 1) - clk.imu_ts_abs(0)) * 1000;
	CHECK(hmd->last_imu_ns == expect_imu_ns);
	int64_t last_slam_k = (N - 1) / kSlamEvery * kSlamEvery;
	// The last grid record may still be in flight when the stream ends; the accumulation is over what
	// was delivered.
	while (last_slam_k >= 0 && last_slam_k + kSlamLatencySamples > N - 1) {
		last_slam_k -= kSlamEvery;
	}
	int64_t expect_slam_vts_ns =
	    (int64_t)clk.vts_field(0) * 1000 + (clk.vts_us(last_slam_k) - clk.vts_us(0)) * 1000;
	CHECK(hmd->last_slam_vts_ns == expect_slam_vts_ns);

	// The VTS->host estimate never moved (constant offset), and the watch saw no glitch gap: a wrap
	// mistake would show up as a huge or negative inter-record gap in the accumulated clock.
	CHECK(hmd->hw2mono_vts == clk.host_off_ns);
	CHECK(hmd->slam_watch.longest_gap > 0);
	CHECK(hmd->slam_watch.longest_gap < 20 * 1000 * 1000); // < 20 ms, the grid is 16.5 ms
	CHECK(pump.delivered > 0);
}

TEST_CASE("psvr2 simulated headset: clock wrap — the u16 IMU timestamp and shared-VTS spacing")
{
	banner();
	Headset hs;
	struct psvr2_hmd *hmd = hs.hmd;
	// The u16 IMU timestamp starts near its wrap (65000 of 65536): the first burst crosses it within
	// milliseconds, like every 65 ms of real operation.
	Clock clk{.vts_us0 = 1000000, .imu_ts0 = 65000, .host_off_ns = 1234567890123};

	// One SLAM record at identity, then four IMU samples that SHARE one VTS field — the real headset's
	// VTS advances about once per millisecond while the IMU runs at 2 kHz, so two samples share each
	// VTS (psvr2_imu_time.h). The driver must space them 500 us apart anyway (psvr2_imu_time_fix), or
	// the filter would drop every second sample. The gyro is a fast 180 deg/s left yaw so the spacing
	// shows up as a measurable turn.
	const xrt_pose identity = {.orientation = {0.0f, 0.0f, 0.0f, 1.0f}, .position = {0.0f, 1.6f, 0.0f}};
	const double omega_deg = quantised_yaw_rate(180.0);
	const xrt_vec3 w_eff = quantised_yaw_vec(180.0);
	const xrt_vec3 a_grav = gravity();

	uint8_t slam_buf[USB_SLAM_XFER_SIZE];
	SlamFields f = {};
	f.vts_us = clk.vts_field(0);
	memcpy(f.state, kStateTracked, 4);
	f.six_dof = 1;
	encode_slam_pos(identity.position, f.pos);
	encode_slam_orient(identity.orientation, f.orient);
	make_slam(slam_buf, f);
	feed_slam(hmd, slam_buf);

	// Four samples, one shared VTS field, u16 timestamps crossing the wrap between samples 1 and 2.
	uint8_t status_buf[sizeof(struct status_record_hdr) + 4 * sizeof(struct imu_usb_record)];
	ImuFields recs[4];
	int16_t g_raw[3], a_raw[3];
	encode_gyro(w_eff, g_raw);
	encode_accel(a_grav, a_raw);
	for (int j = 0; j < 4; j++) {
		recs[j] = {.vts_us = clk.vts_field(0), // SHARED: all four carry the same VTS field
		           .accel = {a_raw[0], a_raw[1], a_raw[2]},
		           .gyro = {g_raw[0], g_raw[1], g_raw[2]},
		           .imu_ts = clk.imu_ts_field(j), // 65000, 65500, then the u16 crosses 65536 here
		           .dp_frame = 0,
		           .dp_line = 0};
	}
	int len = make_status(status_buf, 2, 1, 0, 65, recs, 4);
	// The report arrives at the last sample's host time; the driver back-dates each record from it.
	feed_status(hmd, status_buf, len, clk.host_ns(3));

	// The u16 accumulation is exact across the wrap inside the burst.
	int64_t expect_imu_ns =
	    (int64_t)clk.imu_ts_field(0) * 1000 + (clk.imu_ts_abs(3) - clk.imu_ts_abs(0)) * 1000;
	CHECK(hmd->last_imu_ns == expect_imu_ns);

	// The shared-VTS spacing: the filter integrated the samples after the SLAM snap (1.5 ms of turn at
	// 180 deg/s = 0.27 deg). Without psvr2_imu_time_fix, samples 2-4 would carry the first sample's
	// timestamp and be dropped ("Older than the state"), leaving ~0 deg — the bounds tell the two
	// outcomes apart.
	xrt_space_relation rel;
	REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(0) + 1500000, &rel));
	double turned = angle_between(rel.pose.orientation, identity.orientation) * 180.0 / M_PI;
	double expected = omega_deg * 0.0015;
	INFO("shared-VTS burst: turned " << turned << " deg (expected " << expected
	                                 << " deg for 1.5 ms at " << omega_deg << " deg/s; ~0 if dropped)");
	CHECK(turned > expected * 0.8); // the shared-VTS samples integrated
	CHECK(turned < expected * 1.2);
	CHECK(turned > 0.2);            // and clearly not the dropped-samples outcome (~0 deg)
}

TEST_CASE("psvr2 motion samples' clock check: the wrap, pauses, wrong time stamps")
{
	// From 1 s before the 32-bit wrap: every sample at the time it is made, two on each millisecond.
	struct psvr2_imu_clock_check c = {};
	const uint32_t start = 0u - 1000000u;
	auto push = [&](int64_t sample, uint32_t wrong_us = 0, int64_t late_ns = 0) {
		return psvr2_imu_clock_push(&c, start + (uint32_t)(sample / 2 * 1000) + wrong_us, 7000000000 + sample * 500000 + late_ns);
	};
	const int64_t minute = 60 * 2000;
	int64_t k = 0;
	auto good = [&](int64_t count) {
		int64_t bad = 0;
		for (const int64_t end = k + count; k < end; k++) {
			bad += push(k) != PSVR2_IMU_CLOCK_OK ? 1 : 0;
		}
		return bad == 0;
	};

	REQUIRE(good(4000)); // across the wrap
	for (int64_t pause : {minute / 60, 10 * minute, 40 * minute, 100 * minute}) {
		k += pause;
		REQUIRE(good(100));
	}

	// One wrong time stamp, and a short run that agrees with itself: left out, and the next good one is taken.
	for (uint32_t wrong : {0u - 600000000u, 600000000u, 3000000000u, 0u - 5000u}) {
		REQUIRE(push(k++, wrong) == PSVR2_IMU_CLOCK_WRONG);
		REQUIRE(good(1));
		for (int i = 0; i < PSVR2_IMU_CLOCK_NEW_COUNT - 1; i++, k++) {
			if (wrong != 0u - 5000u) {
				REQUIRE(push(k, wrong) == PSVR2_IMU_CLOCK_WRONG);
			}
		}
		REQUIRE(good(100));
	}

	// A little ahead is taken, and what is behind it left out until the time has caught up.
	REQUIRE(push(k++, 15000) == PSVR2_IMU_CLOCK_OK);
	for (int i = 0; i < 40; i++, k++) {
		REQUIRE(push(k) != PSVR2_IMU_CLOCK_NEW);
	}
	REQUIRE(good(100));

	// The Mac was busy for 2 s: the samples that waited come late, one after the other, and then on time again.
	for (int i = 0; i < 100; i++, k++) {
		REQUIRE(push(k, 0, 2000000000) == PSVR2_IMU_CLOCK_OK);
	}
	REQUIRE(good(100));

	// The headset's clock starts again: taken as the new one after 50 ms.
	const uint32_t other = 0u - 123456789u;
	for (int i = 1; i < PSVR2_IMU_CLOCK_NEW_COUNT; i++, k++) {
		REQUIRE(push(k, other) == PSVR2_IMU_CLOCK_WRONG);
	}
	REQUIRE(push(k++, other) == PSVR2_IMU_CLOCK_NEW);
	REQUIRE(push(k++, other) == PSVR2_IMU_CLOCK_OK);
}

TEST_CASE("psvr2 simulated headset: a SLAM record with a wrong time stamp doesn't hold back the turning")
{
	for (const int64_t wrong_us : {(int64_t)600000000, (int64_t)-600000000}) {
		CAPTURE(wrong_us);
		Headset hs;
		struct psvr2_hmd *hmd = hs.hmd;
		Clock clk{.vts_us0 = 1000000000, .imu_ts0 = 60000, .host_off_ns = 1234567890123};
		const xrt_vec3 p0 = {0.03f, 1.60f, -0.10f};
		const xrt_quat still = {0, 0, 0, 1};
		const double omega = quantised_yaw_rate(30.0);
		const xrt_vec3 turning = quantised_yaw_vec(30.0), none = {0, 0, 0}, g = gravity();
		Pump pump;
		const int64_t count = 8000, start = 2000;
		for (int64_t k = 0; k < count; k++) {
			const double t = k < start ? 0 : (double)(clk.vts_us(k) - clk.vts_us(start)) * 1e-6;
			const xrt_pose truth = {.orientation = k < start ? still : yaw_q(omega * t), .position = still_position(p0, k)};
			if (k == 1500) {
				SlamFields f = {};
				f.vts_us = clk.vts_field(k) + (uint32_t)wrong_us;
				memcpy(f.state, kStateTracked, sizeof(f.state));
				f.six_dof = 1;
				encode_slam_pos(p0, f.pos);
				encode_slam_orient(still, f.orient);
				uint8_t b[USB_SLAM_XFER_SIZE];
				make_slam(b, f);
				feed_slam(hmd, b);
			}
			pump.feed(hmd, clk, k, truth, k < start ? none : turning, g, kStateTracked, 0, 1, false, false, k == count - 1);
			if (k == count - 1) {
				xrt_space_relation r = {};
				REQUIRE(psvr2_pose_filter_get(&hmd->pose_filter, clk.vts_ns(k), &r));
				CHECK(angle_between(r.pose.orientation, truth.orientation) * 180 / M_PI < 0.5);
				CHECK_FALSE(hmd->position_lost);
			}
		}
	}
}

TEST_CASE("psvr2 SLAM records' time check: one ahead is left out, a stream that goes on alone isn't")
{
	struct psvr2_slam_time_check c = {};
	CHECK(psvr2_slam_time_usable(&c, 5000, 13000));
	CHECK(psvr2_slam_time_usable(&c, 4000, UINT32_MAX - 4000)); // across the wrap
	CHECK_FALSE(psvr2_slam_time_usable(&c, 600000000, 13000));
	CHECK(psvr2_slam_time_usable(&c, 21000, 29000));
	int left_out = 0;
	for (uint32_t i = 0; i < 60; i++) {
		left_out += psvr2_slam_time_usable(&c, 2000000 + i * 16667, 29000) ? 0 : 1;
	}
	CHECK(left_out == PSVR2_SLAM_AHEAD_COUNT - 1);
}
