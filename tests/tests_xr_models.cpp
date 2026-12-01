// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief psvr2-xr-models: which is shown, the controllers' files and where they stand.
 */
#include "catch_amalgamated.hpp"

#include "hv_model_file.hpp"
#include "xr_side.hpp"

using namespace hv;

TEST_CASE("a connected controller has its side")
{
	using S = Side::Show;
	for (bool located : {false, true}) {
		for (bool model : {false, true}) {
			for (bool hand : {false, true}) {
				Side s;
				CHECK(s.update(1, true, located, model, hand) == (located && model ? S::Controller : S::Nothing));
				Side off;
				CHECK(off.update(1, false, located, model, hand) == (hand ? S::Hand : S::Nothing));
			}
		}
	}
	Side s;
	s.update(1000000, true, true, true, false);
	CHECK(s.opacity > 0);
	CHECK(s.opacity < 0.1f);
	s.update(91000000, true, true, true, false);
	s.update(181000000, true, true, true, false);
	CHECK(s.opacity == 1);
	s.update(191000000, true, false, true, false);
	CHECK(s.opacity == 0);
}

TEST_CASE("the model's root is where the grip says: Sony's openxr_grip, taken back")
{
	for (bool left : {true, false}) {
		const M3 root = turn(unit({1, 2, 3}), 0.7f);
		const V pos = {0.3f, 1.2f, -0.5f};
		const M3 grip = root * turn({1, 0, 0}, 20.6f * 3.14159265f / 180);
		const V at = pos + root * V{left ? 0.007f : -0.007f, -0.00182941f, 0.1019482f};
		M3 r;
		V p;
		rootOfGrip(left, grip, at, r, p);
		CHECK(len(p - pos) < 1e-5f);
		CHECK(len(r.x - root.x) + len(r.y - root.y) + len(r.z - root.z) < 1e-5f);
	}
	const float s = std::sin(0.35f), c = std::cos(0.35f);
	const M3 a = turned(0, s, 0, c), b = turn({0, 1, 0}, 0.7f);
	CHECK(len(a.x - b.x) + len(a.y - b.y) + len(a.z - b.z) < 1e-5f);
}

TEST_CASE("OBJ files")
{
	const std::string square = "mtllib a.mtl\r\nv 0 0 0\nv 1 0 0\nv 1 2 0\nv 0 2 -1\nvt 0 0.25\nvn 0 0 1\n";
	ModelMesh m;
	std::string mtl;
	REQUIRE(addObj(square + "f 1/1/1 2/1/1 3/1/1 4/1/1\r\n", m, mtl));
	CHECK(mtl == "a.mtl");
	CHECK(m.vertices.size() == 4);
	CHECK(m.indices == std::vector<uint32_t>{0, 1, 2, 0, 2, 3});
	CHECK(m.vertices[0].uv[1] == 0.75f);
	CHECK(m.hi.y == 2);
	CHECK(m.lo.z == -1);
	REQUIRE(addObj(square + "f -4//1 -3//-1 -2//1", m, mtl)); // a second part, no line end
	CHECK(m.vertices.size() == 7);
	CHECK(m.indices.back() == 6);
	const size_t n = m.indices.size();
	for (const char *bad : {"f 1 2 9\n", "f 1 2\n", "f 0 1 2\n", "f a b c\n", "f 1/7/1 2/1/1 3/1/1\n", "f -9 1 2\n", ""}) {
		CAPTURE(bad);
		CHECK_FALSE(addObj(square + bad, m, mtl));
	}
	CHECK_FALSE(addObj("v 1 nan 2\n", m, mtl));
	CHECK_FALSE(addObj("", m, mtl));
	CHECK(m.indices.size() == n);
	CHECK(mtlTexture("newmtl x\n  map_Kd the picture.png\r\n") == "the picture.png");
	CHECK(mtlTexture("map_Kd ../../x.png\n").empty());
	CHECK(mtlTexture("").empty());
}

TEST_CASE("which parts and which folders")
{
	const std::vector<std::string> parts = modelParts(R"({"components": {
		"body": {"filename": "a.obj"}, "tip": {"component_local": {}},
		"hidden": {"filename": "b.obj", "visibility": {"default": false}},
		"shown": {"filename": "c.obj", "visibility": {"default": true}}, "out": {"filename": "../d.obj"}}})");
	CHECK(parts == std::vector<std::string>{"a.obj", "c.obj"});
	CHECK(modelParts("not json").empty());
	CHECK(modelParts("{}").empty());

	const std::vector<std::string> f = modelFolders(true, "/drv", {"/one", "/two"});
	REQUIRE(f.size() == 5);
	CHECK(f[0] == "/drv/rendermodels/playstation_vr2_sense_left");
	CHECK(f[2].find("/two/steamapps/common/PlayStation VR2 App/") == 0);
	CHECK(f[3].find("oculus_cv1_controller_left") != std::string::npos);
	CHECK(steamLibraries("\"0\"\n{\n\t\"path\"\t\t\"/a b\"\n\"label\" \"x\"\n\"path\" \"/c\"}") ==
	      std::vector<std::string>{"/a b", "/c"});
	ModelMesh m;
	CHECK_FALSE(loadModel("/nowhere/at_all", m));
}
