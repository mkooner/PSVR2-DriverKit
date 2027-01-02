// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the PSVR2 driver's per-eye gaze accessors (psvr2_eye.h): the per-eye values are
 *         independent, the validity bits propagate per eye and per field, a stale sample clears them
 *         (and zeroes the direction), and the timestamps are the packet's. Synthetic eye-tracking data
 *         on a zeroed device (the tests_pssense_stick_calib pattern: the driver's own structures fed
 *         directly, no headset, no USB). The combined getter is smoke-checked to be untouched.
 */
#include "catch_amalgamated.hpp"

#include "psvr2/psvr2.h"
#include "psvr2/psvr2_eye.h"

#include "os/os_time.h"
#include "os/os_threading.h"

#include <cmath>
#include <cstring>

// psvr2_eye.c's USB-side helpers live in psvr2.c: this test never submits a transfer, so stand-ins
// keep the test off the whole device (the test only calls the two accessors and the combined getter).
extern "C" {
bool
psvr2_usb_xfer_continue(struct libusb_transfer *, const char *)
{
	return false;
}
void
psvr2_usb_submit_again(struct psvr2_hmd *, struct libusb_transfer *, const char *)
{
}
bool
send_psvr2_control(struct psvr2_hmd *, uint16_t, uint8_t, uint8_t *, uint32_t)
{
	return false;
}
}

namespace {

constexpr int64_t ms = 1000000;

//! A zeroed PSVR2 HMD with only the eye-tracking mutex live: all the accessors read.
struct FakeHmd
{
	struct psvr2_hmd hmd;

	FakeHmd()
	{
		std::memset(&hmd, 0, sizeof(hmd));
		os_mutex_init(&hmd.et_data.data_mutex);
		hmd.et_data.data_mutex_created = true;
	}
	~FakeHmd() { os_mutex_destroy(&hmd.et_data.data_mutex); }

	FakeHmd(const FakeHmd &) = delete;
	FakeHmd &operator=(const FakeHmd &) = delete;
};

//! One processed gaze packet that arrived @p age_ns ago, with the two eyes' directions and bits.
void
feed_packet(FakeHmd &f,
            int64_t age_ns,
            const struct xrt_vec3 *dir_l,
            const struct xrt_vec3 *dir_r,
            bool valid_l,
            bool valid_r)
{
	struct psvr2_et_data *et = &f.hmd.et_data;
	et->last_packet_host_ns = os_monotonic_get_ns() - age_ns;
	et->last_remote_report_sample_time_ns = 1000 * ms; // a sample time of its own, on the headset's count
	et->processed_sample_packet = true;
	f.hmd.hw2mono_vts = 7 * ms; // a nonzero offset: sample_ns must carry it

	et->eyes[0].filtered_gaze_direction = *dir_l;
	et->eyes[0].gaze_direction_valid = valid_l;
	et->eyes[1].filtered_gaze_direction = *dir_r;
	et->eyes[1].gaze_direction_valid = valid_r;
}

} // namespace

TEST_CASE("eye_gaze_before_the_first_packet")
{
	FakeHmd f;
	struct xrt_vec3 dir = {1.0f, 2.0f, 3.0f};
	bool valid = true;
	int64_t sample_ns = -1, packet_ns = -1;
	CHECK(psvr2_get_eye_gaze(&f.hmd.base, 0, &dir, &valid, &sample_ns, &packet_ns) == false);
	CHECK(dir.x == 1.0f); // the outputs are left untouched, as psvr2_get_combined_gaze leaves them
	CHECK(valid == true);
	CHECK(sample_ns == -1);
	CHECK(packet_ns == -1);

	float blink = 5.0f, pupil = 6.0f;
	bool blink_valid = true, pupil_valid = true;
	CHECK(psvr2_get_eye_blink_pupil(&f.hmd.base, 1, &blink, &blink_valid, &pupil, &pupil_valid) == false);
	CHECK(blink == 5.0f);
	CHECK(pupil == 6.0f);
}

TEST_CASE("eye_gaze_bad_eye_index")
{
	FakeHmd f;
	struct xrt_vec3 d = {0.0f, 0.0f, -1.0f};
	feed_packet(f, 0, &d, &d, true, true);

	struct xrt_vec3 dir;
	bool valid;
	int64_t sample_ns, packet_ns;
	float blink, pupil;
	bool blink_valid, pupil_valid;
	for (int idx : {-1, 2, 17}) {
		CHECK(psvr2_get_eye_gaze(&f.hmd.base, idx, &dir, &valid, &sample_ns, &packet_ns) == false);
		CHECK(psvr2_get_eye_blink_pupil(&f.hmd.base, idx, &blink, &blink_valid, &pupil, &pupil_valid) == false);
	}
}

TEST_CASE("eye_gaze_per_eye_independent")
{
	FakeHmd f;
	struct xrt_vec3 dl = {0.10f, 0.20f, -0.97f};
	struct xrt_vec3 dr = {-0.30f, 0.05f, -0.95f};
	feed_packet(f, 0, &dl, &dr, true, true);
	f.hmd.et_data.eyes[0].blink_interp = 0.25f;
	f.hmd.et_data.eyes[0].blink_valid = true;
	f.hmd.et_data.eyes[0].pupil_diameter = 0.0042f;
	f.hmd.et_data.eyes[0].pupil_diameter_valid = true;
	f.hmd.et_data.eyes[1].blink_interp = 0.75f;
	f.hmd.et_data.eyes[1].blink_valid = true;
	f.hmd.et_data.eyes[1].pupil_diameter = 0.0031f;
	f.hmd.et_data.eyes[1].pupil_diameter_valid = true;

	struct xrt_vec3 dir;
	bool valid;
	int64_t sample_ns, packet_ns;
	REQUIRE(psvr2_get_eye_gaze(&f.hmd.base, 0, &dir, &valid, &sample_ns, &packet_ns));
	CHECK(valid);
	// Copied straight through: the left eye's own direction, bit for bit.
	CHECK(dir.x == dl.x);
	CHECK(dir.y == dl.y);
	CHECK(dir.z == dl.z);
	CHECK((dir.x != dr.x || dir.y != dr.y || dir.z != dr.z));
	// The packet's two host times, derived as the combined getter derives them.
	CHECK(sample_ns == f.hmd.et_data.last_remote_report_sample_time_ns + f.hmd.hw2mono_vts);
	CHECK(sample_ns == 1007 * ms);
	CHECK(packet_ns == f.hmd.et_data.last_packet_host_ns);

	REQUIRE(psvr2_get_eye_gaze(&f.hmd.base, 1, &dir, &valid, &sample_ns, &packet_ns));
	CHECK(valid);
	CHECK(dir.x == dr.x);
	CHECK(dir.y == dr.y);
	CHECK(dir.z == dr.z);
	CHECK(sample_ns == 1007 * ms);
	CHECK(packet_ns == f.hmd.et_data.last_packet_host_ns);

	// The blink and pupil follow the same per-eye independence.
	float blink, pupil;
	bool blink_valid, pupil_valid;
	REQUIRE(psvr2_get_eye_blink_pupil(&f.hmd.base, 0, &blink, &blink_valid, &pupil, &pupil_valid));
	CHECK(blink_valid);
	CHECK(pupil_valid);
	CHECK(blink == 0.25f);
	CHECK(pupil == 0.0042f);
	REQUIRE(psvr2_get_eye_blink_pupil(&f.hmd.base, 1, &blink, &blink_valid, &pupil, &pupil_valid));
	CHECK(blink_valid);
	CHECK(pupil_valid);
	CHECK(blink == 0.75f);
	CHECK(pupil == 0.0031f);
}

TEST_CASE("eye_gaze_validity_bits_propagate_per_eye")
{
	FakeHmd f;
	struct xrt_vec3 dl = {0.1f, 0.0f, -1.0f};
	struct xrt_vec3 dr = {0.0f, 0.1f, -1.0f};
	feed_packet(f, 0, &dl, &dr, true, false); // only the left eye's gaze is valid

	struct xrt_vec3 dir;
	bool valid;
	int64_t sample_ns, packet_ns;
	REQUIRE(psvr2_get_eye_gaze(&f.hmd.base, 0, &dir, &valid, &sample_ns, &packet_ns));
	CHECK(valid);
	CHECK(dir.x == dl.x);
	REQUIRE(psvr2_get_eye_gaze(&f.hmd.base, 1, &dir, &valid, &sample_ns, &packet_ns));
	CHECK_FALSE(valid); // the right eye's own bit, not the left's

	// Blink and pupil propagate their own bits per field: an invalid field reads as its neutral value.
	f.hmd.et_data.eyes[1].blink_interp = 0.9f; // what is stored while the bit says invalid
	f.hmd.et_data.eyes[1].blink_valid = false;
	f.hmd.et_data.eyes[1].pupil_diameter = 0.004f;
	f.hmd.et_data.eyes[1].pupil_diameter_valid = false;
	float blink, pupil;
	bool blink_valid, pupil_valid;
	REQUIRE(psvr2_get_eye_blink_pupil(&f.hmd.base, 1, &blink, &blink_valid, &pupil, &pupil_valid));
	CHECK_FALSE(blink_valid);
	CHECK(blink == 0.0f);
	CHECK_FALSE(pupil_valid);
	CHECK(std::isnan(pupil));

	f.hmd.et_data.eyes[0].blink_interp = 0.1f;
	f.hmd.et_data.eyes[0].blink_valid = true;
	f.hmd.et_data.eyes[0].pupil_diameter = 0.003f;
	f.hmd.et_data.eyes[0].pupil_diameter_valid = true;
	REQUIRE(psvr2_get_eye_blink_pupil(&f.hmd.base, 0, &blink, &blink_valid, &pupil, &pupil_valid));
	CHECK(blink_valid);
	CHECK(blink == 0.1f);
	CHECK(pupil_valid);
	CHECK(pupil == 0.003f);
}

TEST_CASE("eye_gaze_stale_sample_clears")
{
	FakeHmd f;
	struct xrt_vec3 dl = {0.1f, 0.0f, -1.0f};
	struct xrt_vec3 dr = {0.0f, 0.1f, -1.0f};
	feed_packet(f, 200 * ms, &dl, &dr, true, true); // arrived 200 ms ago: past the 100 ms horizon

	struct xrt_vec3 dir = {9.0f, 9.0f, 9.0f};
	bool valid = true;
	int64_t sample_ns, packet_ns;
	REQUIRE(psvr2_get_eye_gaze(&f.hmd.base, 0, &dir, &valid, &sample_ns, &packet_ns));
	CHECK_FALSE(valid); // cleared: a stale sample has no valid bits
	CHECK(dir.x == 0.0f);
	CHECK(dir.y == 0.0f);
	CHECK(dir.z == 0.0f);
	// The timestamps still report, so the consumer can see how stale it is.
	CHECK(packet_ns == f.hmd.et_data.last_packet_host_ns);
	CHECK(sample_ns == 1007 * ms);

	f.hmd.et_data.eyes[0].blink_interp = 1.0f;
	f.hmd.et_data.eyes[0].blink_valid = true;
	f.hmd.et_data.eyes[0].pupil_diameter = 0.004f;
	f.hmd.et_data.eyes[0].pupil_diameter_valid = true;
	float blink, pupil;
	bool blink_valid, pupil_valid;
	REQUIRE(psvr2_get_eye_blink_pupil(&f.hmd.base, 0, &blink, &blink_valid, &pupil, &pupil_valid));
	CHECK_FALSE(blink_valid);
	CHECK(blink == 0.0f);
	CHECK_FALSE(pupil_valid);
	CHECK(std::isnan(pupil));

	// A fresh sample (50 ms old, inside the horizon) keeps its stored values and bits.
	feed_packet(f, 50 * ms, &dl, &dr, true, true);
	REQUIRE(psvr2_get_eye_gaze(&f.hmd.base, 1, &dir, &valid, &sample_ns, &packet_ns));
	CHECK(valid);
	CHECK(dir.x == dr.x);
	REQUIRE(psvr2_get_eye_blink_pupil(&f.hmd.base, 0, &blink, &blink_valid, &pupil, &pupil_valid));
	CHECK(blink_valid);
	CHECK(blink == 1.0f);
	CHECK(pupil_valid);
	CHECK(pupil == 0.004f);
}

TEST_CASE("eye_gaze_combined_untouched")
{
	// The combined getter reads what this task did not touch: still the calibrated combined
	// direction (here straight forward, so the rotation is the identity), the validity bit and the
	// two timestamps; still false before the first packet.
	FakeHmd f;
	struct xrt_vec3 dir = {1.0f, 2.0f, 3.0f};
	bool valid = false;
	int64_t sample_ns, packet_ns;
	CHECK(psvr2_get_combined_gaze(&f.hmd.base, &dir, &valid, &sample_ns, &packet_ns) == false);

	struct psvr2_et_combined_data *c = &f.hmd.et_data.combined;
	struct xrt_vec3 fwd = {0.0f, 0.0f, -1.0f};
	c->calibrated_gaze_direction = fwd;
	c->gaze_direction_valid = true;
	f.hmd.et_data.last_packet_host_ns = os_monotonic_get_ns();
	f.hmd.et_data.last_remote_report_sample_time_ns = 1000 * ms;
	f.hmd.hw2mono_vts = 7 * ms;

	struct xrt_vec3 sentinel = {1.0f, 2.0f, 3.0f};
	dir = sentinel;
	REQUIRE(psvr2_get_combined_gaze(&f.hmd.base, &dir, &valid, &sample_ns, &packet_ns));
	CHECK(valid);
	CHECK(dir.x == Catch::Approx(0.0f).margin(0.0001f));
	CHECK(dir.y == Catch::Approx(0.0f).margin(0.0001f));
	CHECK(dir.z == Catch::Approx(-1.0f).margin(0.0001f));
	CHECK(sample_ns == 1007 * ms);
	CHECK(packet_ns == f.hmd.et_data.last_packet_host_ns);
}