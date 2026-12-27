// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the passthrough: the switch (comp_multi_passthrough.h), pixels (psvr2_passthrough_view.h), sky.
 */
#include "multi/comp_multi_passthrough.h"
#include "main/comp_sky.h"
#include "psvr2/psvr2_passthrough_view.h"

#define BCDEC_BC4BC5_PRECISE
#include "bcdec.h"

#include "catch_amalgamated.hpp"

#include <cstdlib>
#include <vector>

struct Switch
{
	comp_multi_passthrough p = {};
	comp_multi_passthrough_input in = {};

	Switch()
	{
		in.have_source = true;
		in.have_picture = true;
	}
	comp_multi_passthrough_output
	frame(bool wayvr, bool app, bool alpha)
	{
		in.wayvr = wayvr;
		in.app = app;
		in.alpha_blend = alpha;
		return comp_multi_passthrough_update(&p, &in);
	}
};

TEST_CASE("Passthrough: WayVR alone starts with the sky and no cameras, the button switches to the room and back")
{
	Switch s;
	for (int i = 0; i < 100; i++) {
		const auto o = s.frame(true, false, true);
		CHECK(o.background == XRT_BACKGROUND_SKY);
		CHECK_FALSE(o.want_camera);
	}
	s.in.presses++;
	CHECK(s.frame(true, false, true).background == XRT_BACKGROUND_CAMERA_OR_SKY);
	CHECK(s.frame(true, false, true).background == XRT_BACKGROUND_CAMERA_OR_SKY);
	s.in.presses++;
	CHECK(s.frame(true, false, true).background == XRT_BACKGROUND_SKY);
}

TEST_CASE("Passthrough: a game starts uncovered, the button covers it, the next game starts uncovered again")
{
	Switch s;
	s.frame(true, false, true);
	auto o = s.frame(true, true, false);
	CHECK(o.background == XRT_BACKGROUND_NONE);
	CHECK_FALSE(o.hide_apps);
	s.in.presses++;
	o = s.frame(true, true, false);
	CHECK(o.background == XRT_BACKGROUND_CAMERA);
	CHECK(o.hide_apps);
	s.in.presses++;
	CHECK_FALSE(s.frame(true, true, false).hide_apps);
	s.in.presses++;
	CHECK(s.frame(true, true, false).hide_apps);
	CHECK_FALSE(s.frame(true, false, true).hide_apps);
	CHECK_FALSE(s.frame(true, true, false).hide_apps);
}

TEST_CASE("Passthrough: the game stays until there's a picture, and no sky flashes in between")
{
	Switch s;
	s.in.have_picture = false;
	s.frame(true, true, false);
	s.in.presses++;
	for (int i = 0; i < 30; i++) {
		const auto o = s.frame(true, true, false);
		CHECK(o.background == XRT_BACKGROUND_NONE);
		CHECK_FALSE(o.hide_apps);
		CHECK(o.want_camera);
	}
	s.in.have_picture = true;
	auto o = s.frame(true, true, false);
	CHECK(o.hide_apps);
	CHECK(o.background == XRT_BACKGROUND_CAMERA);
	// The cameras stop: the game is back; they return: the room too.
	s.in.have_picture = false;
	o = s.frame(true, true, false);
	CHECK_FALSE(o.hide_apps);
	CHECK(o.background == XRT_BACKGROUND_NONE);
	CHECK(o.want_camera);
	s.in.have_picture = true;
	CHECK(s.frame(true, true, false).hide_apps);
}

TEST_CASE("Passthrough: a second press before the room appears cancels it")
{
	Switch s;
	s.in.have_picture = false;
	s.frame(true, true, false);
	s.in.presses++;
	CHECK(s.frame(true, true, false).want_camera);
	s.in.presses++;
	CHECK_FALSE(s.frame(true, true, false).want_camera);
	s.in.have_picture = true; // the one that was on its way
	CHECK_FALSE(s.frame(true, true, false).hide_apps);
}

TEST_CASE("Passthrough: a game that ends while covered leaves the room, the next one isn't covered")
{
	for (const bool room : {false, true}) {
		Switch s;
		s.in.presses += room ? 1 : 0;
		s.frame(true, false, true);
		s.frame(true, true, false);
		s.in.presses++;
		CHECK(s.frame(true, true, false).hide_apps);
		const auto o = s.frame(true, false, true);
		CHECK(o.background == XRT_BACKGROUND_CAMERA_OR_SKY);
		CHECK_FALSE(o.hide_apps);
		CHECK_FALSE(s.frame(true, true, false).hide_apps);
		CHECK_FALSE(s.frame(true, true, false).want_camera);
	}
}

TEST_CASE("Passthrough: a game that ends uncovered leaves what was there before it")
{
	Switch s;
	s.frame(true, false, true);
	s.frame(true, true, false);
	CHECK(s.frame(true, false, true).background == XRT_BACKGROUND_SKY);
	s.in.presses++;
	s.frame(true, false, true);
	s.frame(true, true, false);
	CHECK(s.frame(true, false, true).background == XRT_BACKGROUND_CAMERA_OR_SKY);
}

TEST_CASE("Passthrough: a game nobody covered doesn't keep the cameras on; without WayVR nothing does")
{
	Switch s;
	CHECK_FALSE(s.frame(true, true, false).want_camera);
	s.in.presses++;
	CHECK_FALSE(s.frame(false, true, false).want_camera);
	CHECK_FALSE(s.frame(true, true, false).want_camera);
}

TEST_CASE("Passthrough: a picture is fresh for 400 ms, and what never came isn't")
{
	const int64_t ms = 1000000, t = 1000 * ms;
	CHECK_FALSE(comp_multi_passthrough_is_fresh(t, 0));
	CHECK(comp_multi_passthrough_is_fresh(t + 30 * ms, t));
	CHECK(comp_multi_passthrough_is_fresh(t + 399 * ms, t));
	CHECK_FALSE(comp_multi_passthrough_is_fresh(t + 400 * ms, t));
}

TEST_CASE("Passthrough: without WayVR the button does nothing, then or later")
{
	Switch s;
	for (int i = 0; i < 3; i++) {
		s.in.presses++;
		const auto o = s.frame(false, true, false);
		CHECK(o.background == XRT_BACKGROUND_NONE);
		CHECK_FALSE(o.hide_apps);
	}
	CHECK(s.frame(true, false, true).background == XRT_BACKGROUND_SKY);
	// WayVR gone while a game was covered: the game is back.
	s.frame(true, true, false);
	s.in.presses++;
	CHECK(s.frame(true, true, false).hide_apps);
	CHECK_FALSE(s.frame(false, true, false).hide_apps);
	CHECK_FALSE(s.frame(true, true, false).hide_apps);
}

TEST_CASE("Passthrough: apps that blend get the cameras; a headset without cameras changes nothing")
{
	Switch s;
	CHECK(s.frame(false, true, true).background == XRT_BACKGROUND_CAMERA);
	CHECK(s.frame(true, true, true).background == XRT_BACKGROUND_CAMERA);
	s.in.have_source = false;
	s.in.presses++;
	const auto o = s.frame(true, true, true);
	CHECK(o.background == XRT_BACKGROUND_NONE);
	CHECK_FALSE(o.hide_apps);
}

TEST_CASE("Passthrough: two presses between frames cancel out")
{
	Switch s;
	s.in.presses += 2;
	CHECK(s.frame(true, false, true).background == XRT_BACKGROUND_SKY);
}

TEST_CASE("Passthrough: BC4 blocks decode as bcdec's do")
{
	srand(1);
	int worst = 0;
	for (int n = 0; n < 20000; n++) {
		uint8_t block[8], ours[16], theirs[16];
		for (uint8_t &b : block) {
			b = (uint8_t)rand();
		}
		psvr2_pt_decode_block(block, ours, 4);
		bcdec_bc4(block, theirs, 4, 0);
		for (int i = 0; i < 16; i++) {
			worst = std::max(worst, std::abs(ours[i] - theirs[i]));
		}
	}
	CHECK(worst <= 1);
}

TEST_CASE("Passthrough: directions are the equirect layer's")
{
	const xrt_vec3 c = psvr2_pt_direction(PSVR2_PT_WIDTH / 2, PSVR2_PT_HEIGHT / 2);
	CHECK(c.z < -0.9999f);
	CHECK(psvr2_pt_direction(PSVR2_PT_WIDTH - 1, PSVR2_PT_HEIGHT / 2).x > 0.9f); // right
	CHECK(psvr2_pt_direction(PSVR2_PT_WIDTH / 2, 0).y > 0.9f);                   // the first row is up
}

TEST_CASE("Passthrough: the lookup finds what the camera sees, and stays inside the image")
{
	// A plain fisheye: 85 degrees at the circle's edge.
	t_camera_calibration cam = {};
	cam.image_size_pixels.w = cam.image_size_pixels.h = PSVR2_PT_ROWS;
	cam.intrinsics[0][0] = cam.intrinsics[1][1] = 340;
	cam.intrinsics[0][2] = cam.intrinsics[1][2] = PSVR2_PT_ROWS / 2.0;
	cam.intrinsics[2][2] = 1;
	cam.distortion_model = T_DISTORTION_FISHEYE_KB4;
	t_camera_model_params model;
	t_camera_model_params_from_t_camera_calibration(&cam, &model);
	std::vector<psvr2_pt_map> map(PSVR2_PT_WIDTH * PSVR2_PT_HEIGHT);
	psvr2_pt_build_map(&model, map.data());
	for (const auto &m : map) {
		if (m.weight != 0) {
			REQUIRE(m.index + PSVR2_PT_STRIDE + 1 < (uint32_t)PSVR2_PT_STRIDE * PSVR2_PT_ROWS);
			REQUIRE(m.index % PSVR2_PT_STRIDE < PSVR2_PT_ROWS - 1);
		}
	}
	// Brightness rises to the right and, less, downwards in the source: so it must in the output.
	std::vector<uint8_t> src(PSVR2_PT_STRIDE * PSVR2_PT_ROWS);
	for (int y = 0; y < PSVR2_PT_ROWS; y++) {
		for (int x = 0; x < PSVR2_PT_STRIDE; x++) {
			src[y * PSVR2_PT_STRIDE + x] = (uint8_t)(x / 8 + y / 16);
		}
	}
	uint16_t lut[256];
	psvr2_pt_build_levels(0.5f, lut);
	CHECK(lut[0] == 0);
	CHECK(lut[255] == 65535);
	std::vector<uint16_t> dst(PSVR2_PT_WIDTH * PSVR2_PT_HEIGHT);
	psvr2_pt_warp(map.data(), src.data(), lut, dst.data(), PSVR2_PT_WIDTH);
	auto at = [&](int x, int y) { return dst[(PSVR2_PT_HEIGHT / 2 + y) * PSVR2_PT_WIDTH + PSVR2_PT_WIDTH / 2 + x]; };
	CHECK(at(200, 0) > at(0, 0));
	CHECK(at(0, 0) > at(-200, 0));
	CHECK(at(0, 200) > at(0, 0));
	CHECK(dst[0] == 0); // a corner is outside the picture
	// The middle of the view is the middle of the image.
	const int centre = (PSVR2_PT_ROWS / 2) / 8 + (PSVR2_PT_ROWS / 2) / 16;
	CHECK(std::abs((int)at(0, 0) - (int)lut[centre]) < 1500);
}

TEST_CASE("Passthrough: the plain sky is dark, opaque and brighter at the horizon; the terrace is round")
{
	std::vector<uint8_t> sky((size_t)COMP_SKY_WIDTH * COMP_SKY_HEIGHT * 4);
	comp_sky_draw(sky.data());
	double top = 0, horizon = 0;
	for (int x = 0; x < COMP_SKY_WIDTH; x++) {
		top += sky[4 * (20 * COMP_SKY_WIDTH + x) + 2];
		horizon += sky[4 * ((COMP_SKY_HEIGHT / 2 - 2) * COMP_SKY_WIDTH + x) + 2];
	}
	CHECK(horizon > 1.5 * top);
	CHECK(horizon / COMP_SKY_WIDTH < 90);
	CHECK(sky[3] == 255);
	const float stone[3] = {.02f, .03f, .04f}, rim[3] = {.3f, .6f, .5f};
	std::vector<uint8_t> terrace((size_t)COMP_SKY_TERRACE_SIZE * COMP_SKY_TERRACE_SIZE * 4);
	comp_sky_draw_terrace(terrace.data(), stone, rim);
	const float per_m = COMP_SKY_TERRACE_SIZE / COMP_SKY_TERRACE_METRES;
	auto px = [&](float mx, float my, int c) {
		const int x = (int)(COMP_SKY_TERRACE_SIZE / 2 + mx * per_m), y = (int)(COMP_SKY_TERRACE_SIZE / 2 + my * per_m);
		return (int)terrace[4 * ((size_t)y * COMP_SKY_TERRACE_SIZE + x) + c];
	};
	for (float a = 0; a < 6.28f; a += 0.37f) {
		CHECK(px(2.9f * cosf(a), 2.9f * sinf(a), 3) == 255);
		CHECK(px(3.05f * cosf(a), 3.05f * sinf(a), 3) == 0);
		CHECK(px(3.05f * cosf(a), 3.05f * sinf(a), 1) == 0); // multiplied by alpha
		// The joint between the first two rings is darker than the slabs, the rim is lighter.
		CHECK(px(.75f * cosf(a), .75f * sinf(a), 1) < px(.6f * cosf(a), .6f * sinf(a), 1));
		CHECK(px(2.94f * cosf(a), 2.94f * sinf(a), 1) > px(2.6f * cosf(a), 2.6f * sinf(a), 1));
	}
}

TEST_CASE("the hands and controllers: over WayVR and what's behind it only")
{
	comp_multi_passthrough_input in = {};
	in.have_picture = true;
	CHECK(comp_multi_models_shown(true, &in, XRT_BACKGROUND_SKY));
	CHECK(comp_multi_models_shown(true, &in, XRT_BACKGROUND_NONE)); // passthrough off
	CHECK_FALSE(comp_multi_models_shown(false, &in, XRT_BACKGROUND_SKY));
	CHECK_FALSE(comp_multi_models_shown(true, &in, XRT_BACKGROUND_CAMERA));
	CHECK_FALSE(comp_multi_models_shown(true, &in, XRT_BACKGROUND_CAMERA_OR_SKY));
	in.have_picture = false; // the sky is still there
	CHECK(comp_multi_models_shown(true, &in, XRT_BACKGROUND_CAMERA_OR_SKY));
	in.app = true;
	CHECK_FALSE(comp_multi_models_shown(true, &in, XRT_BACKGROUND_NONE));
	CHECK_FALSE(comp_multi_models_shown(true, &in, XRT_BACKGROUND_SKY));
}

TEST_CASE("Re-center: both sticks held for a second, only with no app")
{
	const int64_t s = 1000LL * 1000 * 1000;
	comp_multi_recenter r = {};
	CHECK_FALSE(comp_multi_recenter_update(&r, true, true, 10 * s));
	CHECK_FALSE(comp_multi_recenter_update(&r, true, true, 10 * s + s / 2));
	CHECK(comp_multi_recenter_update(&r, true, true, 11 * s));
	CHECK(comp_multi_recenter_update(&r, true, true, 11 * s + 1)); // not tracked: tried again
	r.done = true;
	CHECK_FALSE(comp_multi_recenter_update(&r, true, true, 13 * s)); // once per hold
	CHECK_FALSE(comp_multi_recenter_update(&r, true, false, 14 * s));
	CHECK_FALSE(comp_multi_recenter_update(&r, true, true, 15 * s));
	CHECK(comp_multi_recenter_update(&r, true, true, 16 * s));
	// In a game never, and not from a hold that began there.
	CHECK_FALSE(comp_multi_recenter_update(&r, false, true, 20 * s));
	CHECK_FALSE(comp_multi_recenter_update(&r, false, true, 30 * s));
	CHECK_FALSE(comp_multi_recenter_update(&r, true, true, 31 * s));
	CHECK_FALSE(comp_multi_recenter_update(&r, true, true, 33 * s));
}
