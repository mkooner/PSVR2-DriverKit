// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for recolor without a compositor (comp_recolor_host, SteamVR's own mode): its own Vulkan device, the
 *         source's pictures taken and run through recolor, the cameras kept going while colour is asked for, and a
 *         clean stop. Needs a Vulkan device (skipped without one); recolor's program isn't started from here, so the
 *         pictures stay grey: the plumbing is what's tested, the colour itself by recolor's own tests and the headset.
 */
#include "main/comp_recolor_host.h"
#include "main/comp_recolor_chroma.h"

#include "os/os_time.h"
#include "util/u_time.h"

#include "catch_amalgamated.hpp"

#include <atomic>
#include <cstdlib>
#include <vector>

namespace {

struct FakeSource
{
	xrt_passthrough_source base = {};
	xrt_passthrough_sink_t sink = nullptr;
	void *user = nullptr;
	std::atomic<int> keep_alives{0};
	int set_sinks = 0;
};

void
fake_set_sink(xrt_passthrough_source *src, xrt_passthrough_sink_t sink, void *user)
{
	auto *f = reinterpret_cast<FakeSource *>(src);
	f->sink = sink;
	f->user = user;
	f->set_sinks++;
}

void
fake_keep_alive(xrt_passthrough_source *src)
{
	reinterpret_cast<FakeSource *>(src)->keep_alives++;
}

uint32_t
fake_presses(xrt_passthrough_source *)
{
	return 0;
}

void
init(FakeSource &f)
{
	f.base.set_sink = fake_set_sink;
	f.base.keep_alive = fake_keep_alive;
	f.base.get_button_presses = fake_presses;
}

} // namespace

TEST_CASE("recolor host: off unless RECOLOR_CAMERA=1, and nothing touched then")
{
	unsetenv("RECOLOR_CAMERA");
	FakeSource f;
	init(f);
	CHECK(comp_recolor_host_create(&f.base) == nullptr);
	CHECK(f.set_sinks == 0);
	CHECK(comp_recolor_host_create(nullptr) == nullptr);
	comp_recolor_host *none = nullptr;
	comp_recolor_host_destroy(&none); // NULL-safe
}

TEST_CASE("recolor host: takes the pictures, keeps the cameras going while colour is asked for, stops cleanly")
{
	setenv("RECOLOR_CAMERA", "1", 1);
	FakeSource f;
	init(f);
	comp_recolor_host *h = comp_recolor_host_create(&f.base);
	if (h == nullptr) {
		WARN("no Vulkan device for recolor here: skipped");
		unsetenv("RECOLOR_CAMERA");
		return;
	}
	REQUIRE(f.sink != nullptr);
	REQUIRE(f.user != nullptr);

	// Not asked for colour yet: the cameras aren't kept going.
	os_nanosleep(500 * U_TIME_1MS_IN_NS);
	const int before = f.keep_alives.load();

	// The driver's pictures for SteamVR ask for colour (as ovrn_camera.hpp does for each picture).
	const uint32_t w = 64, hh = 64;
	std::vector<uint16_t> pixels((size_t)w * 2 * hh);
	for (size_t i = 0; i < pixels.size(); i++) {
		pixels[i] = (uint16_t)(i * 37);
	}
	xrt_passthrough_frame frame = {};
	frame.pixels = pixels.data();
	frame.width = w;
	frame.height = hh;
	frame.horizontal_angle = frame.vertical_angle = 2.0f;
	frame.poses[0].orientation.w = frame.poses[1].orientation.w = 1.0f;
	for (int i = 0; i < 10; i++) {
		comp_recolor_chroma_request();
		frame.exposure_ns = (int64_t)os_monotonic_get_ns();
		f.sink(f.user, &frame); // uploaded and run through recolor on the host's device
		os_nanosleep(50 * U_TIME_1MS_IN_NS);
	}
	CHECK(comp_recolor_chroma_wanted());
	CHECK(f.keep_alives.load() > before);
	CHECK(before == 0);

	// A picture of another size is left alone (recolor's images are made for the first size).
	xrt_passthrough_frame other = frame;
	other.width = 32;
	f.sink(f.user, &other);

	comp_recolor_host_destroy(&h);
	CHECK(h == nullptr);
	CHECK(f.sink == nullptr); // no picture comes after the stop
	unsetenv("RECOLOR_CAMERA");
}
