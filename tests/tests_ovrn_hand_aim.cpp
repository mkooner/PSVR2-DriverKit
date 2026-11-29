// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the bare hands' laser (ovrn_hand_aim.hpp). Made-up hands, not tracking data.
 */
#include "ovrn_hand_aim.hpp"

#include "catch_amalgamated.hpp"

#include <random>

using namespace ovrn::aim;

namespace {

constexpr int64_t kFrame = 1000000000LL / 90;

Q
turn(V axis, float a)
{
	return {std::cos(a / 2), axis.x * std::sin(a / 2), axis.y * std::sin(a / 2), axis.z * std::sin(a / 2)};
}

In
hand(int i, float x = 0.2f, float y = 1.35f)
{
	In in;
	in.t_ns = 1000000000LL + i * kFrame;
	in.head = {0, 1.6f, 0};
	in.knuckle = {x, y, -0.45f};
	return in;
}

float
angle(V a, V b)
{
	return std::atan2(length(cross(a, b)), dot(a, b)) * 57.29578f;
}

Ray
settle(Aim &a, In in, int frames, int from = 0)
{
	Ray r;
	for (int i = 0; i < frames; i++) {
		in.t_ns = hand(from + i).t_ns;
		r = a.update(in);
	}
	return r;
}

} // namespace

TEST_CASE("Hand aim: turning the wrist leaves the laser where it was")
{
	Aim a(false);
	const Ray before = settle(a, hand(0), 60);
	In in = hand(0);
	in.palm_rot = turn({1, 0, 0}, 0.5f) * turn({0, 1, 0}, 0.4f);
	CHECK(angle(settle(a, in, 60, 60).dir, before.dir) < 0.01f);
}

TEST_CASE("Hand aim: it points from the shoulder through the knuckle, the same for both hands")
{
	Aim l(true), r(false);
	const Ray a = settle(l, hand(0, -0.2f), 60), b = settle(r, hand(0, 0.2f), 60);
	CHECK(std::abs(a.dir.x + b.dir.x) < 1e-4f);
	CHECK(std::abs(a.dir.y - b.dir.y) < 1e-4f);
	const V want = unit(V{0.2f, 1.35f, -0.45f} - V{0.17f, 1.38f, 0.05f}, {});
	CHECK(angle(b.dir, want) < 0.1f);
	CHECK(length(b.pos - V{0.2f, 1.35f, -0.45f}) < 1e-3f);
}

TEST_CASE("Hand aim: a glance aside doesn't move it at once, turning the body does")
{
	Aim a(false);
	const Ray before = settle(a, hand(0), 60);
	In in = hand(0);
	in.head_rot = turn({0, 1, 0}, -1.4f);
	const float glance = angle(settle(a, in, 9, 60).dir, before.dir); // 0.1 s
	const Ray turned = settle(a, in, 400, 69);
	const V shoulder = V{0, 1.38f, 0} + rotate(in.head_rot, V{0.17f, 0, 0.05f});
	CHECK(angle(turned.dir, unit(in.knuckle - shoulder, {})) < 0.2f);
	CHECK(angle(turned.dir, before.dir) > 5.0f);
	CHECK(glance < 0.4f * angle(turned.dir, before.dir));
	In up = hand(0);
	Aim b(false);
	settle(b, up, 60);
	up.head_rot = turn({1, 0, 0}, 0.6f); // looking up or down turns no shoulder
	CHECK(angle(settle(b, up, 200, 60).dir, before.dir) < 0.1f);
}

TEST_CASE("Hand aim: a still hand's noise goes down")
{
	std::mt19937 rng(1);
	std::normal_distribution<float> n(0, 0.0015f);
	Aim a(false);
	const Ray truth = settle(a, hand(0), 60);
	float raw = 0, smooth = 0;
	for (int i = 60; i < 660; i++) {
		In in = hand(i);
		in.knuckle = in.knuckle + V{n(rng), n(rng), n(rng)};
		const V direct = unit(in.knuckle - V{0.17f, 1.38f, 0.05f}, {});
		smooth += angle(a.update(in).dir, truth.dir);
		raw += angle(direct, truth.dir);
	}
	CHECK(smooth < 0.7f * raw);
}

TEST_CASE("Hand aim: a moving hand isn't left far behind")
{
	Aim a(false);
	settle(a, hand(0), 60);
	Ray r;
	In in;
	for (int i = 60; i < 105; i++) { // 1 m/s sideways
		in = hand(i, 0.2f - (i - 60) / 90.0f);
		r = a.update(in);
	}
	CHECK(length(r.pos - in.knuckle) < 0.03f);
}

//! A hand pointing steadily whose fingers close from @p from to 0.4 in @p frames, dragging the knuckle sideways.
static Ray
close_pinch(Aim &a, int start, int frames, float *thumb = nullptr)
{
	Ray r;
	for (int i = 0; i <= frames; i++) {
		In in = hand(start + i, 0.2f + 0.02f * i / frames);
		in.pinch_known = true;
		in.thumb_index = 0.9f + (0.4f - 0.9f) * i / frames;
		in.pinched = in.thumb_index <= in.pinch_on;
		r = a.update(in);
		if (thumb) {
			*thumb = in.thumb_index;
		}
	}
	return r;
}

TEST_CASE("Hand aim: the click lands where the hand pointed before the fingers closed")
{
	In open = hand(0);
	open.pinch_known = true;
	open.thumb_index = 0.9f;
	for (int frames : {9, 18, 27}) { // a quick, a normal and a slow pinch
		Aim held(false), loose(false);
		loose.hold_on_pinch = false;
		const Ray before = settle(held, open, 60);
		settle(loose, open, 60);
		const float with = angle(close_pinch(held, 60, frames).dir, before.dir);
		const float without = angle(close_pinch(loose, 60, frames).dir, before.dir);
		CHECK(held.holding());
		CHECK(with < 0.3f * without);
	}
}

TEST_CASE("Hand aim: fingers that come close without a pinch never hold the laser")
{
	std::mt19937 rng(5);
	std::normal_distribution<float> n(0, 0.08f);
	Aim a(false), loose(false);
	loose.hold_on_pinch = false;
	int held = 0;
	float worst = 0;
	for (int i = 0; i < 3000; i++) {
		In in = hand(i, 0.2f + 0.1f * std::sin(i * 0.03f));
		in.pinch_known = true;
		in.thumb_index = std::max(0.51f, 0.62f + 0.1f * std::sin(i * 0.2f) + n(rng));
		const Ray r = a.update(in), l = loose.update(in);
		held += a.holding();
		worst = std::max(worst, angle(r.dir, l.dir));
	}
	CHECK(held == 0);
	CHECK(worst < 1e-3f);
}

TEST_CASE("Hand aim: a click while the hand sweeps lands where it is, not far behind")
{
	Aim a(false);
	In in = hand(0, -0.1f);
	in.pinch_known = true;
	in.thumb_index = 0.9f;
	settle(a, in, 60);
	Ray r;
	for (int i = 60; i < 90; i++) { // 1.5 m/s sideways, pinching on the way
		in = hand(i, -0.1f + 1.5f * (i - 60) / 90);
		in.pinch_known = true;
		in.thumb_index = i < 70 ? 0.9f : 0.9f - 0.03f * (i - 70);
		in.pinched = in.thumb_index <= in.pinch_on;
		r = a.update(in);
	}
	CHECK(std::abs(r.pos.x - in.knuckle.x) < 0.06f);
}

TEST_CASE("Hand aim: after the click it follows again, so a drag works")
{
	Aim a(false);
	In open = hand(0);
	open.pinch_known = true;
	open.thumb_index = 0.9f;
	settle(a, open, 60);
	close_pinch(a, 60, 18);
	In drag = hand(0, 0.4f);
	drag.pinch_known = drag.pinched = true;
	drag.thumb_index = 0.4f;
	const Ray r = settle(a, drag, 90, 79);
	CHECK_FALSE(a.holding());
	CHECK(std::abs(r.pos.x - 0.4f) < 0.005f);
}

TEST_CASE("Hand aim: letting go of the hold doesn't jump")
{
	Aim a(false);
	In open = hand(0);
	open.pinch_known = true;
	open.thumb_index = 0.9f;
	settle(a, open, 60);
	Ray last = close_pinch(a, 60, 18);
	In in = hand(0, 0.22f);
	in.pinch_known = in.pinched = true;
	in.thumb_index = 0.4f;
	float worst = 0;
	for (int i = 79; i < 170; i++) {
		in.t_ns = hand(i).t_ns;
		const Ray r = a.update(in);
		worst = std::max(worst, angle(r.dir, last.dir));
		last = r;
	}
	CHECK(worst < 0.5f);
}

TEST_CASE("Hand aim: a relaxed hand near a pinch isn't held for good")
{
	Aim a(false);
	In in = hand(0);
	in.pinch_known = true;
	in.thumb_index = 0.9f;
	settle(a, in, 60);
	in.thumb_index = 0.58f; // near, never a pinch
	settle(a, in, 5, 60);
	settle(a, in, 120, 65);
	CHECK_FALSE(a.holding());
	in.knuckle.x = 0.4f;
	CHECK(std::abs(settle(a, in, 60, 185).pos.x - 0.4f) < 0.005f);
}

TEST_CASE("Hand aim: no hold without closing fingers or without a measurement")
{
	Aim a(false);
	In in = hand(0);
	in.pinch_known = true;
	in.thumb_index = 0.6f; // found like this
	settle(a, in, 30);
	CHECK_FALSE(a.holding());
	in.pinch_known = false;
	in.thumb_index = 0.1f;
	settle(a, in, 10, 30);
	CHECK_FALSE(a.holding());
}

TEST_CASE("Hand aim: a hand found again starts afresh")
{
	Aim a(false);
	settle(a, hand(0), 60);
	a.reset();
	const Ray r = a.update(hand(60, -0.3f));
	CHECK(std::abs(r.pos.x + 0.3f) < 1e-5f);
	CHECK_FALSE(a.holding());
	CHECK(a.from_shoulder);
}

TEST_CASE("Hand aim: along the palm when the shoulder is off")
{
	Aim a(false);
	a.from_shoulder = false;
	In in = hand(0);
	in.palm_rot = turn({0, 1, 0}, 0.3f);
	CHECK(angle(settle(a, in, 60).dir, rotate(in.palm_rot, {0, 0, -1})) < 0.05f);
}

TEST_CASE("Hand aim: the rotation's -Z is the direction, also straight up and back")
{
	for (const V d : {V{0, 0, -1}, V{0, 0, 1}, V{1, 0, 0}, V{0, 1, 0}, V{0, -1, 0}, V{0.6f, -0.64f, 0.48f}}) {
		const V got = rotate(looking(d), {0, 0, -1});
		CHECK(length(got - d) < 1e-3f);
	}
}
