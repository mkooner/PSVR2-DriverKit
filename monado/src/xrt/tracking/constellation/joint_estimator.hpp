// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  One motion model per device, carried by its IMU and corrected by the LEDs of every camera together.
 * @ingroup constellation
 *
 * The per-camera tracker has every picture prove a pose by itself, from enough LEDs in one camera. Here the IMU carries
 * the device's position, velocity and rotation (with their uncertainty) from exposure to exposure, and all cameras'
 * blobs of an exposure are one measurement. Where the prediction doesn't explain them, positions that put two expected
 * LEDs on two blobs are tried, at the predicted rotation. Each is scored by its likelihood (an expected LED has a blob
 * near it, or was missed; a blob can be something else) and one is taken when it is clearly better than "the device
 * isn't seen" and than the next different one. What "clearly" takes grows with the space searched, since a few LEDs fit
 * somewhere by chance. There are no LED counts.
 *
 * State errors: position, velocity, rotation (device frame), gyro bias, accelerometer bias, and the camera clock's
 * shift against the IMU's. OpenXR axes throughout.
 *
 * Replays through the tracker (2026-12-13): lights hidden 0.4 to 2 s, then all, 4, 3 or 2 per camera, returns over 0.3 s
 * late 43 -> 3 of 696 against the per-camera tracker; three sessions of fast swings close to the headset, 53 to 65 ->
 * 70 to 81 % of the time tracked.
 */
#pragma once

#include "xrt/xrt_defines.h"

#include <Eigen/Dense>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

namespace xrt::tracking::constellation::joint {

using Eigen::Matrix;
using Eigen::Matrix3d;
using Eigen::MatrixXd;
using Eigen::Quaterniond;
using Eigen::Vector3d;
using Eigen::VectorXd;

struct Led
{
	Vector3d position, normal;
};

//! One camera's view of an exposure: its pose and the unit rays to its blobs, in its own frame.
struct View
{
	Vector3d p;
	Matrix3d R;
	std::vector<Vector3d> rays;
	std::vector<bool> used; //!< Taken by a device (or never to be used).
};

struct Match
{
	int view, blob, led;
};

struct Result
{
	Vector3d position;
	Quaterniond orientation;
	std::vector<Match> matches;
	int expected = 0;
	//! True when this is a degraded one-LED bearing correction (find()), not a full optical pose.
	bool degraded = false;
};

// Blob positions are good to this much of the picture (px at the centre), and the LEDs to this much on the device.
constexpr double kFocalPx = 381.0;
constexpr double kBlobSigma = 0.45 / kFocalPx;
constexpr double kLedSigmaM = 0.0008;
/*!
 * How far off the optical axis a camera sees (deg). Up to kFovDeg an LED facing it shows nearly always; out to kRimDeg
 * less and less often, by the rings below: three recordings with the pose known, LEDs on a blob at 60-74 deg 93-98%,
 * 74-78 74%, 78-82 50%, 82-86 32%, past 86 1%, just as well placed as further in. Until 2026-12-17 LEDs past 78 deg
 * weren't looked for, so a controller at the edge of the view had LEDs in the picture and was lost.
 *
 * With only a controller's blobs past 72 deg left in those recordings, right within 3 cm: 4 to 6 blobs 62.6 -> 88.8% of
 * the pictures, 2 or 3 38.0 -> 66.2%; over 5 cm off 0.19 -> 0 and 0.05 -> 0%.
 */
constexpr double kFovDeg = 78.0, kRimDeg = 86.0;
//! Cosine of how far from its normal an LED is seen.
constexpr double kLedConeCos = 0.2079; // 78 deg
//! log-likelihood of not seeing an expected LED, the chance to see it, other blobs per steradian.
constexpr double kMissCost = 1.2, kSeenChance = 0.75, kClutterPerSr = 3.3;

//! The chance to see an LED that far off the axis (deg), and what it costs not to.
struct RimRing
{
	double to_deg, seen, miss;
};
constexpr RimRing kRings[] = {{kFovDeg, kSeenChance, kMissCost}, {82.0, 0.5, 0.6}, {kRimDeg, 0.32, 0.33}};
//! Stray-light count (score()): fewer unexplained blobs than this in the outline aren't a group of stray lights.
constexpr int kStrayMinBlobs = 3;
//! Blobs this close (m) to another device's position are its LEDs, not stray lights.
constexpr double kOtherDeviceM = 0.12;
/*!
 * Agreement over pictures (agree_enabled, off): a pose turned down for too little evidence in one exposure is taken once it
 * has agreed with the carried state in kAgreePictures exposures in a row, with enough evidence between them, while it moved
 * with the device: kAgreeMovedM at least, and kAgreeRatio times what its offset from the state changed. A wrong match on
 * fixed lights stays behind when the hand moves. Between exposures (kAgreeGapNs at most) the offset may change by
 * kAgreeStepM and kAgreeStepPerM of the way moved; never with stray lights in the outline, with the next pose too close, or
 * after kAgreeMaxLostS.
 *
 * Replays of five recordings (2026-12-13 and 12-18): 22 of 135 such exposures found on the fast one, 13 of 457 on the calm
 * ones, losses over 0.3 s 88 -> 85, none worse. With LEDs taken away, right within 3 cm: 2 LEDs in one camera 46.7 -> 56.2%,
 * in two 31.9 -> 35.8, 3 LEDs 75.0 -> 77.1 and 64.0 -> 68.0. Over 5 cm off in all of those tests 654 -> 646 exposures, but
 * more with 2 LEDs in two cameras (38 -> 52) and 4 in one (3 -> 6): off for that. Not headset-tested.
 */
constexpr int kAgreePictures = 2, kAgreeMaxPictures = 12;
constexpr double kAgreeMovedM = 0.005, kAgreeRatio = 3.0, kAgreeStepM = 0.005, kAgreeStepPerM = 0.3, kAgreeMaxLostS = 1.2;
constexpr int64_t kAgreeGapNs = 60 * 1000 * 1000;
//! Degraded one-LED tracking: the carried prediction must be this fresh (s since the last full pose) for its
//! bearing to be trusted, and the LED the prediction puts on the blob must be within this angle (rad) of it.
constexpr double kDegradedMaxSinceS = 0.5, kDegradedMaxAngRad = 0.05;
//! Evidence needed (log-likelihood) over "not seen" in no space at all, and over the next different pose.
constexpr double kNeedBase = 6.0, kNeedOverNext = 10.0;
/*!
 * Over the next different pose that much is only needed after a long loss: the margin is how many times likelier the best
 * pose is, and how often it is right at a given margin depends on how well the prediction is known. Measured where the
 * true pose was known, on three sessions with all but 2 to 4 LEDs of a controller taken out of the pictures (63446
 * candidates), right at a margin of 5 to 6 / 6 to 8 / 8 to 10: last seen under 0.05 s ago 99.4 / 100 / 99.5%, under 0.3 s
 * 88 / 98 / 99%, under 1 s too few / 91 / 100%. With 10 for all, the right pose was the best one and turned down for its
 * margin in 4 to 13% of those pictures, mostly the one after a good one, so the loss began there; a wrong one in 0.1 to
 * 0.7%. So this much just after the device was seen and after kMarginMidS, growing to kNeedOverNext at kMarginLongS, and
 * all of it at once where stray lights are in the outline of the best pose or of one it has to be told from.
 *
 * Right within 3 cm, before and with it: 2 LEDs in two cameras 22.5 -> 33.9% of the pictures, 3 LEDs 49.9 -> 62.2, 4 LEDs
 * 80.6 -> 86.1; 4 in one camera 84.2 -> 91.5. Over 5 cm off: 0.20 -> 0.11%, 0.17 -> 0.14, 0.04 -> 0.01, 0.01 -> 0.01. With
 * big groups of stray lights and 3 LEDs, six arrangements of the lights: 59 -> 63 separate wrong poses.
 */
constexpr double kMarginSeen = 5.0, kMarginMid = 7.0, kMarginMidS = 0.3, kMarginLongS = 1.0;

//! The margin over the next different pose a device last seen @p since s ago needs.
inline double
need_over_next(double since)
{
	if (since < kMarginMidS) {
		return kMarginSeen + (kMarginMid - kMarginSeen) * std::clamp((since - 0.05) / (kMarginMidS - 0.05), 0.0, 1.0);
	}
	return kMarginMid +
	       (kNeedOverNext - kMarginMid) * std::clamp((since - kMarginMidS) / (kMarginLongS - kMarginMidS), 0.0, 1.0);
}
//! The space searched counts in cells of this size.
constexpr double kSearchCellM = 0.01;
//! With this much for the prediction itself nothing else is tried.
constexpr double kSureEvidence = 60.0, kSureMaxPriorCost = 8.0, kSureMaxMoveM = 0.03;
constexpr double kSearchMaxM = 0.7;
constexpr size_t kMaxCandidates = 400, kMaxRefined = 14;
//! Without a correction for this long the model is given up.
constexpr double kGiveUpS = 5.0;
//! From here on the per-camera tracker searches as well, and may start the model again.
constexpr double kHelpAfterS = 0.5;
constexpr double kGravity = 9.81;
/*!
 * The camera clock's shift is a property of the two clocks: it only creeps (this much, s per square root of a second). A
 * wrong speed looks just like a wrong shift, so it isn't learned until the speed is known this well, with motion samples
 * this recent, and one exposure moves it by no more than this many of its standard deviations. Before anything is learned
 * it is what the Sense controllers' were (seven sessions, two headsets: 6.5 to 11 ms), give or take kShiftSigma.
 */
constexpr double kShiftStart = 0.008, kShiftSigma = 0.002;
constexpr double kShiftCreep = 5e-5, kShiftMaxVelSigma = 0.15, kShiftMaxImuAgeS = 0.01, kShiftMaxSigmas = 2.0;
//! Two devices' centres are never this close: a pose there is on the other one's LEDs.
constexpr double kMinApartM = 0.06;
/*!
 * Two controllers held together are 6 to 9 cm apart, so closer than this to the other one a device that was lost could
 * also be the other one's LEDs, the ring's spare ones matched by chance. There it has to show this part of the LEDs
 * expected, when it is found again and for this many exposures after. Replays of three sessions with both controllers
 * hidden and one back earlier: pictures with a controller in the wrong place 258 -> 22 of 58000, returns over 0.3 s late
 * 8 -> 4 of 563, with nothing hidden 5 of 15231 pictures fewer. A larger kMinApartM instead (10 cm) made all of it worse.
 */
constexpr double kNearOtherM = 0.20, kNearOtherSeen = 0.5, kLostS = 0.05;
/*!
 * Only where it could be: a blob is one of another device's LEDs only if its ray passes within that device's LED reach
 * (plus this) of its centre. Until 2026-12-17 the rule above held for any blobs, so a controller held next to the other
 * one with a few LEDs showing was turned down on blobs that couldn't be the other's: replays with the true pose known
 * and 2 or 3 of its LEDs left, the right pose found and then turned down for it in 8 to 13% of the pictures (the other
 * controller 5 to 10 cm away in most). With stray lights in its outline it still holds (they could be what it matched).
 *
 * Right within 3 cm, before and with it: 2 LEDs in one camera 51.6 -> 56.4%, 3 LEDs 72.6 -> 76.8, 2 LEDs in two cameras
 * 38.5 -> 43.4, 3 LEDs 62.2 -> 69.7; over 5 cm off the same or less. Both controllers hidden and back a few LEDs at a
 * time: wrong pictures 186 -> 180 of 64000. Groups of stray lights and 3 LEDs, six arrangements: 323 -> 166 wrong
 * pictures.
 */
constexpr double kOtherReachMarginM = 0.02;
/*!
 * A device corrected within kLostS has its LEDs where its pose puts them, to about this (m): then a blob is one of its LEDs
 * only if one of them facing that camera is on it (within the gate, with this added), not anywhere within its reach.
 * Until 2026-12-17 the reach held for it too, and with two controllers held 7 to 9 cm apart nearly every blob was within
 * the other's reach: replays with the true pose known and 3 LEDs left, the right pose was the first candidate and then
 * turned down for it in 6.2% of the pictures, 11.7% with the controller turning at 40 to 100 deg/s (2 LEDs: 2.1 / 11.6%).
 * The stray-light count in score() takes the same test: stray lights next to the other device were "its" there too, and
 * with only the veto changed a lost controller took them (wrong pictures with groups of stray lights 123 -> 358).
 *
 * Both together, right within 3 cm: 3 LEDs at 40 to 100 deg/s 70.6 -> 72.9%, 3 LEDs in two cameras 69.7 -> 70.7, in one
 * 76.8 -> 77.5, 2 in one 56.4 -> 57.2, 2 in two 43.4 -> 43.0. Wrong pictures: both controllers hidden and back a few LEDs
 * at a time 180 -> 174 of 64000; groups of stray lights and 3 LEDs, six arrangements 166 -> 157 (one of them 63 -> 56,
 * one 11 -> 31). Most of the 11.7% stays turned down: there the other controller isn't corrected either, or the blobs are
 * on its LEDs. Whole recordings unchanged; the update 4 to 7% slower.
 */
constexpr double kOtherPoseM = 0.01;

//! Another device this exposure: its centre, and its LEDs where it was corrected within kLostS (else nullptr).
struct OtherDevice
{
	Vector3d p = Vector3d::Zero();
	Matrix3d R = Matrix3d::Identity();
	const std::vector<Led> *leds = nullptr;
};
constexpr int kNearOtherExposures = 10;
/*!
 * Farthest a held controller can be from the headset (the middle of its cameras), as FARTHEST_HELD_POSE_M for the
 * per-camera search: an arm reaches about 1.1 m, and in every session log a controller was at most 0.89 m from a camera.
 * Without it the model, lost and searching around its prediction, could take a group of stray room lights for the
 * controller and keep following them, fixed in the room, as the head moved away from them.
 */
constexpr double kReachM = 1.5;
//! Blobs this close to any LED of a device that was found are its own, matched or not.
constexpr double kOwnBlobM = 0.008;
/*!
 * A pose to start from can be wrong: on the other device's LEDs, or a step around the LED ring. The first exposures have to
 * show this part of the expected LEDs, or it is dropped again.
 */
constexpr int kProbation = 3;
constexpr double kProbationSeen = 0.5;

inline Matrix3d
skew(const Vector3d &v)
{
	Matrix3d m;
	m << 0, -v.z(), v.y(), v.z(), 0, -v.x(), -v.y(), v.x(), 0;
	return m;
}

inline Quaterniond
exp_q(const Vector3d &w)
{
	const double a = w.norm();
	if (a < 1e-12) {
		return Quaterniond(1, w.x() / 2, w.y() / 2, w.z() / 2).normalized();
	}
	return Quaterniond(Eigen::AngleAxisd(a, w / a));
}

inline Vector3d
log_q(Quaterniond q)
{
	if (q.w() < 0) {
		q.coeffs() *= -1;
	}
	const Eigen::AngleAxisd a(q);
	return a.axis() * a.angle();
}

//! Squared angular error (rad) to expect of an LED at this distance.
inline double
led_variance(double distance)
{
	return kBlobSigma * kBlobSigma + kLedSigmaM * kLedSigmaM / (distance * distance);
}

/*!
 * Replay diagnostics (ct_replay, never in a session): JOINT_TRACE=<file> writes one line per device and exposure with
 * every stage of the search below; JOINT_TRUTH=<file> ("device ts x y z qx qy qz qw" lines, from a recording's own
 * poses) adds how the true pose fared at each stage: inside the search radius, proposed, its evidence and margin.
 */
struct TraceFiles
{
	FILE *out = nullptr;
	std::map<std::pair<int, int64_t>, std::pair<Vector3d, Quaterniond>> truth;
	std::mutex lock;

	static TraceFiles &
	get()
	{
		static TraceFiles t;
		static std::once_flag once;
		std::call_once(once, [] {
			TraceFiles &f = t;
			if (const char *o = getenv("JOINT_TRACE")) {
				f.out = fopen(o, "w");
			}
			if (const char *tr = getenv("JOINT_TRUTH"); tr != nullptr && f.out != nullptr) {
				if (FILE *in = fopen(tr, "r")) {
					int d;
					long long ts;
					double x, y, z, qx, qy, qz, qw;
					while (fscanf(in, "%d %lld %lf %lf %lf %lf %lf %lf %lf", &d, &ts, &x, &y, &z, &qx, &qy, &qz, &qw) == 9) {
						f.truth[{d, (int64_t)ts}] = {Vector3d(x, y, z), Quaterniond(qw, qx, qy, qz).normalized()};
					}
					fclose(in);
				}
			}
		});
		return t;
	}
};

//! For the replay diagnostics: how far propose() got, and where a given position (the truth) came in it.
struct ProposeStats
{
	const Vector3d *truth = nullptr;
	size_t lines = 0, points = 0, tried = 0;
	int point_rank = -1, tried_rank = -1; //!< First within 2 cm of the truth among the points / scored tries.
	bool capped = false;                    //!< kMaxCandidates was reached.
};

class Estimator
{
public:
	//! The device's id in the replay diagnostics (TraceFiles).
	void
	set_trace_id(int id)
	{
		trace_id = id;
	}

	//! Degraded optical tracking: when exactly one LED is measured and the carried prediction is still fresh,
	//! steer the state across that LED's ray instead of refusing the exposure. A full pose still needs two or
	//! more LEDs; this only helps the prediction with the one bearing and claims no fix, so the loss is not
	//! masked. Off until simulated against ground truth (see find() and degrade_correct()).
	bool degraded_enabled = false;
	//! Take a pose with too little evidence once it agreed with the state over several exposures (kAgreePictures). Off.
	bool agree_enabled = false;

	//! What the last update() saw of stray lights, for the log (read from the thread that called it).
	struct StrayNote
	{
		//! A position beyond reach was turned down.
		bool beyond_reach = false;
		//! The best position had more stray blobs in its outline than kClutterPerSr, and how many (per steradian).
		bool stray_best = false;
		double stray_density = 0;
		//! Why the last update() took no pose: fewer than 2 LEDs matched, too little evidence, the next pose too close,
		//! or the best one turned down next to another device (kNearOtherM).
		enum class Refused
		{
			NO,
			TOO_FEW,
			EVIDENCE,
			MARGIN,
			NEAR_OTHER,
		} refused = Refused::NO;
		//! Taken with a margin under kNeedOverNext.
		bool graded = false;
	};

private:
	using Matrix15 = Matrix<double, 15, 15>;
	using Matrix16 = Matrix<double, 16, 16>;
	using Matrix6 = Matrix<double, 6, 6>;
	using Vector6 = Matrix<double, 6, 1>;

	struct Imu
	{
		int64_t t;
		Vector3d gyro, accel;
	};

	struct Hypothesis
	{
		Vector3d p;
		Quaterniond q;
		std::vector<Match> m;
		double score = -1e18;
		int expected = 0; //!< LEDs it should show, past kFovDeg only those that are there.
		double miss = 0;  //!< What it costs to see none of them.
		//! The highest density of stray blobs (per steradian) in its outline in a camera, see score().
		double stray = 0;
	};

	/*!
	 * update() and start() take a while, and the thread that hands every device's pose (the headset's too) to SteamVR
	 * asks for poses a thousand times a second: it must never wait for them. So they work on the state below under
	 * @ref work, and what is asked from other threads is a copy of it under @ref lock, held for moments only.
	 */
	std::mutex work;
	std::vector<Led> leds;
	std::deque<Imu> imu; //!< Not yet in the state; what is, is dropped.

	//! What other threads see (lock): the state after the last exposure, and the samples since.
	struct Shown
	{
		bool running = false;
		int64_t t = 0, seen_ns = 0;
		Vector3d p = Vector3d::Zero(), v = Vector3d::Zero(), bg = Vector3d::Zero(), ba = Vector3d::Zero();
		Quaterniond q = Quaterniond::Identity();
		Vector3d last_gyro = Vector3d::Zero(), last_accel = Vector3d::Zero();
		double td = kShiftStart, uncertainty = 1e9;
	};
	mutable std::mutex lock;
	Shown shown;
	std::deque<Imu> recent; //!< Newer than the shown state.
	std::deque<Imu> fresh;  //!< Not yet taken by update() or start().
	bool stop_wanted = false;

	bool running_ = false;
	int64_t t = 0;      //!< The state's time, on the IMU's clock.
	int64_t seen_ns = 0; //!< The last correction's exposure.
	int64_t imu_ns = 0;  //!< The newest motion sample in the state.
	Vector3d p = Vector3d::Zero(), v = Vector3d::Zero(), bg = Vector3d::Zero(), ba = Vector3d::Zero();
	Quaterniond q = Quaterniond::Identity();
	Matrix15 P = Matrix15::Zero();
	double td = kShiftStart, Ptd = kShiftSigma * kShiftSigma; //!< The camera clock's shift (s): an exposure at T shows the device at T + td.
	Matrix<double, 15, 1> Pxt = Matrix<double, 15, 1>::Zero();
	Vector3d last_gyro = Vector3d::Zero(), last_accel = Vector3d::Zero();
	bool have_last = false;
	int probation = 0; //!< Exposures left in which a pose it was started from has to prove itself.
	int trace_id = -1; //!< The device in the replay diagnostics (TraceFiles).
	double led_reach = 0; //!< The farthest LED from the device's centre (m).
	ProposeStats last_propose; //!< This exposure's propose() figures, for the trace.
	std::chrono::steady_clock::time_point find_start, propose_end; //!< For the trace's timings.
	int since_lost = 0; //!< Exposures it was found in since it was started or last lost.
	StrayNote note;     //!< The last update()'s, under work.
	//! The other devices' positions during update(), for score()'s stray-light count.
	const std::vector<Vector3d> *others_ = nullptr;
	const std::vector<OtherDevice> *other_models_ = nullptr; //!< The same devices' LEDs (update()), or nullptr.

	//! The samples that came since (work held).
	void
	take_imu()
	{
		std::lock_guard<std::mutex> g(lock);
		imu.insert(imu.end(), fresh.begin(), fresh.end());
		fresh.clear();
		if (stop_wanted) {
			stop_wanted = false;
			running_ = false;
		}
		while (imu.size() > 4000 || (!running_ && !imu.empty() && imu.back().t - imu.front().t > 300000000)) {
			imu.pop_front();
		}
	}

	//! What was worked out, for the other threads (work held).
	void
	show()
	{
		std::lock_guard<std::mutex> g(lock);
		shown.running = running_ && !stop_wanted;
		shown.t = t;
		shown.seen_ns = seen_ns;
		shown.p = p;
		shown.v = v;
		shown.bg = bg;
		shown.ba = ba;
		shown.q = q;
		shown.last_gyro = last_gyro;
		shown.last_accel = last_accel;
		shown.td = td;
		shown.uncertainty = running_ ? P.block<3, 3>(0, 0).trace() : 1e9;
		while (!recent.empty() && recent.front().t <= t) {
			recent.pop_front();
		}
	}

	static void
	integrate(Vector3d &p, Vector3d &v, Quaterniond &q, const Vector3d &gyro, const Vector3d &accel, double dt)
	{
		const Vector3d acc = q * accel - Vector3d(0, kGravity, 0);
		p += v * dt + 0.5 * acc * dt * dt;
		v += acc * dt;
		q = (q * exp_q(gyro * dt)).normalized();
	}

	void
	step(const Vector3d &gyro, const Vector3d &accel, double dt)
	{
		const Vector3d w = gyro - bg, f = accel - ba;
		const Matrix3d R = q.toRotationMatrix();
		integrate(p, v, q, w, f, dt);

		Matrix15 A = Matrix15::Identity();
		A.block<3, 3>(0, 3) = Matrix3d::Identity() * dt;
		A.block<3, 3>(3, 6) = -R * skew(f) * dt;
		A.block<3, 3>(3, 12) = -R * dt;
		A.block<3, 3>(6, 6) = exp_q(-w * dt).toRotationMatrix();
		A.block<3, 3>(6, 9) = -Matrix3d::Identity() * dt;
		P = A * P * A.transpose();
		Pxt = A * Pxt;
		// 1 m/s^2 and 0.03 rad/s a sample at 400 Hz, 1 % of the turn (scale), slow biases.
		const double k = 0.0025, turn = 0.01 * w.norm() * dt;
		for (int i = 0; i < 3; i++) {
			P(i, i) += 1e-7 * dt;
			P(3 + i, 3 + i) += 1.0 * k * dt;
			P(6 + i, 6 + i) += 0.03 * 0.03 * k * dt + turn * turn;
			P(9 + i, 9 + i) += 1e-9 * dt;
			P(12 + i, 12 + i) += 1e-4 * dt;
		}
	}

	//! Brings the state to @p to with the samples there are.
	void
	advance(int64_t to)
	{
		while (!imu.empty() && imu.front().t <= to) {
			const Imu s = imu.front();
			imu.pop_front();
			if (!have_last) {
				last_gyro = s.gyro;
				last_accel = s.accel;
				have_last = true;
			}
			const double dt = (double)(s.t - t) / 1e9;
			if (dt > 0) {
				step((s.gyro + last_gyro) / 2, (s.accel + last_accel) / 2, dt);
				t = s.t;
				// Samples missing in between: how far off the straight line between its ends can be.
				const double eg = 0.3 * (s.gyro - last_gyro).norm() * dt;
				const double ea = 0.3 * (s.accel - last_accel).norm() * dt;
				for (int i = 0; i < 3; i++) {
					P(i, i) += ea * ea * dt * dt / 4;
					P(3 + i, 3 + i) += ea * ea;
					P(6 + i, 6 + i) += eg * eg;
				}
			}
			last_gyro = s.gyro;
			last_accel = s.accel;
			imu_ns = s.t;
		}
		if (to > t && have_last) {
			step(last_gyro, last_accel, (double)(to - t) / 1e9);
			t = to;
		}
	}

	static bool
	expected(const View &view, const Vector3d &p, const Matrix3d &R, const Led &led, Vector3d &in_view)
	{
		in_view = view.R.transpose() * (p + R * led.position - view.p);
		const double d = in_view.norm();
		if (d < 0.03 || in_view.z() > 0 || std::acos(std::clamp(-in_view.z() / d, -1.0, 1.0)) > kRimDeg * M_PI / 180.0) {
			return false;
		}
		return (in_view / d).dot(view.R.transpose() * R * led.normal) < -kLedConeCos;
	}

	/*!
	 * The log-likelihood of the device there, over all cameras, and which blob is which LED.
	 *
	 * A match is worth how unlikely a stray blob is right there: the stray blobs' density is at least kClutterPerSr,
	 * and more where the picture shows it, counted in the device's own outline (the blobs there it doesn't explain).
	 * Stray room lights come in groups (a window's glints, a lamp's reflections): a pose fitted on such a group has the
	 * group's other blobs in its outline and so earns little for its matches, while the controller in a clear part of
	 * the picture keeps the full worth. Before 2026-12-14 the density was kClutterPerSr everywhere, and a lost model
	 * could take a group of stray lights within reach for the controller (simulated: clusters of 12 stray lights 0.6
	 * to 1.2 m away, a controller in the wrong place 6.2% of the time).
	 */
	void
	score(const std::vector<View> &views, const Matrix3d &R, double rot_sigma, double gate, Hypothesis &h) const
	{
		struct Pair
		{
			double r2, gain;
			int blob, led;
			double miss;
		};
		static thread_local std::vector<Pair> pairs, chosen;
		static thread_local std::vector<Vector3d> dirs;
		h.m.clear();
		h.expected = 0;
		h.miss = 0;
		h.stray = 0;
		double s = 0;
		for (size_t vi = 0; vi < views.size(); vi++) {
			const View &view = views[vi];
			pairs.clear();
			chosen.clear();
			dirs.clear();
			int n = 0;
			double widest = 0, miss = 0;
			for (size_t l = 0; l < leds.size(); l++) {
				Vector3d X;
				if (!expected(view, h.p, R, leds[l], X)) {
					continue;
				}
				const double d = X.norm(), turn = rot_sigma * 0.06 / d;
				const Vector3d u = X / d;
				const double s2 = led_variance(d) + turn * turn;
				dirs.push_back(u);
				widest = std::max(widest, s2);
				const double off_deg = std::acos(std::clamp(-u.z(), -1.0, 1.0)) * 180.0 / M_PI;
				const RimRing &ring = kRings[off_deg <= kRings[0].to_deg ? 0 : off_deg <= kRings[1].to_deg ? 1 : 2];
				n += off_deg <= kFovDeg ? 1 : 0;
				miss += ring.miss;
				const double gain = std::log(ring.seen / (2 * M_PI * s2 * kClutterPerSr));
				for (size_t b = 0; b < view.rays.size(); b++) {
					const double r2 = (view.rays[b] - u).squaredNorm() / s2;
					if (r2 < gate && !view.used[b]) {
						pairs.push_back({r2, gain, (int)b, (int)l, ring.miss});
					}
				}
			}
			std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.r2 < b.r2; });
			uint64_t blobs[4] = {0, 0, 0, 0}, taken = 0, own[4] = {0, 0, 0, 0};
			for (const Pair &k : pairs) {
				own[(k.blob >> 6) & 3] |= 1ull << (k.blob & 63); // within the gate of one of its LEDs
			}
			for (const Pair &k : pairs) {
				const uint64_t bb = 1ull << (k.blob & 63), lb = 1ull << (k.led & 63);
				if ((blobs[(k.blob >> 6) & 3] & bb) != 0 || (taken & lb) != 0 ||
				    std::max(0.5, k.gain) - k.r2 / 2 + k.miss <= 0) {
					continue;
				}
				blobs[(k.blob >> 6) & 3] |= bb;
				taken |= lb;
				chosen.push_back(k);
			}
			/*
			 * The stray blobs' density in the outline: the cap around the expected LEDs, a little wider. Stray means
			 * explained by nothing: not one of its own LEDs (within the gate of one, matched or not), not another
			 * device's (within kOtherDeviceM of where it is), and at least kStrayMinBlobs of them. The outline is a few
			 * hundredths of a steradian, so before (2026-12-14 to 16) a single such blob read as 20-200 per sr: a clean
			 * room's tracked controller was "on stray lights" in 55% of its exposures (the user's 2026-12-16 19:49
			 * session; replays of three recordings 43.9%, now 1.0%, and 3.3-3.8% with clusters of stray lights added,
			 * which before read the same 43-46% with or without them). Tracking the same within 0.05% in all of them,
			 * no wrong poses, with clusters of 12 lights and only 3 LEDs visible too.
			 */
			double more = 0;
			if (!dirs.empty()) {
				Vector3d mid = Vector3d::Zero();
				for (const Vector3d &u : dirs) {
					mid += u;
				}
				mid.normalize();
				double cap = 0;
				for (const Vector3d &u : dirs) {
					cap = std::max(cap, std::acos(std::clamp(u.dot(mid), -1.0, 1.0)));
				}
				cap += 3 * std::sqrt(widest);
				const double cos_cap = std::cos(cap), sr = 2 * M_PI * (1 - cos_cap);
				// The other devices as seen from this camera: direction and angular size.
				std::array<Vector3d, 4> od;
				std::array<double, 4> ocos;
				std::array<const OtherDevice *, 4> omodel;
				size_t no = 0;
				if (others_ != nullptr) {
					for (size_t oi = 0; oi < others_->size(); oi++) {
						const Vector3d X = view.R.transpose() * ((*others_)[oi] - view.p);
						const double d = X.norm();
						if (no < od.size() && d > 0.05) {
							od[no] = X / d;
							ocos[no] = std::cos(std::atan(kOtherDeviceM / d));
							omodel[no] = other_models_ != nullptr && (*other_models_)[oi].leds != nullptr
							                 ? &(*other_models_)[oi]
							                 : nullptr;
							no++;
						}
					}
				}
				int stray = 0;
				for (size_t b = 0; b < view.rays.size(); b++) {
					const uint64_t bit = 1ull << (b & 63);
					if (view.used[b] || (blobs[(b >> 6) & 3] & bit) != 0 || (own[(b >> 6) & 3] & bit) != 0 ||
					    view.rays[b].dot(mid) < cos_cap) {
						continue;
					}
					bool other = false;
					// Within its reach, and where its pose is known (kOtherPoseM) on one of its LEDs.
					for (size_t i = 0; i < no && !other; i++) {
						other = view.rays[b].dot(od[i]) >= ocos[i] &&
						        (omodel[i] == nullptr || on_led_of(view, view.rays[b], *omodel[i]));
					}
					if (!other) {
						stray++;
					}
				}
				if (stray < kStrayMinBlobs) {
					stray = 0;
				}
				h.stray = std::max(h.stray, stray / sr);
				more = stray == 0 ? 0.0 : std::max(0.0, std::log(stray / sr / kClutterPerSr));
			}
			for (const Pair &k : chosen) {
				const double worth = std::max(0.5, k.gain - more) - k.r2 / 2 + k.miss;
				if (worth > 0) {
					s += worth;
					h.m.push_back({(int)vi, k.blob, k.led});
					n += k.miss < kMissCost ? 1 : 0; // past kFovDeg
				}
			}
			s -= miss;
			h.miss += miss;
			h.expected += n;
		}
		h.score = s;
	}

	//! The best pose for the matches, with the prediction as one more measurement. Returns what it costs against that.
	double
	refine(const std::vector<View> &views, const Matrix6 &information, Hypothesis &h) const
	{
		double cost = 0;
		for (int it = 0; it < 4; it++) {
			Vector6 x;
			x << h.p - p, log_q(q.conjugate() * h.q);
			Matrix6 A = information;
			Vector6 b = -information * x;
			cost = -x.dot(b);
			const Matrix3d R = h.q.toRotationMatrix();
			for (const Match &m : h.m) {
				const View &view = views[m.view];
				const Matrix3d Rt = view.R.transpose();
				const Vector3d X = Rt * (h.p + R * leds[m.led].position - view.p);
				const double d = X.norm();
				const Vector3d u = X / d;
				const Matrix3d T = (Matrix3d::Identity() - u * u.transpose()) / d;
				Matrix<double, 3, 6> J;
				J.leftCols<3>() = T * Rt;
				J.rightCols<3>() = -T * Rt * R * skew(leds[m.led].position);
				const Vector3d r = view.rays[m.blob] - u;
				const double s2 = led_variance(d), k = r.squaredNorm() / s2;
				const double w = (k > 9 ? 3 / std::sqrt(k) : 1) / s2;
				A += w * J.transpose() * J;
				b += w * J.transpose() * r;
			}
			const Vector6 dx = A.ldlt().solve(b);
			h.p += dx.head<3>();
			h.q = (h.q * exp_q(dx.tail<3>())).normalized();
			if (dx.norm() < 1e-6) {
				break;
			}
		}
		return cost;
	}

	//! Refine, match again, three times over: the score then holds the prediction's cost too.
	double
	settle(const std::vector<View> &views, const Matrix6 &information, double rot_sigma, Hypothesis &h) const
	{
		double cost = 0;
		for (int r = 0; r < 3 && !h.m.empty(); r++) {
			cost = refine(views, information, h);
			score(views, h.q.toRotationMatrix(), r < 1 ? rot_sigma * 0.3 : 0, r < 2 ? 16 : 12, h);
		}
		h.score -= cost / 2;
		return cost;
	}

	//! Positions within @p radius that put two expected LEDs on two blobs, at the predicted rotation.
	void
	propose(const std::vector<View> &views,
	        double radius,
	        double rot_sigma,
	        const Matrix3d &pos_information,
	        std::vector<Hypothesis> &out,
	        ProposeStats *stats = nullptr) const
	{
		struct Line
		{
			int view, blob, led;
			Vector3d a, dir;
		};
		const Matrix3d R = q.toRotationMatrix();
		std::vector<Line> lines;
		for (size_t vi = 0; vi < views.size(); vi++) {
			const View &view = views[vi];
			for (size_t l = 0; l < leds.size(); l++) {
				const Vector3d a = view.p - R * leds[l].position, n = R * leds[l].normal;
				for (size_t b = 0; b < view.rays.size(); b++) {
					if (view.used[b]) {
						continue;
					}
					const Vector3d dir = view.R * view.rays[b];
					const double s = std::max(0.05, (p - a).dot(dir));
					if ((a + s * dir - p).norm() <= radius && dir.dot(n) < -0.15) {
						lines.push_back({(int)vi, (int)b, (int)l, a, dir});
					}
				}
			}
		}
		std::vector<std::pair<double, Vector3d>> points;
		for (size_t i = 0; i < lines.size(); i++) {
			for (size_t j = i + 1; j < lines.size(); j++) {
				const Line &x = lines[i], &y = lines[j];
				if (x.view == y.view && (x.blob == y.blob || x.led == y.led)) {
					continue;
				}
				const Vector3d w = x.a - y.a;
				const double bb = x.dir.dot(y.dir), dd = x.dir.dot(w), ee = y.dir.dot(w), den = 1 - bb * bb;
				if (den < 1e-5) {
					continue;
				}
				const double s = (bb * ee - dd) / den, u = (ee - bb * dd) / den;
				if (s < 0.05 || u < 0.05 || s > 2 || u > 2) {
					continue;
				}
				const Vector3d a = x.a + s * x.dir, b = y.a + u * y.dir, m = (a + b) / 2;
				const double tolerance = 3 * std::sqrt(led_variance(s)) * s + 2.5 * rot_sigma * 0.08;
				if ((a - b).norm() <= tolerance && (m - p).norm() <= radius) {
					points.push_back({(m - p).dot(pos_information * (m - p)), m});
				}
			}
		}
		std::sort(points.begin(), points.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
		if (stats != nullptr) {
			stats->lines = lines.size();
			stats->points = points.size();
			for (size_t i = 0; stats->truth != nullptr && i < points.size(); i++) {
				if ((points[i].second - *stats->truth).norm() < 0.02) {
					stats->point_rank = (int)i;
					break;
				}
			}
		}
		std::vector<Hypothesis> tried;
		std::map<std::tuple<int, int, int>, bool> cells;
		for (const auto &k : points) {
			if (tried.size() >= kMaxCandidates) {
				if (stats != nullptr) {
					stats->capped = true;
				}
				break;
			}
			const double c = 0.006;
			bool &known = cells[{(int)std::floor(k.second.x() / c), (int)std::floor(k.second.y() / c),
			                     (int)std::floor(k.second.z() / c)}];
			if (known) {
				continue;
			}
			known = true;
			Hypothesis h;
			h.p = k.second;
			h.q = q;
			score(views, R, rot_sigma, 12, h);
			if (h.m.size() >= 2) {
				h.score -= k.first / 2;
				tried.push_back(std::move(h));
			}
		}
		std::sort(tried.begin(), tried.end(),
		          [](const Hypothesis &a, const Hypothesis &b) { return a.score > b.score; });
		if (stats != nullptr) {
			stats->tried = tried.size();
			for (size_t i = 0; stats->truth != nullptr && i < tried.size(); i++) {
				if ((tried[i].p - *stats->truth).norm() < 0.02) {
					stats->tried_rank = (int)i;
					break;
				}
			}
		}
		for (size_t i = 0; i < tried.size() && i < kMaxRefined; i++) {
			out.push_back(std::move(tried[i]));
		}
	}

	//! The full state's update with the chosen matches (iterated at the refined pose).
	void
	correct(const std::vector<View> &views, const Hypothesis &h)
	{
		const int n = (int)h.m.size();
		MatrixXd H = MatrixXd::Zero(2 * n, 16);
		VectorXd r(2 * n), W(2 * n);
		const Matrix3d R = h.q.toRotationMatrix();
		for (int i = 0; i < n; i++) {
			const Match &m = h.m[i];
			const View &view = views[m.view];
			const Matrix3d Rt = view.R.transpose();
			const Vector3d X = Rt * (h.p + R * leds[m.led].position - view.p);
			const double d = X.norm();
			const Vector3d u = X / d, b1 = u.unitOrthogonal(), b2 = u.cross(b1);
			Matrix<double, 2, 3> B;
			B << b1.transpose(), b2.transpose();
			const Matrix<double, 2, 3> T = B * Rt / d;
			H.block<2, 3>(2 * i, 0) = T;
			H.block<2, 3>(2 * i, 6) = -T * R * skew(leds[m.led].position);
			r.segment<2>(2 * i) = B * (view.rays[m.blob] - u);
			W.segment<2>(2 * i).setConstant(led_variance(d));
		}
		// A later exposure sees the device further along its motion.
		H.col(15) = H.leftCols<3>() * v + H.block(0, 6, 2 * n, 3) * (last_gyro - bg);

		Matrix16 P6;
		P6 << P, Pxt, Pxt.transpose(), Ptd;
		Matrix<double, 16, 1> x0 = Matrix<double, 16, 1>::Zero();
		x0.head<3>() = h.p - p;
		x0.segment<3>(6) = log_q(q.conjugate() * h.q);
		const MatrixXd S = H * P6 * H.transpose() + MatrixXd(W.asDiagonal());
		MatrixXd K = S.ldlt().solve(H * P6).transpose();
		const VectorXd innovation = r + H * x0;
		const bool shift_known = std::sqrt(P.block<3, 3>(3, 3).trace()) < kShiftMaxVelSigma &&
		                         (double)(t - imu_ns) / 1e9 < kShiftMaxImuAgeS;
		const double shift = K.row(15).dot(innovation), most = kShiftMaxSigmas * std::sqrt(Ptd);
		// Less than the optimal gain: the covariance below is right for any.
		K.row(15) *= !shift_known ? 0.0 : std::abs(shift) > most ? most / std::abs(shift) : 1.0;
		const Matrix<double, 16, 1> dx = K * innovation;
		if (!dx.allFinite()) {
			running_ = false;
			return;
		}
		p += dx.head<3>();
		v += dx.segment<3>(3);
		q = (q * exp_q(dx.segment<3>(6))).normalized();
		bg = (bg + dx.segment<3>(9)).cwiseMax(-0.05).cwiseMin(0.05);
		ba = (ba + dx.segment<3>(12)).cwiseMax(-0.5).cwiseMin(0.5);
		td = std::clamp(td + dx(15), -0.02, 0.02);
		const Matrix16 IK = Matrix16::Identity() - K * H;
		P6 = IK * P6 * IK.transpose() + K * W.asDiagonal() * K.transpose();
		P6 = ((P6 + P6.transpose()) / 2).eval();
		P = P6.topLeftCorner<15, 15>();
		Pxt = P6.topRightCorner<15, 1>();
		Ptd = P6(15, 15);
	}

	//! Degraded: the bearing of the single measured LED @p m0, anchored to the carried pose (p, q). Ties the
	//! blob to the LED the prediction projects onto it — facing the camera and within kDegradedMaxAngRad of it,
	//! as on_led_of() errs — then applies the same across-the-ray correction correct() makes for a full match,
	//! with no hypothesis offset, so the state is nudged toward the ray and range and the rest stay at the
	//! prediction. Reports the match it settled on. Returns false when no LED confidently explains the blob
	//! (clutter, or the prediction has drifted too far to say which LED it was): then nothing is corrected.
	bool
	degrade_correct(const std::vector<View> &views, const Match &m0, Match &out_match)
	{
		const View &view = views[(size_t)m0.view];
		if (m0.blob < 0 || (size_t)m0.blob >= view.rays.size()) {
			return false;
		}
		const Vector3d &ray = view.rays[(size_t)m0.blob];
		const Matrix3d R = q.toRotationMatrix();
		int found_led = -1;
		double best_ang = kDegradedMaxAngRad;
		for (int li = 0; li < (int)leds.size(); li++) {
			const Vector3d X = view.R.transpose() * (p + R * leds[(size_t)li].position - view.p);
			const double d = X.norm();
			// In front of the camera and facing it, as on_led_of(): err towards not correcting.
			if (d < 0.03 || X.z() >= 0 || (X / d).dot(view.R.transpose() * R * leds[(size_t)li].normal) >= 0) {
				continue;
			}
			const double ang = (ray - X / d).norm();
			if (ang < best_ang) {
				best_ang = ang;
				found_led = li;
			}
		}
		if (found_led < 0) {
			return false;
		}
		out_match = Match{m0.view, m0.blob, found_led};
		Hypothesis h;
		h.p = p;
		h.q = q;
		h.m.push_back(out_match);
		h.expected = 1;
		correct(views, h);
		return running_;
	}

public:
	void
	set_leds(std::vector<Led> l)
	{
		std::lock_guard<std::mutex> g(work);
		leds = std::move(l);
		led_reach = 0;
		for (const Led &led : leds) {
			led_reach = std::max(led_reach, led.position.norm());
		}
	}

	//! Set once, before any other use.
	const Led &
	led(int i) const
	{
		return leds[i];
	}

	void
	push_imu(int64_t ts, const Vector3d &gyro, const Vector3d &accel)
	{
		std::lock_guard<std::mutex> g(lock);
		if (!recent.empty() && ts <= recent.back().t) {
			return;
		}
		recent.push_back({ts, gyro, accel});
		fresh.push_back({ts, gyro, accel});
		// Not running, only the last moments are of use: an exposure's pose comes a little after it.
		for (auto *d : {&recent, &fresh}) {
			while (d->size() > 4000 || (!shown.running && ts - d->front().t > 300000000)) {
				d->pop_front();
			}
		}
	}

	//! Has the IMU covered this exposure yet?
	bool
	imu_covers(int64_t ts) const
	{
		std::lock_guard<std::mutex> g(lock);
		return !recent.empty() && recent.back().t >= ts + (int64_t)(shown.td * 1e9);
	}

	bool
	running() const
	{
		std::lock_guard<std::mutex> g(lock);
		return shown.running;
	}

	//! The last correction's exposure (the bench dump's seen_ns); 0 when it has never been corrected.
	int64_t
	seen() const
	{
		std::lock_guard<std::mutex> g(lock);
		return shown.seen_ns;
	}

	//! Drop what it has: the rotation was found to be wrong. The per-camera tracker starts it again.
	void
	stop()
	{
		std::lock_guard<std::mutex> g(lock);
		stop_wanted = true;
		shown.running = false;
	}

	//! Running and corrected lately: the per-camera tracker has nothing to do for it.
	bool
	holds(int64_t ts) const
	{
		std::lock_guard<std::mutex> g(lock);
		return shown.running && (double)(ts - shown.seen_ns) / 1e9 < kHelpAfterS;
	}

	//! Running, and its last correction isn't older than @p other_ns (the last pose something else found).
	bool
	leads(int64_t other_ns) const
	{
		std::lock_guard<std::mutex> g(lock);
		return shown.running && shown.seen_ns >= other_ns;
	}

	StrayNote
	stray_note()
	{
		std::lock_guard<std::mutex> g(work);
		return note;
	}

	double
	clock_shift() const
	{
		std::lock_guard<std::mutex> g(lock);
		return shown.td;
	}

	//! Start (over) from a pose the per-camera tracker found.
	void
	start(int64_t ts, const Vector3d &position, const Quaterniond &orientation)
	{
		std::lock_guard<std::mutex> g(work);
		take_imu();
		if (running_ && (double)(ts - seen_ns) / 1e9 < kHelpAfterS) {
			return;
		}
		running_ = true;
		probation = kProbation;
		since_lost = 0;
		seen_ns = ts;
		// The state's time is the IMU's: the exposure shows the device that much later.
		t = ts + (int64_t)(td * 1e9);
		p = position;
		q = orientation.normalized();
		v.setZero();
		P.setZero();
		Pxt.setZero();
		for (int i = 0; i < 3; i++) {
			P(i, i) = 1e-4;
			P(3 + i, 3 + i) = 1.0;
			P(6 + i, 6 + i) = 1e-3;
			P(9 + i, 9 + i) = 4e-5;
			P(12 + i, 12 + i) = 1e-2;
		}
		while (!imu.empty() && imu.front().t <= t) {
			last_gyro = imu.front().gyro;
			last_accel = imu.front().accel;
			imu_ns = imu.front().t;
			have_last = true;
			imu.pop_front();
		}
		show();
	}

	//! A pose turned down for its evidence, its offset from the carried state, and where both were (kAgreePictures).
	struct Pending
	{
		int64_t ts;
		Vector3d offset, at, predicted;
		double evidence;
	};
	std::deque<Pending> pending;

	//! Whether @p best has agreed with the carried state over the last exposures while the device moved (kAgreePictures).
	bool
	agrees_over_pictures(int64_t ts, const Hypothesis &best, double evidence, double need, double since)
	{
		if (since > kAgreeMaxLostS) {
			return false;
		}
		const Vector3d offset = best.p - p;
		if (!pending.empty()) {
			const Pending &last = pending.back();
			const double step = kAgreeStepM + kAgreeStepPerM * (p - last.predicted).norm();
			if (ts - last.ts > kAgreeGapNs || (offset - last.offset).norm() > step) {
				pending.clear();
			}
		}
		pending.push_back({ts, offset, best.p, p, evidence});
		double sum = 0;
		for (const Pending &e : pending) {
			sum += e.evidence;
		}
		if (pending.size() > (size_t)kAgreeMaxPictures) {
			pending.pop_front();
		}
		const double moved = (best.p - pending.front().at).norm();
		const double drift = (offset - pending.front().offset).norm();
		return pending.size() >= (size_t)kAgreePictures && sum >= need && moved >= kAgreeMovedM && moved >= kAgreeRatio * drift;
	}

	//! One exposure, every camera. True with @p out when the device was found; its blobs are marked used then.
	bool
	update(int64_t ts,
	       std::vector<View> &views,
	       const std::vector<Vector3d> &others,
	       Result &out,
	       const std::vector<OtherDevice> *other_models = nullptr)
	{
		std::lock_guard<std::mutex> g(work);
		take_imu();
		note = {};
		others_ = &others;
		other_models_ = other_models != nullptr && other_models->size() == others.size() ? other_models : nullptr;
		find_start = std::chrono::steady_clock::now();
		const bool found = find(ts, views, others, out);
		others_ = nullptr;
		other_models_ = nullptr;
		show();
		return found;
	}

	//! Its LEDs. Set once (set_leds()) before it's used, never changed after.
	const std::vector<Led> &
	led_model() const
	{
		return leds;
	}

	//! Running and corrected within @p s of @p ts.
	bool
	corrected_within(int64_t ts, double s) const
	{
		std::lock_guard<std::mutex> g(lock);
		return shown.running && (double)(ts - shown.seen_ns) / 1e9 < s;
	}

private:
	//! Whether @p ray (in @p view's frame) is on one of @p model's LEDs facing that camera (with kOtherPoseM).
	static bool
	on_led_of(const View &view, const Vector3d &ray, const OtherDevice &model)
	{
		for (const Led &led : *model.leds) {
			const Vector3d X = view.R.transpose() * (model.p + model.R * led.position - view.p);
			const double d = X.norm();
			// In front of the camera and facing it at all (wider than expected(): it errs towards "on it").
			if (d < 0.03 || X.z() >= 0 || (X / d).dot(view.R.transpose() * model.R * led.normal) >= 0) {
				continue;
			}
			const double s2 = led_variance(d) + kOtherPoseM * kOtherPoseM / (d * d);
			if ((ray - X / d).squaredNorm() < 12 * s2) {
				return true;
			}
		}
		return false;
	}

	//! Whether a blob it matched could be another device's LED, or stray lights are in its outline: one of that device's
	//! LEDs facing the camera on it where its pose is known (kOtherPoseM), else its ray within reach of that centre
	//! (kOtherReachMarginM).
	bool
	could_be_other(const std::vector<View> &views, const Hypothesis &h, const Vector3d &other, const OtherDevice *model) const
	{
		if (h.stray > 0) {
			return true;
		}
		for (const Match &m : h.m) {
			const View &view = views[m.view];
			if (model != nullptr && model->leds != nullptr) {
				if (on_led_of(view, view.rays[m.blob], *model)) {
					return true;
				}
				continue;
			}
			const Vector3d dir = view.R * view.rays[m.blob];
			const Vector3d to = other - view.p;
			const double along = to.dot(dir);
			if (along > 0 && (to - along * dir).norm() < led_reach + kOtherReachMarginM) {
				return true;
			}
		}
		return false;
	}

	//! One line of the replay diagnostics (TraceFiles): the stages of this exposure's search, and the truth's.
	void
	trace(int64_t ts,
	      const std::vector<View> &views,
	      double since,
	      double radius,
	      double rot_sigma,
	      const Matrix6 &information,
	      const Hypothesis &predicted,
	      bool sure,
	      const std::vector<Hypothesis> &all,
	      size_t proposed,
	      double unseen,
	      double next,
	      double need,
	      double margin,
	      const char *decision) const
	{
		TraceFiles &tf = TraceFiles::get();
		if (tf.out == nullptr) {
			return;
		}
		size_t blobs = 0, free = 0;
		for (const View &v : views) {
			blobs += v.rays.size();
			for (bool u : v.used) {
				free += u ? 0 : 1;
			}
		}
		const Hypothesis *best = all.empty() ? nullptr : &all[0];
		char truth[400] = "-";
		auto it = tf.truth.find({trace_id, ts});
		if (it != tf.truth.end()) {
			Hypothesis t;
			t.p = it->second.first;
			t.q = it->second.second;
			const double off = (t.p - p).norm(), turn = t.q.angularDistance(q);
			score(views, t.q.toRotationMatrix(), rot_sigma, 12, t);
			const size_t raw_m = t.m.size();
			const int raw_e = t.expected;
			// At the predicted rotation, as propose() looks: the truth's position with the model's rotation.
			Hypothesis tp;
			tp.p = t.p;
			tp.q = q;
			score(views, q.toRotationMatrix(), rot_sigma, 12, tp);
			settle(views, information, rot_sigma, t);
			double near = 1e9, near_vetoed = 1e9;
			for (const Hypothesis &h : all) {
				(h.score > -1e16 ? near : near_vetoed) = std::min(h.score > -1e16 ? near : near_vetoed, (h.p - it->second.first).norm());
			}
			double other = 1e9;
			for (size_t o = 0; others_ != nullptr && o < others_->size(); o++) {
				other = std::min(other, ((*others_)[o] - it->second.first).norm());
			}
			const double best_off = best != nullptr ? (best->p - it->second.first).norm() : 1e9;
			const ProposeStats &ps = last_propose;
			snprintf(truth, sizeof(truth), "%.4f %.3f %zu %d %zu %.2f %d %.4f %.4f %zu %zu %zu %d %d %d %.4f %.4f", off, turn, raw_m, raw_e,
			         tp.m.size(), t.score, (int)t.m.size(), near, best_off, ps.lines, ps.points, ps.tried, ps.point_rank, ps.tried_rank,
			         (int)ps.capped, near_vetoed, other);
		}
		const auto now = std::chrono::steady_clock::now();
		const double us_all = std::chrono::duration<double, std::micro>(now - find_start).count();
		const double us_propose = std::chrono::duration<double, std::micro>(propose_end - find_start).count();
		std::lock_guard<std::mutex> g(tf.lock);
		fprintf(tf.out, "T %d %lld %.0f %.0f %zu %zu\n", trace_id, (long long)ts, us_all, us_propose, last_propose.lines,
		        last_propose.points);
		fprintf(tf.out, "J %d %lld %.3f %zu %zu %zu %.4f %.3f %zu %d %d %zu %zu %d %d %.2f %.2f %.2f %.2f %.2f %.1f %s %s\n", trace_id,
		        (long long)ts, since, views.size(), blobs, free, radius, rot_sigma, predicted.m.size(), predicted.expected,
		        (int)sure, proposed, all.size(), best != nullptr ? (int)best->m.size() : 0, best != nullptr ? best->expected : 0,
		        best != nullptr ? best->score : -1e9, unseen, next, need, margin, best != nullptr ? best->stray : 0.0, decision,
		        truth);
		fflush(tf.out); // the replay ends with _exit
	}

	bool
	find(int64_t ts, std::vector<View> &views, const std::vector<Vector3d> &others, Result &out)
	{
		if (!running_) {
			return false;
		}
		advance(ts + (int64_t)(td * 1e9));
		Ptd = std::min(Ptd + kShiftCreep * kShiftCreep / 60.0, kShiftSigma * kShiftSigma);
		const double since = (double)(ts - seen_ns) / 1e9;
		if (since > kGiveUpS || !p.allFinite() || !P.allFinite()) {
			running_ = false;
			return false;
		}

		// The prediction's uncertainty, with a little for what the model doesn't hold.
		Matrix6 Pp;
		Pp << P.block<3, 3>(0, 0), P.block<3, 3>(0, 6), P.block<3, 3>(6, 0), P.block<3, 3>(6, 6);
		for (int i = 0; i < 3; i++) {
			Pp(i, i) += 0.01 * 0.01;
			Pp(3 + i, 3 + i) += 0.02 * 0.02;
		}
		const Matrix6 information = Pp.inverse();
		const double pos_sigma =
		    std::sqrt(Eigen::SelfAdjointEigenSolver<Matrix3d>(Pp.block<3, 3>(0, 0)).eigenvalues().maxCoeff());
		const double rot_sigma = std::min(0.2, std::sqrt(Pp.block<3, 3>(3, 3).trace() / 3));
		const double radius = std::min(kSearchMaxM, 0.04 + 5 * pos_sigma + 0.3 * std::max(0.0, since - 0.05));

		std::vector<Hypothesis> all(1);
		all[0].p = p;
		all[0].q = q;
		score(views, q.toRotationMatrix(), rot_sigma, 12, all[0]);
		Hypothesis predicted = all[0];
		const double cost = settle(views, information, rot_sigma, predicted);
		const bool sure = predicted.score + predicted.miss > kSureEvidence &&
		                  cost < kSureMaxPriorCost && (predicted.p - p).norm() < kSureMaxMoveM;
		ProposeStats ps;
		TraceFiles &tf = TraceFiles::get();
		Vector3d truth_p;
		if (tf.out != nullptr) {
			auto it = tf.truth.find({trace_id, ts});
			if (it != tf.truth.end()) {
				truth_p = it->second.first;
				ps.truth = &truth_p;
			}
		}
		if (!sure) {
			propose(views, radius, rot_sigma, Matrix3d(Pp.block<3, 3>(0, 0).inverse()), all, tf.out != nullptr ? &ps : nullptr);
		}
		last_propose = ps;
		propose_end = std::chrono::steady_clock::now();
		const size_t proposed = all.size() - 1;
		const bool unsure = since > kLostS || since_lost < kNearOtherExposures;
		Vector3d head = Vector3d::Zero();
		for (const View &view : views) {
			head += view.p / (double)views.size();
		}
		double near_other_best = -1e16; // the best score turned down next to another device
		for (Hypothesis &h : all) {
			settle(views, information, rot_sigma, h);
			if (!views.empty() && (h.p - head).norm() > kReachM) {
				h.score = -1e17;
				note.beyond_reach = true;
				continue;
			}
			for (size_t oi = 0; oi < others.size(); oi++) {
				const Vector3d &o = others[oi];
				const OtherDevice *model = other_models_ != nullptr ? &(*other_models_)[oi] : nullptr;
				const double apart = (h.p - o).norm();
				if (apart < kMinApartM ||
				    (unsure && apart < kNearOtherM && (double)h.m.size() < kNearOtherSeen * h.expected &&
				     could_be_other(views, h, o, model))) {
					if (h.score > -1e16 && h.m.size() >= 2) {
						near_other_best = std::max(near_other_best, h.score);
					}
					h.score = -1e17;
				}
			}
		}
		std::sort(all.begin(), all.end(),
		          [](const Hypothesis &a, const Hypothesis &b) { return a.score > b.score; });
		const Hypothesis &best = all[0];
		if (best.score > -1e16 && best.stray > kClutterPerSr) {
			note.stray_best = true;
			note.stray_density = best.stray;
		}
		if (best.m.size() < 2 || best.score < -1e16) {
			// Degraded optical tracking: exactly one LED measured and the prediction still fresh. Refusing throws
			// the one bearing away; instead steer the state across its ray (range stays uncertain) and claim no
			// full fix, so the loss is not masked. degrade_correct ties the blob to the LED the carried pose puts
			// there, or declines when that is not confident.
			if (degraded_enabled && best.m.size() == 1 && best.score > -1e16 && since < kDegradedMaxSinceS) {
				Match dm{};
				if (degrade_correct(views, best.m[0], dm)) {
					out.position = p;
					out.orientation = q;
					out.matches.clear();
					out.matches.push_back(dm);
					out.expected = 1;
					out.degraded = true;
					trace(ts, views, since, radius, rot_sigma, information, predicted, sure, all, proposed, 0, 0, 0, 0,
					      "degraded");
					return false;
				}
			}
			note.refused = near_other_best > -1e16 ? StrayNote::Refused::NEAR_OTHER : StrayNote::Refused::TOO_FEW;
			trace(ts, views, since, radius, rot_sigma, information, predicted, sure, all, proposed, 0, 0, 0, 0,
			      note.refused == StrayNote::Refused::NEAR_OTHER ? "near_other" : "too_few");
			return false;
		}
		const double unseen = -best.miss;
		double next = unseen;
		for (size_t i = 1; i < all.size(); i++) {
			if ((all[i].p - best.p).norm() > 0.02 || best.q.angularDistance(all[i].q) > 0.12) {
				next = std::max(next, all[i].score);
				break;
			}
		}
		const double need = kNeedBase + 3 * std::log(1 + 2 * radius / kSearchCellM);
		double stray = best.stray;
		for (size_t i = 1; i < all.size() && all[i].score > best.score - kNeedOverNext; i++) {
			stray = std::max(stray, all[i].stray);
		}
		const double margin = stray > 0 ? kNeedOverNext : need_over_next(since);
		const bool little = !sure && best.score - unseen <= need;
		const bool agreed = agree_enabled && little && stray == 0 && best.score - next > margin &&
		                    agrees_over_pictures(ts, best, best.score - unseen, need, since);
		if (little && !agreed) {
			note.refused = StrayNote::Refused::EVIDENCE;
			trace(ts, views, since, radius, rot_sigma, information, predicted, sure, all, proposed, unseen, next, need, margin, "evidence");
			return false;
		}
		if (!sure && best.score - next <= margin) {
			note.refused = StrayNote::Refused::MARGIN;
			trace(ts, views, since, radius, rot_sigma, information, predicted, sure, all, proposed, unseen, next, need, margin, "margin");
			return false;
		}
		note.graded = !sure && best.score - next <= kNeedOverNext;

		if (probation > 0) {
			if ((double)best.m.size() < kProbationSeen * best.expected) {
				trace(ts, views, since, radius, rot_sigma, information, predicted, sure, all, proposed, unseen, next, need, margin, "probation");
				running_ = false;
				return false;
			}
			probation--;
		}
		trace(ts, views, since, radius, rot_sigma, information, predicted, sure, all, proposed, unseen, next, need, margin, sure ? "taken_sure" : agreed ? "taken_agreed" : "taken");

		pending.clear();
		correct(views, best);
		if (!running_) {
			return false;
		}
		since_lost = since > kLostS ? 1 : std::min(since_lost + 1, kNearOtherExposures);
		seen_ns = ts;
		for (const Match &m : best.m) {
			views[m.view].used[m.blob] = true;
		}
		const Matrix3d R = q.toRotationMatrix();
		for (View &view : views) {
			for (const Led &l : leds) {
				const Vector3d X = view.R.transpose() * (p + R * l.position - view.p);
				const double d = X.norm();
				for (size_t b = 0; b < view.rays.size() && d > 0.03; b++) {
					if ((view.rays[b] - X / d).norm() * d < kOwnBlobM) {
						view.used[b] = true;
					}
				}
			}
		}
		out.position = p;
		out.orientation = q;
		out.matches = best.m;
		out.expected = best.expected;
		return true;
	}

public:
	//! Where the device is at @p ts (the cameras' and display's clock): the state carried on by the samples since.
	bool
	pose_at(int64_t ts, Vector3d &op, Vector3d &ov, Quaterniond &oq, Vector3d &ow) const
	{
		std::lock_guard<std::mutex> g(lock);
		if (!shown.running) {
			return false;
		}
		const Vector3d &bg = shown.bg, &ba = shown.ba;
		const int64_t to = ts + (int64_t)(shown.td * 1e9);
		op = shown.p;
		ov = shown.v;
		oq = shown.q;
		int64_t at = shown.t;
		Vector3d lg = shown.last_gyro, la = shown.last_accel;
		for (const Imu &s : recent) {
			if (s.t > to) {
				break;
			}
			const double dt = (double)(s.t - at) / 1e9;
			if (dt > 0) {
				integrate(op, ov, oq, (s.gyro + lg) / 2 - bg, (s.accel + la) / 2 - ba, dt);
				at = s.t;
			}
			lg = s.gyro;
			la = s.accel;
		}
		// Past the newest sample (or a little before the state): straight on.
		const double dt = std::clamp((double)(to - at) / 1e9, -0.1, 0.1);
		const Vector3d w = lg - bg;
		op += ov * dt;
		oq = (oq * exp_q(w * dt)).normalized();
		ow = oq * w;
		return op.allFinite() && ov.allFinite();
	}

	//! The device with the surer position goes first when two want the same blobs.
	double
	uncertainty() const
	{
		std::lock_guard<std::mutex> g(lock);
		return shown.running ? shown.uncertainty : 1e9;
	}
};

} // namespace xrt::tracking::constellation::joint
