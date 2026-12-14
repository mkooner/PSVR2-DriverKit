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
