// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for what the SteamVR driver does with SteamVR's commits: the room and the floor height (OvrdRoom).
 */

#include "ovrn_room_state.hpp"

#include "util/u_json.h"

#include "catch_amalgamated.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>

using Catch::Approx;

#ifdef XRT_BUILD_DRIVER_PSVR2
//! No headset here.
uint32_t
psvr2_get_slam_reset_count(struct xrt_device *)
{
	return 0;
}
#endif

namespace {

using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

//! A config folder of its own: the user's rooms are never touched.
struct Folder
{
	std::string dir;
	Folder()
	{
		char tmpl[] = "/tmp/ovrn_room_state_XXXXXX";
		REQUIRE(mkdtemp(tmpl) != nullptr);
		dir = tmpl;
		REQUIRE(setenv("XDG_CONFIG_HOME", dir.c_str(), 1) == 0);
		REQUIRE(setenv("XDG_RUNTIME_DIR", dir.c_str(), 1) == 0);
		REQUIRE(mkdir((dir + "/monado").c_str(), 0755) == 0);
	}
	~Folder()
	{
		std::error_code e;
		std::filesystem::remove_all(dir, e);
	}
	std::string
	room() const
	{
		return dir + "/monado/ovrd_playspace.json";
	}
	std::string
	saved() const
	{
		std::ifstream f(room());
		std::stringstream s;
		s << f.rdbuf();
		return s.str();
	}
};

//! What SteamVR has: the one universe of the document in the driver's property.
std::string
held(OvrdRoom &room)
{
	Json doc(cJSON_Parse(room.playspace_json().c_str()), cJSON_Delete);
	cJSON *u = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(doc.get(), "universes"), 0);
	REQUIRE(u != nullptr);
	char *text = cJSON_PrintUnformatted(u);
	std::string out(text);
	cJSON_free(text);
	return out;
}

ovrd_room_universe_info
info_of(const std::string &u)
{
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(u, &info));
	return info;
}

float
floor_of(const std::string &u)
{
	return -info_of(u).standing.position.y;
}

std::string
id_of(const std::string &u)
{
	Json j(cJSON_Parse(u.c_str()), cJSON_Delete);
	return cJSON_GetObjectItemCaseSensitive(j.get(), "universeID")->valuestring;
}

//! SteamVR's commit as the driver reads it: always as 5022, the setup-standing origin the same as the standing one.
std::string
commit(const std::string &u, float floor_y)
{
	Json j(cJSON_Parse(ovrd_room_universe_at_floor(u, floor_y).c_str()), cJSON_Delete);
	REQUIRE(j);
	cJSON_AddItemToObject(j.get(), "setup_standing2",
	                      cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(j.get(), "standing"), true));
	char *text = cJSON_PrintUnformatted(j.get());
	std::string out = ovrd_room_universe_placed(text, ovrd_room_transform_identity(), "5022");
	cJSON_free(text);
	return out;
}

void
start(OvrdRoom &room)
{
	room.init(2.0f, 0.0f, "", 5022, 5024, true);
	REQUIRE(room.playspace());
}

//! A room as drawn: 3 x 2 m, its floor at @p floor_y.
std::string
drawn(float floor_y)
{
	return ovrd_room_universe_at_floor(
	    "{\"universeID\":\"5022\",\"play_area\":[3,2],\"collision_bounds\":["
	    "[[-1.5,0,-1],[-1.5,2.43,-1],[-1.5,2.43,1],[-1.5,0,1]],[[-1.5,0,1],[-1.5,2.43,1],[1.5,2.43,1],[1.5,0,1]],"
	    "[[1.5,0,1],[1.5,2.43,1],[1.5,2.43,-1],[1.5,0,-1]],[[1.5,0,-1],[1.5,2.43,-1],[-1.5,2.43,-1],[-1.5,0,-1]]],"
	    "\"seated\":{\"translation\":[0,0,0],\"yaw\":0},\"standing\":{\"translation\":[0.2,0,0.1],\"yaw\":0.3}}",
	    floor_y);
}

} // namespace

TEST_CASE("room state: SteamVR's document always has the room it was last given (2026-12-30 21:18 to 21:31)")
{
	Folder folder;
	OvrdRoom room;
	start(room);
	// A room drawn: whether or not its origin has to move, the document is that room, under the published universe.
	for (int round = 0; round < 3; round++) {
		const float floor_y = -1.0f - 0.1f * (float)round;
		const uint64_t version = room.playspace_version();
		room.playspace_from_steamvr(commit(round == 0 ? drawn(0) : held(room), floor_y), "test");
		const std::string now = held(room);
		CHECK(room.playspace_version() == version + 1);
		CHECK(info_of(now).walls == 4);
		CHECK(info_of(now).play_width == Approx(3).margin(0.1));
		CHECK(floor_of(now) == Approx(floor_y).margin(1e-4));
		CHECK(id_of(now) == std::to_string(room.universe()));
		CHECK(floor_of(folder.saved().empty() ? now : [&] {
			std::string s;
			REQUIRE(ovrd_room_load_playspace(folder.room(), &s));
			return s;
		}()) == Approx(floor_y).margin(1e-4));

		// SteamVR reads the document again (a recentre) and tells us what it has: nothing new, so no loop.
		room.playspace_from_steamvr(commit(now, floor_y), "test");
		CHECK(room.playspace_version() == version + 1);
	}
}

TEST_CASE("room state: a floor height set before the room is recognised holds, and isn't saved as a room")
{
	Folder folder;
	REQUIRE(ovrd_room_save_playspace(folder.room(), drawn(-0.5f), "test"));
	const std::string file = folder.saved();
	OvrdRoom room;
	start(room);
	// SteamVR needs walls to save a floor height; these are nowhere near anyone.
	const std::string first = held(room);
	CHECK(info_of(first).walls == 4);
	CHECK(info_of(first).play_width == Approx(2));
	CHECK_FALSE(ovrd_room_at_walls(ovrd_room_read_walls(first), {3.0f, 0.0f, -3.0f}, 1.5f));
	const uint64_t version = room.playspace_version();

	room.playspace_from_steamvr(commit(first, 0.0f), "test"); // committed as it was
	CHECK(room.playspace_version() == version);

	room.playspace_from_steamvr(commit(first, -1.1f), "test");
	CHECK(room.playspace_version() == version + 1);
	CHECK(floor_of(held(room)) == Approx(-1.1f));
	CHECK(id_of(held(room)) == std::to_string(room.universe()));
	CHECK(folder.saved() == file); // the user's room as it was
	ovrd_room_transform rfs;
	CHECK_FALSE(room.take_map_save(&rfs)); // and its map

	// Found: the user's room, on the floor they just set, and saved so for the next time.
	const ovrd_room_transform T = {ovrd_room_quat_from_yaw(0.4f), {0.3f, -0.2f, 0.1f}};
	room.playspace_recognised(T, "test");
	room.run_frame(os_monotonic_get_ns());
	CHECK(info_of(held(room)).play_width == Approx(3));
	CHECK(floor_of(held(room)) == Approx(-1.1f));
	std::string saved;
	REQUIRE(ovrd_room_load_playspace(folder.room(), &saved));
	CHECK(floor_of(saved) == Approx(-0.9f)); // 0.2 m higher in the saved frame
	CHECK(info_of(saved).standing.yaw == Approx(0.3f).margin(1e-4));

	// The recognition refines the place: the floor goes with the room, as always.
	room.playspace_recognised({T.rotation, {0.3f, -0.19f, 0.1f}}, "test");
	room.run_frame(os_monotonic_get_ns());
	CHECK(floor_of(held(room)) == Approx(-1.09f));
}

TEST_CASE("room state: without a floor set, a recognised room keeps its own")
{
	Folder folder;
	REQUIRE(ovrd_room_save_playspace(folder.room(), drawn(-0.5f), "test"));
	const std::string file = folder.saved();
	OvrdRoom room;
	start(room);
	room.playspace_recognised({ovrd_room_quat_from_yaw(0.0f), {0.0f, 0.1f, 0.0f}}, "test");
	room.run_frame(os_monotonic_get_ns());
	CHECK(floor_of(held(room)) == Approx(-0.4f));
	CHECK(folder.saved() == file);
}
