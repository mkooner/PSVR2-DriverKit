// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Two cameras' finds: one hand, or two things.
 */

#include "hg_detection_pair.hpp"

#include "catch_amalgamated.hpp"

#include <initializer_list>

using namespace xrt::tracking::hand::mercury;
using V = Eigen::Vector3f;

namespace {

// Metres, in the first camera's axes: x right, y up, looking along -z.
const V k_bottom(0.079f, 0, 0), k_top(0.133f, 0, 0);

bool
same(const V &in_a, const V &in_b, const V &from)
{
	return can_be_one_hand(in_a, in_b - from, from);
}

} // namespace

TEST_CASE("detection pair: a hand both cameras see is one hand")
{
	for (const V &from : {k_bottom, k_top}) {
		for (float far : {0.15f, 0.3f, 0.5f, 0.8f, 1.2f}) {
			for (float x : {-0.8f, -0.3f, 0.0f, 0.3f, 0.8f}) {
				for (float y : {-0.7f, 0.0f, 0.5f}) {
					CAPTURE(from.x(), far, x, y);
					const V p = V(x, y, -1) * far;
					CHECK(same(p, p, from));
					CHECK(same(p, p + V(0.03f, -0.03f, 0.02f), from)); // each box around another part of it
					CHECK(same(p + V(-0.03f, 0.03f, 0), p + V(0.03f, 0, 0), from));
				}
			}
		}
	}
}

TEST_CASE("detection pair: how long the directions are makes no difference")
{
	const V p(0.1f, -0.2f, -0.4f);
	CHECK(can_be_one_hand(p * 7, (p - k_top) * 0.01f, k_top));
}

TEST_CASE("detection pair: two things aren't one hand")
{
	// The hand out to the left in one camera, something out to the right in the other: the lines part.
	CHECK_FALSE(same(V(-0.4f, 0, -0.3f), V(0.6f, 0, -0.3f), k_top));
	CHECK_FALSE(same(V(-0.4f, 0, -0.3f), V(0.6f, 0, -0.3f), k_bottom));
	// The left hand and the right one, half a metre out.
	CHECK_FALSE(same(V(-0.25f, 0, -0.5f), V(0.25f, 0, -0.5f), k_top));
	// One above the other.
	CHECK_FALSE(same(V(0, 0.3f, -0.4f), V(0, -0.3f, -0.4f), k_top));
}

TEST_CASE("detection pair: behind a camera is no place for a hand")
{
	// These lines only meet behind both cameras.
	const V p(0.05f, 0, 0.6f);
	CHECK_FALSE(can_be_one_hand(-p, -(p - k_top), k_top));
}
