// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The passthrough's camera worker (psvr2_passthrough.c): where it puts the cameras, when they run, the button.
 */
#include "util/u_device.h"
#include "util/u_json.h"
#include "math/m_api.h"
#include "os/os_time.h"
#include "tracking/t_tracking.h"
#include "xrt/xrt_passthrough.h"
#include "psvr2/psvr2_interface.h"
#include "psvr2/psvr2_passthrough.h"
#include "psvr2/psvr2_passthrough_view.h"

#include "catch_amalgamated.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

using Catch::Approx;

static std::atomic<int> g_requests{0};
static std::atomic<int> g_tracker_poses{-1};
static const xrt_pose kCams[2] = {{{-0.24f, 0.14f, 0.04f, 0.96f}, {-0.0395f, 0, 0}},
                                  {{-0.24f, -0.14f, -0.04f, 0.96f}, {0.0395f, 0, 0}}};
static xrt_pose g_head = {{0, 0.6f, 0, 0.8f}, {1, 1.6f, -2}};

// Stand-ins for the headset driver.
extern "C" void
psvr2_camera_want(xrt_device *, psvr2_camera_user user, enum psvr2_camera_want want)
{
	CHECK(user == PSVR2_CAMERA_PASSTHROUGH);
	g_requests = want == PSVR2_CAMERA_WANT_BOTTOM ? 1 : 0;
}

extern "C" bool
psvr2_get_bottom_cameras(xrt_device *, t_camera_calibration *cams, xrt_pose *poses, bool tracker_poses)
{
	g_tracker_poses = tracker_poses ? 1 : 0;
	for (int i = 0; i < 2; i++) {
		cams[i] = {};
		cams[i].image_size_pixels.w = cams[i].image_size_pixels.h = PSVR2_PT_ROWS;
		cams[i].intrinsics[0][0] = cams[i].intrinsics[1][1] = 380;
		cams[i].intrinsics[0][2] = cams[i].intrinsics[1][2] = 508;
		cams[i].distortion_model = T_DISTORTION_FISHEYE_KB4;
		poses[i] = kCams[i];
	}
	return true;
}

#ifdef XRT_OS_OSX
static std::atomic<bool> g_usb2{false};
// Stand-in for the headset driver: whether the headset is on a USB 2 port (WP-27). The cases above are not on one;
// the refusal case below turns it on.
extern "C" bool
psvr2_is_usb2()
{
	return g_usb2;
}
#endif

static xrt_result_t
get_pose(xrt_device *, xrt_input_name, int64_t, xrt_space_relation *out)
{
	*out = {};
	out->relation_flags = (xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	                                                 XRT_SPACE_RELATION_POSITION_VALID_BIT);
	out->pose = g_head;
	return XRT_SUCCESS;
}

struct Got
{
	std::mutex m;
	int count = 0;
	xrt_passthrough_frame f = {};
	int left = 0, right = 0;
};

static void
sink(void *user, const xrt_passthrough_frame *f)
{
	Got *g = (Got *)user;
	std::lock_guard<std::mutex> l(g->m);
	g->count++;
	g->f = *f;
	const size_t middle = (size_t)f->height / 2 * 2 * f->width;
	g->left = f->pixels[middle + f->width / 2];
	g->right = f->pixels[middle + f->width + f->width / 2];
}

template <typename F>
static bool
wait_for(F f, int ms)
{
	for (int i = 0; i < ms / 10; i++) {
		if (f()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return f();
}

TEST_CASE("Passthrough source: cameras where SteamVR's picture has them, on only while wanted")
{
	xrt_device head = {};
	head.get_tracked_pose = get_pose;
	psvr2_passthrough *pt = psvr2_passthrough_create(&head);
	REQUIRE(pt != nullptr);
	xrt_passthrough_source *src = psvr2_passthrough_source(pt);
	Got got;
	src->set_sink(src, sink, &got);

	// Left camera dark, right camera bright (a block of one level: both ends of the palette the same).
	std::vector<uint8_t> pair(2 * PSVR2_PT_IMAGE_BYTES, 0);
	for (size_t i = 0; i < pair.size(); i += 8) {
		pair[i] = pair[i + 1] = i < PSVR2_PT_IMAGE_BYTES ? 20 : 180;
	}
	psvr2_passthrough_push(pt, pair.data(), pair.size(), 1);
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	CHECK(got.count == 0); // nobody asked
	CHECK(g_requests == 0);

	src->keep_alive(src);
	REQUIRE(wait_for([] { return g_requests == 1; }, 1000));
	// The first picture also builds the tables.
	const bool came = wait_for(
	    [&] {
		    src->keep_alive(src);
		    psvr2_passthrough_push(pt, pair.data(), pair.size(), 1234);
		    std::lock_guard<std::mutex> l(got.m);
		    return got.count >= 3;
	    },
	    20000);
	REQUIRE(came);
	CHECK(g_tracker_poses == 0); // the measured placement, as SteamVR's camera, not the controller tracker's
	{
		std::lock_guard<std::mutex> l(got.m);
		CHECK(got.f.exposure_ns == 1234);
		CHECK(got.left > 0);
		CHECK(got.right > 2 * got.left); // camera 0 is the left half
		for (int i = 0; i < 2; i++) {
			xrt_pose want;
			math_pose_transform(&g_head, &kCams[i], &want);
			CHECK(got.f.poses[i].position.x == Approx(want.position.x));
			CHECK(got.f.poses[i].position.y == Approx(want.position.y));
			CHECK(got.f.poses[i].position.z == Approx(want.position.z));
			CHECK(got.f.poses[i].orientation.x == Approx(want.orientation.x));
			CHECK(got.f.poses[i].orientation.y == Approx(want.orientation.y));
			CHECK(got.f.poses[i].orientation.z == Approx(want.orientation.z));
			CHECK(got.f.poses[i].orientation.w == Approx(want.orientation.w));
		}
	}

	// Off about 2 s after the last frame that wanted it, on again with the next.
	REQUIRE(wait_for([] { return g_requests == 0; }, 4000));
	src->keep_alive(src);
	REQUIRE(wait_for([] { return g_requests == 1; }, 1000));
	src->set_sink(src, nullptr, nullptr);
	psvr2_passthrough_stop(pt);
	psvr2_passthrough_push(pt, pair.data(), pair.size(), 1); // still allowed
	psvr2_passthrough_destroy(&pt);
	CHECK(pt == nullptr);
	g_requests = 0;
}

#ifdef XRT_OS_OSX
TEST_CASE("Passthrough source: on a USB 2 port the room is refused, the cameras never asked for")
{
	// WP-27: USB 2 has no cameras (WP-22). The sky needs none; whatever keeps the cameras alive is refused, once said.
	g_usb2 = true;
	xrt_device head = {};
	head.get_tracked_pose = get_pose;
	psvr2_passthrough *pt = psvr2_passthrough_create(&head);
	REQUIRE(pt != nullptr);
	xrt_passthrough_source *src = psvr2_passthrough_source(pt);
	g_requests = 0;
	// Wanted for 2.5 s, past the 2 s the worker lingers: had the refusal not been there, the worker would have
	// asked for the cameras within 250 ms of the first keep_alive.
	for (int i = 0; i < 25; i++) {
		src->keep_alive(src);
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		CHECK(g_requests == 0);
	}
	src->set_sink(src, nullptr, nullptr);
	psvr2_passthrough_destroy(&pt);
	g_usb2 = false;
}
#endif

TEST_CASE("Passthrough source: a press counts once, a bounce doesn't")
{
	xrt_device head = {};
	head.get_tracked_pose = get_pose;
	psvr2_passthrough *pt = psvr2_passthrough_create(&head);
	REQUIRE(pt != nullptr);
	xrt_passthrough_source *src = psvr2_passthrough_source(pt);
	const int64_t ms = 1000000;
	int64_t t = 1000 * ms;
	auto report = [&](bool down, int64_t after) { psvr2_passthrough_button(pt, down, t += after * ms); };
	report(false, 1);
	report(true, 200);
	for (int i = 0; i < 500; i++) {
		report(true, 1);
	}
	CHECK(src->get_button_presses(src) == 1);
	report(false, 1);
	report(true, 5); // a bounce
	report(false, 5);
	CHECK(src->get_button_presses(src) == 1);
	report(true, 300);
	CHECK(src->get_button_presses(src) == 2);
	psvr2_passthrough_destroy(&pt);
}

TEST_CASE("Camera users: nobody can take away what another wants")
{
	enum psvr2_camera_want w[PSVR2_CAMERA_USERS] = {};
	const auto pick = [&] { return psvr2_camera_pick(w, PSVR2_CAMERA_MODE_OFF); };
	CHECK(pick() == PSVR2_CAMERA_MODE_OFF);
	w[PSVR2_CAMERA_HANDS] = PSVR2_CAMERA_WANT_ALL;
	CHECK(pick() == PSVR2_CAMERA_MODE_10);
	w[PSVR2_CAMERA_STEAMVR] = w[PSVR2_CAMERA_PASSTHROUGH] = PSVR2_CAMERA_WANT_BOTTOM;
	CHECK(pick() == PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4);
	// One passthrough lets go, twice: the other still has its pictures.
	for (int i = 0; i < 2; i++) {
		w[PSVR2_CAMERA_PASSTHROUGH] = PSVR2_CAMERA_WANT_NONE;
		CHECK(pick() == PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4);
	}
	w[PSVR2_CAMERA_STEAMVR] = PSVR2_CAMERA_WANT_NONE;
	CHECK(pick() == PSVR2_CAMERA_MODE_10);
	// Hands on and off a hundred times with the room shown: the room's pictures stay.
	w[PSVR2_CAMERA_STEAMVR] = PSVR2_CAMERA_WANT_BOTTOM;
	for (int i = 0; i < 100; i++) {
		w[PSVR2_CAMERA_HANDS] = i % 2 ? PSVR2_CAMERA_WANT_ALL : PSVR2_CAMERA_WANT_NONE;
		CHECK(pick() == PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4);
	}
	// SteamVR reads the camera without showing it: all four for the hands, the bottom pair as ever without them.
	w[PSVR2_CAMERA_STEAMVR] = PSVR2_CAMERA_WANT_BOTTOM_IF_FREE;
	w[PSVR2_CAMERA_HANDS] = PSVR2_CAMERA_WANT_ALL;
	CHECK(pick() == PSVR2_CAMERA_MODE_10);
	w[PSVR2_CAMERA_HANDS] = PSVR2_CAMERA_WANT_NONE;
	CHECK(pick() == PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4);
	w[PSVR2_CAMERA_HANDS] = PSVR2_CAMERA_WANT_BOTTOM;
	CHECK(pick() == PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4);
}
