// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for a bare hand's click in SteamVR's dashboard (ovrn_dash_click.hpp).
 */
#include "ovrn_dash_click.hpp"

#include "catch_amalgamated.hpp"

using namespace ovrn::dash;

namespace {

constexpr int64_t ms = 1000000;

struct Result
{
	int presses = 0;
	int64_t first = -1, last = -1; //!< ms, down
	bool down = false;
};

//! @p pinches of @p held ms, @p gap apart, at @p hz, followed until 300 ms after.
Result
run(Click &c, int64_t held, int pinches = 1, int64_t gap = 100, int hz = 90, int64_t t0 = 1000)
{
	Result r;
	const int64_t step = 1000000000LL / hz, all = pinches * (held + gap) + 300;
	for (int64_t t = 0; t < all * ms; t += step) {
		const int64_t in = t / ms;
		const bool pinched = in < pinches * (held + gap) && in % (held + gap) < held;
		const bool down = c.update(t0 * ms + t, pinched);
		r.presses += down && !r.down ? 1 : 0;
		if (down) {
			r.first = r.first < 0 ? in : r.first;
			r.last = in;
		}
		r.down = down;
	}
	return r;
}

} // namespace

TEST_CASE("dash click: a pinch clicks once, a little later, as long")
{
	for (int hz : {60, 72, 90, 120}) {
		for (int64_t held : {50, 100, 400, 3000}) {
			Click c;
			const Result r = run(c, held, 1, 100, hz);
			CHECK(r.presses == 1);
			CHECK(r.first >= 59);
			CHECK(r.first <= 59 + 2 * 1000 / hz);
			CHECK(r.last - r.first >= held - 2 * 1000 / hz - 1);
			CHECK(r.last - r.first <= held + 1000 / hz + 1);
			CHECK_FALSE(r.down);
		}
	}
}

TEST_CASE("dash click: the click begins only after the pinch has, at any rate")
{
	// What makes one pinch enough: the trigger (which moves the laser) is down for a while before the click.
	Click c;
	CHECK_FALSE(c.update(1000 * ms, false));
	for (int64_t t = 1000; t < 1060; t += 5) {
		CHECK_FALSE(c.update(t * ms, true));
	}
	CHECK(c.update(1060 * ms, true));
}

TEST_CASE("dash click: quick pinches each click, also shorter than the delay")
{
	for (int64_t held : {20, 33, 45}) {
		for (int n : {1, 2, 3, 5}) {
			Click c;
			const Result r = run(c, held, n, 45);
			CHECK(r.presses == n);
			CHECK_FALSE(r.down);
		}
	}
}

TEST_CASE("dash click: a slow frame doesn't swallow a click")
{
	Click c;
	c.update(1000 * ms, true);
	c.update(1033 * ms, false);
	// Nothing for 200 ms: press, then release on the next frame.
	CHECK(c.update(1233 * ms, false));
	CHECK_FALSE(c.update(1244 * ms, false));
	CHECK_FALSE(c.update(1255 * ms, false));
}

TEST_CASE("dash click: a lost hand lets go and what was to come doesn't")
{
	Click c;
	c.update(1000 * ms, true);
	c.reset();
	for (int64_t t = 1010; t < 1200; t += 11) {
		CHECK_FALSE(c.update(t * ms, false));
	}
	c.update(1300 * ms, true);
	CHECK(c.update(1400 * ms, true));
	c.reset();
	CHECK_FALSE(c.update(1411 * ms, false));
	// And it works again after.
	CHECK(run(c, 100, 1, 100, 90, 2000).presses == 1);
}

TEST_CASE("dash click: a flickering pinch never leaves it down")
{
	Click c;
	for (int i = 0; i < 101; i++) {
		c.update((1000 + i * 3) * ms, i % 2 == 0);
	}
	bool down = true;
	for (int i = 0; i < 40; i++) {
		down = c.update((1400 + i * 11) * ms, false);
	}
	CHECK_FALSE(down);
}
