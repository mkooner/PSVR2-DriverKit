// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * A PS VR2 that isn't there: stands in for libusb-1.0.0.dylib in the tests of WP-15, so that the real, unchanged driver
 * finds, opens, starts, reads and stops a headset. Nothing in this file talks to USB. SIMULATED DATA ONLY.
 *
 * How it gets loaded: run_tests.py sets DYLD_LIBRARY_PATH, for one child process, to the folder that holds this file built
 * as libusb-1.0.0.dylib. dyld then takes it for the runtime's libusb. The real one is never loaded into that process, so no
 * real USB device can be opened, not even with a headset plugged in.
 *
 * Why it can't load in a normal run: no CMake file builds or installs it; its folder is macos/tests/fake_headset/build and
 * nothing outside the tests names it; and, if it is loaded all the same, it ends the process at once unless
 * PSVR2_FAKE_HEADSET_TEST=1 is set (guard()). It also ends the process if a real libusb is in it too.
 *
 * What it models of libusb 1.0.30 on macOS (os/darwin_usb.c, core.c, io.c), because the driver can notice it:
 *  - callbacks run only inside libusb_handle_events_*, on one thread at a time, and a control transfer waiting for its
 *    answer handles events too: other streams' callbacks can run on the thread that sent it;
 *  - cancelling one transfer aborts every transfer of that endpoint;
 *  - after an unplug, transfers end with a plain error, never with "no device".
 *
 * Settings, in PSVR2_FAKE_HEADSET as "name=value,name=value" (times in ms from the driver's first status transfer):
 *   absent=1             no headset on the bus
 *   appear_at=MS         the headset appears on the bus this long after the bus was first looked at, as one plugged
 *                        in later does (for the service that started without one: KI-25)
 *   open_error=N         opening it fails with this libusb error
 *   claim_error=N        claiming interface claim_no fails with this libusb error
 *   submit_error_at=N    the n-th transfer submitted fails, 1 = first
 *   unplug_at=MS         it is unplugged
 *   slam_from=MS slam_until=MS   SLAM records only in between
 *   silent_until=1|2     nothing at all is sent until the streams were set up again (1), or USB was reset (2)
 *   damage=1..5         from 1000 to 2000 ms: 1 short packets, 2 motion samples (status reports) full of rubbish, 3 SLAM
 *                        records full of rubbish, 4 SLAM records marked good with a pose that isn't a number,
 *                        5 motion samples and SLAM records with time stamps 10 minutes back
 *   calib=0..3           calibration block on the VD stream: 0 none, 1 good (default), 2 header with length 0,
 *                        3 an entry that says it is longer than the transfer
 *   loop=0               the motion only once (default: it starts over every 11 s)
 *   alt_error=N          alternate setting 1 of interface 7 is there, but setting it fails with this libusb error
 *   usb2=1|2             it is on a USB 2 port, as gav's player (MIT, player/cpsvr2.c) describes it: 12 Mbit/s, interface 7 has
 *                        no alternate setting 1 and so no status stream; the SLAM records go on. How a record of 8 full packets
 *                        ends there isn't known: 1 by itself (two become one transfer if there's room), 2 with an empty packet
 *   slam_delay=MS        a SLAM record comes this long after its moment (default 8; 24 on USB 2, as psvr2_head_at.h measured)
 *   slam_off=MS slam_on=MS   no SLAM records from slam_off to slam_on
 *   worn_at=MS           the wear sensor says worn only from then on (default: from the start)
 *   old_slam=N           the first N SLAM records are leftovers, 17 minutes old and somewhere else
 *   wrap_at=MS           the headset's 32-bit microsecond counter starts again at 0 then
 *   cam_stop=MS          the camera pictures stop from then on, the mode as it is (cameras that went quiet)
 *   button_at=MS         the function button is pressed then, for a quarter of a second
 *   button2_at=MS        a second press then (0: none)
 *
 * Camera pictures (WP-30): in the room's mode (0x10, the setting the Linux and Windows drivers already send; never a
 * new request) the fake sends its made-up pair every 50 ms: a 256-byte header (the pair's exposure VTS on the IMU's
 * clock, and a frame count) and two BC4 pictures of four known tones each, the left eye's first. The calibration
 * block carries two cameras, so the driver has a camera calibration (psvr2_get_bottom_cameras). In any other mode,
 * and on USB 2, no picture: as the headset, which sends one kind at a time.
 *
 * With PSVR2_FAKE_SENSE (fake_sense.h) the LED detector sends the lights of the controllers that both made-up cameras see.
 *
 * PSVR2_FAKE_HEADSET_LOG names the recording: every call, and the true head pose of every SLAM record ("truth").
 */
#include <dlfcn.h>
#include <libusb.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fake_sense.h"
#include "psvr2_protocol.h"

#define MS 1000000LL
#define MAX_FLYING 32

// The picture's geometry, as psvr2_passthrough_view.h has it (that header's include chain is too much for the fake;
// the size check in fill() keeps this honest if the driver's ever changes).
#define PT_STRIDE 1024
#define PT_ROWS 1016
#define PT_IMAGE_BYTES (PT_STRIDE * PT_ROWS / 2)
#define EXPOSURE_NS 800000LL     //!< psvr2.c and pssense_count_calibration.h: 606 to 1000 us were measured
#define FAKE_LD_X_BIAS_PX 8.0 //!< psvr2_blobwatch.h
#define CAM_NS (50 * MS)          //!< One made-up pair every 50 ms (20 a second).
#define BUTTON_HOLD_NS (250 * MS) //!< A press lasts this long: more than the driver's 100 ms debounce.

struct libusb_context
{
	bool interrupted;
};
struct libusb_device
{
	int dummy;
};
struct libusb_device_handle
{
	int dummy;
};

struct flying
{
	struct libusb_transfer *x;
	bool aborted, cancelling;
};

static struct
{
	int absent, appear_at, open_error, claim_error, claim_no, submit_error_at, unplug_at, slam_from, slam_until, silent_until, damage,
	    calib, loop, alt_error, usb2, slam_delay, slam_off, slam_on, old_slam, wrap_at, worn_at,
	    cam_stop, button_at, button2_at;
} set = {.claim_no = 7, .slam_until = 0x7fffffff, .calib = 1, .loop = 1};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static FILE *recording;
static struct libusb_device the_device;
static struct libusb_device_handle the_handle;
static struct flying flying[MAX_FLYING];
static bool claimed[16];
static int alt[16];
static int open_handles, contexts, submits, resets, alt_cycles, wrong;
static bool handling; //!< a thread is handling events
static _Thread_local bool in_callback;
static bool gone, reloc_on;
static int64_t t0; //!< the driver's first status transfer, on USB 2 its first SLAM transfer
static int64_t status_sent, slam_sent, reloc_sent;
static bool calib_sent, slam_empty_next;
//! WP-30: the camera mode last set (report 0x0B), -1: none yet; and whether the made-up pair is going out.
static int cam_mode = -1;
static bool cam_streaming;
static int64_t cam_sent;
static int64_t led_sent;
static bool cam_pair_noted, cam_stop_noted, button1_noted, button2_noted;

/*
 *
 * Recording.
 *
 */

static int64_t
now_ns(void)
{
	return (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW); // as os_monotonic_get_ns on macOS
}

__attribute__((format(printf, 1, 2))) static void
note(const char *fmt, ...)
{
	if (recording == NULL) {
		return;
	}
	char name[64] = "";
	pthread_getname_np(pthread_self(), name, sizeof(name));
	for (char *c = name; *c != '\0'; c++) {
		*c = *c == '\t' ? ' ' : *c;
	}
	char what[2048];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(what, sizeof(what), fmt, ap);
	va_end(ap);
	// One write, so that nothing is lost when the process is killed.
	fprintf(recording, "%lld\t%s\t%s\n", (long long)now_ns(), pthread_main_np() ? "main" : name[0] ? name : "-", what);
	fflush(recording);
}

//! A call libusb forbids, or one that shows the driver lost track of something.
__attribute__((format(printf, 1, 2))) static void
bad(const char *fmt, ...)
{
	char what[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(what, sizeof(what), fmt, ap);
	va_end(ap);
	wrong++;
	note("wrong\t%s", what);
}

__attribute__((destructor)) static void
at_exit(void)
{
	int n = 0, c = 0;
	for (int i = 0; i < MAX_FLYING; i++) {
		n += flying[i].x != NULL;
	}
	for (int i = 0; i < 16; i++) {
		c += claimed[i];
	}
	note("end\tclaimed=%d in_flight=%d open_handles=%d contexts=%d wrong=%d", c, n, open_handles, contexts, wrong);
}

static void
setting(const char *name, int value)
{
	const struct
	{
		const char *name;
		int *to;
	} all[] = {
	    {"absent", &set.absent},
	    {"appear_at", &set.appear_at},
	    {"open_error", &set.open_error},
	    {"claim_error", &set.claim_error},
	    {"claim_no", &set.claim_no},
	    {"submit_error_at", &set.submit_error_at},
	    {"unplug_at", &set.unplug_at},
	    {"slam_from", &set.slam_from},
	    {"slam_until", &set.slam_until},
	    {"silent_until", &set.silent_until},
	    {"damage", &set.damage},
	    {"calib", &set.calib},
	    {"loop", &set.loop},
	    {"alt_error", &set.alt_error},
	    {"usb2", &set.usb2},
	    {"slam_delay", &set.slam_delay},
	    {"slam_off", &set.slam_off},
	    {"slam_on", &set.slam_on},
	    {"worn_at", &set.worn_at},
	    {"old_slam", &set.old_slam},
	    {"wrap_at", &set.wrap_at},
	    {"cam_stop", &set.cam_stop},
	    {"button_at", &set.button_at},
	    {"button2_at", &set.button2_at},
	};
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		if (strcmp(all[i].name, name) == 0) {
			*all[i].to = value;
			return;
		}
	}
	fprintf(stderr, "FAKE PS VR2: unknown setting '%s'\n", name);
	_exit(86);
}

__attribute__((constructor)) static void
guard(void)
{
	const char *on = getenv("PSVR2_FAKE_HEADSET_TEST");
	if (on == NULL || strcmp(on, "1") != 0) {
		fprintf(stderr, "FAKE PS VR2: this libusb is a stand-in for tests (macos/tests/fake_headset) and was loaded "
		                "outside them. Unset DYLD_LIBRARY_PATH. Stopping.\n");
		_exit(86);
	}
	int libusbs = 0;
	for (uint32_t i = 0; i < _dyld_image_count(); i++) {
		const char *name = _dyld_get_image_name(i);
		libusbs += name != NULL && strstr(name, "libusb-1.0") != NULL;
	}
	if (libusbs != 1) {
		fprintf(stderr, "FAKE PS VR2: %d libusb libraries in this process, only this one may be. Stopping.\n", libusbs);
		_exit(86);
	}
	char *text = strdup(getenv("PSVR2_FAKE_HEADSET") != NULL ? getenv("PSVR2_FAKE_HEADSET") : "");
	for (char *next = text, *one; (one = strsep(&next, ",")) != NULL;) {
		char *eq = strchr(one, '=');
		if (eq != NULL) {
			*eq = '\0';
			setting(one, atoi(eq + 1));
		}
	}
	free(text);
	set.slam_delay = set.slam_delay != 0 ? set.slam_delay : set.usb2 ? 24 : 8;
	if (getenv("PSVR2_FAKE_HEADSET_LOG") != NULL) {
		recording = fopen(getenv("PSVR2_FAKE_HEADSET_LOG"), "w");
	}
	fprintf(stderr, "FAKE PS VR2: simulated headset, no USB device is used\n");
	note("start\tlibusb libraries in this process: %d", libusbs);
}

/*
 *
 * The head's motion, in Monado's head frame (x right, y up, looking along -z): still for 2 s, 40 degrees to the left and
 * back, 20 up and back, tilted 15 to the left and back, 20 cm to the right and back.
 *
 */

struct pose
{
	double p[3], q[4]; // x y z, x y z w
};

static double
bump(double t, double from, double to)
{
	return t <= from || t >= to ? 0.0 : 0.5 * (1.0 - cos(2.0 * M_PI * (t - from) / (to - from)));
}

static void
quat_mul(const double a[4], const double b[4], double out[4])
{
	const double r[4] = {
	    a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
	    a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
	    a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
	    a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
	};
	memcpy(out, r, sizeof(r));
}

static void
turn(int axis, double degrees, double out[4])
{
	const double h = degrees * M_PI / 360.0;
	out[0] = out[1] = out[2] = 0.0;
	out[axis] = sin(h);
	out[3] = cos(h);
}

static void
rotate(const double q[4], const double v[3], double out[3])
{
	const double inv[4] = {-q[0], -q[1], -q[2], q[3]}, p[4] = {v[0], v[1], v[2], 0.0};
	double r[4];
	quat_mul(q, p, r);
	quat_mul(r, inv, r);
	memcpy(out, r, 3 * sizeof(double));
}

//! Relative to where the head started.
static struct pose
motion(double t)
{
	if (set.loop) {
		t = t < 0.0 ? 0.0 : fmod(t, 11.0);
	}
	double yaw[4], pitch[4], roll[4];
	turn(1, 40.0 * bump(t, 2.0, 4.5), yaw);
	turn(0, 20.0 * bump(t, 4.8, 6.6), pitch);
	turn(2, 15.0 * bump(t, 6.9, 8.4), roll);
	struct pose p = {.p = {0.20 * bump(t, 8.7, 10.7), 0.0, 0.0}};
	quat_mul(yaw, pitch, p.q);
	quat_mul(p.q, roll, p.q);
	return p;
}

//! In the headset's own world, where the head starts somewhere, turned 30 degrees: the driver has to take that out.
static struct pose
motion_in_world(double t)
{
	const struct pose rel = motion(t);
	const double start[3] = {0.5, 0.2, -0.3};
	double heading[4];
	turn(1, 30.0, heading);
	struct pose p;
	rotate(heading, rel.p, p.p);
	for (int i = 0; i < 3; i++) {
		p.p[i] += start[i];
	}
	quat_mul(heading, rel.q, p.q);
	return p;
}

/*
 *
 * Packets: written through the driver's own structs, the inverse of its axis mappings (psvr2.c process_imu_record and
 * process_slam_record, as macos/tests/headset_sim/sim_headset.h, which cites the lines).
 *
 */

#define SAMPLES_PER_STATUS 8
#define SAMPLE_NS 500000LL
#define STATUS_NS (SAMPLES_PER_STATUS * SAMPLE_NS)
#define SLAM_NS 16683400LL //!< the 59.94 a second of psvr2.c's recordings
#define RELOC_NS (200 * MS)

//! The headset's counter at the driver's first transfer.
static uint32_t
vts_start_us(void)
{
	return set.wrap_at != 0 ? 0u - (uint32_t)set.wrap_at * 1000u : 1000000u;
}

static __le16
le16(double v)
{
	v = v > 32767.0 ? 32767.0 : v < -32768.0 ? -32768.0 : v;
	return __cpu_to_le16((uint16_t)(int16_t)lrint(v));
}

static struct imu_usb_record
imu_record(int64_t sample)
{
	const double t = (double)(sample * SAMPLE_NS) * 1e-9, h = 1e-3;
	const struct pose before = motion_in_world(t - h), at = motion_in_world(t), after = motion_in_world(t + h);

	// The turning rate in the head's own axes: q(t-h)^-1 * q(t+h) = 1 + w * h.
	const double inv[4] = {-before.q[0], -before.q[1], -before.q[2], before.q[3]};
	double d[4], w[3];
	quat_mul(inv, after.q, d);
	for (int i = 0; i < 3; i++) {
		w[i] = 2.0 * d[i] * (d[3] < 0.0 ? -1.0 : 1.0) / (2.0 * h) * 180.0 / M_PI;
	}
	// What an accelerometer feels: the acceleration, and 1 g upwards.
	double f[3];
	for (int i = 0; i < 3; i++) {
		f[i] = (after.p[i] - 2.0 * at.p[i] + before.p[i]) / (h * h) + (i == 1 ? 9.80665 : 0.0);
	}
	const double at_inv[4] = {-at.q[0], -at.q[1], -at.q[2], at.q[3]};
	rotate(at_inv, f, f);

	const double gyro = 2000.0 / 32767.0, accel = 4.0 * 9.80665 / 32767.0;
	struct imu_usb_record r = {
	    .vts_us = __cpu_to_le32(vts_start_us() + (uint32_t)(sample / 2 * 1000)), // two samples share each millisecond
	    .accel = {le16(-f[2] / accel), le16(-f[0] / accel), le16(f[1] / accel)},
	    .gyro = {le16(-w[2] / gyro), le16(-w[0] / gyro), le16(w[1] / gyro)},
	    .dp_frame_cnt = __cpu_to_le16((uint16_t)(sample / 33)),
	    .imu_ts_us = __cpu_to_le16((uint16_t)(sample * 500)),
	};
	return r;
}

static bool
damaged(int64_t since, int kind)
{
	return set.damage == kind && since >= 1000 * MS && since < 2000 * MS;
}

static void
rubbish(uint8_t *out, int size, int64_t seed)
{
	for (int i = 0; i < size; i++) {
		out[i] = (uint8_t)((uint32_t)(seed * 512 + i) * 2654435761u >> 24);
	}
}

//! The function button's state at @p since (WP-30): pressed for a quarter of a second at each set time.
static bool
function_button_at(int64_t since)
{
	const int64_t b1 = set.button_at * MS, b2 = set.button2_at * MS;
	const bool down1 = set.button_at != 0 && since >= b1 && since < b1 + BUTTON_HOLD_NS;
	const bool down2 = set.button2_at != 0 && since >= b2 && since < b2 + BUTTON_HOLD_NS;
	if (down1 && !button1_noted) {
		button1_noted = true;
		note("button press\t1");
	}
	if (down2 && !button2_noted) {
		button2_noted = true;
		note("button press\t2");
	}
	return down1 || down2;
}

static int
make_status(uint8_t *out, int64_t report, int64_t since)
{
	struct status_record_hdr h = {.dprx_status = 2,
	                              .prox_sensor_flag = since >= set.worn_at * MS,
	                              .function_button = function_button_at(since),
	                              .ipd_dial_mm = 64};
	memcpy(out, &h, sizeof(h));
	for (int i = 0; i < SAMPLES_PER_STATUS; i++) {
		const struct imu_usb_record r = imu_record(report * SAMPLES_PER_STATUS + i);
		memcpy(out + sizeof(h) + (size_t)i * sizeof(r), &r, sizeof(r));
	}
	if (damaged(since, 5)) {
		for (int i = 0; i < SAMPLES_PER_STATUS; i++) {
			struct imu_usb_record r = imu_record(report * SAMPLES_PER_STATUS + i);
			r.vts_us = __cpu_to_le32(__le32_to_cpu(r.vts_us) - 600u * 1000 * 1000);
			memcpy(out + sizeof(h) + (size_t)i * sizeof(r), &r, sizeof(r));
		}
	}
	if (damaged(since, 2)) {
		rubbish(out, 224, report);
	}
	if (damaged(since, 1)) {
		static const int lengths[] = {0, 1, 31, 32, 45, 200};
		return lengths[report % 6];
	}
	return (int)(sizeof(h) + SAMPLES_PER_STATUS * sizeof(struct imu_usb_record));
}

static int
make_slam(uint8_t *out, int64_t record, int64_t since)
{
	const int64_t at = record * SLAM_NS;
	const struct pose rel = motion((double)at * 1e-9), p = motion_in_world((double)at * 1e-9);
	// The driver turns every orientation by 90 degrees about z (SLAM_POSE_CORRECTION); the headset's own is without it.
	double back[4], q[4];
	turn(2, -90.0, back);
	quat_mul(back, p.q, q);

	struct slam_usb_record r = {
	    .SLAhdr = {'S', 'L', 'A'},
	    .const1 = 1,
	    .pkt_size = __cpu_to_le32(512),
	    .vts_ts_us = __cpu_to_le32(vts_start_us() + (uint32_t)(at / 1000)),
	    .state = {3},
	};
	if (damaged(since, 5)) {
		r.vts_ts_us = __cpu_to_le32(__le32_to_cpu(r.vts_ts_us) - 600u * 1000 * 1000); // one clock for both streams
	}
	// A few micrometres of noise: six times the very same position is "stuck" to the driver (psvr2_slam_watch.h).
	const double noise = (double)(record * 7919 % 100) * 1e-7;
	const double pos[3] = {-p.p[2] + noise, p.p[1] + noise, p.p[0] + noise};
	const double orient[4] = {q[3], -q[1], -q[0], q[2]};
	for (int i = 0; i < 3; i++) {
		r.pos[i] = __cpu_to_lef32((float)pos[i]);
	}
	for (int i = 0; i < 4; i++) {
		r.orient[i] = __cpu_to_lef32((float)orient[i]);
	}
	const bool old = record < set.old_slam;
	if (old) {
		r.vts_ts_us = __cpu_to_le32(__le32_to_cpu(r.vts_ts_us) - 1020u * 1000 * 1000);
		r.pos[0] = __cpu_to_lef32(3.0f);
	}
	memcpy(out, &r, sizeof(r));
	out[0x1E1] = 1; // 6DoF
	if (old) {
		return 512;
	}

	if (damaged(since, 1)) {
		static const int lengths[] = {0, 3, 100, 511};
		return lengths[record % 4];
	}
	if (damaged(since, 3)) {
		rubbish(out, 512, record);
		return 512;
	}
	if (damaged(since, 4)) {
		memset(out + offsetof(struct slam_usb_record, pos), 0xff, sizeof(r.pos) + sizeof(r.orient));
		return 512;
	}
	note("truth\t%lld %.6f %.6f %.6f %.7f %.7f %.7f %.7f", (long long)(t0 + at), rel.p[0], rel.p[1], rel.p[2], rel.q[0],
	     rel.q[1], rel.q[2], rel.q[3]);
	return 512;
}

int64_t
fake_headset_t0(void)
{
	return t0; // set once
}

static bool
lit(bool left, int64_t from)
{
	static bool (*get)(bool, int64_t, int64_t);
	if (get == NULL) {
		get = (bool (*)(bool, int64_t, int64_t))dlsym(RTLD_DEFAULT, "fake_sense_lit");
	}
	return get != NULL && get(left, from, from + EXPOSURE_NS);
}

static int
higher(const void *a, const void *b)
{
	const struct ld_led *x = a, *y = b;
	return (int)x->topmost - (int)y->topmost;
}

/*!
 * The lights that the two cameras of make_calibration() see in frame @p frame, relative to the head's origin at the start. Camera 0 is where the driver puts it for that
 * calibration (psvr2_constellation_tracking.c: its rig offset, and 15 degrees down), camera 1 is 6 cm to its left.
 */
static int
make_leds(uint8_t *out, int64_t frame)
{
	struct ld_payload *all = (struct ld_payload *)out;
	const int64_t at = frame * SLAM_NS;
	const double t = (double)at * 1e-9, focal = 380.0, middle = 508.0;
	memset(out, 0, sizeof(*all));
	all->header.magic = 'L' | 'D' << 8;
	all->header.timestamp = vts_start_us() + (uint32_t)(at / 1000);
	all->header.frame_counter = (uint32_t)frame;
	// The headset's positions are of its sensor, the head's origin is behind it (psvr2.c: T_imu_head).
	struct pose head = motion(t);
	const double behind[3] = {0.000247, -0.000273, 0.104826};
	double turned[3];
	rotate(head.q, behind, turned);
	for (int i = 0; i < 3; i++) {
		head.p[i] += turned[i] - behind[i];
	}
	const double head_inv[4] = {-head.q[0], -head.q[1], -head.q[2], head.q[3]};
	double up[4];
	turn(0, 15.0, up); // from the head's axes to the camera's
	const bool on[2] = {lit(false, t0 + at), lit(true, t0 + at)};
	for (int c = 0; c < 2; c++) {
		const double from_head[3] = {-0.029 - 0.06 * c, -0.016, -0.113};
		struct ld_camera *cam = &all->cameras[c];
		for (int left = 1; left >= 0; left--) {
			if (!on[left] || !sense_there(left, t0, t0 + at)) {
				continue;
			}
			const struct sense_pose s = sense_at(left, t);
			const struct t_constellation_tracker_led *leds = left ? pssense_left_leds : pssense_right_leds;
			const size_t n = left ? sizeof(pssense_left_leds) / sizeof(*leds) : sizeof(pssense_right_leds) / sizeof(*leds);
			for (size_t i = 0; i < n; i++) {
				double p[3] = {leds[i].position.x, leds[i].position.y, leds[i].position.z};
				double normal[3] = {leds[i].normal.x, leds[i].normal.y, leds[i].normal.z};
				sense_rotate(s.q, p, p);
				sense_rotate(s.q, normal, normal);
				for (int k = 0; k < 3; k++) {
					p[k] += s.p[k] - head.p[k];
				}
				rotate(head_inv, p, p);
				rotate(head_inv, normal, normal);
				for (int k = 0; k < 3; k++) {
					p[k] -= from_head[k];
				}
				rotate(up, p, p);
				rotate(up, normal, normal);
				const double far = sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
				const double facing = -(p[0] * normal[0] + p[1] * normal[1] + p[2] * normal[2]) / far;
				if (p[2] > -0.05 || facing < 0.25) { // behind the camera, or the light looks away
					continue;
				}
				// The detector's pixels are two of the camera's wide; PSVR2_LD_X_BIAS_PX is what it is off by.
				const double x = (middle + focal * p[0] / -p[2] - FAKE_LD_X_BIAS_PX) / 2.0;
				const double y = (middle + focal * p[1] / p[2]) / 2.0;
				if (x < 4.0 || y < 4.0 || x > 503.0 || y > 503.0) {
					continue;
				}
				struct ld_led *led = &cam->leds[cam->num_leds++];
				led->leftmost = (uint16_t)(x - 2.0), led->rightmost = (uint16_t)(x + 2.0);
				led->topmost = (uint16_t)(y - 2.0), led->bottommost = (uint16_t)(y + 2.0);
				led->m00 = 60 * 25 * 100;
				led->m10 = (uint32_t)lrint((x - led->leftmost) * led->m00);
				led->m01 = (uint32_t)lrint((y - led->topmost) * led->m00);
			}
		}
		qsort(cam->leds, cam->num_leds, sizeof(cam->leds[0]), higher);
	}
	for (int left = 1; left >= 0; left--) {
		if (sense_there(left, t0, t0 + at)) {
			const struct sense_pose s = sense_at(left, t);
			note("sense\t%lld %c %.6f %.6f %.6f %.7f %.7f %.7f %.7f %d %d", (long long)(t0 + at), left ? 'L' : 'R', s.p[0],
			     s.p[1], s.p[2], s.q[0], s.q[1], s.q[2], s.q[3], all->cameras[0].num_leds, all->cameras[1].num_leds);
		}
	}
	return (int)sizeof(*all);
}

//! One made-up camera pair: each eye a BC4 picture of four known tones, the left eye's first (the driver's
//! decoded[0] is the left eye). Built once: the room is the same picture every time, as a room is.
static const uint8_t *
camera_pair(void)
{
	static uint8_t pair[2 * PT_IMAGE_BYTES];
	static bool built;
	if (built) {
		return pair;
	}
	built = true;
	// Top left, top right, bottom left, bottom right, of each eye; all eight different.
	static const uint8_t tones[2][4] = {
	    {40, 80, 120, 160},
	    {200, 220, 100, 60},
	};
	for (int eye = 0; eye < 2; eye++) {
		uint8_t *img = pair + (size_t)eye * PT_IMAGE_BYTES;
		for (int by = 0; by < PT_ROWS / 4; by++) {
			for (int bx = 0; bx < PT_STRIDE / 4; bx++) {
				const int q = (by >= PT_ROWS / 8 ? 2 : 0) + (bx >= PT_STRIDE / 8 ? 1 : 0);
				const uint8_t level = tones[eye][q];
				// A BC4 block of one level: both endpoints the tone, every index 0 (psvr2_pt_decode_block).
				uint8_t *b = img + ((size_t)by * (PT_STRIDE / 4) + bx) * 8;
				b[0] = b[1] = level;
			}
		}
	}
	return pair;
}

//! The start-up data stream: one block with one entry, a made-up calibration of two cameras (WP-30).
static int
make_calibration(uint8_t *out)
{
	enum { ENTRY = 0x40, SIZE = 2048, LEN = 0x1000 };
	memset(out, 0, LEN);
	const uint16_t magic = 'V' | 'D' << 8, unk = 0x200, entries = 1, type = 0x11;
	const uint32_t len = set.calib == 2 ? 0 : LEN, size = set.calib == 3 ? 64u * 1024 * 1024 : SIZE, offset = ENTRY;
	memcpy(out, &magic, 2);
	memcpy(out + 2, &unk, 2);
	memcpy(out + 4, &len, 4);
	memcpy(out + 8, &entries, 2);
	memcpy(out + 0x20, &type, 2);
	memcpy(out + 0x24, &size, 4);
	memcpy(out + 0x28, &offset, 4);
	uint8_t *block = out + ENTRY;
	const uint16_t block_size = SIZE;
	memcpy(block, "SIE\x01", 4);
	memcpy(block + 4, &block_size, 2);
	/*
	 * Two bottom cameras (psvr2_constellation_tracking.h's layouts): so the driver has a camera calibration
	 * (psvr2_get_bottom_cameras) and the passthrough can build its maps. Made-up values: 1016x1016 pictures,
	 * fx fy 380, cx cy 508 (as tests_psvr2_passthrough_source.cpp's), no distortion (the model is then a plain
	 * pinhole), camera 1 6 cm from camera 0, and camera 0's mount at 0x6f0 a plain rotation (the driver tilts it
	 * by -15 degrees, psvr2_cam_mount.h).
	 */
	block[15] = 2; // camera_distortion_calibration_count
	block[16] = 1; // camera_relation_count
	for (int i = 0; i < 2; i++) {
		uint8_t *c = block + 24 + i * 228;
		const uint32_t id = (uint32_t)i;
		const uint16_t px = 1016;
		memcpy(c, &id, 4);
		memcpy(c + 4, &px, 2);
		memcpy(c + 6, &px, 2);
		const float K[3][3] = {{380, 0, 508}, {0, 380, 508}, {0, 0, 1}};
		for (int j = 0; j < 9; j++) {
			const float f = K[j / 3][j % 3];
			uint32_t bits;
			memcpy(&bits, &f, 4);
			bits = __cpu_to_le32(bits);
			memcpy(c + 8 + j * 4, &bits, 4);
		}
		// distortion_coeffs[20]: all zero, the memset above.
	}
	// The relation "to camera 0, from camera 1": identity rotation, 6 cm along x.
	uint8_t *r = block + 24 + 2 * 228;
	r[0] = 0;
	r[1] = 1;
	for (int j = 0; j < 9; j++) {
		const float f = j % 3 == j / 3 ? 1.0f : 0.0f;
		uint32_t bits;
		memcpy(&bits, &f, 4);
		bits = __cpu_to_le32(bits);
		memcpy(r + 4 + j * 4, &bits, 4);
	}
	const float t[3] = {0.06f, 0.0f, 0.0f};
	for (int j = 0; j < 3; j++) {
		uint32_t bits;
		memcpy(&bits, &t[j], 4);
		bits = __cpu_to_le32(bits);
		memcpy(r + 40 + j * 4, &bits, 4);
	}
	// Camera 0's mount at 0x6f0: identity as stored.
	for (int j = 0; j < 9; j++) {
		const float f = j % 3 == j / 3 ? 1.0f : 0.0f;
		uint32_t bits;
		memcpy(&bits, &f, 4);
		bits = __cpu_to_le32(bits);
		memcpy(block + 0x6f0 + j * 4, &bits, 4);
	}
	return LEN;
}

/*
 *
 * Events. With the lock held unless said otherwise.
 *
 */

static bool
sends(void)
{
	return set.silent_until == 0 || (set.silent_until == 1 && alt_cycles > 1) || (set.silent_until == 2 && resets > 0);
}

//! When this transfer ends (0: now), or a time far away.
static int64_t
due_at(const struct flying *f)
{
	const int64_t never = INT64_MAX;
	if (f->aborted || gone) {
		return 0;
	}
	if (t0 == 0 || !sends()) {
		return never;
	}
	switch (f->x->endpoint) {
	case 0x80 | PSVR2_STATUS_ENDPOINT:
		return alt[PSVR2_STATUS_INTERFACE] == 1 ? t0 + (status_sent + 1) * STATUS_NS : never;
	case 0x80 | PSVR2_SLAM_ENDPOINT: {
		if (slam_empty_next) {
			return 0;
		}
		if (slam_sent < set.old_slam) {
			return t0; // all at once
		}
		int64_t at = slam_sent * SLAM_NS;
		if (set.slam_on != 0 && at >= set.slam_off * MS && at < set.slam_on * MS) {
			slam_sent = set.slam_on * MS / SLAM_NS + 1;
			at = slam_sent * SLAM_NS;
		}
		if (at < set.slam_from * MS) {
			slam_sent = set.slam_from * MS / SLAM_NS + 1;
			at = slam_sent * SLAM_NS;
		}
		// Without a short packet at the end of a record, a longer transfer goes on into the next one.
		at += set.usb2 == 1 && f->x->length >= 1024 ? SLAM_NS : 0;
		return at / MS >= set.slam_until ? never : t0 + at + set.slam_delay * MS;
	}
	case 0x80 | PSVR2_VD_ENDPOINT: return calib_sent || set.calib == 0 ? never : t0 + 150 * MS;
	case 0x80 | PSVR2_RP_ENDPOINT: return reloc_on ? t0 + (reloc_sent + 1) * RELOC_NS : never;
	case 0x80 | PSVR2_CAMERA_ENDPOINT: {
		// WP-30: the made-up pair, in the room's mode only, until cam_stop.
		if (!cam_streaming) {
			return never;
		}
		const int64_t at = (cam_sent + 1) * CAM_NS;
		return set.cam_stop != 0 && at >= set.cam_stop * MS ? never : t0 + at;
	}
	case 0x80 | PSVR2_LD_ENDPOINT: {
		const int64_t at = (led_sent + 1) * SLAM_NS + 8 * MS;
		return sense_wanted(true) || sense_wanted(false) ? t0 + at : never;
	}
	default: return never; // the eyes send nothing here
	}
}

static int
fill(struct libusb_transfer *x, int64_t now)
{
	const int64_t since = now - t0;
	memset(x->buffer, 0xa5, (size_t)x->length);
	switch (x->endpoint) {
	case 0x80 | PSVR2_STATUS_ENDPOINT:
		if (since / STATUS_NS - status_sent > 25) { // the headset doesn't keep what nobody fetched for 100 ms
			status_sent = since / STATUS_NS - 1;
		}
		return make_status(x->buffer, status_sent++, since);
	case 0x80 | PSVR2_SLAM_ENDPOINT:
		if (slam_sent >= set.old_slam && since / SLAM_NS - slam_sent > 6) {
			slam_sent = since / SLAM_NS;
		}
		if (slam_empty_next) {
			slam_empty_next = false;
			return 0;
		}
		slam_empty_next = set.usb2 == 2 && x->length == 512;
		if (set.usb2 == 1 && x->length >= 1024) {
			make_slam(x->buffer, slam_sent++, since);
			return 512 + make_slam(x->buffer + 512, slam_sent++, since);
		}
		return make_slam(x->buffer, slam_sent++, since);
	case 0x80 | PSVR2_LD_ENDPOINT:
		if (since / SLAM_NS - led_sent > 6) {
			led_sent = since / SLAM_NS - 1;
		}
		return make_leds(x->buffer, ++led_sent);
	case 0x80 | PSVR2_VD_ENDPOINT: calib_sent = true; return make_calibration(x->buffer);
	case 0x80 | PSVR2_CAMERA_ENDPOINT: {
		// WP-30: the header img_xfer_cb reads (the exposure VTS at 8, on the IMU's clock; the frame count at
		// 12, psvr2_camera_time) and the made-up pair after it.
		if (x->length != 256 + 2 * PT_IMAGE_BYTES) {
			bad("camera transfer of %d bytes, not the pair's %d", x->length, 256 + 2 * PT_IMAGE_BYTES);
			return 0;
		}
		cam_sent++;
		if (!cam_pair_noted) {
			cam_pair_noted = true;
			note("camera pair\t%u bytes", 256u + 2u * PT_IMAGE_BYTES);
		}
		uint8_t *out = x->buffer;
		memset(out, 0, 256);
		const uint32_t vts = __cpu_to_le32(vts_start_us() + (uint32_t)(since / 1000));
		const uint32_t count = __cpu_to_le32((uint32_t)cam_sent);
		memcpy(out + 8, &vts, 4);
		memcpy(out + 12, &count, 4);
		memcpy(out + 256, camera_pair(), 2 * PT_IMAGE_BYTES);
		return (int)x->length;
	}
	case 0x80 | PSVR2_RP_ENDPOINT: {
		// A picture of nothing from a top camera, with a time stamp: the driver has to answer it.
		reloc_sent = since / RELOC_NS;
		memset(x->buffer, 0, (size_t)x->length);
		const uint32_t ts = vts_start_us() + (uint32_t)(since / 1000), camera = 2;
		memcpy(x->buffer + 0x2c, &ts, 4);
		memcpy(x->buffer + 0x2c + 0x9ae68, &camera, 4);
		return 0x2c + 0x9ae68 + 72 * 4;
	}
	default: return 0;
	}
}

static void
check_unplug(int64_t now)
{
	if (set.unplug_at != 0 && t0 != 0 && !gone && now - t0 >= set.unplug_at * MS) {
		gone = true;
		note("unplugged");
	}
}

static void
wait_until(int64_t at)
{
	const int64_t left = at - now_ns();
	if (left > 0) {
		const struct timespec ts = {left / 1000000000, left % 1000000000};
		pthread_cond_timedwait_relative_np(&cond, &lock, &ts);
	}
}

//! One round of events: returns after callbacks were called, at @p until, when interrupted, or when @p completed is set.
static void
handle_events(libusb_context *ctx, int64_t until, const int *completed)
{
	while (handling) { // another thread has the events
		if (now_ns() >= until || (completed != NULL && *completed != 0)) {
			return;
		}
		wait_until(until < now_ns() + 5 * MS ? until : now_ns() + 5 * MS);
	}
	handling = true;
	for (;;) {
		const int64_t now = now_ns();
		check_unplug(now);
		if (set.cam_stop != 0 && t0 != 0 && cam_streaming && !cam_stop_noted && now - t0 >= set.cam_stop * MS) {
			cam_stop_noted = true;
			note("cameras stopped");
		}
		int64_t next = until;
		if (set.unplug_at != 0 && t0 != 0 && !gone && t0 + set.unplug_at * MS < next) {
			next = t0 + set.unplug_at * MS;
		}
		int called = 0;
		for (int i = 0; i < MAX_FLYING; i++) {
			if (flying[i].x == NULL) {
				continue;
			}
			const int64_t due = due_at(&flying[i]);
			if (due > now) {
				next = due < next ? due : next;
				continue;
			}
			struct libusb_transfer *x = flying[i].x;
			const bool aborted = flying[i].aborted;
			x->status = aborted ? LIBUSB_TRANSFER_CANCELLED : gone ? LIBUSB_TRANSFER_ERROR : LIBUSB_TRANSFER_COMPLETED;
			x->actual_length = x->status == LIBUSB_TRANSFER_COMPLETED ? fill(x, now) : 0;
			if (x->status != LIBUSB_TRANSFER_COMPLETED) {
				note("transfer ends\tep=%02x status=%d", x->endpoint, x->status);
			}
			flying[i] = (struct flying){0};
			pthread_mutex_unlock(&lock);
			in_callback = true;
			x->callback(x);
			in_callback = false;
			pthread_mutex_lock(&lock);
			called++;
		}
		if (called > 0 || now >= until || (ctx != NULL && ctx->interrupted) || (completed != NULL && *completed != 0)) {
			break;
		}
		wait_until(next);
	}
	if (ctx != NULL) {
		ctx->interrupted = false;
	}
	handling = false;
	pthread_cond_broadcast(&cond);
}

/*
 *
 * What the runtime uses of libusb.
 *
 */

int LIBUSB_CALL
libusb_init(libusb_context **ctx)
{
	*ctx = calloc(1, sizeof(**ctx));
	pthread_mutex_lock(&lock);
	contexts++;
	note("init");
	pthread_mutex_unlock(&lock);
	return 0;
}

void LIBUSB_CALL
libusb_exit(libusb_context *ctx)
{
	pthread_mutex_lock(&lock);
	contexts--;
	note("exit\topen_handles=%d", open_handles);
	pthread_mutex_unlock(&lock);
	free(ctx);
}

const char *LIBUSB_CALL
libusb_error_name(int code)
{
	switch (code) {
	case LIBUSB_ERROR_ACCESS: return "LIBUSB_ERROR_ACCESS";
	case LIBUSB_ERROR_NO_DEVICE: return "LIBUSB_ERROR_NO_DEVICE";
	case LIBUSB_ERROR_NOT_FOUND: return "LIBUSB_ERROR_NOT_FOUND";
	case LIBUSB_ERROR_PIPE: return "LIBUSB_ERROR_PIPE";
	case LIBUSB_ERROR_OTHER: return "LIBUSB_ERROR_OTHER";
	default: return "LIBUSB_ERROR (fake)";
	}
}

static int64_t list_first_ns; //!< the first time the bus was looked at; appear_at is counted from it

//! Once appear_at has passed since the bus was first looked at, a headset that was absent is there to be seen.
static bool
appeared(void)
{
	if (set.appear_at <= 0) {
		return true;
	}
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	const int64_t ns = (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
	if (list_first_ns == 0) {
		list_first_ns = ns;
	}
	return ns - list_first_ns >= (int64_t)set.appear_at * MS;
}

ssize_t LIBUSB_CALL
libusb_get_device_list(libusb_context *ctx, libusb_device ***list)
{
	(void)ctx;
	*list = calloc(2, sizeof(**list));
	const bool there = !set.absent && !gone && appeared();
	(*list)[0] = there ? &the_device : NULL;
	note("list\tdevices=%d", there);
	return there ? 1 : 0;
}

void LIBUSB_CALL
libusb_free_device_list(libusb_device **list, int unref)
{
	(void)unref;
	free(list);
}

int LIBUSB_CALL
libusb_get_device_descriptor(libusb_device *dev, struct libusb_device_descriptor *d)
{
	(void)dev;
	memset(d, 0, sizeof(*d));
	d->idVendor = 0x054c;
	d->idProduct = 0x0cde;
	return 0;
}

int LIBUSB_CALL
libusb_get_device_speed(libusb_device *dev)
{
	(void)dev;
	return set.usb2 ? LIBUSB_SPEED_FULL : LIBUSB_SPEED_SUPER;
}

//! Interfaces 0 to 10 without their endpoints, which the driver doesn't look at; interface 7 has two settings on USB 3.
int LIBUSB_CALL
libusb_get_active_config_descriptor(libusb_device *dev, struct libusb_config_descriptor **config)
{
	(void)dev;
	static struct libusb_interface_descriptor settings[11][2];
	static struct libusb_interface interfaces[11];
	static struct libusb_config_descriptor c = {.bNumInterfaces = 11, .interface = interfaces};
	for (int i = 0; i < 11; i++) {
		for (int k = 0; k < 2; k++) {
			settings[i][k].bInterfaceNumber = (uint8_t)i;
			settings[i][k].bAlternateSetting = (uint8_t)k;
		}
		interfaces[i].altsetting = settings[i];
		interfaces[i].num_altsetting = i == PSVR2_STATUS_INTERFACE && !set.usb2 ? 2 : 1;
	}
	*config = &c;
	return 0;
}

void LIBUSB_CALL
libusb_free_config_descriptor(struct libusb_config_descriptor *config)
{
	(void)config;
}

uint8_t LIBUSB_CALL
libusb_get_bus_number(libusb_device *dev)
{
	(void)dev;
	return 1;
}

uint8_t LIBUSB_CALL
libusb_get_device_address(libusb_device *dev)
{
	(void)dev;
	return 5;
}

int LIBUSB_CALL
libusb_get_port_numbers(libusb_device *dev, uint8_t *ports, int len)
{
	(void)dev;
	if (len > 0) {
		ports[0] = 1;
	}
	return 1;
}

libusb_device *LIBUSB_CALL
libusb_get_device(libusb_device_handle *h)
{
	(void)h;
	return &the_device;
}

int LIBUSB_CALL
libusb_open(libusb_device *dev, libusb_device_handle **h)
{
	(void)dev;
	pthread_mutex_lock(&lock);
	const int res = set.open_error != 0 ? set.open_error : gone ? LIBUSB_ERROR_NO_DEVICE : 0;
	note("open\tres=%d", res);
	open_handles += res == 0;
	pthread_mutex_unlock(&lock);
	if (res == 0) {
		*h = &the_handle;
	}
	return res;
}

libusb_device_handle *LIBUSB_CALL
libusb_open_device_with_vid_pid(libusb_context *ctx, uint16_t vid, uint16_t pid)
{
	(void)ctx;
	libusb_device_handle *h = NULL;
	if (vid != 0x054c || pid != 0x0cde || set.absent || !appeared() || libusb_open(&the_device, &h) != 0) {
		return NULL;
	}
	return h;
}

void LIBUSB_CALL
libusb_close(libusb_device_handle *h)
{
	(void)h;
	pthread_mutex_lock(&lock);
	open_handles--;
	note("close");
	pthread_mutex_unlock(&lock);
}

int LIBUSB_CALL
libusb_set_auto_detach_kernel_driver(libusb_device_handle *h, int enable)
{
	(void)h;
	note("auto detach\t%d", enable);
	return 0;
}

int LIBUSB_CALL
libusb_claim_interface(libusb_device_handle *h, int no)
{
	(void)h;
	pthread_mutex_lock(&lock);
	const int res = set.claim_error != 0 && no == set.claim_no ? set.claim_error : gone ? LIBUSB_ERROR_NO_DEVICE : 0;
	note("claim\tinterface=%d res=%d", no, res);
	if (res == 0) {
		claimed[no] = true;
	}
	pthread_mutex_unlock(&lock);
	return res;
}

int LIBUSB_CALL
libusb_release_interface(libusb_device_handle *h, int no)
{
	(void)h;
	pthread_mutex_lock(&lock);
	const int res = gone ? LIBUSB_ERROR_NO_DEVICE : 0;
	note("release\tinterface=%d res=%d", no, res);
	if (!claimed[no]) {
		bad("released interface %d, which it didn't have", no);
	}
	claimed[no] = false;
	pthread_mutex_unlock(&lock);
	return res;
}

int LIBUSB_CALL
libusb_set_interface_alt_setting(libusb_device_handle *h, int no, int to)
{
	(void)h;
	pthread_mutex_lock(&lock);
	const bool status_on = no == PSVR2_STATUS_INTERFACE && to == 1;
	const int res = gone ? LIBUSB_ERROR_NO_DEVICE : !status_on ? 0 : set.usb2 ? LIBUSB_ERROR_NOT_FOUND : set.alt_error;
	note("alt setting\tinterface=%d alt=%d res=%d", no, to, res);
	if (!claimed[no]) {
		bad("alternate setting of interface %d, which it didn't have", no);
	}
	if (res == 0) {
		alt_cycles += no == PSVR2_STATUS_INTERFACE && to == 1;
		alt[no] = to;
	}
	pthread_mutex_unlock(&lock);
	return res;
}

int LIBUSB_CALL
libusb_reset_device(libusb_device_handle *h)
{
	(void)h;
	pthread_mutex_lock(&lock);
	resets++;
	note("reset");
	pthread_mutex_unlock(&lock);
	return gone ? LIBUSB_ERROR_NO_DEVICE : 0;
}

int LIBUSB_CALL
libusb_control_transfer(libusb_device_handle *h,
                        uint8_t type,
                        uint8_t request,
                        uint16_t value,
                        uint16_t index,
                        unsigned char *data,
                        uint16_t len,
                        unsigned int timeout)
{
	(void)h;
	(void)timeout;
	struct sie_ctrl_pkt p = {0};
	memcpy(&p, data, len < sizeof(p) ? len : sizeof(p));
	const unsigned report = __le16_to_cpu(p.report_id), sub = __le16_to_cpu(p.subcmd), size = __le32_to_cpu(p.len);

	pthread_mutex_lock(&lock);
	int res = gone ? LIBUSB_ERROR_NO_DEVICE : len;
	if ((type & 0x80) != 0) { // the headset is asked for a report
		if (res >= 0 && report == 0x81 && value == 0x81) {
			struct pkt_firmware_info fw = {.version = __cpu_to_le32(0x06000102), .pcb_id = "FAKESERIAL00001"};
			memcpy(p.data, &fw, sizeof(fw));
			memcpy(data, &p, len);
		} else if (res >= 0 && report == 0x8f && value == 0x8f) {
			// Made-up lens values near the middle of what the driver's formula expects.
			const float lens[7] = {0.51f, 0.49f, 0.50f, 0.52f, 0.30f, -0.20f, 0.01f};
			p.data[0] = 4;
			memcpy(p.data + 8, lens, sizeof(lens));
			memcpy(data, &p, len);
		} else if (res >= 0) {
			res = LIBUSB_ERROR_PIPE;
		}
	} else if (res >= 0 && report == PSVR2_REPORT_ID_SET_RELOC_PRE && sub == PSVR2_RELOC_SUBCMD_OUTPUT) {
		reloc_on = p.data[0] != 0;
	} else if (res >= 0 && report == PSVR2_REPORT_ID_SET_CAMERA_MODE) {
		// WP-30: the mode the driver sets (psvr2_set_camera_mode: 1, then the mode). The fake streams its
		// made-up pair in the room's mode (0x10) only, as the headset sends one kind at a time; on USB 2 there
		// are no cameras (WP-22), so never there.
		uint32_t mode;
		memcpy(&mode, p.data + 4, sizeof(mode));
		cam_mode = (int)__le32_to_cpu(mode);
		const bool was = cam_streaming;
		cam_streaming = cam_mode == PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4 && !set.usb2;
		if (cam_streaming && !was) {
			cam_sent = 0;
			cam_pair_noted = false;
			cam_stop_noted = false;
			note("cameras on\tmode=%d", cam_mode);
		} else if (!cam_streaming && was) {
			note("cameras off");
		}
	}
	char hex[3 * 32 + 1] = "";
	for (unsigned i = 0; i < size && i < 32 && (type & 0x80) == 0; i++) {
		snprintf(hex + strlen(hex), 4, "%02x", p.data[i]);
	}
	note("control\ttype=%02x request=%02x value=%04x index=%04x length=%u report=%02x sub=%u size=%u data=%s res=%d", type,
	     request, value, index, len, report, sub, size, hex, res);
	if (in_callback) {
		bad("a control transfer from a transfer's callback: libusb can't do that");
	} else {
		handle_events(NULL, now_ns() + 1 * MS, NULL); // waiting for the answer handles events, as libusb does
	}
	pthread_mutex_unlock(&lock);
	return res;
}

int LIBUSB_CALL
libusb_interrupt_transfer(libusb_device_handle *h, unsigned char ep, unsigned char *data, int len, int *got, unsigned timeout)
{
	(void)h;
	(void)data;
	(void)timeout;
	bad("synchronous interrupt transfer ep=%02x length=%d", ep, len);
	*got = 0;
	return LIBUSB_ERROR_OTHER;
}

int LIBUSB_CALL
libusb_get_string_descriptor_ascii(libusb_device_handle *h, uint8_t index, unsigned char *data, int len)
{
	(void)h;
	note("string descriptor\tindex=%d", index);
	return snprintf((char *)data, (size_t)len, "FAKE");
}

struct libusb_transfer *LIBUSB_CALL
libusb_alloc_transfer(int iso)
{
	(void)iso;
	return calloc(1, sizeof(struct libusb_transfer));
}

void LIBUSB_CALL
libusb_free_transfer(struct libusb_transfer *x)
{
	if (x == NULL) {
		return;
	}
	pthread_mutex_lock(&lock);
	for (int i = 0; i < MAX_FLYING; i++) {
		if (flying[i].x == x) {
			bad("freed the transfer of endpoint %02x while it was under way", x->endpoint);
			flying[i] = (struct flying){0};
		}
	}
	pthread_mutex_unlock(&lock);
	if ((x->flags & LIBUSB_TRANSFER_FREE_BUFFER) != 0) {
		free(x->buffer);
	}
	free(x);
}

int LIBUSB_CALL
libusb_submit_transfer(struct libusb_transfer *x)
{
	pthread_mutex_lock(&lock);
	int res = LIBUSB_ERROR_NO_MEM;
	submits++;
	check_unplug(now_ns());
	if (submits == set.submit_error_at) {
		res = LIBUSB_ERROR_OTHER;
	} else if (gone) {
		res = LIBUSB_ERROR_NO_DEVICE;
	} else if (set.usb2 && x->endpoint == (0x80 | PSVR2_STATUS_ENDPOINT)) {
		res = LIBUSB_ERROR_NOT_FOUND; // an endpoint the claimed setting doesn't have
	} else {
		for (int i = 0; i < MAX_FLYING && res != 0; i++) {
			if (flying[i].x == NULL) {
				flying[i] = (struct flying){.x = x};
				res = 0;
			}
		}
	}
	if (!in_callback || res != 0) { // a stream going on isn't worth a line each time
		note("submit\tep=%02x length=%d type=%d res=%d", x->endpoint, x->length, x->type, res);
	}
	if (res == 0 && t0 == 0 && x->endpoint == (0x80 | (set.usb2 ? PSVR2_SLAM_ENDPOINT : PSVR2_STATUS_ENDPOINT))) {
		t0 = now_ns();
	}
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&lock);
	return res;
}

int LIBUSB_CALL
libusb_cancel_transfer(struct libusb_transfer *x)
{
	pthread_mutex_lock(&lock);
	int res = LIBUSB_ERROR_NOT_FOUND;
	for (int i = 0; i < MAX_FLYING; i++) {
		if (flying[i].x == x && !flying[i].cancelling) {
			flying[i].cancelling = true;
			res = 0;
		}
	}
	for (int i = 0; res == 0 && i < MAX_FLYING; i++) {
		if (flying[i].x != NULL && flying[i].x->endpoint == x->endpoint) {
			flying[i].aborted = true;
		}
	}
	note("cancel\tep=%02x res=%d", x->endpoint, res);
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&lock);
	return res;
}

int LIBUSB_CALL
libusb_handle_events_timeout_completed(libusb_context *ctx, struct timeval *tv, int *completed)
{
	pthread_mutex_lock(&lock);
	handle_events(ctx, now_ns() + (int64_t)tv->tv_sec * 1000000000 + (int64_t)tv->tv_usec * 1000, completed);
	pthread_mutex_unlock(&lock);
	return 0;
}

int LIBUSB_CALL
libusb_handle_events_timeout(libusb_context *ctx, struct timeval *tv)
{
	return libusb_handle_events_timeout_completed(ctx, tv, NULL);
}

void LIBUSB_CALL
libusb_interrupt_event_handler(libusb_context *ctx)
{
	pthread_mutex_lock(&lock);
	ctx->interrupted = true;
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&lock);
}
