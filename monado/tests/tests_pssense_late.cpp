// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief A Sense controller that connects after the start, drops off and comes back, on a fake Bluetooth HID device.
 */
#include "catch_amalgamated.hpp"

#include "xrt/xrt_device.h"
#include "xrt/xrt_prober.h"
#include "xrt/xrt_frame.h"
#include "hid/h_hid.h"
#include "os/os_time.h"
#include "pssense/pssense_interface.h"

#include <atomic>
#include <cstring>

namespace {

struct FakeHid
{
	struct h_hid_device base;
	uint32_t seq;
	int64_t last_ns;
};

std::atomic<bool> g_gone{false};
std::atomic<uint8_t> g_stick_x{128};
std::atomic<int> g_opened{0}, g_closed{0};

uint32_t
crc32(const uint8_t *p, size_t n)
{
	uint32_t c = 0xffffffff;
	for (size_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int b = 0; b < 8; b++) {
			c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0u);
		}
	}
	return c ^ 0xffffffff;
}

int
fake_read(struct h_hid_device *d, uint8_t *data, size_t size, int)
{
	FakeHid *h = (FakeHid *)d;
	const int64_t now = os_monotonic_get_ns();
	if (g_gone) {
		return -1;
	}
	if (size < 78 || now - h->last_ns < 4000000) {
		return 0;
	}
	h->last_ns = now;
	uint8_t r[79] = {0xa1, 0x31}; // CRC seed, report id
	r[3] = g_stick_x;             // thumbstick_x, after the Bluetooth header
	r[4] = 128;
	const uint32_t seq = ++h->seq, ticks = (uint32_t)(now / 1000) * 3;
	memcpy(r + 14, &seq, 4);
	memcpy(r + 30, &ticks, 4);
	memcpy(r + 50, &ticks, 4);
	const uint32_t c = crc32(r, 75);
	memcpy(r + 75, &c, 4);
	memcpy(data, r + 1, 78);
	return 78;
}
int
fake_write(struct h_hid_device *, const uint8_t *, size_t n)
{
	return (int)n;
}
int
fake_feature(struct h_hid_device *, uint8_t, uint8_t *, size_t)
{
	return -1;
}
int
fake_set_feature(struct h_hid_device *, const uint8_t *, size_t n)
{
	return (int)n;
}
void
fake_destroy(struct h_hid_device *d)
{
	g_closed++;
	delete (FakeHid *)d;
}
int
fake_open(struct xrt_prober *, struct xrt_prober_device *, int, struct h_hid_device **out)
{
	FakeHid *h = new FakeHid();
	h->base.read = fake_read;
	h->base.write = fake_write;
	h->base.get_feature = fake_feature;
	h->base.set_feature = fake_set_feature;
	h->base.destroy = fake_destroy;
	*out = &h->base;
	g_opened++;
	return 0;
}

struct xrt_input *
stick(struct xrt_device *x)
{
	for (size_t i = 0; i < x->input_count; i++) {
		if (x->inputs[i].name == XRT_INPUT_PSSENSE_THUMBSTICK) {
			return &x->inputs[i];
		}
	}
	return nullptr;
}

template <typename F>
bool
wait_for(F f)
{
	for (int i = 0; i < 300; i++) {
		if (f()) {
			return true;
		}
		os_nanosleep(10000000);
	}
	return false;
}

} // namespace

TEST_CASE("pssense_late_connect")
{
	const bool left = GENERATE(true, false);
	const bool connects = GENERATE(true, false);
	g_gone = false;
	g_opened = g_closed = 0;

	struct xrt_frame_context xfctx = {};
	struct t_timing_event_sink *sink = nullptr;
	struct xrt_device *x = pssense_create_unconnected(left, &xfctx, &sink);
	REQUIRE(x != nullptr);
	REQUIRE(sink != nullptr);
	CHECK(x->name == XRT_DEVICE_PSSENSE);
	CHECK(x->serial[0] != '\0');
	struct xrt_input *in = stick(x);
	REQUIRE(in != nullptr);

	auto update = [&] { REQUIRE(xrt_device_update_inputs(x) == XRT_SUCCESS); };
	auto untracked = [&] {
		struct xrt_space_relation rel;
		REQUIRE(xrt_device_get_tracked_pose(x, XRT_INPUT_PSSENSE_AIM_POSE, os_monotonic_get_ns(), &rel) == XRT_SUCCESS);
		return rel.relation_flags == 0;
	};

	// Not connected: in the device list, no input, no pose; the cameras' events and vibrations do nothing.
	CHECK(pssense_is_disconnected(x));
	update();
	CHECK_FALSE(in->active);
	CHECK(untracked());
	for (uint64_t i = 0; i < 30; i++) {
		struct t_timing_event e = {};
		e.type = T_TIMING_EVENT_TYPE_CAMERA_EXPOSURE_START;
		e.camera_exposure_start.sequence_id = i + 1;
		e.camera_exposure_start.timestamp_ns = os_monotonic_get_ns();
		e.camera_exposure_start.frame_period_ns = 16683000;
		sink->push_timing_event(sink, &e);
	}

	if (connects) {
		struct xrt_prober xp = {};
		xp.open_hid_interface = fake_open;
		struct xrt_prober_device dev = {};
		dev.vendor_id = PSSENSE_VID;
		dev.product_id = left ? PSSENSE_PID_LEFT : PSSENSE_PID_RIGHT;
		dev.bus = XRT_BUS_TYPE_BLUETOOTH;

		for (int round = 0; round < 2; round++) {
			g_gone = false;
			g_stick_x = 255;
			REQUIRE(pssense_reconnect(x, &xp, &dev) == 1);
			CHECK(pssense_reconnect(x, &xp, &dev) == 0); // connected already
			CHECK(wait_for([&] {
				update();
				return in->active && in->value.vec2.x > 0.9f;
			}));
			// Drops off with the stick pushed: released, untracked.
			g_gone = true;
			CHECK(wait_for([&] { return pssense_is_disconnected(x); }));
			update();
			CHECK_FALSE(in->active);
			CHECK(in->value.vec2.x == 0.0f);
			CHECK(untracked());
		}
	}

	xrt_device_destroy(&x);
	xrt_frame_context_destroy_nodes(&xfctx);
	CHECK(g_opened == g_closed);
}
