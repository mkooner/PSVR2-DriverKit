// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
#include "check.h"
#include "packets.h"

#include "../probe_decode.h"
#include "../probe_layout.h"

#include <math.h>
#include <stddef.h>

// Our offsets against the driver's structs.
static_assert(PROBE_SLAM_INTERFACE == PSVR2_SLAM_INTERFACE && PROBE_STATUS_INTERFACE == PSVR2_STATUS_INTERFACE, "");
static_assert(PROBE_SLAM_ENDPOINT == (0x80 | PSVR2_SLAM_ENDPOINT), "");
static_assert(PROBE_STATUS_ENDPOINT == (0x80 | PSVR2_STATUS_ENDPOINT), "");
static_assert(PROBE_XFER_SIZE == USB_STATUS_XFER_SIZE && PROBE_XFER_SIZE == USB_SLAM_XFER_SIZE, "");
static_assert(STATUS_HDR_SIZE == sizeof(struct status_record_hdr), "");
static_assert(STATUS_DPRX == offsetof(struct status_record_hdr, dprx_status), "");
static_assert(STATUS_PROX == offsetof(struct status_record_hdr, prox_sensor_flag), "");
static_assert(STATUS_IPD == offsetof(struct status_record_hdr, ipd_dial_mm), "");
static_assert(IMU_SIZE == sizeof(struct imu_usb_record), "");
static_assert(IMU_VTS_US == offsetof(struct imu_usb_record, vts_us), "");
static_assert(IMU_ACCEL == offsetof(struct imu_usb_record, accel), "");
static_assert(IMU_FRAME_CNT == offsetof(struct imu_usb_record, dp_frame_cnt), "");
static_assert(IMU_LINE_CNT == offsetof(struct imu_usb_record, dp_line_cnt), "");
static_assert(SLAM_SIZE == sizeof(struct slam_usb_record), "");
static_assert(SLAM_PKT_SIZE == offsetof(struct slam_usb_record, pkt_size), "");
static_assert(SLAM_VTS_US == offsetof(struct slam_usb_record, vts_ts_us), "");
static_assert(SLAM_STATE == offsetof(struct slam_usb_record, state), "");
static_assert(FIRMWARE_SIZE == sizeof(struct pkt_firmware_info), "");
static_assert(FIRMWARE_VERSION == offsetof(struct pkt_firmware_info, version), "");

#define MS 1000000ull

//! Pushes from a heap block of exactly the packet's size, so the address sanitizer sees any read past its end.
static void
push(struct probe_stats *s, uint8_t interface_no, uint64_t t_ns, const uint8_t *data, size_t len)
{
	uint8_t *exact = malloc(len ? len : 1);
	memcpy(exact, data, len);
	probe_stats_push(s, interface_no, t_ns, exact, len);
	free(exact);
}

//! @p seconds of a status stream, 10 IMU records each 5 ms, with a picture counter at @p hz. Reports in [skip_from, skip_to) are lost.
static void
run_status(struct probe_stats *s, double seconds, double hz, uint32_t vts0, uint16_t frame0, uint32_t skip_from, uint32_t skip_to)
{
	uint8_t b[PROBE_XFER_SIZE];
	for (uint32_t i = 0; i < (uint32_t)(seconds * 200 + 0.5); i++) {
		if (i >= skip_from && i < skip_to) {
			continue;
		}
		const uint16_t frame = (uint16_t)(frame0 + (uint32_t)(i * 0.005 * hz));
		push(s, 7, i * 5 * MS, b, make_status(b, 2, 10, i * 10, vts0, frame, (uint16_t)(i % 1125)));
	}
}

static void
test_status(void)
{
	struct probe_stats s = {0};
	run_status(&s, 10, 60, 1000, 5, 0, 0);
	CHECK(s.stream[PROBE_STATUS].packets == 2000 && s.stream[PROBE_STATUS].usable == 2000);
	CHECK(s.imu == 20000);
	CHECK(fabs(probe_clock_rate(&s.imu_clock, s.imu) - 2000) < 2);
	CHECK(s.imu_clock.gaps == 0 && s.imu_clock.jumps == 0);
	CHECK(s.dprx_last == 2 && s.dprx_seen[2] == 2000);
	CHECK(s.worn == 2000 && s.ipd_mm == 64);
	CHECK(fabs(probe_frame_rate(&s) - 60) < 0.5);
	CHECK(s.frame_jumps == 0 && s.line_max == 1124);
	CHECK(fabs(s.accel_sum / (double)s.imu - 9.8066) < 0.01);
}

static void
test_status_wraps(void)
{
	// The 32 bit clock and the 16 bit picture counter both run over during the run.
	struct probe_stats s = {0};
	run_status(&s, 4, 120, UINT32_MAX - 2000000, 65500, 0, 0);
	CHECK(s.imu_clock.jumps == 0 && s.imu_clock.gaps == 0 && s.frame_jumps == 0);
	CHECK(fabs(probe_clock_rate(&s.imu_clock, s.imu) - 2000) < 2);
	CHECK(fabs(probe_frame_rate(&s) - 120) < 1);
}

static void
test_no_video(void)
{
	struct probe_stats s = {0};
	run_status(&s, 2, 0, 0, 77, 0, 0);
	CHECK(s.frames == 0 && probe_frame_rate(&s) == 0);
}

static void
test_status_gap(void)
{
	struct probe_stats s = {0};
	run_status(&s, 10, 60, 0, 0, 400, 420); // 100 ms lost
	CHECK(s.imu_clock.gaps == 1 && s.imu_clock.jumps == 0 && s.frame_jumps == 0);
	CHECK(s.imu_clock.longest_us >= 100000 && s.imu_clock.longest_us <= 101000);
	CHECK(fabs(probe_clock_rate(&s.imu_clock, s.imu) - 1980) < 3);
	CHECK(fabs(probe_frame_rate(&s) - 60) < 0.5);
}

static void
test_clock_jump(void)
{
	// The headset restarts its clock: not a gap of an hour, and the rate survives it.
	struct probe_stats s = {0};
	run_status(&s, 1, 60, 3600000000u, 100, 0, 0);
	uint8_t b[PROBE_XFER_SIZE];
	for (uint32_t i = 0; i < 200; i++) {
		push(&s, 7, 1000 * MS + i * 5 * MS, b, make_status(b, 0, 10, i * 10, 0, 0, 0));
	}
	CHECK(s.imu_clock.jumps == 1 && s.imu_clock.gaps == 0);
	CHECK(s.frame_jumps == 1);
	CHECK(fabs(probe_clock_rate(&s.imu_clock, s.imu) - 2000) < 5);
	CHECK(s.dprx_seen[2] == 200 && s.dprx_seen[0] == 200 && s.dprx_last == 0);
}

static void
test_status_damaged(void)
{
	uint8_t b[PROBE_XFER_SIZE];
	const size_t full = make_status(b, 1, 10, 0, 0, 0, 0);
	for (size_t len = 0; len <= full; len++) {
		struct probe_stats s = {0};
		push(&s, 7, 0, b, len);
		CHECK(s.stream[PROBE_STATUS].packets == 1);
		if (len < 32) {
			CHECK(s.status_short == 1 && s.stream[PROBE_STATUS].usable == 0 && s.imu == 0 && s.dprx_seen[1] == 0);
		} else {
			CHECK(s.status_short == 0 && s.dprx_seen[1] == 1);
			CHECK(s.imu == (len - 32) / 24 && s.status_trailing == (len - 32) % 24);
		}
	}
}

static void
test_slam(void)
{
	struct probe_stats s = {0};
	uint8_t b[PROBE_XFER_SIZE];
	for (uint32_t i = 0; i < 600; i++) {
		if (i >= 300 && i < 306) {
			continue; // six lost
		}
		push(&s, 3, i * 16667000ull, b, make_slam(b, i * 16667, i < 100 ? 1 : 3));
	}
	CHECK(s.stream[PROBE_SLAM].usable == 594 && s.slam_tracking == 494);
	CHECK(s.slam_clock.gaps == 1 && s.slam_clock.longest_us == 7 * 16667);
	CHECK(fabs(probe_clock_rate(&s.slam_clock, 594) - 59.4) < 0.1);
}

static void
test_slam_damaged(void)
{
	uint8_t b[PROBE_XFER_SIZE] = {0};
	make_slam(b, 5, 3);
	for (size_t len = 0; len <= sizeof(b); len++) {
		struct probe_stats s = {0};
		push(&s, 3, 0, b, len);
		CHECK(s.stream[PROBE_SLAM].packets == 1);
		CHECK(s.stream[PROBE_SLAM].usable == (len == 512) && s.slam_wrong_size == (len != 512));
	}
	struct probe_stats s = {0};
	b[1] = 'X';
	push(&s, 3, 0, b, 512);
	CHECK(s.slam_wrong_header == 1 && s.stream[PROBE_SLAM].usable == 0);
	b[1] = 'L';
	b[4] = 9;
	push(&s, 3, 0, b, 512);
	CHECK(s.slam_odd_size_field == 1 && s.stream[PROBE_SLAM].usable == 1);

	// The driver's three ways to say "tracking" (psvr2_slam_watch.h, psvr2_slam_tracked).
	struct probe_stats t = {0};
	const uint8_t states[5][3] = {{3, 0, 0}, {0, 5, 0}, {0, 0, 1}, {0, 0, 0}, {5, 3, 3}};
	for (int i = 0; i < 5; i++) {
		make_slam(b, 5, 0);
		memcpy(b + 12, states[i], 3);
		push(&t, 3, 0, b, 512);
	}
	CHECK(t.slam_tracking == 3);
}

static void
test_unknown(void)
{
	struct probe_stats s = {0};
	uint8_t b[64] = {0};
	push(&s, 5, 0, b, sizeof(b));
	push(&s, 255, 0, b, 0);
	CHECK(s.unknown_packets == 2 && s.stream[0].packets == 0 && s.stream[1].packets == 0);
}

static char *
summary(const struct probe_info *info, const struct probe_stats *s, const struct probe_end *end)
{
	char *text = NULL;
	size_t size = 0;
	FILE *f = open_memstream(&text, &size);
	probe_summary_print(f, info, s, end);
	fclose(f);
	return text;
}

static void
test_random(void)
{
	// Noise, and real packets with noise in them; the sanitizers do the checking.
	srandom(1);
	struct probe_stats s = {0};
	uint8_t b[PROBE_XFER_SIZE];
	for (int i = 0; i < 100000; i++) {
		size_t len = (size_t)random() % (sizeof(b) + 1);
		const uint8_t itf = random() % 8 == 0 ? (uint8_t)random() : (random() % 2 ? 3 : 7);
		if (random() % 2) {
			len = itf == 3 ? make_slam(b, (uint32_t)random(), (uint8_t)random())
			               : make_status(b, (uint8_t)random(), 41, (uint32_t)random(), (uint32_t)random(), 1, 1);
			for (int k = 0; k < 8; k++) {
				b[(size_t)random() % len] = (uint8_t)random();
			}
		} else {
			for (size_t k = 0; k < len; k++) {
				b[k] = (uint8_t)random();
			}
		}
		push(&s, itf, ((uint64_t)random() << 33) ^ (uint64_t)random(), b, len);
	}
	const struct probe_info info = {.speed = 200, .claim = {99, 98}};
	const struct probe_end end = {.duration_ns = UINT64_MAX, .reason = 77};
	char *t = summary(&info, &s, &end);
	CHECK(strlen(t) > 100);
	free(t);
}

static void
test_summary(void)
{
	const struct probe_info usb3 = {.speed = 4, .claim = {PROBE_CLAIM_OPEN, PROBE_CLAIM_OPEN}, .firmware_known = true, .firmware = 0x06000102};
	const struct probe_end end = {.duration_ns = 10000 * MS, .reason = PROBE_END_TIME};
	struct probe_stats s = {0};
	run_status(&s, 10, 60, 0, 0, 0, 0);
	char *t = summary(&usb3, &s, &end);
	CHECK(strstr(t, "5 Gbit/s") && strstr(t, "06000102") && strstr(t, "dprx_status"));
	CHECK(strstr(t, "[ok]   Motion sensor: 2000 readings a second"));
	CHECK(strstr(t, "[ok]   Video signal: the headset counts pictures, about 60 a second"));
	CHECK(strstr(t, "[note] Head tracking (SLAM): silent")); // a finding, not an error
	free(t);

	// Nothing at all came.
	const struct probe_stats none = {0};
	const struct probe_info full_speed = {.speed = 2, .claim = {PROBE_CLAIM_OPEN, PROBE_CLAIM_REFUSED}};
	t = summary(&full_speed, &none, &end);
	CHECK(strstr(t, "[!!]   USB link: only 12 Mbit/s"));
	CHECK(strstr(t, "[!!]   Headset status: nothing came"));
	CHECK(strstr(t, "[!!]   Head tracking (SLAM): macOS refused access"));
	CHECK(strstr(t, "nan") == NULL && strstr(t, "inf ") == NULL);
	free(t);
}

int
main(void)
{
	test_status();
	test_status_wraps();
	test_no_video();
	test_status_gap();
	test_clock_jump();
	test_status_damaged();
	test_slam();
	test_slam_damaged();
	test_unknown();
	test_random();
	test_summary();
	return CHECK_DONE("test_decode");
}
