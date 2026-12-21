// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the feature gate (ovrn_hand_gate.hpp): A3/4a keeps aim/laser/poke/menu up while
 *         the palm and wrist are valid, whatever the per-finger joint flags say (4b may clear them).
 */
#include "ovrn_hand_gate.hpp"

#include "catch_amalgamated.hpp"

using namespace ovrn;

namespace {

HandJoints
hj(bool v0, bool v1, bool fingers)
{
	HandJoints j;
	j.joint_valid[0] = v0;
	j.joint_valid[1] = v1;
	for (int i = 2; i < HandJoints::kCount; i++) {
		j.joint_valid[i] = fingers;
	}
	return j;
}

skel::Joints
sj(bool v0, bool v1, bool fingers)
{
	skel::Joints in;
	in.valid[0] = v0;
	in.valid[1] = v1;
	for (int i = 2; i < skel::kJointCount; i++) {
		in.valid[i] = fingers;
	}
	return in;
}

} // namespace

TEST_CASE("features: an absent hand never keeps them up")
{
	CHECK(!features_up(hj(false, false, false)));
	CHECK(!features_up(hj(true, false, true))); // palm valid, wrist not: convert() drops the hand anyway
	CHECK(!features_up(hj(false, true, true))); // wrist valid, palm not
	CHECK(!features_up(sj(false, false, false)));
	CHECK(!features_up(sj(true, false, true)));
	CHECK(!features_up(sj(false, true, true)));
}

TEST_CASE("features: finger flags do not gate once palm and wrist are up")
{
	CHECK(features_up(hj(true, true, true)));
	CHECK(features_up(hj(true, true, false))); // 4b cleared every finger joint: the features stay up
	CHECK(features_up(sj(true, true, true)));
	CHECK(features_up(sj(true, true, false)));
}
