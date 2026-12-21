// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the fit-error trust (psvr2_ht_fit_trust.h): the doubt Mercury's fit error puts on
 *         a result, faded by the palm's speed. Values pinned from the shipped smooth_hand formula.
 */
#include "catch_amalgamated.hpp"

#include "psvr2_ht_fit_trust.h"

#include <cmath>

using Catch::Approx;

TEST_CASE("fit trust: full trust to 0.06, then doubt fading with speed, floored")
{
	CHECK(psvr2_ht_fit_trust(0.06f, 0.0f) == 1.0f); // the guard is strict >
	CHECK(psvr2_ht_fit_trust(0.03f, 0.0f) == 1.0f);
	CHECK(psvr2_ht_fit_trust(-1.0f, 0.0f) == 1.0f); // unknown error
	CHECK(psvr2_ht_fit_trust(NAN, 0.0f) == 1.0f);

	CHECK(psvr2_ht_fit_trust(0.12f, 0.0f) == Approx(0.5f));  // doubt = 1 - max(0.3, 0.5)
	CHECK(psvr2_ht_fit_trust(0.12f, 0.4f) == Approx(0.75f)); // speed fade 0.5
	CHECK(psvr2_ht_fit_trust(0.12f, 0.8f) == 1.0f);          // no doubt from 0.8 m/s
	CHECK(psvr2_ht_fit_trust(0.12f, 1.2f) == 1.0f);          // fade clamped at 0

	CHECK(psvr2_ht_fit_trust(1.0f, 0.0f) == Approx(0.3f)); // doubt floors at 0.7
	CHECK(psvr2_ht_fit_trust(6.0f, 0.0f) == Approx(0.3f));
}

TEST_CASE("fit trust: trust falls monotonically as the fit error grows")
{
	float last = 1.0f;
	for (float e = 0.06f; e < 10.0f; e += 0.1f) {
		const float t = psvr2_ht_fit_trust(e, 0.0f);
		CHECK(t <= last + 1e-6f);
		last = t;
	}
	CHECK(last == Approx(0.3f));
}
