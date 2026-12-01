// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief The room in driver direct mode (ovrn_direct_room.hpp).
 */

#include "catch_amalgamated.hpp"

#include "ovrn_direct_room.hpp"

#include <array>
#include <map>
#include <string>

using ovrn::DirectButton;
using ovrn::DirectRoom;

namespace {
const int64_t kMs = 1000000;
int g_kept = 0;
} // namespace

namespace {
using Show = DirectRoom::Show;

std::vector<uint8_t>
pixels(int key, int other)
{
	std::vector<uint8_t> v;
	for (int i = 0; i < key + other; i++) {
		if (i < key) {
			v.insert(v.end(), {200, 10, 190, 255});
		} else {
			v.insert(v.end(), {40, 45, 60, 255});
		}
	}
	return v;
}

struct Fixture
{
	xrt_passthrough_source src = {};
	DirectRoom room;
	int64_t t = 10000 * kMs;
	Fixture()
	{
		src.keep_alive = [](xrt_passthrough_source *) { g_kept++; };
		room.setSource(&src);
		g_kept = 0;
	}
	Show
	frame(int layers, bool pictures = true)
	{
		t += 11 * kMs;
		if (pictures) {
			src.shown_exposure_ns = t;
		}
		return room.frame(t, layers);
	}
	bool
	look(int key, int other)
	{
		t += DirectRoom::kPixelsNs;
		src.shown_exposure_ns = t;
		REQUIRE(room.wantsPixels(t, 1));
		return room.setPixels(pixels(key, other));
	}
};
} // namespace

TEST_CASE("direct room: only with a picture that's new enough, so never black")
{
	Fixture f;
	CHECK(f.frame(1) == Show::Game);
	CHECK(g_kept == 0); // not wanted: the cameras stay off
	f.room.setWanted(true);
	f.src.shown_exposure_ns = 0;
	for (int layers : {1, 2}) {
		CHECK(f.frame(layers, false) == Show::Game); // the game until the first picture
	}
	CHECK(g_kept == 2);
	CHECK_FALSE(f.room.ready());
	CHECK(f.frame(2) == Show::Over);
	CHECK(f.room.ready());
	f.t += DirectRoom::kFreshNs;
	CHECK(f.frame(2, false) == Show::Game); // the cameras stopped
	CHECK(f.room.ready());                  // a gap
	f.t += DirectRoom::kChangeNs;
	CHECK(f.frame(2, false) == Show::Game);
	CHECK_FALSE(f.room.ready());
	DirectRoom none;
	none.setWanted(true);
	CHECK_FALSE(none.available());
	CHECK(none.frame(f.t, 1) == Show::Game);
	CHECK_FALSE(none.wantsPixels(f.t, 1));
}

TEST_CASE("direct room: no game, the only picture is never taken away")
{
	Fixture f;
	f.room.setWanted(true);
	// At the start SteamVR doesn't say that its dashboard is open.
	CHECK(f.frame(1) == Show::Keyed);
	CHECK_FALSE(f.look(0, 1000));
	CHECK(f.frame(1) == Show::Keyed);
	CHECK(f.look(700, 300));
	// Then whatever it says: the key colour tells.
	for (bool open : {false, true, false}) {
		f.room.setDashboard(open);
		CHECK(f.frame(1) == Show::Keyed);
	}
	CHECK(f.look(1000, 0)); // nothing but the background
	CHECK(f.frame(1) == Show::Keyed);
	// A few magenta pixels aren't the background.
	CHECK_FALSE(f.look(5, 995));
}

TEST_CASE("direct room: a game is replaced, what's over it isn't")
{
	Fixture f;
	f.room.setWanted(true);
	f.room.setDashboard(false);
	CHECK_FALSE(f.look(0, 1000));
	CHECK(f.frame(1) == Show::Room); // a full switch
	CHECK(f.frame(2) == Show::Over);
	f.room.setDashboard(true);
	CHECK(f.frame(2) == Show::Over); // the dashboard over the room
	CHECK(f.frame(1) == Show::Keyed);
}

TEST_CASE("direct room: switched off, the key colour isn't shown until SteamVR's background is back")
{
	Fixture f;
	f.room.setWanted(true);
	CHECK(f.look(700, 300));
	CHECK(f.frame(1) == Show::Keyed);
	f.room.setWanted(false);
	CHECK(f.frame(1) == Show::Keyed);
	CHECK_FALSE(f.room.ready()); // SteamVR's background goes back meanwhile
	CHECK(f.look(700, 300));
	CHECK(f.frame(1) == Show::Keyed);
	CHECK_FALSE(f.look(0, 1000));
	CHECK(f.frame(1) == Show::Game);
	// It never goes back: not for ever.
	f.room.setWanted(true);
	f.frame(1);
	CHECK(f.look(700, 300));
	f.room.setWanted(false);
	CHECK(f.frame(1) == Show::Keyed);
	f.t += DirectRoom::kChangeNs;
	CHECK(f.frame(1) == Show::Game);
}

TEST_CASE("direct room: no key colour on screen, whichever call sees the switch first")
{
	Fixture f;
	f.room.setWanted(true);
	CHECK(f.look(700, 300));
	CHECK(f.frame(1) == Show::Keyed);
	f.t += 10 * DirectRoom::kChangeNs; // shown for a while
	CHECK(f.look(700, 300));
	CHECK(f.frame(1) == Show::Keyed);
	f.room.setWanted(false);
	f.t += 11 * kMs;
	(void)f.room.wantsPixels(f.t, 1); // as the frame thread: before frame()
	CHECK(f.frame(1) == Show::Keyed);

	// The pictures stop while the key colour is there.
	Fixture g;
	g.room.setWanted(true);
	CHECK(g.look(700, 300));
	for (int i = 0; i < 1000; i++) {
		REQUIRE(g.frame(1, false) == Show::Keyed);
		if (g.room.wantsPixels(g.t, 1)) {
			REQUIRE(g.room.setPixels(pixels(700, 300)));
		}
	}
	CHECK_FALSE(g.room.ready()); // SteamVR's background goes back
	CHECK_FALSE(g.room.setPixels(pixels(0, 1000)));
	CHECK(g.frame(1, false) == Show::Game);
}

TEST_CASE("direct room: a game that started SteamVR is replaced too")
{
	Fixture f;
	f.room.setScene(true); // not a word about the dashboard
	f.room.setWanted(true);
	CHECK_FALSE(f.look(0, 1000));
	CHECK(f.frame(1) == Show::Room);
	f.room.setDashboard(true);
	CHECK(f.frame(1) == Show::Keyed);
	// Once SteamVR has said something, that's what counts.
	f.room.setScene(false);
	f.room.setScene(true);
	CHECK(f.frame(1) == Show::Keyed);
}

TEST_CASE("direct room: which pixels are the key colour")
{
	auto key = [](int r, int g, int b) {
		const uint8_t p[4] = {(uint8_t)r, (uint8_t)g, (uint8_t)b, 255};
		return DirectRoom::isKey(p);
	};
	CHECK(key(255, 0, 255));
	CHECK(key(128, 0, 128));
	CHECK(key(80, 4, 78));
	CHECK(key(250, 20, 235));
	for (auto c : {std::array<int, 3>{255, 255, 255}, {0, 0, 0}, {40, 45, 60}, {255, 0, 0}, {0, 0, 255}, {0, 255, 0}, {26, 159, 255},
	               {128, 0, 255}, {255, 0, 128}, {30, 0, 30}, {200, 150, 200}}) {
		CAPTURE(c[0], c[1], c[2]);
		CHECK_FALSE(key(c[0], c[1], c[2]));
	}
}

namespace {
struct FakeSettings
{
	std::map<std::string, std::string> m;
	std::string k(const char *s, const char *n) { return std::string(s) + "/" + n; }
	std::string getString(const char *s, const char *n, bool *t) { *t = m.count(k(s, n)) != 0; return *t ? m[k(s, n)] : ""; }
	int getInt(const char *s, const char *n, bool *t) { const std::string v = getString(s, n, t); return *t ? std::stoi(v) : 0; }
	bool getBool(const char *s, const char *n, bool *t) { return getInt(s, n, t) != 0; }
	void setString(const char *s, const char *n, const char *v) { m[k(s, n)] = v; }
	void setInt(const char *s, const char *n, int v) { m[k(s, n)] = std::to_string(v); }
	void setBool(const char *s, const char *n, bool v) { setInt(s, n, v); }
	void remove(const char *s, const char *n) { m.erase(k(s, n)); }
};
} // namespace

TEST_CASE("direct background: the user's own comes back, whatever happens")
{
	std::map<std::string, std::string> none, some = {{"steamvr/background", "/home/x/sky.png"}, {"steamvr/environmentMode", "1"},
	                                                  {"steamvr/showFloor", "1"}, {"steamvr/other", "7"}};
	for (const auto &user : {none, some}) {
		FakeSettings s;
		s.m = user;
		{
			ovrn::DirectBackground<FakeSettings> b;
			b.start(&s);
			CHECK(s.m == user);
			b.set(true);
			CHECK(s.m["steamvr/background"] == "#FF00FF");
			CHECK(s.m["steamvr/environmentMode"] == "0");
			CHECK(s.m["steamvr/showFloor"] == "0");
			b.set(true);
			b.set(false);
			CHECK(s.m == user);
			b.set(true);
		} // SteamVR crashed
		ovrn::DirectBackground<FakeSettings> next;
		next.start(&s);
		CHECK(s.m == user);
		next.set(true);
		next.set(false);
		CHECK(s.m == user);
	}
	// Crashed while noting it down: what's there is the user's.
	FakeSettings s;
	s.m = some;
	s.m["driver_monado_psvr2/room_background"] = "half";
	ovrn::DirectBackground<FakeSettings> b;
	b.start(&s);
	CHECK(s.m["steamvr/background"] == "/home/x/sky.png");
}

TEST_CASE("direct button: a press with controllers, held with bare hands")
{
	DirectButton b;
	int64_t t = 1000 * kMs;
	CHECK_FALSE(b.update(false, false, t));
	CHECK(b.update(true, false, t += 10 * kMs)); // at once
	CHECK_FALSE(b.update(true, false, t += 2000 * kMs));
	CHECK_FALSE(b.dashboard(t));
	CHECK_FALSE(b.update(false, false, t += 10 * kMs));
	CHECK_FALSE(b.dashboard(t));
	CHECK_FALSE(b.update(true, false, t += 10 * kMs)); // bounce
	CHECK_FALSE(b.update(false, false, t += 10 * kMs));
	CHECK(b.update(true, false, t += 200 * kMs));
	b.update(false, false, t += 50 * kMs);

	// Bare hands: short is the dashboard's, when it's let go.
	CHECK_FALSE(b.update(true, true, t += 500 * kMs));
	CHECK_FALSE(b.update(true, true, t += DirectButton::kHoldNs - 10 * kMs));
	CHECK_FALSE(b.dashboard(t));
	CHECK_FALSE(b.update(false, true, t += 5 * kMs));
	CHECK(b.dashboard(t));
	CHECK(b.dashboard(t + DirectButton::kPulseNs - 1));
	CHECK_FALSE(b.dashboard(t + DirectButton::kPulseNs));

	// Held: the room, once, and no dashboard.
	CHECK_FALSE(b.update(true, true, t += 500 * kMs));
	CHECK(b.update(true, true, t += DirectButton::kHoldNs));
	CHECK_FALSE(b.update(true, true, t += DirectButton::kHoldNs));
	CHECK_FALSE(b.update(false, true, t += 10 * kMs));
	CHECK_FALSE(b.dashboard(t));

	// The hand goes out of view during the press: as it began.
	CHECK_FALSE(b.update(true, true, t += 500 * kMs));
	CHECK_FALSE(b.update(true, false, t += 100 * kMs));
	CHECK_FALSE(b.update(false, false, t += 100 * kMs));
	CHECK(b.dashboard(t));
}
