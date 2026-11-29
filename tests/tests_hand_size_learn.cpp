// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the user's hand size from many good frames (hg_hand_size_learn.hpp).
 */
#include "catch_amalgamated.hpp"

#include "hg_hand_size_learn.hpp"

using xrt::tracking::hand::mercury::HandSizeLearner;
using Catch::Approx;

namespace {
void
settle(HandSizeLearner &l)
{
	for (int i = 0; i < 500; i++) {
		l.step();
	}
}
} // namespace

TEST_CASE("hand size: nothing from a few frames, then the middle one, whatever a third of them say")
{
	HandSizeLearner l(0.09f, 0.06f, 0.12f);
	CHECK(l.size() == 0.09f);
	for (int i = 0; i < HandSizeLearner::kFirst - 1; i++) {
		l.add(0.08f);
	}
	settle(l);
	CHECK(l.size() == 0.09f);
	l.add(0.08f);
	settle(l);
	CHECK(l.size() == Approx(0.08f));

	HandSizeLearner bad(0.09f, 0.06f, 0.12f);
	for (int i = 0; i < 300; i++) {
		bad.add(i % 3 == 0 ? 0.065f : 0.0921f);
	}
	settle(bad);
	CHECK(bad.size() == Approx(0.0921f));
}

TEST_CASE("hand size: bad first frames don't stay")
{
	HandSizeLearner l(0.09f, 0.06f, 0.12f);
	for (int i = 0; i < 30; i++) {
		l.add(0.07f);
	}
	settle(l);
	CHECK(l.size() == Approx(0.07f));
	for (int i = 0; i < 100; i++) {
		l.add(0.092f);
	}
	settle(l);
	CHECK(l.size() == Approx(0.092f));
}

TEST_CASE("hand size: a fit that ran into the limit measured nothing")
{
	HandSizeLearner l(0.09f, 0.06f, 0.12f);
	for (int i = 0; i < 100; i++) {
		l.add(0.06f);
		l.add(0.12f);
		l.add(NAN);
	}
	CHECK(l.count() == 0);
	settle(l);
	CHECK(l.size() == 0.09f);
}

TEST_CASE("hand size: changes slowly, keeps the newest, and only good frames are measured")
{
	HandSizeLearner l(0.09f, 0.06f, 0.12f);
	for (int i = 0; i < 50; i++) {
		l.add(0.08f);
	}
	l.step();
	CHECK(l.size() == Approx(0.09f - HandSizeLearner::kMaxStep));
	for (size_t i = 0; i < 3 * HandSizeLearner::kKeep; i++) {
		l.add(0.1f);
	}
	CHECK(l.count() == HandSizeLearner::kKeep);
	settle(l);
	CHECK(l.size() == Approx(0.1f));
	CHECK_FALSE(l.wants(false));
	int n = 0;
	for (int i = 0; i < HandSizeLearner::kEvery; i++) {
		n += l.wants(true) ? 1 : 0;
	}
	CHECK(n == HandSizeLearner::kEvery);
	n = 0;
	for (int i = 0; i < 120; i++) {
		n += l.wants(true) ? 1 : 0;
	}
	CHECK(n == 120 / HandSizeLearner::kRareEvery);
	l.reset();
	CHECK(l.size() == 0.09f);
	CHECK(l.count() == 0);
	CHECK(l.wants(true));
}
