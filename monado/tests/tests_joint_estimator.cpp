// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Tests of the one-model controller tracker (joint_estimator.hpp) on a simulated ring of LEDs.
 */
#include "joint_estimator.hpp"

#include "catch_amalgamated.hpp"

#include <random>

using namespace xrt::tracking::constellation::joint;

namespace {

struct Sim
{
	std::vector<Led> leds;
	std::vector<View> cameras;
	std::mt19937 rng{1};
	std::normal_distribution<double> noise{0.0, 0.0005};
	int64_t imu_ns = 0;

	Sim()
	{
		std::uniform_real_distribution<double> u(-0.012, 0.012);
		for (int i = 0; i < 17; i++) {
			const double a = 2 * M_PI * i / 17;
			const Vector3d n(std::cos(a), std::sin(a), 0.3);
			leds.push_back({Vector3d(0.065 * std::cos(a), 0.065 * std::sin(a), u(rng)), n.normalized()});
		}
		for (double x : {-0.05, 0.05}) {
			for (double y : {-0.04, 0.04}) {
				View v;
				v.p = Vector3d(x, y, 0);
				v.R = exp_q(Vector3d(y * 6, -x * 6, 0)).toRotationMatrix();
				cameras.push_back(v);
			}
		}
	}

	static Vector3d
	position(double t)
	{
		return {0.15, -0.1 + 0.3 * std::sin(6 * t), -0.4};
	}

	static Quaterniond
	orientation(double t)
	{
		return exp_q(Vector3d(1.0 * std::sin(6 * t + 0.4), 0.2, 0));
	}

	void
	imu(Estimator &e, double until)
	{
		for (; imu_ns <= (int64_t)(until * 1e9); imu_ns += 2500000) {
			const double t = (double)imu_ns / 1e9, h = 1e-3;
			const Vector3d a = (position(t + h) + position(t - h) - 2 * position(t)) / (h * h);
			const Vector3d w = log_q(orientation(t - h).conjugate() * orientation(t + h)) / (2 * h);
			e.push_imu(imu_ns, w, orientation(t).conjugate() * (a + Vector3d(0, kGravity, 0)));
		}
	}

	std::vector<View>
	see(double t, size_t most = 99)
	{
		std::vector<View> out = cameras;
		const Matrix3d R = orientation(t).toRotationMatrix();
		for (View &v : out) {
			for (const Led &l : leds) {
				const Vector3d X = v.R.transpose() * (position(t) + R * l.position - v.p);
				if (X.z() < 0 && X.normalized().dot(v.R.transpose() * R * l.normal) < -0.35 && v.rays.size() < most) {
					v.rays.push_back((X.normalized() + Vector3d(noise(rng), noise(rng), noise(rng))).normalized());
				}
			}
			v.used.assign(v.rays.size(), false);
		}
		return out;
	}
};

} // namespace

TEST_CASE("joint estimator follows a fast swing and finds it again")
{
	Sim sim;
	Estimator e;
	e.set_leds(sim.leds);
	sim.imu(e, 0.1);
	e.start(100000000, Sim::position(0.1), Sim::orientation(0.1));
	REQUIRE(e.running());

	int seen = 0, shown = 0;
	double back = -1;
	for (int i = 1; i < 360; i++) {
		const double t = 0.1 + i / 60.0;
		sim.imu(e, t + 0.005);
		const bool hidden = t > 2.0 && t < 3.0;
		std::vector<View> views = sim.see(t, hidden ? 0 : t < 4.0 ? 99 : 2);
		Result r;
		const bool found = e.update((int64_t)(t * 1e9), views, {}, r);
		if (hidden) {
			CHECK_FALSE(found);
			continue;
		}
		shown++;
		if (!found) {
			continue;
		}
		seen++;
		if (t > 3.0 && back < 0) {
			back = t - 3.0;
		}
		CHECK((r.position - Sim::position(t)).norm() < 0.02);
		CHECK(r.orientation.angularDistance(Sim::orientation(t)) < 0.1);
	}
	CHECK(seen > 0.9 * shown);
	CHECK(back >= 0);
	CHECK(back < 0.3);
}

TEST_CASE("joint estimator doesn't find a device that isn't there")
{
	Sim sim;
	Estimator e;
	e.set_leds(sim.leds);
	sim.imu(e, 0.1);
	e.start(100000000, Sim::position(0.1), Sim::orientation(0.1));
	std::uniform_real_distribution<double> u(-1, 1);
	int found = 0;
	for (int i = 1; i < 240; i++) {
		const double t = 0.1 + i / 60.0;
		sim.imu(e, t + 0.005);
		std::vector<View> views = sim.cameras;
		for (View &v : views) {
			for (int b = 0; b < 6; b++) {
				v.rays.push_back(Vector3d(u(sim.rng), u(sim.rng), -1).normalized());
			}
			v.used.assign(v.rays.size(), false);
		}
		Result r;
		found += e.update((int64_t)(t * 1e9), views, {}, r);
	}
	CHECK(found == 0);
	// Given up after 5 s without it.
	std::vector<View> views = sim.cameras;
	Result r;
	sim.imu(e, 6.0);
	e.update(6000000000, views, {}, r);
	CHECK_FALSE(e.running());
}

TEST_CASE("joint estimator doesn't take the other device's spare LEDs after a loss")
{
	Sim sim;
	Estimator e;
	e.set_leds(sim.leds);
	sim.imu(e, 0.1);
	e.start(100000000, Sim::position(0.1), Sim::orientation(0.1));
	for (int i = 1; i < 240; i++) {
		const double t = 0.1 + i / 60.0;
		sim.imu(e, t + 0.005);
		const bool hidden = t > 2.0 && t < 3.0;
		const bool few = t >= 3.0 && t < 3.5;
		// Back with two LEDs a camera while another device is said to be 10 cm away: too few to tell them apart there.
		std::vector<View> views = sim.see(t, hidden ? 0 : few ? 2 : 99);
		std::vector<Vector3d> others;
		if (t > 2.0) {
			others.push_back(Sim::position(t) + Vector3d(0.10, 0, 0));
		}
		Result r;
		const bool found = e.update((int64_t)(t * 1e9), views, others, r);
		if (hidden || few) {
			CHECK_FALSE(found);
		}
		// With all its LEDs it is found next to the other one too.
		if (t > 3.7) {
			CHECK(found);
			CHECK((r.position - Sim::position(t)).norm() < 0.02);
		}
	}
}

namespace {

//! Feeds the true trajectory's IMU up to @p until, adding the constant accelerometer bias @p bias from @p bias_from
//! on (none before). A bias introduced after the state has settled is one the estimator has not learned yet, so a
//! coast started there drifts — the case a degraded one-LED bearing has something to correct.
void
imu_phase(Sim &sim, Estimator &e, double until, double bias_from, const Vector3d &bias)
{
	for (; sim.imu_ns <= (int64_t)(until * 1e9); sim.imu_ns += 2500000) {
		const double t = (double)sim.imu_ns / 1e9, h = 1e-3;
		const Vector3d a = (Sim::position(t + h) + Sim::position(t - h) - 2 * Sim::position(t)) / (h * h);
		const Vector3d w = log_q(Sim::orientation(t - h).conjugate() * Sim::orientation(t + h)) / (2 * h);
		const Vector3d b = t >= bias_from ? bias : Vector3d::Zero();
		e.push_imu(sim.imu_ns, w, Sim::orientation(t).conjugate() * (a + b + Vector3d(0, kGravity, 0)));
	}
}

//! The close-range collapse: the device's single LED as one camera sees it, the other cameras blind.
std::vector<View>
see_one_led(const Sim &sim, double t)
{
	std::vector<View> out = sim.cameras;
	const Matrix3d R = Sim::orientation(t).toRotationMatrix();
	bool added = false;
	for (View &v : out) {
		if (added) {
			break;
		}
		for (const Led &l : sim.leds) {
			const Vector3d X = v.R.transpose() * (Sim::position(t) + R * l.position - v.p);
			if (X.z() < 0 && X.normalized().dot(v.R.transpose() * R * l.normal) < -0.35) {
				v.rays.push_back(X.normalized());
				added = true;
				break;
			}
		}
	}
	for (View &v : out) {
		v.used.assign(v.rays.size(), false);
	}
	return out;
}

struct DegradedRun
{
	double err = 0;     //!< Mean position error over the single-LED window.
	int fixes = 0;      //!< Full poses claimed in that window.
	int degraded = 0;   //!< Exposures the one-LED bearing corrected.
	double rot_err = 0; //!< Worst rotation error in the window.
};

//! Track with all LEDs for a second on exact IMU (state and biases settle), then collapse to one visible LED for
//! 0.4 s while a fresh accelerometer bias starts. Returns the coast's error, fixes claimed, corrections and rotation.
DegradedRun
run_single_led(bool degraded_mode)
{
	Sim sim;
	Estimator e;
	e.set_leds(sim.leds);
	e.degraded_enabled = degraded_mode;
	imu_phase(sim, e, 0.1, 1e9, Vector3d::Zero());
	e.start(100000000, Sim::position(0.1), Sim::orientation(0.1));
	const Vector3d bias(0.4, 0, 0);
	DegradedRun out;
	int n = 0;
	for (int i = 1; i < 120; i++) {
		const double t = 0.1 + i / 60.0;
		imu_phase(sim, e, t + 0.005, 1.0, bias);
		const bool single = t >= 1.0 && t < 1.4;
		std::vector<View> views = single ? see_one_led(sim, t) : sim.see(t);
		Result r;
		const bool found = e.update((int64_t)(t * 1e9), views, {}, r);
		if (!single) {
			continue;
		}
		if (found) {
			out.fixes++;
		}
		if (r.degraded) {
			out.degraded++;
		}
		Vector3d op, ov;
		Quaterniond oq;
		Vector3d ow;
		if (e.pose_at((int64_t)(t * 1e9), op, ov, oq, ow)) {
			out.err += (op - Sim::position(t)).norm();
			out.rot_err = std::max(out.rot_err, oq.angularDistance(Sim::orientation(t)));
			n++;
		}
	}
	out.err = n > 0 ? out.err / n : 1e9;
	return out;
}

} // namespace

TEST_CASE("degraded mode steers on the one LED and claims no full fix")
{
	const DegradedRun off = run_single_led(false);
	const DegradedRun on = run_single_led(true);
	// Works as designed: the one LED's bearing keeps the drifting coast closer than IMU alone. Simulated with a
	// fresh accel bias and one visible LED, this cut the coast's mean position error about tenfold (2.1 cm -> 0.2 cm)
	// over 24/24 exposures, claiming no full fix and leaving rotation to the IMU (worst 1.7 deg).
	CHECK(on.err < off.err);
	CHECK(on.degraded > 0);
	// No bad behaviour: a degraded exposure is not a fix (the loss is not masked) and one LED does not spin the pose.
	CHECK(on.fixes == 0);
	CHECK(off.fixes == 0);
	CHECK(on.rot_err < 0.1);
	INFO("collapse position error: off " << off.err << " m, on " << on.err << " m; " << on.degraded
	     << " corrected exposures; worst rotation " << on.rot_err << " rad");
}

TEST_CASE("degraded mode stays off once the prediction is stale")
{
	Sim sim;
	Estimator e;
	e.set_leds(sim.leds);
	e.degraded_enabled = true;
	sim.imu(e, 0.1);
	e.start(100000000, Sim::position(0.1), Sim::orientation(0.1));
	// Track with all LEDs, go blind for 0.6 s so the prediction outlives kDegradedMaxSinceS, then show one LED.
	int stale_exposures = 0, stale_degraded = 0;
	for (int i = 1; i < 110; i++) {
		const double t = 0.1 + i / 60.0;
		sim.imu(e, t + 0.005);
		const bool gap = t >= 1.0 && t < 1.6;
		const bool one_after = t >= 1.6 && t < 1.8;
		std::vector<View> views = gap ? sim.see(t, 0) : one_after ? see_one_led(sim, t) : sim.see(t);
		Result r;
		e.update((int64_t)(t * 1e9), views, {}, r);
		if (one_after) {
			stale_exposures++;
			stale_degraded += r.degraded ? 1 : 0;
		}
	}
	// A stale prediction's bearing is not trusted: nothing is corrected.
	CHECK(stale_exposures > 0);
	CHECK(stale_degraded == 0);
}
