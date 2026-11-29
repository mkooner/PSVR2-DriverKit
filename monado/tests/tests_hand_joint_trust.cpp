// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for how much each joint of each camera counts in the 3D fit (hg_joint_trust.hpp).
 */
#include "catch_amalgamated.hpp"

#include "hg_joint_trust.hpp"

#include <cmath>

using namespace xrt::tracking::hand::mercury;
using Catch::Approx;

TEST_CASE("joint trust: full where the cameras agree or only one sees the joint, less the more they differ, never none")
{
	CHECK(JointTrust::agreement(-1.0f) == 1.0f);
	CHECK(JointTrust::agreement(NAN) == 1.0f);
	CHECK(JointTrust::agreement(0.0f) == 1.0f);
	CHECK(JointTrust::agreement(JointTrust::kAgreeM) == 1.0f);
	float last = 1.0f;
	for (float m = 0.005f; m < 0.03f; m += 0.001f) {
		const float t = JointTrust::agreement(m);
		CHECK(t <= last);
		last = t;
	}
	CHECK(JointTrust::agreement(0.012f) == Approx(0.5f));
	CHECK(JointTrust::agreement(0.5f) == JointTrust::kLeast);
}

TEST_CASE("joint trust: a camera MediaPipe is sure of counts in full, one it's about to drop half")
{
	CHECK(JointTrust::camera(0.95f) == 1.0f);
	CHECK(JointTrust::camera(0.5f) == Approx(0.5f));
	CHECK(JointTrust::camera(0.7f) == Approx(0.75f));
	CHECK(JointTrust::camera(-1.0f) == 0.5f);
}
