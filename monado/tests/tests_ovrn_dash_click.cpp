// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for a bare hand's click in SteamVR's dashboard (ovrn_dash_click.hpp).
 */
#include "ovrn_dash_click.hpp"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <vector>

using namespace ovrn::dash;

namespace {

constexpr int64_t ms = 1000000;

struct Frame
{
	int64_t t; //!< ms
	Click::Out o;
};

struct Hand
{
	Click c;
	std::vector<Frame> f;
	int64_t t = 1000 * ms;
	int hz = 90;
	Laser laser = Laser::This;

	void
	go(bool pinched, int64_t for_ms)
	{
		for (int64_t end = t + for_ms * ms; t < end; t += 1000000000LL / hz) {
			f.push_back({t / ms, c.update(t, pinched, laser)});
		}
	}
	int
	count(bool Click::Out::*what) const
	{
		int n = 0;
		bool was = false;
		for (const Frame &x : f) {
			n += x.o.*what && !was ? 1 : 0;
			was = x.o.*what;
		}
		return n;
	}
	int64_t
	first(bool Click::Out::*what) const
	{
		for (const Frame &x : f) {
			if (x.o.*what) {
				return x.t;
			}
		}
		return -1;
	}
	int64_t
	last(bool Click::Out::*what) const
	{
		int64_t r = -1;
		for (const Frame &x : f) {
			r = x.o.*what ? x.t : r;
		}
		return r;
	}
	//! Whatever happens: never down unless locked; locked before the press and after the release.
	void
	sound() const
	{
		for (size_t i = 0; i < f.size(); i++) {
			const bool before = i > 0 && f[i - 1].o.down;
			CHECK((!f[i].o.down || f[i].o.lock));
			if (f[i].o.down && !before) {
				CHECK((i > 0 && f[i - 1].o.lock));
			}
			if (!f[i].o.down && before) {
				CHECK(f[i].o.lock);
			}
		}
	}
};

} // namespace

TEST_CASE("dash click: the hand with the laser: locked, then pressed and released once, as long as the pinch")
{
	for (int hz : {60, 72, 90, 111, 120}) {
		for (int64_t held : {50, 100, 170, 400, 3000}) {
			Hand h;
			h.hz = hz;
			h.go(false, 50);
			const int64_t begin = h.t / ms;
			h.go(true, held);
			h.go(false, 300);
			CHECK(h.count(&Click::Out::down) == 1);
			CHECK(h.count(&Click::Out::lock) == 1);
			CHECK(h.count(&Click::Out::switch_hand) == 0);
			CHECK(h.first(&Click::Out::lock) - begin <= 1000 / hz + 1);
			const int64_t press = h.first(&Click::Out::down) - begin;
			CHECK(press >= 19);
			CHECK(press <= 21 + 2 * 1000 / hz);
			CHECK(h.last(&Click::Out::down) - h.first(&Click::Out::down) >= std::min<int64_t>(held - press, 40) - 1000 / hz - 1);
			CHECK(h.last(&Click::Out::down) <= begin + std::max<int64_t>(held, press + 40) + 2 * 1000 / hz + 1);
			CHECK(h.last(&Click::Out::lock) >= h.last(&Click::Out::down) + 29);
			CHECK(h.c.state() == Click::State::Idle);
			h.sound();
		}
	}
}

TEST_CASE("dash click: the other hand asks for the laser and clicks once it has it")
{
	Hand h;
	h.laser = Laser::Other;
	h.go(true, 30);
	CHECK(h.count(&Click::Out::switch_hand) == 0);
	CHECK(h.count(&Click::Out::lock) == 0); // the other hand is pointing
	h.go(true, 30);
	CHECK(h.count(&Click::Out::switch_hand) == 1);
	CHECK(h.count(&Click::Out::down) == 0);
	h.laser = Laser::This; // 20 ms later SteamVR says so
	h.go(true, 100);
	h.go(false, 200);
	CHECK(h.count(&Click::Out::down) == 1);
	CHECK(h.first(&Click::Out::down) - 1000 >= 74);
	CHECK(h.first(&Click::Out::down) - 1000 < 115);
	CHECK(h.count(&Click::Out::switch_hand) == 1);
	h.sound();
	// The next one has it already.
	h.f.clear();
	h.go(true, 100);
	h.go(false, 200);
	CHECK(h.count(&Click::Out::switch_hand) == 0);
	CHECK(h.count(&Click::Out::down) == 1);
}

TEST_CASE("dash click: SteamVR never says: 60 ms, as before")
{
	for (Laser l : {Laser::Unknown, Laser::Other}) {
		Hand h;
		h.laser = l;
		h.go(true, 150);
		h.go(false, 300);
		CHECK(h.count(&Click::Out::down) == 1);
		CHECK(h.count(&Click::Out::switch_hand) == 1);
		const int64_t take = l == Laser::Other ? 35 : 0;
		CHECK(h.first(&Click::Out::down) - 1000 >= take + 59);
		CHECK(h.first(&Click::Out::down) - 1000 <= take + 96);
		h.sound();
	}
}

TEST_CASE("dash click: every pinch is one click, quick ones and short ones too")
{
	for (Laser l : {Laser::This, Laser::Unknown}) {
		for (int64_t held : {22, 33, 45, 100}) {
			for (int n : {1, 2, 3, 5}) {
				Hand h;
				h.laser = l;
				for (int i = 0; i < n; i++) {
					h.go(true, held);
					h.go(false, 80);
				}
				h.go(false, 1000);
				CHECK(h.count(&Click::Out::down) == n);
				CHECK(h.c.state() == Click::State::Idle);
				h.sound();
			}
		}
	}
}

TEST_CASE("dash click: a press is never too short for SteamVR, held doesn't repeat")
{
	Hand s;
	s.go(true, 15);
	s.go(false, 300);
	CHECK(s.count(&Click::Out::down) == 1);
	CHECK(s.last(&Click::Out::down) - s.first(&Click::Out::down) >= 27); // 40 ms of frames 11 ms apart
	Hand h;
	h.go(true, 10000);
	CHECK(h.count(&Click::Out::down) == 1);
	CHECK(h.f.back().o.down);
	h.go(false, 100);
	CHECK_FALSE(h.f.back().o.down);
}

TEST_CASE("dash click: a pinch that began while the last was still at work and is held is a press that's held")
{
	Hand h;
	h.go(true, 22);
	h.go(false, 22);
	h.go(true, 500);
	CHECK(h.count(&Click::Out::down) == 2);
	CHECK(h.f.back().o.down);
	h.go(false, 200);
	CHECK(h.count(&Click::Out::down) == 2);
	CHECK_FALSE(h.f.back().o.down);
	h.sound();
}

TEST_CASE("dash click: a pinch too short takes nothing from the other hand and clicks nothing")
{
	for (int hz : {72, 90, 111, 120}) {
		Hand h;
		h.hz = hz;
		h.laser = Laser::Other;
		h.go(true, 22);
		h.go(false, 500);
		CHECK(h.count(&Click::Out::switch_hand) == 0);
		CHECK(h.count(&Click::Out::lock) == 0);
		CHECK(h.count(&Click::Out::down) == 0);
		CHECK(h.c.takeRefused() == 1);
		CHECK(h.c.takeRefused() == 0);
		h.go(true, 77);
		h.go(false, 300);
		CHECK(h.count(&Click::Out::down) == 1);
	}
}

TEST_CASE("dash click: a pinch held while the dashboard opens or closes is no press in what comes after")
{
	for (Laser l : {Laser::This, Laser::Other, Laser::Unknown}) {
		for (int64_t held : {5, 30, 100, 684}) {
			Hand h;
			h.laser = l;
			h.go(true, held);
			h.c.drop(h.t);
			h.f.clear();
			h.go(true, 600);
			h.go(false, 300);
			CHECK(h.count(&Click::Out::down) == 0);
			CHECK(h.count(&Click::Out::lock) == 0);
			CHECK(h.count(&Click::Out::switch_hand) == 0);
			h.go(true, 120);
			h.go(false, 300);
			CHECK(h.count(&Click::Out::down) == 1);
			h.sound();
		}
	}
}

TEST_CASE("dash click: a pinch held through a short loss doesn't click again, one after a long loss does")
{
	for (int64_t gone : {22, 200, 450, 700}) {
		Hand h;
		h.go(true, 200);
		for (int64_t end = h.t + gone * ms; h.t < end; h.t += 11 * ms) {
			h.c.lost(h.t);
		}
		h.f.clear();
		h.go(true, 300);
		h.go(false, 300);
		CHECK(h.count(&Click::Out::down) == (gone > 500 ? 1 : 0));
	}
}

TEST_CASE("dash click: a lost hand lets go of everything, in every state, and nothing comes after")
{
	for (int64_t after : {5, 15, 30, 100, 200}) {
		Hand h;
		h.go(true, after < 200 ? after : 100);
		if (after == 200) {
			h.go(false, 25); // settling
		}
		h.c.lost(h.t);
		h.f.clear();
		h.go(false, 400);
		CHECK(h.count(&Click::Out::down) == 0);
		CHECK(h.count(&Click::Out::lock) == 0);
		CHECK(h.count(&Click::Out::switch_hand) == 0);
		h.go(true, 100);
		h.go(false, 300);
		CHECK(h.count(&Click::Out::down) == 1);
	}
}

TEST_CASE("dash click: a flickering pinch never leaves it down, slow frames neither")
{
	Hand h;
	h.hz = 300;
	for (int i = 0; i < 101; i++) {
		h.go(i % 2 == 0, 3);
	}
	h.go(false, 1500);
	CHECK_FALSE(h.f.back().o.lock);
	CHECK(h.c.state() == Click::State::Idle);
	Hand s;
	s.hz = 6; // 167 ms a frame
	s.go(true, 160);
	s.go(false, 2000);
	CHECK(s.count(&Click::Out::down) == 1);
	CHECK_FALSE(s.f.back().o.lock);
}

TEST_CASE("dash click: two hands don't share anything")
{
	Hand l, r;
	l.laser = Laser::This;
	r.laser = Laser::Other;
	for (int i = 0; i < 12; i++) {
		l.go(true, 11);
		r.go(false, 11);
	}
	CHECK(l.f.back().o.down);
	CHECK(r.count(&Click::Out::lock) == 0);
}

TEST_CASE("dash click: which hand has the laser")
{
	LaserHand h;
	CHECK(h.of(3) == Laser::Unknown);
	h.set(3);
	CHECK(h.of(3) == Laser::This);
	CHECK(h.of(4) == Laser::Other);
	CHECK(h.of(0xffffffffu) == Laser::Unknown);
	h.set(4);
	CHECK(h.of(3) == Laser::Other);
	h.forget();
	CHECK(h.of(4) == Laser::Unknown);
	h.set(0xffffffffu);
	CHECK(h.of(4) == Laser::Unknown);
}

TEST_CASE("dash click: a pinch held through a short loss of the hand isn't a second click, as the driver calls it")
{
	// ovrn_hand.hpp: lost() alone in every frame without the hand; until 2026-12-22 update(false) came after it in the same frame
	// and made the pinch a new one when the hand was back.
	const auto clicks = [](int64_t lost_ms, bool held) {
		Hand h;
		h.go(true, 300);
		for (const int64_t end = h.t + lost_ms * ms; h.t < end; h.t += 1000000000LL / h.hz) {
			h.c.lost(h.t);
			h.f.push_back({h.t / ms, Click::Out{}});
		}
		h.go(held, 300);
		h.go(false, 200);
		return h.count(&Click::Out::down);
	};
	CHECK(clicks(100, true) == 1);
	CHECK(clicks(400, true) == 1);
	CHECK(clicks(700, true) == 2); // long gone: a new one
	CHECK(clicks(100, false) == 1);
	Hand h; // opened while it was away, then pinched again
	h.go(true, 200);
	h.c.lost(h.t);
	h.go(false, 100);
	h.go(true, 200);
	h.go(false, 200);
	CHECK(h.count(&Click::Out::down) == 2);
}
