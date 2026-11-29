// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for where two cameras' rays to a joint meet (hg_stereo_joints.hpp).
 */
#include "catch_amalgamated.hpp"

#include "hg_stereo_joints.hpp"

using namespace xrt::tracking::hand::mercury;
using Catch::Approx;

namespace {
Ray
toward(float ox, float x, float y, float z)
{
	return {{ox, 0, 0}, {3 * (x - ox), 3 * y, 3 * z}};
}
} // namespace

TEST_CASE("stereo joints: the rays meet at the joint")
{
	const Meeting m = meet(toward(0, 0.05f, -0.1f, -0.4f), toward(0.079f, 0.05f, -0.1f, -0.4f));
	REQUIRE(m.valid);
	CHECK(m.p[0] == Approx(0.05f).margin(1e-4));
	CHECK(m.p[1] == Approx(-0.1f).margin(1e-4));
	CHECK(m.p[2] == Approx(-0.4f).margin(1e-4));
	CHECK(m.miss == Approx(0.0f).margin(1e-4));
}

TEST_CASE("stereo joints: cameras that disagree up and down miss by that much")
{
	const Meeting m = meet(toward(0, 0.04f, 0.00f, -0.4f), toward(0.079f, 0.04f, 0.01f, -0.4f));
	REQUIRE(m.valid);
	CHECK(m.miss == Approx(0.01f).margin(0.0005));
	CHECK(m.p[1] == Approx(0.005f).margin(0.0005));
}

TEST_CASE("stereo joints: nothing from rays that are parallel, meet behind the cameras, or have no direction")
{
	CHECK_FALSE(meet({{0, 0, 0}, {0, 0, -1}}, {{0.079f, 0, 0}, {0, 0, -1}}).valid);
	CHECK_FALSE(meet({{0, 0, 0}, {-0.3f, 0, -1}}, {{0.079f, 0, 0}, {0.3f, 0, -1}}).valid);
	CHECK_FALSE(meet({{0, 0, 0}, {0, 0, 0}}, {{0.079f, 0, 0}, {0, 0, -1}}).valid);
}
