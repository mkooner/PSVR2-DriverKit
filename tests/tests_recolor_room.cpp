// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-recolor's room (recolor_room.hpp): the live colour, steadied over guesses where the picture didn't change.
 */
#include "recolor_room.hpp"

#include "catch_amalgamated.hpp"

#include <memory>

using namespace recolor;

namespace {

constexpr float kAngle = (float)(M_PI * 150 / 180);

struct Fixture
{
	std::unique_ptr<recolor_shm> shm = std::make_unique<recolor_shm>();
	std::unique_ptr<recolor_map> map = std::make_unique<recolor_map>();
	Room room;

	Fixture()
	{
		room.angle = kAngle;
		room.styled = false; // the guesses as they are (no tint out, no spread): only the steadying is seen
		turn(0);
		light(0.2f);
	}

	//! Both cameras turned left by @p deg.
	void
	turn(float deg)
	{
		const float a = deg * (float)M_PI / 180 / 2;
		for (int e = 0; e < 2; e++) {
			shm->q[e][0] = 0;
			shm->q[e][1] = sinf(a);
			shm->q[e][2] = 0;
			shm->q[e][3] = cosf(a);
		}
	}

	void
	light(float l, int from_column = 0)
	{
		for (int e = 0; e < 2; e++) {
			for (int i = 0; i < PIXELS; i++) {
				if (i % N >= from_column) {
					shm->y[e][i] = l;
				}
			}
		}
	}

	//! a = @p left on the left half of each picture, -left on the right half; b 0 (every guess as strong: the same gain).
	std::vector<float>
	guess(float left)
	{
		std::vector<float> ab(4 * PIXELS, 0);
		for (int e = 0; e < 2; e++) {
			for (int i = 0; i < PIXELS; i++) {
				ab[e * 2 * PIXELS + i] = i % N < N / 2 ? left : -left;
			}
		}
		return ab;
	}

	float
	a_at(int e, int x, int y) const
	{
		return map->live[e][0][y * N + x];
	}

	void
	show(const std::vector<float> &ab)
	{
		room.look(*shm);
		room.live(ab, *shm, *map);
	}
};

} // namespace

TEST_CASE("Recolor room: a guess that differs on a picture that didn't change keeps some of the colour so far")
{
	Fixture f;
	f.show(f.guess(10)); // toned: gain 9 / 10 -> +-9
	CHECK(f.a_at(0, 40, 128) == Catch::Approx(9).margin(0.01));
	f.show(f.guess(-10));
	// -9 + (9 - -9) * 0.6
	CHECK(f.a_at(0, 40, 128) == Catch::Approx(1.8).margin(0.05));
	CHECK(f.a_at(1, 200, 128) == Catch::Approx(-1.8).margin(0.05));
}

TEST_CASE("Recolor room: where the picture changed (something moved there) the new guess alone")
{
	Fixture f;
	f.show(f.guess(10));
	f.light(0.6f, N / 2); // the right half got brighter: something else is there
	f.show(f.guess(-10));
	CHECK(f.a_at(0, 40, 128) == Catch::Approx(1.8).margin(0.05)); // the left half is as it was
	CHECK(f.a_at(0, 200, 128) == Catch::Approx(9).margin(0.01));  // the right half: the new guess, +9
}

TEST_CASE("Recolor room: steady 0, every guess as it is")
{
	Fixture f;
	f.room.steady = 0;
	f.show(f.guess(10));
	f.show(f.guess(-10));
	CHECK(f.a_at(0, 40, 128) == Catch::Approx(-9).margin(0.01));
}

TEST_CASE("Recolor room: the head turned, the colour so far stays with the room, not with the picture")
{
	Fixture f;
	f.show(f.guess(10)); // the room's left half +9, its right half -9
	f.turn(20);          // the head turns 20 degrees left: what was in the middle moves right in the picture
	// A guess with no a at all (b only, as strong): what's left of a is the colour so far, carried with the room.
	std::vector<float> b_only(4 * PIXELS, 0);
	for (int e = 0; e < 2; e++) {
		for (int i = 0; i < PIXELS; i++) {
			b_only[(e * 2 + 1) * PIXELS + i] = 10;
		}
	}
	f.show(b_only);
	// The edge between the room's halves was at column 128; 20 degrees is 34 columns of 150 degrees' 256. (The picture's
	// left 34 columns show what the last picture didn't: no colour so far there.)
	int edge = -1;
	for (int x = 60; x < N && edge < 0; x++) {
		edge = f.a_at(0, x, 128) < 0 ? x : -1;
	}
	CAPTURE(edge);
	CHECK(std::abs(edge - (128 + 34)) <= 2);
	CHECK(f.a_at(0, 80, 128) == Catch::Approx(9 * 0.6).margin(0.1));
	CHECK(f.a_at(0, 220, 128) == Catch::Approx(-9 * 0.6).margin(0.1));
	CHECK(f.a_at(0, 10, 128) == Catch::Approx(0).margin(0.01));
}
