// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the Sense controllers' thumbstick rest-centre calibration and deadzone
 * (pssense_stick_calib.h): learning the rest from untouched samples, the gates that keep a held or
 * moving stick from being learned as rest, the clamp, the deadzone curve, and the calibrated stick
 * as the device exposes it on a fake Bluetooth HID controller (the offsets are the captured left
 * stick's measured in-hand rest, reports/joystick-drift).
 */
#include "catch_amalgamated.hpp"

#include "pssense/pssense_stick_calib.h"

#include "xrt/xrt_device.h"
#include "xrt/xrt_prober.h"
#include "xrt/xrt_frame.h"
#include "hid/h_hid.h"
#include "os/os_time.h"
#include "pssense/pssense_interface.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

constexpr int64_t ms = 1000000;

//! The captured left stick's in-hand rest: raw (130, 124), decoded (0.0156, 0.0313), stdev 0.
constexpr float REST_X = 0.015625f;
constexpr float REST_Y = 0.03125f;

bool
feed(struct pssense_stick_calib &c,
     int64_t &ts_ns,
     float x,
     float y,
     bool touched = false,
     bool clicked = false,
     int n = 1,
     int64_t step_ns = 2 * ms)
{
	bool learned_now = false;
	for (int i = 0; i < n; i++) {
		ts_ns += step_ns;
		struct xrt_vec2 v = {x, y};
		learned_now = pssense_stick_calib_push(&c, ts_ns, &v, touched, clicked) || learned_now;
	}
	return learned_now;
}

// ---------------------------------------------------------------- fake HID (as tests_pssense_late)

struct FakeHid
{
	struct h_hid_device base;
	uint32_t seq;
	int64_t last_ns;
};

std::atomic<bool> g_gone{false};
std::atomic<uint8_t> g_stick_x{130};
std::atomic<uint8_t> g_stick_y{124};
std::atomic<bool> g_touch{false};
std::atomic<bool> g_click{false};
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
	r[4] = g_stick_y;             // thumbstick_y
	if (g_touch) {
		r[12] |= 4; // buttons[2] bit 2: stick touch
	}
	if (g_click) {
		r[11] |= 4; // buttons[1] bit 2: left stick click
	}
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
		os_nanosleep(10 * ms);
	}
	return false;
}

} // namespace

// ---------------------------------------------------------------- the calibration on its own

TEST_CASE("stick_calib_mode_from_string")
{
	CHECK(pssense_stick_calib_mode_from_string("auto") == PSSENSE_STICK_CALIB_MODE_AUTO);
	CHECK(pssense_stick_calib_mode_from_string("manual") == PSSENSE_STICK_CALIB_MODE_MANUAL);
	CHECK(pssense_stick_calib_mode_from_string("off") == PSSENSE_STICK_CALIB_MODE_OFF);
	CHECK(pssense_stick_calib_mode_from_string(NULL) == PSSENSE_STICK_CALIB_MODE_AUTO);
	CHECK(pssense_stick_calib_mode_from_string("junk") == PSSENSE_STICK_CALIB_MODE_AUTO);
}

TEST_CASE("stick_calib_learns_rest")
{
	struct pssense_stick_calib c;
	pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_AUTO, {0, 0}, 0.0f);
	int64_t ts = 0;
	// The measured in-hand rest, stdev 0: the first window closes and sets the centre.
	CHECK(feed(c, ts, REST_X, REST_Y, false, false, 400));
	CHECK(c.center.x == Catch::Approx(REST_X).epsilon(0.01));
	CHECK(c.center.y == Catch::Approx(REST_Y).epsilon(0.01));
	struct xrt_vec2 rest = {REST_X, REST_Y};
	pssense_stick_calib_apply(&c, &rest);
	CHECK(rest.x == Catch::Approx(0.0f).margin(0.0001));
	CHECK(rest.y == Catch::Approx(0.0f).margin(0.0001));

	// A later rest that moved (table to in hand, the measured ~0.02 shift) is followed by the slow
	// gain, staying inside the clamp.
	feed(c, ts, 0.03f, 0.05f, false, false, 1200);
	CHECK(c.center.x > 0.0156f);
	CHECK(c.center.x < 0.03f);
	CHECK(c.center.y > REST_Y);
	CHECK(c.center.y < 0.05f);
}

TEST_CASE("stick_calib_rejects_moving_and_held")
{
	struct pssense_stick_calib c;
	pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_AUTO, {0, 0}, 0.0f);
	int64_t ts = 0;
	// A ramp inside one window has a wide spread: not rest, never learned.
	for (int i = 0; i < 300; i++) {
		ts += 2 * ms;
		struct xrt_vec2 v = {-0.4f + 0.8f * i / 299.0f, 0.0f};
		CHECK_FALSE(pssense_stick_calib_push(&c, ts, &v, false, false));
	}
	CHECK_FALSE(c.learned);
	CHECK(c.center.x == 0.0f);

	// Touch and click throw the window away: a held stick is never learned as rest.
	feed(c, ts, 0.5f, 0.5f, true, false, 400);
	feed(c, ts, 0.5f, 0.5f, false, true, 400);
	CHECK_FALSE(c.learned);
	CHECK(c.center.x == 0.0f);

	// Untouched rest after that is learned.
	CHECK(feed(c, ts, 0.03f, -0.02f, false, false, 400));
	CHECK(c.center.x == Catch::Approx(0.03f).epsilon(0.01));
	CHECK(c.center.y == Catch::Approx(-0.02f).epsilon(0.01));
}

TEST_CASE("stick_calib_reset")
{
	struct pssense_stick_calib c;
	pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_AUTO, {0.02f, 0.03f}, 0.1f);
	int64_t ts = 0;
	CHECK(feed(c, ts, REST_X, REST_Y, false, false, 400));
	CHECK(c.learned);
	// Reset (DriverKit's "Recalibrate") starts over: the centre goes back to zero and is learned
	// again; the mode and the deadzone stay.
	pssense_stick_calib_reset(&c);
	CHECK_FALSE(c.learned);
	CHECK(c.center.x == 0.0f);
	CHECK(c.center.y == 0.0f);
	CHECK(c.deadzone == 0.1f);
	CHECK(feed(c, ts, 0.04f, 0.01f, false, false, 400));
	CHECK(c.center.x == Catch::Approx(0.04f).epsilon(0.01));
	CHECK(c.center.y == Catch::Approx(0.01f).epsilon(0.01));

	// Manual: the centre goes back to the manual one, not to zero.
	struct pssense_stick_calib m;
	pssense_stick_calib_init(&m, PSSENSE_STICK_CALIB_MODE_MANUAL, {0.02f, 0.03f}, 0.0f);
	pssense_stick_calib_reset(&m);
	CHECK(m.center.x == Catch::Approx(0.02f));
	CHECK(m.center.y == Catch::Approx(0.03f));
}

TEST_CASE("stick_calib_rejects_pressed")
{
	struct pssense_stick_calib c;
	pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_AUTO, {0, 0}, 0.0f);
	int64_t ts = 0;
	// Something presses the stick and holds it, untouched: a window mean beyond any measured rest
	// offset is not rest. The centre is never learned toward it, before or after a real rest.
	feed(c, ts, 0.9f, -0.9f, false, false, 800);
	CHECK_FALSE(c.learned);
	CHECK(c.center.x == 0.0f);
	CHECK(c.center.y == 0.0f);
	// The first window after the pressed phase is mixed (pressed tail + rest) and its mean is
	// refused too; the next pure-rest window learns. 600 samples cover both.
	CHECK(feed(c, ts, REST_X, REST_Y, false, false, 600));
	CHECK(c.center.x == Catch::Approx(REST_X).epsilon(0.01));
	feed(c, ts, 0.9f, -0.9f, false, false, 1200);
	CHECK(c.center.x == Catch::Approx(REST_X).epsilon(0.01));
	CHECK(c.center.y == Catch::Approx(REST_Y).epsilon(0.01));
}

TEST_CASE("stick_calib_deadzone")
{
	struct pssense_stick_calib c;
	pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_OFF, {0, 0}, 0.2f);
	struct xrt_vec2 v = {0.1f, 0.0f};
	pssense_stick_calib_apply(&c, &v);
	CHECK(v.x == 0.0f); // inside the deadzone
	v = {0.6f, -0.6f};
	pssense_stick_calib_apply(&c, &v);
	CHECK(v.x == Catch::Approx(0.5f).margin(0.0001)); // (0.6 - 0.2) / 0.8
	CHECK(v.y == Catch::Approx(-0.5f).margin(0.0001));
	v = {1.0f, -1.0f};
	pssense_stick_calib_apply(&c, &v);
	CHECK(v.x == Catch::Approx(1.0f).margin(0.0001)); // full deflection still reaches +-1
	CHECK(v.y == Catch::Approx(-1.0f).margin(0.0001));

	// The default 0 is the identity.
	struct pssense_stick_calib c0;
	pssense_stick_calib_init(&c0, PSSENSE_STICK_CALIB_MODE_OFF, {0, 0}, 0.0f);
	v = {0.05f, -0.047f};
	pssense_stick_calib_apply(&c0, &v);
	CHECK(v.x == Catch::Approx(0.05f));
	CHECK(v.y == Catch::Approx(-0.047f));

	// A deadzone outside 0..cap is a mistake, not a setting: it is bounded, not obeyed.
	struct pssense_stick_calib cbad;
	pssense_stick_calib_init(&cbad, PSSENSE_STICK_CALIB_MODE_OFF, {0, 0}, 5.0f);
	CHECK(cbad.deadzone == PSSENSE_STICK_CALIB_MAX_DEADZONE);
	struct pssense_stick_calib cneg;
	pssense_stick_calib_init(&cneg, PSSENSE_STICK_CALIB_MODE_OFF, {0, 0}, -1.0f);
	CHECK(cneg.deadzone == 0.0f);
}

TEST_CASE("stick_calib_manual_and_off")
{
	struct pssense_stick_calib m;
	pssense_stick_calib_init(&m, PSSENSE_STICK_CALIB_MODE_MANUAL, {0.0313f, 0.0469f}, 0.0f);
	int64_t ts = 0;
	// Manual learns nothing, even from long untouched rest.
	feed(m, ts, 0.5f, 0.5f, false, false, 800);
	CHECK_FALSE(m.learned);
	CHECK(m.center.x == Catch::Approx(0.0313f));
	struct xrt_vec2 v = {0.0313f, 0.0469f};
	pssense_stick_calib_apply(&m, &v);
	CHECK(v.x == Catch::Approx(0.0f).margin(0.0001));
	CHECK(v.y == Catch::Approx(0.0f).margin(0.0001));

	struct pssense_stick_calib o;
	pssense_stick_calib_init(&o, PSSENSE_STICK_CALIB_MODE_OFF, {0, 0}, 0.0f);
	feed(o, ts, 0.05f, 0.05f, false, false, 800);
	CHECK_FALSE(o.learned);
	v = {0.047f, 0.0f};
	pssense_stick_calib_apply(&o, &v);
	CHECK(v.x == Catch::Approx(0.047f)); // off: no centre correction
}

TEST_CASE("stick_calib_output_clamped")
{
	struct pssense_stick_calib c;
	pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_MANUAL, {0.05f, 0.05f}, 0.0f);
	struct xrt_vec2 v = {-1.2f, 1.2f};
	pssense_stick_calib_apply(&c, &v);
	CHECK(v.x == -1.0f); // SteamVR only ever sees normalized values
	CHECK(v.y == 1.0f);
}

//! Every byte the stick can send, around every believable rest: rest 0, both ends +-1, and always further out for a further push.
TEST_CASE("stick_calib_full_range_kept")
{
	for (float deadzone : {0.0f, 0.1f}) {
		for (int rest = 116; rest <= 140; rest++) {
			struct pssense_stick_calib c;
			pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_AUTO, {0, 0}, deadzone);
			int64_t ts = 0;
			const float rx = (rest - 128) / 128.0f, ry = (rest - 128) / -128.0f;
			REQUIRE(feed(c, ts, rx, ry, false, false, 400));
			struct xrt_vec2 last = {-2.0f, 2.0f};
			for (int b = 0; b < 256; b++) {
				struct xrt_vec2 v = {(b - 128) / 128.0f, (b - 128) / -128.0f};
				pssense_stick_calib_apply(&c, &v);
				if (b == rest) {
					CHECK(fabsf(v.x) < 0.0001f);
					CHECK(fabsf(v.y) < 0.0001f);
				}
				CHECK((deadzone > 0.0f ? v.x >= last.x : v.x > last.x));
				CHECK((deadzone > 0.0f ? v.y <= last.y : v.y < last.y));
				if (b == 0) {
					CHECK(v.x == Catch::Approx(-1.0f).margin(0.0001));
					CHECK(v.y == Catch::Approx(1.0f).margin(0.0001));
				}
				last = v;
			}
			CHECK(last.x == Catch::Approx(1.0f).margin(0.0001));
			CHECK(last.y == Catch::Approx(-1.0f).margin(0.0001));
		}
	}
}

//! Manual with no centre for this stick: it learns, rather than being centred on 0. One that is far out is bounded.
TEST_CASE("stick_calib_manual_without_a_centre_learns")
{
	for (struct xrt_vec2 none : {xrt_vec2{NAN, NAN}, xrt_vec2{0.02f, NAN}, xrt_vec2{INFINITY, 0.0f}}) {
		struct pssense_stick_calib c;
		pssense_stick_calib_init(&c, PSSENSE_STICK_CALIB_MODE_MANUAL, none, 0.0f);
		CHECK(c.mode == PSSENSE_STICK_CALIB_MODE_AUTO);
		int64_t ts = 0;
		CHECK(feed(c, ts, REST_X, REST_Y, false, false, 400));
		CHECK(c.center.x == Catch::Approx(REST_X));
		CHECK(c.center.y == Catch::Approx(REST_Y));
	}
	struct pssense_stick_calib far_out;
	pssense_stick_calib_init(&far_out, PSSENSE_STICK_CALIB_MODE_MANUAL, {0.9f, -0.9f}, 0.0f);
	CHECK(far_out.center.x == PSSENSE_STICK_CALIB_MAX_CENTER);
	CHECK(far_out.center.y == -PSSENSE_STICK_CALIB_MAX_CENTER);
}

// ---------------------------------------------------------------- the device end to end

TEST_CASE("stick_calib_device_rest_reads_zero")
{
	// The device writes its state file and takes the recalibrate marker in DriverKit's folder: one of the test's own.
	const std::filesystem::path root = std::filesystem::temp_directory_path() / ("stick-calib-" + std::to_string(os_monotonic_get_ns()));
	const std::filesystem::path folder = root / "PSVR2-DriverKit";
	const std::filesystem::path marker = folder / "stick-calibration-recalibrate-L";
	std::filesystem::create_directories(folder);
#ifdef _WIN32
	_putenv_s("LOCALAPPDATA", root.string().c_str());
#else
	setenv("XDG_CONFIG_HOME", root.string().c_str(), 1);
	// A marker that can't be deleted (a folder with something in it): the centre must be learned all the same.
	std::filesystem::create_directories(marker / "x");
#endif

	g_gone = false;
	g_opened = g_closed = 0;
	g_stick_x = 130;
	g_stick_y = 124; // the captured left stick's in-hand rest
	g_touch = false;
	g_click = false;

	struct xrt_frame_context xfctx = {};
	struct t_timing_event_sink *sink = nullptr;
	struct xrt_device *x = pssense_create_unconnected(true, &xfctx, &sink);
	REQUIRE(x != nullptr);
	REQUIRE(sink != nullptr);
	struct xrt_input *in = stick(x);
	REQUIRE(in != nullptr);
	auto update = [&] { REQUIRE(xrt_device_update_inputs(x) == XRT_SUCCESS); };

	struct xrt_prober xp = {};
	xp.open_hid_interface = fake_open;
	struct xrt_prober_device dev = {};
	dev.vendor_id = PSSENSE_VID;
	dev.product_id = PSSENSE_PID_LEFT;
	dev.bus = XRT_BUS_TYPE_BLUETOOTH;
	REQUIRE(pssense_reconnect(x, &xp, &dev) == 1);

	// The stick rests at the captured offset. Before the fix the device reported +0.016/+0.031 at
	// rest; once the first rest window closes it must report 0.
	CHECK(wait_for([&] {
		update();
		return in->active && fabs(in->value.vec2.x) < 0.001f && fabs(in->value.vec2.y) < 0.001f;
	}));

	// Full deflection still reads the whole range on both sides of the centre. A pushed stick is a
	// touched stick, so the touch bit goes with it.
	g_touch = true;
	g_stick_y = 255;
	CHECK(wait_for([&] {
		update();
		return in->value.vec2.y < -0.999f;
	}));
	g_stick_y = 0;
	CHECK(wait_for([&] {
		update();
		return in->value.vec2.y > 0.999f;
	}));
	g_touch = false;
	g_stick_y = 124;

	// A touched or clicked stick is never learned as rest: push it around held for two windows,
	// then back to rest -- the centre must not have moved.
	const int64_t held_until = os_monotonic_get_ns() + 1200 * ms;
	g_touch = true;
	g_stick_x = 200;
	g_stick_y = 60;
	while (os_monotonic_get_ns() < held_until) {
		update();
		os_nanosleep(10 * ms);
	}
	g_touch = false;
	g_click = true;
	g_stick_x = 60;
	g_stick_y = 200;
	while (os_monotonic_get_ns() < held_until + 1200 * ms) {
		update();
		os_nanosleep(10 * ms);
	}
	g_click = false;
	g_stick_x = 130;
	g_stick_y = 124;
	CHECK(wait_for([&] {
		update();
		return fabs(in->value.vec2.x) < 0.001f && fabs(in->value.vec2.y) < 0.001f;
	}));

	// Recalibrate: the marker is taken once and deleted, and the rest the stick has now is learned at once (without it,
	// the centre would only creep there).
	std::filesystem::remove_all(marker);
	os_nanosleep(300 * ms); // the driver sees that it's gone
	g_stick_x = 136;
	std::ofstream(marker).close();
	CHECK(wait_for([&] { return !std::filesystem::exists(marker); }));
	CHECK(wait_for([&] {
		update();
		return fabs(in->value.vec2.x) < 0.001f;
	}));
	g_stick_x = 130;
	std::ofstream(marker).close();
	CHECK(wait_for([&] { return !std::filesystem::exists(marker); }));

	// The centre survives a reconnect (it is a property of the stick, not of the connection).
	g_gone = true;
	CHECK(wait_for([&] { return pssense_is_disconnected(x); }));
	g_gone = false;
	g_stick_x = 130;
	g_stick_y = 124;
	REQUIRE(pssense_reconnect(x, &xp, &dev) == 1);
	CHECK(wait_for([&] {
		update();
		return in->active && fabs(in->value.vec2.x) < 0.001f && fabs(in->value.vec2.y) < 0.001f;
	}));

	g_gone = true;
	CHECK(wait_for([&] { return pssense_is_disconnected(x); }));
	xrt_device_destroy(&x);
	xrt_frame_context_destroy_nodes(&xfctx);
	CHECK(g_opened == g_closed);
	std::filesystem::remove_all(root);
}