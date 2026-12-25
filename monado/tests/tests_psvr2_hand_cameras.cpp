// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  When hand tracking has the bottom pair at full size and when all four cameras (psvr2_hand_cameras.h).
 */
#include "catch_amalgamated.hpp"

#include "psvr2_hand_cameras.h"

#include <functional>
#include <vector>

namespace {

constexpr int64_t kMs = U_TIME_1MS_IN_NS;

enum Where
{
	FRONT,    //!< every picture has it
	ABOVE,    //!< straight ahead and high: only the full-size pictures have it
	UP_SIDE,  //!< only a top camera has it
	NOWHERE,  //!< out of all pictures, and not where a top camera looks
};

//! The headset sends one kind of picture, and none for a while at each change.
struct Play
{
	psvr2_hand_cameras c = {};
	psvr2_hand_sight hand[2] = {};
	int64_t ts = 10000 * kMs;
	int64_t switch_ms = 400;
	bool room = false;  //!< Room View is on: the full-size pictures, whatever is asked for
	bool top_blind = false; //!< the top cameras never see a hand
	bool sends_all = false;
	int64_t none_until = 0;
	std::vector<int64_t> on, off; //!< when it changed its mind

	//! @p where: each hand's place, by the ms since the start.
	void
	run(int64_t for_ms, const std::function<void(int64_t, Where[2])> &where, const std::function<void(int64_t)> &then = nullptr)
	{
		const int64_t start = ts;
		for (; ts - start < for_ms * kMs; ts += 1000 * kMs / 60) {
			if (sends_all != (c.all && !room) && none_until == 0) {
				none_until = ts + switch_ms * kMs;
			}
			if (ts < none_until) {
				continue;
			}
			if (none_until != 0) {
				none_until = 0;
				sends_all = c.all && !room;
			}
			Where w[2] = {FRONT, FRONT};
			where((ts - start) / kMs, w);
			for (int h = 0; h < 2; h++) {
				const bool top = sends_all && w[h] == UP_SIDE && !top_blind;
				if (top || w[h] == FRONT || (w[h] == ABOVE && !sends_all)) {
					hand[h].ns = ts;
					hand[h].by_top = top;
				}
				hand[h].in_full = w[h] == FRONT || w[h] == ABOVE;
				hand[h].in_small = w[h] == FRONT || w[h] == UP_SIDE;
				hand[h].up_side = w[h] == UP_SIDE;
			}
			if (then) {
				then((ts - start) / kMs);
			}
			const bool was = c.all;
			const bool now = psvr2_hand_cameras_choose(&c, hand, !sends_all, ts);
			CHECK(now == c.all);
			if (now != was) {
				(now ? on : off).push_back((ts - start) / kMs);
			}
		}
	}
};

} // namespace

TEST_CASE("hand cameras: the bottom pair at full size, unless a hand is up and to the side")
{
	const Where w = GENERATE(FRONT, ABOVE, NOWHERE);
	CAPTURE(w);
	Play p;
	p.run(5000, [&](int64_t t, Where at[2]) {
		at[0] = t > 1000 ? w : FRONT;
		at[1] = t > 3000 ? w : FRONT;
	});
	CHECK(p.on.empty());
}

TEST_CASE("hand cameras: hands never seen don't turn the top ones on")
{
	Play p;
	p.run(3000, [&](int64_t, Where at[2]) { at[0] = at[1] = UP_SIDE; });
	CHECK(p.on.empty());
}

TEST_CASE("hand cameras: a hand that leaves up and to the side gets the top ones after 0.1 s, also with the other in use")
{
	const Where other = GENERATE(FRONT, NOWHERE);
	const int hd = GENERATE(0, 1);
	CAPTURE(other, hd);
	Play p;
	p.run(3000, [&](int64_t t, Where at[2]) {
		at[hd] = t > 1000 ? UP_SIDE : FRONT;
		at[1 - hd] = other;
	});
	REQUIRE(p.on.size() == 1);
	CHECK(p.on[0] >= 1080);
	CHECK(p.on[0] <= 1140);
	CHECK(p.off.empty()); // it's found there and stays
	CHECK(p.hand[hd].by_top);
}

TEST_CASE("hand cameras: a picture or two without the hand is no reason")
{
	Play p;
	p.run(3000, [&](int64_t t, Where at[2]) { at[0] = t % 500 > 430 ? UP_SIDE : FRONT; });
	CHECK(p.on.empty());
}

TEST_CASE("hand cameras: not when the other hand would be lost by it")
{
	Play p;
	p.run(3000, [&](int64_t t, Where at[2]) {
		at[0] = t > 1000 ? UP_SIDE : FRONT;
		at[1] = ABOVE;
	});
	CHECK(p.on.empty());
}

TEST_CASE("hand cameras: where the other hand was long ago doesn't turn the top ones off")
{
	Play p;
	p.run(6000, [&](int64_t t, Where at[2]) {
		at[0] = t > 4000 ? UP_SIDE : FRONT;
		at[1] = FRONT;
		if (t > 1000) { // gone since then, from where only the full-size pictures reach
			p.hand[1].ns = std::min(p.hand[1].ns, (int64_t)11000 * kMs);
			at[1] = NOWHERE;
		}
	}, [&](int64_t t) {
		if (t > 1000) {
			p.hand[1].in_full = true;
		}
	});
	CHECK(p.on.size() == 1);
	CHECK(p.off.empty());
}

TEST_CASE("hand cameras: back to full size when the other hand goes where only that has it")
{
	Play p;
	p.run(5000, [&](int64_t t, Where at[2]) {
		at[0] = t > 1000 ? UP_SIDE : FRONT;
		at[1] = t > 3000 ? ABOVE : FRONT;
	});
	CHECK(p.on.size() == 1); // and not again while that's so
	REQUIRE(p.off.size() == 1);
	CHECK(p.off[0] >= 3080);
	CHECK(p.off[0] <= 3140);
}

TEST_CASE("hand cameras: off once the hand has been back for 0.7 s, and on again no sooner than 1 s after")
{
	Play p;
	p.run(8000, [&](int64_t t, Where at[2]) { at[0] = (t > 1000 && t < 2500) || t > 4000 ? UP_SIDE : FRONT; });
	REQUIRE(p.off.size() == 1);
	CHECK(p.off[0] >= 3150);
	CHECK(p.off[0] <= 3250);
	REQUIRE(p.on.size() == 2);
	// Full-size pictures are back at about 3.6 s.
	CHECK(p.on[1] >= 4580);
	CHECK(p.on[1] <= 4700);
}

TEST_CASE("hand cameras: a hand going in and out at the edge doesn't switch them each time")
{
	Play p;
	p.run(12000, [&](int64_t t, Where at[2]) { at[0] = t > 1000 && t % 800 > 400 ? UP_SIDE : FRONT; });
	CHECK(p.on.size() == 1);
	CHECK(p.off.empty());
}

TEST_CASE("hand cameras: off after 1 s without finding it, and then less and less often")
{
	Play p;
	p.top_blind = true;
	// Seen in front for 0.3 s and gone for 0.7 s, over and over.
	p.run(70000, [&](int64_t t, Where at[2]) {
		at[0] = p.sends_all || t % 1000 > 300 ? UP_SIDE : FRONT;
	});
	REQUIRE(p.on.size() >= 6);
	REQUIRE(p.off.size() >= 5);
	CHECK(p.off[0] - p.on[0] >= 1380); // 0.4 s until the pictures come, then 1 s
	CHECK(p.off[0] - p.on[0] <= 1480);
	const int64_t wait[5] = {2000, 4000, 8000, 16000, 16000};
	for (int i = 0; i < 5; i++) {
		const int64_t was = p.on[i + 1] - p.off[i] - 400;
		CAPTURE(i, was);
		CHECK(was >= wait[i] - 20);
		CHECK(was <= wait[i] + 1050); // the next time it leaves
	}
}

TEST_CASE("hand cameras: found once, the next time is after 1 s again")
{
	Play p;
	p.top_blind = true;
	p.run(5000, [&](int64_t t, Where at[2]) { at[0] = p.sends_all || t % 1000 > 300 ? UP_SIDE : FRONT; });
	REQUIRE(p.off.size() == 1);
	p.top_blind = false;
	p.on.clear(), p.off.clear();
	p.run(20000, [&](int64_t t, Where at[2]) { at[0] = t % 5000 > 3000 ? UP_SIDE : FRONT; });
	REQUIRE(p.on.size() >= 3);
	CHECK(p.on[2] - p.on[1] <= 5100);
	CHECK(p.on[2] - p.on[1] >= 4900);
}

TEST_CASE("hand cameras: a hand gone for more than a second isn't one that just left")
{
	Play p;
	p.run(1000, [&](int64_t, Where at[2]) { at[0] = FRONT; });
	p.run(3000, [&](int64_t t, Where at[2]) { at[0] = t < 1500 ? NOWHERE : UP_SIDE; });
	CHECK(p.on.empty());
}

TEST_CASE("hand cameras: while the room is shown the wish is given up, and it doesn't count as not found")
{
	Play p;
	p.room = true;
	p.run(6000, [&](int64_t t, Where at[2]) { at[0] = t > 1000 ? UP_SIDE : FRONT; });
	REQUIRE(p.on.size() == 1);
	REQUIRE(p.off.size() == 1);
	CHECK(p.off[0] - p.on[0] >= 1980);
	CHECK(p.off[0] - p.on[0] <= 2060);
	CHECK_FALSE(p.c.all);
	p.room = false;
	p.on.clear();
	p.run(3000, [&](int64_t t, Where at[2]) { at[0] = t > 1100 ? UP_SIDE : FRONT; });
	REQUIRE(p.on.size() == 1);
	CHECK(p.on[0] <= 1250);
}

TEST_CASE("hand cameras: Room View turned on while all four are in use")
{
	Play p;
	p.run(2500, [&](int64_t t, Where at[2]) { at[0] = t > 1000 ? UP_SIDE : FRONT; });
	REQUIRE(p.c.all);
	p.room = true;
	p.run(5000, [&](int64_t, Where at[2]) { at[0] = UP_SIDE; });
	CHECK_FALSE(p.c.all);
	CHECK(p.on.size() == 1);
}
