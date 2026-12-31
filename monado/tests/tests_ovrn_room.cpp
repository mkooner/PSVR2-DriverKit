// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the SteamVR driver's room calibration (ovrd_room).
 */

#include "ovrn_room.hpp"
#include "../src/xrt/targets/service/room_floor.hpp"

#include "math/m_api.h"
#include "util/u_json.h"

#include "catch_amalgamated.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <unistd.h>

using Catch::Approx;

namespace {

xrt_vec3
random_point(std::mt19937 &rng)
{
	std::uniform_real_distribution<float> d(-3.0f, 3.0f);
	return xrt_vec3{d(rng), d(rng), d(rng)};
}

ovrd_room_transform
random_transform(std::mt19937 &rng)
{
	std::uniform_real_distribution<float> yaw(-3.14159f, 3.14159f);
	return ovrd_room_transform{ovrd_room_quat_from_yaw(yaw(rng)), random_point(rng)};
}

void
check_vec(const xrt_vec3 &a, const xrt_vec3 &b, float margin = 1e-4f)
{
	CHECK(a.x == Approx(b.x).margin(margin));
	CHECK(a.y == Approx(b.y).margin(margin));
	CHECK(a.z == Approx(b.z).margin(margin));
}

float
wrap(float a)
{
	while (a > 3.14159265f) {
		a -= 6.2831853f;
	}
	while (a < -3.14159265f) {
		a += 6.2831853f;
	}
	return a;
}

std::string
temp_dir()
{
	char tmpl[] = "/tmp/ovrd_room_test_XXXXXX";
	char *dir = mkdtemp(tmpl);
	REQUIRE(dir != nullptr);
	return dir;
}

std::string
slurp(const std::string &path)
{
	std::ifstream f(path);
	std::stringstream s;
	s << f.rdbuf();
	return s.str();
}

void
spit(const std::string &path, const std::string &text)
{
	std::ofstream f(path);
	f << text;
}

cJSON *
find_universe(cJSON *doc, const char *id)
{
	cJSON *entry = nullptr;
	cJSON_ArrayForEach(entry, cJSON_GetObjectItem(doc, "universes"))
	{
		cJSON *u = cJSON_GetObjectItem(entry, "universeID");
		if (cJSON_IsString(u) && std::string(u->valuestring) == id) {
			return entry;
		}
	}
	return nullptr;
}

} // namespace


TEST_CASE("ovrd_room heading")
{
	for (float yaw : {0.0f, 0.5f, -1.2f, 2.9f, -3.0f}) {
		xrt_quat q = ovrd_room_quat_from_yaw(yaw);
		CHECK(wrap(ovrd_room_heading(q) - yaw) == Approx(0).margin(1e-5));
	}
	// Positive yaw turns left: facing -X.
	xrt_vec3 f;
	xrt_vec3 fwd = {0, 0, -1};
	xrt_quat left = ovrd_room_quat_from_yaw(1.5707963f);
	math_quat_rotate_vec3(&left, &fwd, &f);
	check_vec(f, xrt_vec3{-1, 0, 0});

	// Heading ignores pitch and roll up to ~60 degrees.
	xrt_quat yaw = ovrd_room_quat_from_yaw(0.7f);
	xrt_quat pitch = {sinf(0.4f), 0, 0, cosf(0.4f)}; // 46 degrees about X
	xrt_quat both;
	math_quat_rotate(&yaw, &pitch, &both);
	CHECK(ovrd_room_heading(both) == Approx(0.7f).margin(1e-5));

	// Pointing straight up or down: no heading.
	xrt_quat up = {sinf(0.785398f), 0, 0, cosf(0.785398f)}; // 90 degrees about X
	CHECK(std::isnan(ovrd_room_heading(up)));
}

TEST_CASE("ovrd_room heading of a controller resting on its ring")
{
	// A recorded rest: world up was (0, 0.27, -0.96) in the grip frame, so the forward axis points up.
	xrt_vec3 up_in_grip = {0.0f, 0.27f, -0.96f};
	math_vec3_normalize(&up_in_grip);
	// Orientation taking up_in_grip to world +Y, then a yaw.
	xrt_vec3 world_up = {0, 1, 0};
	xrt_quat tilt;
	math_quat_from_vec_a_to_vec_b(&up_in_grip, &world_up, &tilt);
	CHECK(std::isnan(ovrd_room_heading(tilt))); // forward can't give a heading here
	ovrd_room_heading_axis axis = ovrd_room_most_level_axis(tilt);
	CHECK(axis != OVRD_ROOM_AXIS_FORWARD);
	for (float yaw : {0.0f, 1.0f, -2.5f}) {
		xrt_quat yq = ovrd_room_quat_from_yaw(yaw);
		xrt_quat q;
		math_quat_rotate(&yq, &tilt, &q);
		float base = ovrd_room_heading_of_axis(tilt, axis);
		// Turning the resting controller by yaw turns the chosen axis' heading by the same amount.
		CHECK(wrap(ovrd_room_heading_of_axis(q, axis) - base - yaw) == Approx(0).margin(1e-4));
	}
}

TEST_CASE("ovrd_room transform composition and inversion")
{
	std::mt19937 rng(7);
	for (int i = 0; i < 200; i++) {
		ovrd_room_transform a = random_transform(rng);
		ovrd_room_transform b = random_transform(rng);
		xrt_vec3 p = random_point(rng);

		// (a * b)(p) == a(b(p))
		check_vec(ovrd_room_apply(ovrd_room_compose(a, b), p), ovrd_room_apply(a, ovrd_room_apply(b, p)));
		// inverse(a)(a(p)) == p, and a * inverse(a) == identity
		check_vec(ovrd_room_apply(ovrd_room_invert(a), ovrd_room_apply(a, p)), p);
		ovrd_room_transform id = ovrd_room_compose(a, ovrd_room_invert(a));
		check_vec(ovrd_room_apply(id, p), p);
		// Rotations stay about Y: heights are preserved apart from the shift.
		CHECK(ovrd_room_apply(a, p).y == Approx(p.y + a.translation.y).margin(1e-4));
	}
}

TEST_CASE("ovrd_room first capture defines the room frame")
{
	// Controller on the floor 1.37 m below the raw origin (raw floor guess was 1.6 m below the head).
	ovrd_room_yaw_pose capture = {{0.4f, -1.37f + 1.6f, -0.8f}, 0.3f};
	ovrd_room_yaw_pose anchor;
	ovrd_room_transform T = ovrd_room_transform_from_capture(capture, nullptr, &anchor);

	// The floor goes to y = 0, nothing else moves or turns.
	check_vec(ovrd_room_apply(T, capture.position), xrt_vec3{0.4f, 0.0f, -0.8f});
	check_vec(ovrd_room_apply(T, xrt_vec3{1, 2, 3}), xrt_vec3{1, 2 - 0.23f, 3});
	CHECK(anchor.position.y == 0.0f);
	CHECK(anchor.yaw == Approx(0.3f));
}

TEST_CASE("ovrd_room later capture recovers the room in a new session")
{
	std::mt19937 rng(11);
	std::uniform_real_distribution<float> yaw(-3.14159f, 3.14159f);
	std::uniform_real_distribution<float> shift(-2.0f, 2.0f);

	// Session 1: the room frame and where the controller lay.
	ovrd_room_yaw_pose capture1 = {{0.5f, 0.31f, -1.2f}, 0.9f};
	ovrd_room_yaw_pose anchor;
	ovrd_room_transform T1 = ovrd_room_transform_from_capture(capture1, nullptr, &anchor);

	for (int i = 0; i < 100; i++) {
		// Session 2 starts with the head somewhere else: raw2 = S * raw1 for an unknown yaw + shift S.
		ovrd_room_transform S = {ovrd_room_quat_from_yaw(yaw(rng)), {shift(rng), shift(rng), shift(rng)}};

		// The controller is put back in the same place, so its capture in raw2 is S applied to capture1.
		ovrd_room_yaw_pose capture2;
		capture2.position = ovrd_room_apply(S, capture1.position);
		capture2.yaw = wrap(capture1.yaw + ovrd_room_heading(S.rotation));

		ovrd_room_transform T2 = ovrd_room_transform_from_capture(capture2, &anchor, nullptr);

		// Every physical point must land at the same room coordinates as in session 1: T2 * S == T1.
		for (int k = 0; k < 5; k++) {
			xrt_vec3 p1 = random_point(rng);
			check_vec(ovrd_room_apply(T2, ovrd_room_apply(S, p1)), ovrd_room_apply(T1, p1), 2e-4f);
		}
	}
}

TEST_CASE("ovrd_room capture error sensitivity")
{
	// How far a boundary corner 2 m away moves for a 1 degree / 1 cm placement error.
	ovrd_room_yaw_pose capture = {{0, 0, 0}, 0};
	ovrd_room_yaw_pose anchor;
	ovrd_room_transform_from_capture(capture, nullptr, &anchor);

	ovrd_room_yaw_pose off = {{0.01f, 0, 0}, 0.0174533f};
	ovrd_room_transform T = ovrd_room_transform_from_capture(off, &anchor, nullptr);
	xrt_vec3 corner = ovrd_room_apply(T, xrt_vec3{2.0f, 0, 0});
	float moved = sqrtf((corner.x - 2.0f) * (corner.x - 2.0f) + corner.z * corner.z);
	CHECK(moved < 0.05f); // 3.5 cm from the turn + 1 cm shift
}

TEST_CASE("ovrd_room lowest point")
{
	xrt_vec3 outline[] = {{0, 0, 0}, {0, -0.05f, 0}, {0.02f, 0.01f, 0}};
	xrt_pose grip = {XRT_QUAT_IDENTITY, {0, 1.0f, 0}};
	CHECK(ovrd_room_lowest_point(grip, outline, 3, 0.006f) == Approx(1.0f - 0.05f - 0.006f));
	// Upside down, the other end is lowest.
	grip.orientation = xrt_quat{1, 0, 0, 0};
	CHECK(ovrd_room_lowest_point(grip, outline, 3, 0.0f) == Approx(1.0f - 0.01f));
}

TEST_CASE("ovrd_room chaperone file: the driver's rectangle in the room universe")
{
	std::string dir = temp_dir();
	std::string path = dir + "/chaperone_info.vrchap";
	bool has_room = true;
	std::string err;

	// An undrawn room (seeded without a play area) gets the rectangle; it doesn't count as a drawn room.
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err));
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 3.0f));
	CHECK_FALSE(has_room);
	cJSON *doc = cJSON_Parse(slurp(path).c_str());
	REQUIRE(doc != nullptr);
	cJSON *u2 = find_universe(doc, "2");
	REQUIRE(u2 != nullptr);
	CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(u2, "collision_bounds")) == 4);
	CHECK(cJSON_GetArrayItem(cJSON_GetObjectItem(u2, "play_area"), 0)->valuedouble == Catch::Approx(3.0));
	cJSON_Delete(doc);

	// Unchanged on a second run; a new size replaces the driver's own rectangle.
	std::string before = slurp(path);
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 3.0f));
	CHECK(slurp(path) == before);
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 2.5f));
	CHECK_FALSE(has_room);
	doc = cJSON_Parse(slurp(path).c_str());
	u2 = find_universe(doc, "2");
	CHECK(cJSON_GetArrayItem(cJSON_GetObjectItem(u2, "play_area"), 0)->valuedouble == Catch::Approx(2.5));

	// A room drawn in Room Setup (SteamVR rewrites the entry without our mark) is never replaced.
	cJSON_DeleteItemFromObject(u2, "monado_rectangle");
	cJSON_ReplaceItemInObject(u2, "play_area", cJSON_Parse("[1.7,2.2]"));
	char *text = cJSON_Print(doc);
	FILE *f = fopen(path.c_str(), "w");
	fputs(text, f);
	fclose(f);
	cJSON_free(text);
	cJSON_Delete(doc);
	before = slurp(path);
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 3.0f));
	CHECK(has_room);
	CHECK(slurp(path) == before);
}

TEST_CASE("ovrd_room chaperone file: fresh, existing room, idempotent, foreign files")
{
	std::string dir = temp_dir();
	std::string path = dir + "/chaperone_info.vrchap";

	SECTION("no file: universes 3 and 2 are created")
	{
		bool has_room = true;
		std::string err;
		REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err));
		CHECK_FALSE(has_room);
		cJSON *doc = cJSON_Parse(slurp(path).c_str());
		REQUIRE(doc != nullptr);
		cJSON *u3 = find_universe(doc, "3");
		cJSON *u2 = find_universe(doc, "2");
		REQUIRE(u3 != nullptr);
		REQUIRE(u2 != nullptr);
		CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(u3, "collision_bounds")) == 4);
		CHECK(cJSON_GetObjectItem(u2, "collision_bounds") == nullptr);
		CHECK(cJSON_GetObjectItem(u2, "standing") != nullptr);
		cJSON_Delete(doc);

		// A second run changes nothing.
		std::string before = slurp(path);
		REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err));
		CHECK(slurp(path) == before);
	}

	SECTION("a drawn room in universe 2 and another driver's universe are kept, universe 3 is reset")
	{
		std::string original =
		    "{\"jsonid\":\"chaperone_info\",\"version\":5,\"universes\":["
		    "{\"universeID\":\"4\",\"play_area\":[1.8,1.9],\"standing\":{\"translation\":[-33.8,6.49,25.58],"
		    "\"yaw\":-1.72},\"seated\":{\"translation\":[0,0,0],\"yaw\":0},\"collision_bounds\":[]},"
		    "{\"universeID\":\"2\",\"play_area\":[2.5,3.0],\"standing\":{\"translation\":[0.1,0.02,-0.3],"
		    "\"yaw\":0.4},\"seated\":{\"translation\":[0,0,0],\"yaw\":0},\"collision_bounds\":[[[1,0,1],[1,2.43,1],"
		    "[1,2.43,-1],[1,0,-1]]]},"
		    "{\"universeID\":\"3\",\"standing\":{\"translation\":[0,0.3,0],\"yaw\":1.0},\"seated\":{\"translation\":"
		    "[0,0,0],\"yaw\":0}}]}";
		spit(path, original);
		bool has_room = false;
		std::string err;
		REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err));
		CHECK(has_room);
		CHECK(slurp(path + ".monado-backup") == original);

		cJSON *doc = cJSON_Parse(slurp(path).c_str());
		REQUIRE(doc != nullptr);
		cJSON *orig = cJSON_Parse(original.c_str());
		CHECK(cJSON_Compare(find_universe(doc, "4"), find_universe(orig, "4"), true));
		CHECK(cJSON_Compare(find_universe(doc, "2"), find_universe(orig, "2"), true));
		cJSON *u3 = find_universe(doc, "3");
		REQUIRE(u3 != nullptr);
		cJSON *standing = cJSON_GetObjectItem(u3, "standing");
		CHECK(cJSON_GetObjectItem(standing, "yaw")->valuedouble == 0.0);
		CHECK(cJSON_GetArrayItem(cJSON_GetObjectItem(standing, "translation"), 1)->valuedouble == 0.0);
		cJSON_Delete(doc);
		cJSON_Delete(orig);
	}

	SECTION("a file that isn't a chaperone document is left alone")
	{
		spit(path, "{\"something\":\"else\"}");
		std::string err;
		CHECK_FALSE(ovrd_room_prepare_chaperone(path, 2.0f, nullptr, &err));
		CHECK(slurp(path) == "{\"something\":\"else\"}");
	}
}

TEST_CASE("ovrd_room room file round trip and validation")
{
	std::string dir = temp_dir();
	std::string path = dir + "/room.json";

	ovrd_room_anchor room = {{{0.25f, 0.0f, -1.5f}, -2.1f}, OVRD_ROOM_AXIS_UP, 1000, 2000, 3};
	REQUIRE(ovrd_room_save(path, room));
	ovrd_room_anchor loaded = {};
	REQUIRE(ovrd_room_load(path, &loaded));
	check_vec(loaded.anchor.position, room.anchor.position, 1e-5f);
	CHECK(loaded.anchor.yaw == Approx(room.anchor.yaw));
	CHECK(loaded.captures == 3);
	CHECK(loaded.axis == OVRD_ROOM_AXIS_UP);

	spit(path, "{\"jsonid\":\"monado_room\",\"version\":99,\"anchor\":{\"position\":[0,0,0],\"yaw\":0}}");
	CHECK_FALSE(ovrd_room_load(path, &loaded));
	spit(path, "{\"jsonid\":\"monado_room\",\"version\":1,\"anchor\":{\"position\":[0,0],\"yaw\":0}}");
	CHECK_FALSE(ovrd_room_load(path, &loaded));
	spit(path, "not json");
	CHECK_FALSE(ovrd_room_load(path, &loaded));
	CHECK_FALSE(ovrd_room_load(dir + "/missing.json", &loaded));
}

namespace {

//! A universe entry with the given floor polygon (x, z corners in order) as SteamVR stores walls: bottom, top, top,
//! bottom, 2.43 m high; each wall from corner i to corner i+1, closing back to the first.
std::string
universe_with_walls(const std::vector<std::pair<float, float>> &corners, float play_w, float play_d, bool close = true)
{
	std::ostringstream s;
	s << "{\"universeID\":\"5022\",\"play_area\":[" << play_w << "," << play_d << "],\"collision_bounds\":[";
	const size_t n = corners.size(), walls = close ? n : n - 1;
	for (size_t i = 0; i < walls; i++) {
		const auto &a = corners[i], &b = corners[(i + 1) % n];
		s << (i ? "," : "") << "[[" << a.first << ",0," << a.second << "],[" << a.first << ",2.43," << a.second
		  << "],[" << b.first << ",2.43," << b.second << "],[" << b.first << ",0," << b.second << "]]";
	}
	s << "],\"seated\":{\"translation\":[0,0,0],\"yaw\":0},\"standing\":{\"translation\":[0.5,0,-0.25],\"yaw\":"
	     "1.5708},\"time\":\"Wed Nov 18 20:00:00 2026\"}";
	return s.str();
}

bool
has_issue(const ovrd_room_universe_info &info, const char *text)
{
	for (const auto &i : info.issues) {
		if (i.find(text) != std::string::npos) {
			return true;
		}
	}
	return false;
}

} // namespace

TEST_CASE("ovrd_room boundary check: SteamVR's own 2 m rectangle is valid")
{
	// As SteamVR wrote it into chaperone_info.vrchap (2026-11-18).
	const std::string steamvr =
	    "{\"collision_bounds\":[[[-1,0,-1],[-1,2.43000007,-1],[-1,2.43000007,1],[-1,0,1]],[[-1,0,1],[-1,2.43000007,1],"
	    "[1,2.43000007,1],[1,0,1]],[[1,0,1],[1,2.43000007,1],[1,2.43000007,-1],[1,0,-1]],[[1,0,-1],[1,2.43000007,-1],"
	    "[-1,2.43000007,-1],[-1,0,-1]]],\"play_area\":[2,2],\"seated\":{\"translation\":[0,0,0],\"yaw\":0},\"standing\":"
	    "{\"translation\":[0,0,0],\"yaw\":0},\"time\":\"Wed Nov 18 15:58:17 2026\",\"universeID\":\"2\"}";
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(steamvr, &info));
	CHECK(info.issues.empty());
	CHECK(info.walls == 4);
	CHECK(info.perimeter_m == Approx(8.0f));
	CHECK(info.area_m2 == Approx(4.0f));
	CHECK(info.winding == 1); // front-left, back-left, back-right, front-right: counter-clockwise seen from above
	CHECK(info.play_width == Approx(2.0f));
	CHECK(info.time == "Wed Nov 18 15:58:17 2026");
}

TEST_CASE("ovrd_room boundary check: a traced L-shaped room, either direction")
{
	// 2.5 x 2.5 m with a 0.5 x 1.5 m corner cut out (front right), a 0.8 m play area around the origin.
	std::vector<std::pair<float, float>> l = {{-1.5f, -1}, {-1.5f, 1.5f}, {1, 1.5f}, {1, 0.5f}, {0.5f, 0.5f}, {0.5f, -1}};
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(universe_with_walls(l, 0.8f, 0.8f), &info));
	CHECK(info.issues.empty());
	CHECK(info.walls == 6);
	CHECK(info.area_m2 == Approx(2.5f * 2.5f - 0.5f * 1.5f));
	// The same room with a 1.2 m play area reaches into the cut-out.
	ovrd_room_universe_info big;
	REQUIRE(ovrd_room_check_universe(universe_with_walls(l, 1.2f, 1.2f), &big));
	CHECK(has_issue(big, "outside the boundary"));
	CHECK(info.has_standing);
	CHECK(info.standing.yaw == Approx(1.5708f));
	std::vector<std::pair<float, float>> r(l.rbegin(), l.rend());
	ovrd_room_universe_info back;
	REQUIRE(ovrd_room_check_universe(universe_with_walls(r, 0.8f, 0.8f), &back));
	CHECK(back.issues.empty());
	CHECK(back.winding == -info.winding);
}

TEST_CASE("ovrd_room boundary check: malformed geometry is reported")
{
	ovrd_room_universe_info info;
	const std::vector<std::pair<float, float>> square = {{-1, -1}, {-1, 1}, {1, 1}, {1, -1}};

	// Not closed.
	REQUIRE(ovrd_room_check_universe(universe_with_walls(square, 1, 1, false), &info));
	CHECK(has_issue(info, "doesn't end where"));
	CHECK(info.winding == 0);

	// Walls crossing (a bow tie).
	REQUIRE(ovrd_room_check_universe(universe_with_walls({{-1, -1}, {1, 1}, {1, -1}, {-1, 1}}, 0.2f, 0.2f), &info));
	CHECK(has_issue(info, "cross"));

	// A corner repeated (a zero-length wall).
	REQUIRE(ovrd_room_check_universe(universe_with_walls({{-1, -1}, {-1, 1}, {-1, 1}, {1, 1}, {1, -1}}, 1, 1), &info));
	CHECK(has_issue(info, "zero length"));
	CHECK(has_issue(info, "same point"));

	// Play area bigger than the room.
	REQUIRE(ovrd_room_check_universe(universe_with_walls(square, 3, 3), &info));
	CHECK(has_issue(info, "outside the boundary"));

	// A wall floating above the floor, a slanted quad, a quad of 3 points.
	REQUIRE(ovrd_room_check_universe(
	    "{\"collision_bounds\":[[[0,0.2,0],[0,2.43,0],[1,2.43,0],[1,0.2,0]],[[1,0,0],[1.5,2.43,0],[1,2.43,1],[1,0,1]],"
	    "[[1,0,1],[1,2.43,1],[0,0,1]]],\"seated\":{\"translation\":[0,0,0],\"yaw\":0},\"standing\":{\"translation\":["
	    "0,0,0],\"yaw\":0}}",
	    &info));
	CHECK(has_issue(info, "not on the floor"));
	CHECK(has_issue(info, "not a vertical quad"));
	CHECK(has_issue(info, "not 4 finite points"));

	// No standing origin.
	REQUIRE(ovrd_room_check_universe("{\"seated\":{\"translation\":[0,0,0],\"yaw\":0}}", &info));
	CHECK(has_issue(info, "standing"));
	CHECK_FALSE(ovrd_room_check_universe("[1,2]", &info));
}

TEST_CASE("ovrd_room chaperone file: a driver-owned file with its own universes")
{
	std::string dir = temp_dir();
	std::string path = dir + "/monado_psvr2/chaperone_info.vrchap"; // the folder doesn't exist yet
	bool has_room = true;
	std::string err;
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 0.0f, "5022", "5023"));
	CHECK_FALSE(has_room);

	// The session universe gets the temporary square, the room universe only a plain origin (no made-up bounds).
	ovrd_room_universe_info session, room;
	REQUIRE(ovrd_room_read_universe(path, "5023", &session));
	CHECK(session.found);
	CHECK(session.walls == 4);
	CHECK(session.issues.empty());
	REQUIRE(ovrd_room_read_universe(path, "5022", &room));
	CHECK(room.found);
	CHECK(room.walls == 0);
	CHECK(room.play_width == 0.0f);
	CHECK(room.issues.empty());
	ovrd_room_universe_info none;
	REQUIRE(ovrd_room_read_universe(path, "2", &none));
	CHECK_FALSE(none.found);

	// A room drawn in Room Setup (SteamVR rewrites the room universe) is kept, and the session universe is reset.
	cJSON *doc = cJSON_Parse(slurp(path).c_str());
	REQUIRE(doc != nullptr);
	cJSON *u = find_universe(doc, "5022");
	REQUIRE(u != nullptr);
	cJSON *drawn = cJSON_Parse(universe_with_walls({{-2, -1}, {-2, 1}, {2, 1}, {2, -1}}, 3, 1.5f).c_str());
	cJSON_ReplaceItemInObject(drawn, "universeID", cJSON_CreateString("5022"));
	cJSON_ReplaceItemViaPointer(cJSON_GetObjectItem(doc, "universes"), u, drawn);
	char *text = cJSON_Print(doc);
	{
		std::ofstream f(path);
		f << text;
	}
	cJSON_free(text);
	cJSON_Delete(doc);
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 0.0f, "5022", "5023"));
	CHECK(has_room);
	REQUIRE(ovrd_room_read_universe(path, "5022", &room));
	CHECK(room.walls == 4);
	CHECK(room.area_m2 == Approx(8.0f));
	CHECK(room.issues.empty());
}

TEST_CASE("ovrd_room chaperone file: a room drawn in the driver's old file moves into SteamVR's file once")
{
	std::string dir = temp_dir();
	const std::string old_file = dir + "/monado_psvr2/chaperone_info.vrchap";
	const std::string steamvr = dir + "/chaperone_info.vrchap";
	std::string note;

	// SteamVR's file with another headset's room (universe 1234) and a plain origin in ours.
	{
		std::ofstream f(steamvr);
		f << "{\"jsonid\":\"chaperone_info\",\"version\":5,\"universes\":[" << universe_with_walls({{-1, -1}, {-1, 1}, {1, 1}, {1, -1}}, 2, 2.0f)
		  << "]}";
	}
	{
		cJSON *doc = cJSON_Parse(slurp(steamvr).c_str());
		REQUIRE(doc != nullptr);
		cJSON *u = cJSON_GetArrayItem(cJSON_GetObjectItem(doc, "universes"), 0);
		cJSON_ReplaceItemInObject(u, "universeID", cJSON_CreateString("1234"));
		char *text = cJSON_Print(doc);
		std::ofstream f(steamvr);
		f << text;
		cJSON_free(text);
		cJSON_Delete(doc);
	}
	bool has_room = true;
	std::string err;
	REQUIRE(ovrd_room_prepare_chaperone(steamvr, 2.0f, &has_room, &err, 0.0f, "5022", "5023"));
	CHECK_FALSE(has_room);

	// No old file / an old file without a drawn room: nothing copied.
	CHECK_FALSE(ovrd_room_migrate_universe(old_file, steamvr, "5022", &note));
	REQUIRE(ovrd_room_prepare_chaperone(old_file, 2.0f, &has_room, &err, 2.0f, "5022", "5023")); // driver's square
	CHECK_FALSE(ovrd_room_migrate_universe(old_file, steamvr, "5022", &note));
	CHECK(note == "no room drawn in the old file");

	// A room drawn in the old file: copied, the other headset's room untouched.
	{
		cJSON *doc = cJSON_Parse(slurp(old_file).c_str());
		REQUIRE(doc != nullptr);
		cJSON *u = find_universe(doc, "5022");
		REQUIRE(u != nullptr);
		cJSON *drawn = cJSON_Parse(universe_with_walls({{-2, -1}, {-2, 1}, {2, 1}, {2, -1}}, 3, 1.5f).c_str());
		cJSON_ReplaceItemInObject(drawn, "universeID", cJSON_CreateString("5022"));
		cJSON_ReplaceItemViaPointer(cJSON_GetObjectItem(doc, "universes"), u, drawn);
		char *text = cJSON_Print(doc);
		std::ofstream f(old_file);
		f << text;
		cJSON_free(text);
		cJSON_Delete(doc);
	}
	REQUIRE(ovrd_room_migrate_universe(old_file, steamvr, "5022", &note));
	CHECK(note == "room copied");
	ovrd_room_universe_info room, other;
	REQUIRE(ovrd_room_read_universe(steamvr, "5022", &room));
	CHECK(room.walls == 4);
	CHECK(room.area_m2 == Approx(8.0f));
	REQUIRE(ovrd_room_read_universe(steamvr, "1234", &other));
	CHECK(other.walls == 4);
	CHECK(other.area_m2 == Approx(4.0f));
	// ... and preparing SteamVR's file afterwards keeps it (a drawn room is never replaced).
	REQUIRE(ovrd_room_prepare_chaperone(steamvr, 2.0f, &has_room, &err, 2.0f, "5022", "5023"));
	CHECK(has_room);

	// A room already drawn in SteamVR's file is never replaced by the old one.
	const std::string before = slurp(steamvr);
	CHECK_FALSE(ovrd_room_migrate_universe(old_file, steamvr, "5022", &note));
	CHECK(note == "SteamVR's file already has a room drawn there; kept");
	CHECK(slurp(steamvr) == before);
}

TEST_CASE("ovrd_room chaperone file: a room drawn before anchoring moves into the saved room at the capture")
{
	const std::string dir = temp_dir();
	const std::string path = dir + "/chaperone_info.vrchap";
	std::string note;

	// The saved room has the driver's plain origin; nothing drawn in the session universe yet: nothing moves.
	bool has_room = true;
	std::string err;
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 0.0f, "5022", "5023"));
	const xrt_vec3 shift = {0.0f, -0.95f, 0.0f}; // a new room frame: the raw floor (0.95 m) moved to y = 0
	// The session universe starts with the driver's 2 m square (SteamVR rewrites the file without our marker keys, so
	// it's recognised by its geometry): not a drawn room, nothing moves.
	CHECK_FALSE(ovrd_room_universe_drawn(path, "5023", 2.0f));
	CHECK_FALSE(ovrd_room_move_universe(path, "5023", "5022", shift, 2.0f, &note));
	CHECK(note == "no room drawn in this session's universe");
	CHECK(ovrd_room_universe_drawn(path, "5023", 0.0f)); // without a default square the square counts

	// The room drawn on 2026-11-19 at 23:06 in the session universe: its origins as SteamVR wrote them.
	{
		cJSON *doc = cJSON_Parse(slurp(path).c_str());
		REQUIRE(doc != nullptr);
		cJSON *u = find_universe(doc, "5023");
		REQUIRE(u != nullptr);
		cJSON *drawn = cJSON_Parse(universe_with_walls({{-0.99f, -0.99f}, {-0.99f, 0.99f}, {0.99f, 0.99f}, {0.99f, -0.99f}},
		                                               1.414f, 1.414f)
		                               .c_str());
		cJSON_ReplaceItemInObject(drawn, "universeID", cJSON_CreateString("5023"));
		cJSON_ReplaceItemInObject(drawn, "standing", cJSON_Parse("{\"translation\":[-1.0023458,-0.982480407,0.155073047],"
		                                                         "\"yaw\":2.16645098}"));
		cJSON_ReplaceItemInObject(drawn, "seated", cJSON_Parse("{\"translation\":[-1.03729105,-2.28991246,0.425276488],"
		                                                       "\"yaw\":1.42500734}"));
		cJSON_ReplaceItemViaPointer(cJSON_GetObjectItem(doc, "universes"), u, drawn);
		char *text = cJSON_Print(doc);
		std::ofstream f(path);
		f << text;
		cJSON_free(text);
		cJSON_Delete(doc);
	}
	CHECK(ovrd_room_universe_drawn(path, "5023", 2.0f));
	REQUIRE(ovrd_room_move_universe(path, "5023", "5022", shift, 2.0f, &note));
	CHECK(note == "room moved");

	ovrd_room_universe_info saved, session;
	REQUIRE(ovrd_room_read_universe(path, "5022", &saved));
	REQUIRE(ovrd_room_read_universe(path, "5023", &session));
	CHECK(saved.walls == 4);
	CHECK(saved.area_m2 == Approx(session.area_m2));
	CHECK(saved.play_width == Approx(1.414f));

	// Every physical point keeps its place in the room: a head seen at raw p is reported at p + shift after the
	// capture, and SteamVR's origin maps it as R(yaw) (p + translation), so p + translation must be unchanged.
	cJSON *doc = cJSON_Parse(slurp(path).c_str());
	REQUIRE(doc != nullptr);
	for (const char *origin : {"standing", "seated"}) {
		cJSON *before = cJSON_GetObjectItem(find_universe(doc, "5023"), origin);
		cJSON *after = cJSON_GetObjectItem(find_universe(doc, "5022"), origin);
		REQUIRE(before != nullptr);
		REQUIRE(after != nullptr);
		CHECK(cJSON_GetObjectItem(after, "yaw")->valuedouble == Approx(cJSON_GetObjectItem(before, "yaw")->valuedouble));
		const float head[3] = {1.019f, 2.300f, -0.155f}; // the head at 23:06:09 (raw)
		const float reported[3] = {head[0] + shift.x, head[1] + shift.y, head[2] + shift.z};
		for (int i = 0; i < 3; i++) {
			const double tb = cJSON_GetArrayItem(cJSON_GetObjectItem(before, "translation"), i)->valuedouble;
			const double ta = cJSON_GetArrayItem(cJSON_GetObjectItem(after, "translation"), i)->valuedouble;
			CHECK(reported[i] + ta == Approx(head[i] + tb).margin(1e-5));
		}
	}
	CHECK(std::string(cJSON_GetObjectItem(find_universe(doc, "5022"), "universeID")->valuestring) == "5022");
	cJSON_Delete(doc);

	// The next start's prepare keeps the moved room (a drawn room is never replaced) and resets the session one.
	REQUIRE(ovrd_room_prepare_chaperone(path, 2.0f, &has_room, &err, 0.0f, "5022", "5023"));
	CHECK(has_room);
	REQUIRE(ovrd_room_read_universe(path, "5022", &saved));
	CHECK(saved.walls == 4);
}


/*
 *
 * The playspace, Steam Frame style.
 *
 */

namespace {

//! A drawn universe as SteamVR writes one: walls relative to the standing origin, origins in the tracking frame.
const char *kDrawn = R"({"universeID":"5022","play_area":[1.6,1.2],
"collision_bounds":[[[-0.8,0,-0.6],[-0.8,2.43,-0.6],[-0.8,2.43,0.6],[-0.8,0,0.6]],
[[-0.8,0,0.6],[-0.8,2.43,0.6],[0.8,2.43,0.6],[0.8,0,0.6]],
[[0.8,0,0.6],[0.8,2.43,0.6],[0.8,2.43,-0.6],[0.8,0,-0.6]],
[[0.8,0,-0.6],[0.8,2.43,-0.6],[-0.8,2.43,-0.6],[-0.8,0,-0.6]]],
"seated":{"translation":[0.1,1.2,-0.3],"yaw":0.2},
"standing":{"translation":[0.5,0.547,-1.0],"yaw":0.3},"time":"Wed Dec 02 12:49:44 2026"})";

cJSON *
field(cJSON *o, const char *a, const char *b = nullptr)
{
	cJSON *x = cJSON_GetObjectItemCaseSensitive(o, a);
	return b != nullptr ? cJSON_GetObjectItemCaseSensitive(x, b) : x;
}

/*!
 * Where SteamVR puts corner @p k of wall @p w in the tracking frame: R_y(a) q - t with the standing origin {t, a}
 * (the translation is minus the origin's position: +0.5 put SteamVR's origin at -0.5, 2026-12-02).
 */
xrt_vec3
world_corner(cJSON *u, int w, int k)
{
	cJSON *t = field(u, "standing", "translation");
	const float a = (float)field(u, "standing", "yaw")->valuedouble;
	cJSON *c = cJSON_GetArrayItem(cJSON_GetArrayItem(field(u, "collision_bounds"), w), k);
	const xrt_vec3 q = {(float)cJSON_GetArrayItem(c, 0)->valuedouble, (float)cJSON_GetArrayItem(c, 1)->valuedouble,
	                    (float)cJSON_GetArrayItem(c, 2)->valuedouble};
	const xrt_vec3 r = ovrd_room_apply(ovrd_room_transform{ovrd_room_quat_from_yaw(a), {0, 0, 0}}, q);
	return {r.x - (float)cJSON_GetArrayItem(t, 0)->valuedouble, r.y - (float)cJSON_GetArrayItem(t, 1)->valuedouble,
	        r.z - (float)cJSON_GetArrayItem(t, 2)->valuedouble};
}

} // namespace

TEST_CASE("ovrn room: near the playspace's walls, outside them, and in the middle")
{
	cJSON *u = cJSON_Parse(kDrawn);
	const ovrd_room_walls w = ovrd_room_read_walls(kDrawn);
	REQUIRE(w.known);
	REQUIRE(w.ends.size() == 8);
	xrt_vec3 c[4], mid = {0, 1.2f, 0};
	for (int i = 0; i < 4; i++) {
		c[i] = world_corner(u, i, 0);
		mid.x += c[i].x / 4;
		mid.z += c[i].z / 4;
	}
	cJSON_Delete(u);
	const auto at = [&](int wall, float along, float in) { // from the wall's first corner, in metres
		const xrt_vec3 a = c[wall], b = c[(wall + 1) % 4], d = c[(wall + 3) % 4];
		const float l = hypotf(b.x - a.x, b.z - a.z), m = hypotf(d.x - a.x, d.z - a.z);
		return xrt_vec3{a.x + along * (b.x - a.x) / l + in * (d.x - a.x) / m, 1.0f, a.z + along * (b.z - a.z) / l + in * (d.z - a.z) / m};
	};
	CHECK_FALSE(ovrd_room_at_walls(w, mid, 0.45f)); // 1.6 x 1.2 m: 0.6 m to the nearest
	CHECK(ovrd_room_at_walls(w, mid, 0.65f));
	for (int i = 0; i < 4; i++) {
		CHECK_FALSE(ovrd_room_at_walls(w, at(i, 0.6f, 0.30f), 0.25f));
		CHECK(ovrd_room_at_walls(w, at(i, 0.6f, 0.20f), 0.25f));
		CHECK(ovrd_room_at_walls(w, at(i, 0.6f, -0.10f), 0.25f));
		CHECK(ovrd_room_at_walls(w, at(i, 0.6f, -3.0f), 0.25f)); // far outside
	}
	// A file with the one universe, no walls, one that can't be read, none.
	CHECK(ovrd_room_read_walls("{\"universes\":[" + std::string(kDrawn) + "]}").ends.size() == w.ends.size());
	const ovrd_room_walls open = ovrd_room_read_walls(R"({"standing":{"translation":[0,0,0],"yaw":0},"play_area":[2,2]})");
	CHECK(open.known);
	CHECK_FALSE(ovrd_room_at_walls(open, mid, 5.0f));
	CHECK_FALSE(ovrd_room_read_walls(R"({"standing":{"translation":[0,0,0],"yaw":0},"collision_bounds":[[[0,0]]]})").known);
	CHECK_FALSE(ovrd_room_read_walls("").known);
}

TEST_CASE("ovrd_room playspace: placing a universe moves its origins only, by the transform")
{
	const float yaw = 1.5707963f;
	const ovrd_room_transform T = {ovrd_room_quat_from_yaw(yaw), {1.0f, 0.2f, 2.0f}};
	const std::string placed = ovrd_room_universe_placed(kDrawn, T, "5022");
	REQUIRE_FALSE(placed.empty());
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> u(cJSON_Parse(placed.c_str()), cJSON_Delete);
	REQUIRE(u);
	// Every wall corner, where SteamVR puts it in the tracking frame (R_y(a) q - t), moves exactly by T.
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> d0(cJSON_Parse(kDrawn), cJSON_Delete);
	for (int w = 0; w < 4; w++) {
		for (int k = 0; k < 4; k++) {
			check_vec(world_corner(u.get(), w, k), ovrd_room_apply(T, world_corner(d0.get(), w, k)), 2e-4f);
		}
	}
	CHECK(field(u.get(), "standing", "yaw")->valuedouble == Approx(0.3 + yaw).margin(1e-5));
	CHECK(field(u.get(), "seated", "yaw")->valuedouble == Approx(0.2 + yaw).margin(1e-5));
	// Walls and play area are relative to the origins: unchanged.
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> d(cJSON_Parse(kDrawn), cJSON_Delete);
	CHECK(cJSON_Compare(field(u.get(), "collision_bounds"), field(d.get(), "collision_bounds"), true));
	CHECK(cJSON_Compare(field(u.get(), "play_area"), field(d.get(), "play_area"), true));
	CHECK(std::string(field(u.get(), "universeID")->valuestring) == "5022");
	// A yaw past pi wraps the way SteamVR writes it.
	const ovrd_room_transform half = {ovrd_room_quat_from_yaw(3.0f), {0, 0, 0}};
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> w(
	    cJSON_Parse(ovrd_room_universe_placed(kDrawn, half, nullptr).c_str()), cJSON_Delete);
	CHECK(field(w.get(), "standing", "yaw")->valuedouble == Approx(3.3 - 2 * M_PI).margin(1e-5));
	CHECK(ovrd_room_universe_placed("not json", T, nullptr).empty());
}

TEST_CASE("ovrd_room playspace: placing and placing back is the same playspace")
{
	std::mt19937 rng(5);
	for (int i = 0; i < 50; i++) {
		const ovrd_room_transform T = random_transform(rng);
		const std::string there = ovrd_room_universe_placed(kDrawn, T, "5022");
		const std::string back = ovrd_room_universe_placed(there, ovrd_room_invert(T), "5022");
		CHECK(ovrd_room_universes_match(back, kDrawn));
		CHECK_FALSE(ovrd_room_universes_match(there, kDrawn)); // it did move
	}
}

TEST_CASE("ovrd_room playspace: SteamVR saving the same playspace again is not a new one")
{
	// SteamVR reprints numbers, reorders nothing we rely on, sets its own time and may write yaw -pi for pi.
	const char *resaved = R"({"universeID":"5022","time":"Wed Dec 02 13:00:00 2026","play_area":[1.6000001,1.2],
"collision_bounds":[[[-0.8,0,-0.6],[-0.8,2.43,-0.6],[-0.8,2.43,0.6],[-0.8,0,0.6]],
[[-0.8,0,0.6],[-0.8,2.43,0.6],[0.8,2.43,0.6],[0.8,0,0.6]],
[[0.8,0,0.6],[0.8,2.43,0.6],[0.8,2.43,-0.6],[0.8,0,-0.6]],
[[0.8,0,-0.6],[0.8,2.43,-0.6],[-0.8,2.43,-0.6],[-0.80004,0,-0.6]]],
"seated":{"translation":[0.1,1.2,-0.3],"yaw":0.2},
"standing":{"translation":[0.50002,0.547,-1.0],"yaw":0.30001}})";
	CHECK(ovrd_room_universes_match(kDrawn, resaved));
	const std::string pi_a = ovrd_room_universe_placed(kDrawn, {ovrd_room_quat_from_yaw(0.0f), {0, 0, 0}}, nullptr);
	std::string pi_b = pi_a, pi_c = pi_a;
	auto set_yaw = [](std::string &s, double y) {
		std::unique_ptr<cJSON, decltype(&cJSON_Delete)> u(cJSON_Parse(s.c_str()), cJSON_Delete);
		cJSON_SetNumberValue(field(u.get(), "standing", "yaw"), y);
		char *p = cJSON_PrintUnformatted(u.get());
		s = p;
		cJSON_free(p);
	};
	set_yaw(pi_b, M_PI);
	set_yaw(pi_c, -M_PI);
	CHECK(ovrd_room_universes_match(pi_b, pi_c));
	// A real change is a new playspace: a wall 5 mm off, the floor moved, a wall more or less.
	std::string moved(kDrawn);
	moved.replace(moved.find("[0.5,0.547,-1.0]"), 16, "[0.5,0.600,-1.0]");
	CHECK_FALSE(ovrd_room_universes_match(kDrawn, moved));
	std::string wall(kDrawn);
	wall.replace(wall.find("[0.8,0,0.6],[0.8,2.43"), 11, "[0.805,0,0.6]");
	CHECK_FALSE(ovrd_room_universes_match(kDrawn, wall));
	CHECK_FALSE(ovrd_room_universes_match(kDrawn, ovrd_room_square_universe("5022", 2.0f)));
}

TEST_CASE("ovrd_room playspace: the saved file, SteamVR's file and the JSON property document")
{
	const std::string dir = temp_dir();
	const std::string saved = dir + "/sub/ovrd_playspace.json";
	REQUIRE(ovrd_room_save_playspace(saved, kDrawn, "test frame"));
	std::string loaded;
	REQUIRE(ovrd_room_load_playspace(saved, &loaded));
	CHECK(ovrd_room_universes_match(loaded, kDrawn));
	{
		std::ofstream f(dir + "/bad.json");
		f << R"({"version":2,"universe":{}})";
	}
	CHECK_FALSE(ovrd_room_load_playspace(dir + "/bad.json", &loaded));
	CHECK_FALSE(ovrd_room_load_playspace(dir + "/missing.json", &loaded));

	// Universe 5022 out of a SteamVR chaperone file with others in it.
	const std::string chap = dir + "/chaperone_info.vrchap";
	{
		std::ofstream f(chap);
		f << R"({"jsonid":"chaperone_info","version":5,"universes":[)" << ovrd_room_square_universe("5023", 2.0f) << ","
		  << kDrawn << "]}";
	}

	// The document for Prop_DriverProvidedChaperoneJson_String: one universe, version 5.
	const std::string doc = ovrd_room_chaperone_document(kDrawn);
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> d(cJSON_Parse(doc.c_str()), cJSON_Delete);
	REQUIRE(d);
	CHECK(std::string(field(d.get(), "jsonid")->valuestring) == "chaperone_info");
	CHECK(field(d.get(), "version")->valueint == 5);
	REQUIRE(cJSON_GetArraySize(field(d.get(), "universes")) == 1);
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(ovrd_room_square_universe("5022", 2.0f), &info));
	CHECK(info.issues.empty());
	CHECK(info.play_width == Approx(2.0f));
}



namespace {
//! SteamVR's path matrix for an origin at @p t turned by @p a: [R_y(-a) | R_y(-a) t] (measured 2026-12-02).
void
path_matrix(float a, xrt_vec3 t, float m[12])
{
	const float c = cosf(-a), s = sinf(-a);
	const float r[3][3] = {{c, 0, s}, {0, 1, 0}, {-s, 0, c}};
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			m[i * 4 + j] = r[i][j];
		}
		m[i * 4 + 3] = r[i][0] * t.x + r[i][1] * t.y + r[i][2] * t.z;
	}
}
} // namespace

TEST_CASE("ovrd_room playspace: a universe from SteamVR's playspace paths")
{
	// Standing origin at (0.5, 0.2, -1.0), turned 0.5 rad about +Y, as SteamVR's path matrix holds it.
	float standing[12];
	path_matrix(0.5f, {0.5f, 0.2f, -1.0f}, standing);
	const float area[2] = {1.6f, 1.2f};
	const std::vector<float> perimeter = {-0.8f, -0.6f, -0.8f, 0.6f, 0.8f, 0.6f, 0.8f, -0.6f};
	const std::string u = ovrd_room_universe_from_paths("5022", standing, nullptr, area, perimeter);
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(u, &info));
	CAPTURE(u);
	CHECK(info.issues.empty());
	CHECK(info.walls == 4);
	CHECK(info.play_width == Approx(1.6f));
	CHECK(info.play_depth == Approx(1.2f));
	CHECK(info.standing.position.x == Approx(0.5f));
	CHECK(info.standing.position.y == Approx(0.2f));
	CHECK(info.standing.position.z == Approx(-1.0f));
	CHECK(info.standing.yaw == Approx(0.5f).margin(1e-5));
	// The yaw read back is the one ovrd_room_quat_from_yaw turns by: placing by its inverse brings it to 0.
	const ovrd_room_transform undo = {ovrd_room_quat_from_yaw(-0.5f), {0, 0, 0}};
	ovrd_room_universe_info back;
	REQUIRE(ovrd_room_check_universe(ovrd_room_universe_placed(u, undo, nullptr), &back));
	CHECK(back.standing.yaw == Approx(0.0f).margin(1e-5));
	// Without a perimeter there are no walls, and the universe is still valid for SteamVR.
	const std::string bare = ovrd_room_universe_from_paths("5022", standing, nullptr, nullptr, std::vector<float>());
	REQUIRE(ovrd_room_check_universe(bare, &info));
	CHECK(info.walls == 0);
}

TEST_CASE("ovrd_room playspace: SteamVR's wall quads are the walls as they are")
{
	const float standing[12] = {1, 0, 0, 0.1f, 0, 1, 0, 0, 0, 0, 1, 0.2f};
	const std::vector<float> quads = {-0.8f, 0, -0.6f, -0.8f, 2.43f, -0.6f, -0.8f, 2.43f, 0.6f,  -0.8f, 0, 0.6f,
	                                  -0.8f, 0, 0.6f,  -0.8f, 2.43f, 0.6f,  0.8f,  2.43f, 0.6f,  0.8f,  0, 0.6f,
	                                  0.8f,  0, 0.6f,  0.8f,  2.43f, 0.6f,  0.8f,  2.43f, -0.6f, 0.8f,  0, -0.6f,
	                                  0.8f,  0, -0.6f, 0.8f,  2.43f, -0.6f, -0.8f, 2.43f, -0.6f, -0.8f, 0, -0.6f};
	const std::string u = ovrd_room_universe_from_paths("5022", standing, nullptr, nullptr, std::vector<float>{1, 2}, quads);
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(u, &info));
	CAPTURE(u);
	CHECK(info.walls == 4);
	CHECK(info.issues.empty());
	CHECK(info.perimeter_m == Approx(5.6f).margin(1e-3));
}

TEST_CASE("ovrd_room playspace: the setup-standing origin (the play area's centre) is kept and placed")
{
	float standing[12], setup[12];
	path_matrix(0.0f, {0, 0, 0}, standing);
	path_matrix(0.0f, {-0.4f, 0, 0.6f}, setup);
	const std::vector<float> quads = {-0.8f, 0, -0.6f, -0.8f, 2.43f, -0.6f, -0.8f, 2.43f, 0.6f, -0.8f, 0, 0.6f};
	const std::string u = ovrd_room_universe_from_paths("5022", standing, nullptr, nullptr, std::vector<float>(), quads, setup);
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(u, &info));
	CHECK(info.has_setup_standing);
	const ovrd_room_transform T = {ovrd_room_quat_from_yaw(0.0f), {1.0f, 0.0f, 0.0f}};
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> p(cJSON_Parse(ovrd_room_universe_placed(u, T, nullptr).c_str()),
	                                                 cJSON_Delete);
	// Shifted 1 m along +x: the translation (minus the position) goes from -0.4 to -1.4.
	CHECK(cJSON_GetArrayItem(field(p.get(), "setup_standing2", "translation"), 0)->valuedouble == Approx(-1.4));
	// A saved playspace with geometry warnings (e.g. the play area judged from the standing origin) still loads.
	const std::string dir = temp_dir();
	REQUIRE(ovrd_room_save_playspace(dir + "/p.json", u, "test"));
	std::string loaded;
	CHECK(ovrd_room_load_playspace(dir + "/p.json", &loaded));
}

TEST_CASE("ovrd_room playspace: after a commit the standing origin becomes the setup-standing one, walls unchanged")
{
	// SteamVR's commit: walls relative to the setup-standing origin (measured 2026-12-02 15:35/15:36), which differs
	// from the standing origin. The hand-back makes the standing origin exactly the setup-standing one.
	float standing[12], setup[12];
	path_matrix(-0.075f, {0.033f, 0.0f, -0.256f}, standing);
	path_matrix(1.79f, {-0.324f, -0.457f, -1.312f}, setup);
	const std::vector<float> quads = {-0.8f, 0, -0.6f, -0.8f, 2.43f, -0.6f, -0.8f, 2.43f, 0.6f,  -0.8f, 0, 0.6f,
	                                  -0.8f, 0, 0.6f,  -0.8f, 2.43f, 0.6f,  0.9f,  2.43f, 0.7f,  0.9f,  0, 0.7f};
	const float area[2] = {1.0f, 1.0f};
	const std::string u = ovrd_room_universe_from_paths("5022", standing, nullptr, area, std::vector<float>(), quads, setup);
	const std::string r = ovrd_room_universe_recentred(u);
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> a(cJSON_Parse(u.c_str()), cJSON_Delete), b(cJSON_Parse(r.c_str()), cJSON_Delete);
	REQUIRE(a);
	REQUIRE(b);
	CHECK(cJSON_Compare(field(b.get(), "standing"), field(a.get(), "setup_standing2"), true));
	CHECK(field(b.get(), "setup_standing2") == nullptr);
	CHECK(cJSON_Compare(field(b.get(), "collision_bounds"), field(a.get(), "collision_bounds"), true));
	CHECK(cJSON_Compare(field(b.get(), "play_area"), field(a.get(), "play_area"), true));
	CHECK(ovrd_room_universe_recentred(kDrawn) == std::string(kDrawn));
}

TEST_CASE("ovrd_room playspace: SteamVR's path matrices read back as the origins handed over (measured pairs)")
{
	// 2026-12-02 15:13:29/30: handed standing (-0.369, 0.094, 0.425) yaw 47.3 deg; SteamVR's matrix then read
	// translation (-0.562, 0.094, 0.017) with m00 0.678, m02 -0.735 (yaw printed as -47.3).
	const float m[12] = {0.678f, 0, -0.735f, -0.562f, 0, 1, 0, 0.094f, 0.735f, 0, 0.678f, 0.017f};
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(ovrd_room_universe_from_paths("5022", m, nullptr, nullptr, std::vector<float>()), &info));
	CHECK(info.standing.position.x == Approx(-0.369f).margin(3e-3));
	CHECK(info.standing.position.z == Approx(0.425f).margin(3e-3));
	CHECK(info.standing.yaw * 57.29578f == Approx(47.3f).margin(0.2f));
	// 15:13:37: handed (-0.452, -0.194) yaw 20.6 -> read (-0.354, -0.341), m00 0.936 m02 -0.352.
	const float m2[12] = {0.936f, 0, -0.352f, -0.354f, 0, 1, 0, 0.094f, 0.352f, 0, 0.936f, -0.341f};
	REQUIRE(ovrd_room_check_universe(ovrd_room_universe_from_paths("5022", m2, nullptr, nullptr, std::vector<float>()), &info));
	CHECK(info.standing.position.x == Approx(-0.452f).margin(3e-3));
	CHECK(info.standing.position.z == Approx(-0.194f).margin(3e-3));
	CHECK(info.standing.yaw * 57.29578f == Approx(20.6f).margin(0.2f));
}

TEST_CASE("ovrd_room playspace: a real commit handed back is drawn where SteamVR stored it (2026-12-02 15:40:22)")
{
	// SteamVR's paths after the user's Playspace Setup commit (P8): the walls lie 0.10 m (the brush) outside the
	// user's laser trace when placed relative to the setup-standing origin.
	const float standing[12] = {0.9999616f, 0.0f, 0.008764155f, 2.063446f, 0.0f, 1.0f, 0.0f, 0.0f, -0.008764155f, 0.0f, 0.9999616f, -2.247744f};
	const float seated[12] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
	const float setup[12] = {0.9947541f, 0.0f, -0.1022945f, 2.722104f, 0.0f, 1.0f, 0.0f, 0.0f, 0.1022945f, 0.0f, 0.9947541f, -2.376565f};
	const float area[2] = {1.0f, 1.0f};
	const std::vector<float> quads = {-0.9398379f, 0.0f, 0.6828497f, -0.9398379f, 2.43f, 0.6828497f, -1.124448f, 2.43f, 0.55121f, -1.124448f, 0.0f, 0.55121f, -1.124448f, 0.0f, 0.55121f, -1.124448f, 2.43f, 0.55121f, -1.161f, 2.43f, 0.4743817f, -1.161f, 0.0f, 0.4743817f, -1.161f, 0.0f, 0.4743817f, -1.161f, 2.43f, 0.4743817f, -1.177732f, 2.43f, 0.291712f, -1.177732f, 0.0f, 0.291712f, -1.177732f, 0.0f, 0.291712f, -1.177732f, 2.43f, 0.291712f, -1.152109f, 2.43f, 0.2152983f, -1.152109f, 0.0f, 0.2152983f, -1.152109f, 0.0f, 0.2152983f, -1.152109f, 2.43f, 0.2152983f, -1.075634f, 2.43f, 0.1297167f, -1.075634f, 0.0f, 0.1297167f, -1.075634f, 0.0f, 0.1297167f, -1.075634f, 2.43f, 0.1297167f, -0.9453278f, 2.43f, 0.05193648f, -0.9453278f, 0.0f, 0.05193648f, -0.9453278f, 0.0f, 0.05193648f, -0.9453278f, 2.43f, 0.05193648f, -0.3495939f, 2.43f, -0.5680775f, -0.3495939f, 0.0f, -0.5680775f, -0.3495939f, 0.0f, -0.5680775f, -0.3495939f, 2.43f, -0.5680775f, -0.01693177f, 2.43f, -0.7645857f, -0.01693177f, 0.0f, -0.7645857f, -0.01693177f, 0.0f, -0.7645857f, -0.01693177f, 2.43f, -0.7645857f, 0.1096475f, 2.43f, -0.8817927f, 0.1096475f, 0.0f, -0.8817927f, 0.1096475f, 0.0f, -0.8817927f, 0.1096475f, 2.43f, -0.8817927f, 0.1955447f, 2.43f, -1.000583f, 0.1955447f, 0.0f, -1.000583f, 0.1955447f, 0.0f, -1.000583f, 0.1955447f, 2.43f, -1.000583f, 0.3048632f, 2.43f, -1.058902f, 0.3048632f, 0.0f, -1.058902f, 0.3048632f, 0.0f, -1.058902f, 0.3048632f, 2.43f, -1.058902f, 0.504153f, 2.43f, -1.24801f, 0.504153f, 0.0f, -1.24801f, 0.504153f, 0.0f, -1.24801f, 0.504153f, 2.43f, -1.24801f, 0.7011709f, 2.43f, -1.400533f, 0.7011709f, 0.0f, -1.400533f, 0.7011709f, 0.0f, -1.400533f, 0.7011709f, 2.43f, -1.400533f, 0.7827904f, 2.43f, -1.40516f, 0.7827904f, 0.0f, -1.40516f, 0.7827904f, 0.0f, -1.40516f, 0.7827904f, 2.43f, -1.40516f, 0.8307009f, 2.43f, -1.34947f, 0.8307009f, 0.0f, -1.34947f, 0.8307009f, 0.0f, -1.34947f, 0.8307009f, 2.43f, -1.34947f, 0.8281367f, 2.43f, -1.267108f, 0.8281367f, 0.0f, -1.267108f, 0.8281367f, 0.0f, -1.267108f, 0.8281367f, 2.43f, -1.267108f, 0.7044978f, 2.43f, -1.123197f, 0.7044978f, 0.0f, -1.123197f, 0.7044978f, 0.0f, -1.123197f, 0.7044978f, 2.43f, -1.123197f, 0.738693f, 2.43f, -1.074095f, 0.738693f, 0.0f, -1.074095f, 0.738693f, 0.0f, -1.074095f, 0.738693f, 2.43f, -1.074095f, 1.178941f, 2.43f, -0.7606734f, 1.178941f, 0.0f, -0.7606734f, 1.178941f, 0.0f, -0.7606734f, 1.178941f, 2.43f, -0.7606734f, 1.268505f, 2.43f, -0.6429547f, 1.268505f, 0.0f, -0.6429547f, 1.268505f, 0.0f, -0.6429547f, 1.268505f, 2.43f, -0.6429547f, 1.31649f, 2.43f, -0.4181326f, 1.31649f, 0.0f, -0.4181326f, 1.31649f, 0.0f, -0.4181326f, 1.31649f, 2.43f, -0.4181326f, 1.291716f, 2.43f, -0.3339597f, 1.291716f, 0.0f, -0.3339597f, 1.291716f, 0.0f, -0.3339597f, 1.291716f, 2.43f, -0.3339597f, 1.103894f, 2.43f, -0.1759907f, 1.103894f, 0.0f, -0.1759907f, 1.103894f, 0.0f, -0.1759907f, 1.103894f, 2.43f, -0.1759907f, 0.9626153f, 2.43f, 0.02404961f, 0.9626153f, 0.0f, 0.02404961f, 0.9626153f, 0.0f, 0.02404961f, 0.9626153f, 2.43f, 0.02404961f, 0.5963826f, 2.43f, 0.283149f, 0.5963826f, 0.0f, 0.283149f, 0.5963826f, 0.0f, 0.283149f, 0.5963826f, 2.43f, 0.283149f, 0.5002626f, 2.43f, 0.4172507f, 0.5002626f, 0.0f, 0.4172507f, 0.5002626f, 0.0f, 0.4172507f, 0.5002626f, 2.43f, 0.4172507f, 0.0555172f, 2.43f, 0.8105884f, 0.0555172f, 0.0f, 0.8105884f, 0.0555172f, 0.0f, 0.8105884f, 0.0555172f, 2.43f, 0.8105884f, -0.1451619f, 2.43f, 0.9407427f, -0.1451619f, 0.0f, 0.9407427f, -0.1451619f, 0.0f, 0.9407427f, -0.1451619f, 2.43f, 0.9407427f, -0.3481269f, 2.43f, 1.107861f, -0.3481269f, 0.0f, 1.107861f, -0.3481269f, 0.0f, 1.107861f, -0.3481269f, 2.43f, 1.107861f, -0.4424274f, 2.43f, 1.1247f, -0.4424274f, 0.0f, 1.1247f, -0.4424274f, 0.0f, 1.1247f, -0.4424274f, 2.43f, 1.1247f, -0.5294225f, 2.43f, 1.080711f, -0.5294225f, 0.0f, 1.080711f, -0.5294225f, 0.0f, 1.080711f, -0.5294225f, 2.43f, 1.080711f, -0.6842954f, 2.43f, 0.9072801f, -0.6842954f, 0.0f, 0.9072801f, -0.6842954f, 0.0f, 0.9072801f, -0.6842954f, 2.43f, 0.9072801f, -0.9398379f, 2.43f, 0.6828497f, -0.9398379f, 0.0f, 0.6828497f};
	const std::string u = ovrd_room_universe_from_paths("5022", standing, seated, area, std::vector<float>(), quads, setup);
	const std::string r = ovrd_room_universe_recentred(u);
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> h(cJSON_Parse(r.c_str()), cJSON_Delete);
	REQUIRE(h);
	// 1. SteamVR's standing path matrix after the hand-back ([R_y(-a) | R_y(-a) t]) is the setup-standing one.
	{
		cJSON *t = field(h.get(), "standing", "translation");
		float m[12];
		path_matrix((float)field(h.get(), "standing", "yaw")->valuedouble,
		            {(float)cJSON_GetArrayItem(t, 0)->valuedouble, (float)cJSON_GetArrayItem(t, 1)->valuedouble,
		             (float)cJSON_GetArrayItem(t, 2)->valuedouble},
		            m);
		for (int i = 0; i < 12; i++) {
			CHECK(m[i] == Approx(setup[i]).margin(1e-4));
		}
	}
	// 2. Every wall corner is drawn where the setup-standing origin puts it: R^T (q - m_t).
	const size_t n = quads.size() / 12;
	REQUIRE(n == 33);
	for (size_t w = 0; w < n; w++) {
		for (int k = 0; k < 4; k++) {
			const float *q = &quads[w * 12 + (size_t)k * 3];
			const float d[3] = {q[0] - setup[3], q[1] - setup[7], q[2] - setup[11]};
			const xrt_vec3 want = {setup[0] * d[0] + setup[4] * d[1] + setup[8] * d[2],
			                       setup[1] * d[0] + setup[5] * d[1] + setup[9] * d[2],
			                       setup[2] * d[0] + setup[6] * d[1] + setup[10] * d[2]};
			check_vec(world_corner(h.get(), (int)w, k), want, 2e-4f);
		}
	}
	// 3. Nothing else lost: walls, play area as SteamVR made them, no separate setup-standing origin.
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(r, &info));
	CHECK(info.walls == 33);
	CHECK_FALSE(info.has_setup_standing);
	CHECK(info.play_width == Approx(area[0]));

	// 4. The play area: the largest box inside the walls (offline fit of this commit: 2.28 x 1.14 m), the standing
	//    origin at its centre, and every wall still exactly where SteamVR stored it.
	ovrd_room_box box;
	const auto t0 = std::chrono::steady_clock::now();
	const std::string b = ovrd_room_universe_boxed(r, &box);
	const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
	WARN("box fit: " << ms << " ms, " << box.width << " x " << box.depth << " m, turn " << box.turn * 57.29578f);
	REQUIRE(box.found);
	ovrd_room_universe_info binfo;
	REQUIRE(ovrd_room_check_universe(b, &binfo));
	CHECK(binfo.walls == 33);
	CHECK(std::max(binfo.play_width, binfo.play_depth) == Approx(2.28).margin(0.06));
	CHECK(std::min(binfo.play_width, binfo.play_depth) == Approx(1.14).margin(0.06));
	CHECK(fabsf(box.turn) <= (float)M_PI / 4.0f + 1e-4f);
	std::unique_ptr<cJSON, decltype(&cJSON_Delete)> bj(cJSON_Parse(b.c_str()), cJSON_Delete);
	REQUIRE(bj);
	for (int w = 0; w < 33; w++) {
		for (int k = 0; k < 4; k++) {
			check_vec(world_corner(bj.get(), w, k), world_corner(h.get(), w, k), 5e-4f);
		}
	}
	// The box, centred on the new standing origin and lined up with it, lies inside the walls (relative to it now).
	std::vector<std::pair<float, float>> poly;
	for (int w = 0; w < 33; w++) {
		cJSON *c = cJSON_GetArrayItem(cJSON_GetArrayItem(field(bj.get(), "collision_bounds"), w), 0);
		poly.emplace_back((float)cJSON_GetArrayItem(c, 0)->valuedouble, (float)cJSON_GetArrayItem(c, 2)->valuedouble);
	}
	auto inside = [&](float x, float z) {
		bool in = false;
		for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
			if ((poly[i].second > z) != (poly[j].second > z) &&
			    x < (poly[j].first - poly[i].first) * (z - poly[i].second) / (poly[j].second - poly[i].second) +
			            poly[i].first) {
				in = !in;
			}
		}
		return in;
	};
	const float hw = binfo.play_width / 2, hd = binfo.play_depth / 2;
	for (int s = 0; s <= 200; s++) {
		const float f = -1.0f + 2.0f * (float)s / 200.0f;
		CHECK(inside(f * hw, -hd));
		CHECK(inside(f * hw, hd));
		CHECK(inside(-hw, f * hd));
		CHECK(inside(hw, f * hd));
	}
	// 5. Handed back and read again, the same playspace: not boxed a second time.
	CHECK(ovrd_room_universe_boxed(b) == b);
}

TEST_CASE("room: the default playspace's walls are far away (SteamVR's sky, not its bounds camera; a floor height can be saved)")
{
	const std::string u = ovrd_room_default_universe("5022", 2.0f);
	ovrd_room_universe_info info;
	REQUIRE(ovrd_room_check_universe(u, &info));
	CHECK(info.play_width == Approx(2)); // games get the play area's size
	CHECK(info.play_depth == Approx(2));
	CHECK(info.walls == 4);
	const ovrd_room_walls walls = ovrd_room_read_walls(u);
	CHECK_FALSE(ovrd_room_at_walls(walls, {5.0f, 0.0f, -5.0f}, 2.0f)); // wherever in a room the headset began
	CHECK(ovrd_room_at_walls(walls, {9.0f, 0.0f, 0.0f}, 2.0f));
	CHECK(ovrd_room_is_default(u));
	CHECK_FALSE(ovrd_room_is_default(ovrd_room_square_universe("5022", 2.0f)));
	CHECK_FALSE(ovrd_room_is_default(ovrd_room_square_universe("5022", 8.0f)));
	CHECK_FALSE(ovrd_room_is_default("nothing"));
	// Turned and moved it's still the default one, and its floor goes where it's put.
	const std::string moved = ovrd_room_universe_at_floor(
	    ovrd_room_universe_placed(u, {ovrd_room_quat_from_yaw(0.7f), {1.0f, 0.4f, -2.0f}}, nullptr), -1.1f);
	CHECK(ovrd_room_is_default(moved));
	REQUIRE(ovrd_room_check_universe(moved, &info));
	CHECK(info.standing.position.y == Approx(1.1f)); // minus its place
	CHECK(info.standing.position.x == Approx(-1.0f));
}

TEST_CASE("monado-service: the stage from the saved playspace")
{
	// Saved with the floor at y = -0.4 and the middle at (1, 2) in its frame: an origin's translation is minus its place.
	const std::string saved =
	    "{\"universeID\": \"5022\", \"play_area\": [2, 2], \"standing\": {\"translation\": [-1, 0.4, -2], \"yaw\": 0.5}}";
	xrt_pose stage;
	REQUIRE(service_room_stage(saved, ovrd_room_transform_identity(), &stage));
	CHECK(stage.position.x == Catch::Approx(1.0f));
	CHECK(stage.position.y == Catch::Approx(-0.4f));
	CHECK(stage.position.z == Catch::Approx(2.0f));
	CHECK(ovrd_room_heading(stage.orientation) == Catch::Approx(0.5f));

	// This session began turned by a quarter and 0.3 m lower: the same point of the room.
	const ovrd_room_transform T = {ovrd_room_quat_from_yaw((float)M_PI_2), {0.5f, 0.3f, 0.0f}};
	REQUIRE(service_room_stage(saved, T, &stage));
	const xrt_vec3 want = ovrd_room_apply(T, {1.0f, -0.4f, 2.0f});
	CHECK(stage.position.x == Catch::Approx(want.x));
	CHECK(stage.position.y == Catch::Approx(-0.1f));
	CHECK(stage.position.z == Catch::Approx(want.z));
	CHECK(ovrd_room_heading(stage.orientation) == Catch::Approx(0.5f + (float)M_PI_2));

	CHECK_FALSE(service_room_stage("{\"play_area\": [2, 2]}", T, &stage));
	CHECK_FALSE(service_room_stage("no playspace", T, &stage));
}
