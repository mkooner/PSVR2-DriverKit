// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * Stands in for libhidapi.0.dylib beside fake_libusb.c: a Mac with no HID device, or with two pretend Sense controllers on
 * Bluetooth (fake_sense.h). The runtime's other drivers look for theirs through hidapi; the tests must not open any real device
 * that way either. Loaded, and kept out of normal runs, as fake_libusb.c.
 *
 * PSVR2_FAKE_SENSE_LOG names a recording of what the driver sent the controllers: "<ns> <L|R> output <strength of the vibration>
 * <phase of the lights>", or "feature <report>".
 */
#include <dlfcn.h>
#include <hidapi.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

#include "fake_sense.h"
#include "util/u_time.h" // before the next, which uses it

#include "pssense/pssense_protocol.h"

__attribute__((constructor)) static void
guard(void)
{
	const char *on = getenv("PSVR2_FAKE_HEADSET_TEST");
	if (on == NULL || strcmp(on, "1") != 0) {
		fprintf(stderr, "This hidapi is a stand-in for tests (macos/tests/fake_headset). Unset DYLD_LIBRARY_PATH. Stopping.\n");
		_exit(86);
	}
}

struct hid_device_
{
	bool left;
	int part;       //!< of the calibration, read in two
	int64_t due;    //!< the next report
	uint32_t count; //!< of the reports
};

#define REPORT_NS 4000000LL
#define COUNTS_PER_G 8192.0
#define COUNTS_PER_DEG 16.0

static int64_t
now_ns(void)
{
	return (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static int64_t
headset_t0(void)
{
	static int64_t (*get)(void);
	if (get == NULL) {
		get = (int64_t(*)(void))dlsym(RTLD_DEFAULT, "fake_headset_t0");
	}
	return get != NULL ? get() : 0;
}

//! What each controller was last told: its lights, and the host's time that it sends back.
static struct
{
	struct pssense_led_settings lights;
	uint32_t host_us;
} told[2];
static pthread_mutex_t told_lock = PTHREAD_MUTEX_INITIALIZER;

bool
fake_sense_lit(bool left, int64_t from, int64_t to)
{
	pthread_mutex_lock(&told_lock);
	const struct pssense_led_settings s = told[left].lights;
	pthread_mutex_unlock(&told_lock);
	const int64_t cycle = __le32_to_cpu(s.cycle_length) / 3, on = PERIOD_ID_TO_DURATION_NS(s.period_id);
	if (s.phase != LED_SYNC_PHASE_PRESCAN || cycle <= 0) {
		return s.phase == LED_SYNC_PHASE_LED_ALL_ON;
	}
	// The controller's clock is the host's here. How long after the last flash began the exposure begins:
	const int32_t ticks = (int32_t)((uint32_t)NS_TO_IMU_TICKS(from) - __le32_to_cpu(s.cycle_position_absolute));
	const int64_t after = ((IMU_TICKS_TO_NS(ticks) % cycle) + cycle) % cycle;
	return after < on || after + (to - from) > cycle;
}

static void
note(const struct hid_device_ *dev, const char *what, int a, int b)
{
	static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
	static FILE *f;
	pthread_mutex_lock(&lock);
	const char *path = getenv("PSVR2_FAKE_SENSE_LOG");
	if (f == NULL && path != NULL) {
		f = fopen(path, "w");
	}
	if (f != NULL) {
		fprintf(f, "%lld %c %s %d %d\n", (long long)now_ns(), dev->left ? 'L' : 'R', what, a, b);
		fflush(f);
	}
	pthread_mutex_unlock(&lock);
}

static uint32_t
checksum(uint8_t seed, const uint8_t *p, size_t n)
{
	uint32_t crc = 0xffffffff;
	for (size_t i = 0; i <= n; i++) {
		crc ^= i == 0 ? seed : p[i - 1];
		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0xedb88320 : 0);
		}
	}
	return crc ^ 0xffffffff;
}

struct hid_device_info *
hid_enumerate(unsigned short vid, unsigned short pid)
{
	struct hid_device_info *first = NULL;
	for (int left = 1; left >= 0; left--) {
		const unsigned short id = left ? 0x0e45 : 0x0e46;
		if ((vid != 0 && vid != 0x054c) || (pid != 0 && pid != id) || !sense_there(left, headset_t0(), now_ns())) {
			continue;
		}
		struct hid_device_info *d = calloc(1, sizeof(*d));
		d->path = strdup(left ? "fake-left" : "fake-right");
		d->vendor_id = 0x054c;
		d->product_id = id;
		d->serial_number = wcsdup(left ? L"00-00-00-00-00-01" : L"00-00-00-00-00-02");
		d->manufacturer_string = wcsdup(L"");
		d->product_string = wcsdup(left ? L"Fake Sense Controller (L)" : L"Fake Sense Controller (R)");
		d->interface_number = -1;
		d->bus_type = HID_API_BUS_BLUETOOTH;
		d->next = first;
		first = d;
	}
	return first;
}

void
hid_free_enumeration(struct hid_device_info *devs)
{
	while (devs != NULL) {
		struct hid_device_info *next = devs->next;
		free(devs->path);
		free(devs->serial_number);
		free(devs->manufacturer_string);
		free(devs->product_string);
		free(devs);
		devs = next;
	}
}

hid_device *
hid_open_path(const char *path)
{
	const bool left = strcmp(path, "fake-left") == 0;
	if (!left && strcmp(path, "fake-right") != 0) {
		return NULL;
	}
	hid_device *dev = calloc(1, sizeof(*dev));
	dev->left = left;
	dev->due = now_ns() + REPORT_NS;
	return dev;
}

void
hid_close(hid_device *dev)
{
	free(dev);
}

int
hid_write(hid_device *dev, const unsigned char *data, size_t length)
{
	struct pssense_ps5_output_report r;
	if (length != sizeof(r)) {
		return -1;
	}
	memcpy(&r, data, sizeof(r));
	if (r.report_id != OUTPUT_REPORT_ID_BLUETOOTH || checksum(OUTPUT_REPORT_CRC32_SEED, data, sizeof(r) - 4) != __le32_to_cpu(r.crc)) {
		note(dev, "wrong", r.report_id, 0);
		return -1;
	}
	pthread_mutex_lock(&told_lock);
	if (r.settings.led_settings.sequence_number != told[dev->left].lights.sequence_number) {
		told[dev->left].lights = r.settings.led_settings;
	}
	told[dev->left].host_us = __le32_to_cpu(r.settings.host_timestamp_send_time_us);
	pthread_mutex_unlock(&told_lock);
	note(dev, "output", r.settings.vibration_amplitude, r.settings.led_settings.phase);
	return (int)length;
}

//! What the controller feels and how it's held then: the trigger half pulled on the left, all the way on the right.
static int
input_report(hid_device *dev, unsigned char *data, size_t length)
{
	struct pssense_bluetooth_input_report r = {.report_id = INPUT_REPORT_ID_BLUETOOTH, .bt_header = 0x10};
	if (length < sizeof(r)) {
		return -1;
	}
	const int64_t t0 = headset_t0(), at = now_ns();
	const double t = t0 != 0 ? (double)(at - t0) * 1e-9 : 0.0, h = 2e-3;
	const struct sense_pose a = sense_at(dev->left, t - h), b = sense_at(dev->left, t), c = sense_at(dev->left, t + h);
	double to_imu[4], tilt[4], d[4], f[3], w[3];
	sense_turn(0, PSSENSE_IMU_ANGLE_DEG_DEFAULT, tilt); // LED model -> motion sensor
	sense_mul(b.q, tilt, to_imu);
	to_imu[0] = -to_imu[0], to_imu[1] = -to_imu[1], to_imu[2] = -to_imu[2];
	for (int i = 0; i < 3; i++) {
		f[i] = (c.p[i] - 2.0 * b.p[i] + a.p[i]) / (h * h) / 9.80665 + (i == 1 ? 1.0 : 0.0);
	}
	sense_rotate(to_imu, f, f);
	// The turning rate, in the room's axes: q(t+h) * q(t-h)^-1.
	const double back[4] = {-a.q[0], -a.q[1], -a.q[2], a.q[3]};
	sense_mul(c.q, back, d);
	for (int i = 0; i < 3; i++) {
		w[i] = 2.0 * d[i] * (d[3] < 0.0 ? -1.0 : 1.0) / (2.0 * h) * 180.0 / M_PI;
	}
	sense_rotate(to_imu, w, w);

	struct pssense_input_report_common *in = &r.common;
	const uint32_t ticks = (uint32_t)NS_TO_IMU_TICKS(at);
	in->thumbstick_x = in->thumbstick_y = 128;
	in->trigger_value = dev->left ? 128 : 255;
	in->seq_no = __cpu_to_le32(dev->count);
	for (int i = 0; i < 3; i++) {
		in->accel[i] = __cpu_to_le16((uint16_t)(int16_t)lrint(f[i] * COUNTS_PER_G));
		in->gyro[i] = __cpu_to_le16((uint16_t)(int16_t)lrint(w[i] * COUNTS_PER_DEG));
	}
	in->imu_ticks = __cpu_to_le32(ticks);
	in->device_timestamp_ticks = __cpu_to_le32(ticks);
	pthread_mutex_lock(&told_lock);
	in->host_timestamp = __cpu_to_le32(told[dev->left].host_us);
	pthread_mutex_unlock(&told_lock);
	in->battery_state = 0x08;
	dev->count++;
	memcpy(data, &r, sizeof(r));
	r.crc = __cpu_to_le32(checksum(INPUT_REPORT_CRC32_SEED, data, sizeof(r) - 4));
	memcpy(data, &r, sizeof(r));
	return sizeof(r);
}

int
hid_read_timeout(hid_device *dev, unsigned char *data, size_t length, int ms)
{
	const int64_t wait = dev->due - now_ns();
	if (wait > ms * 1000000LL) {
		usleep((useconds_t)ms * 1000);
		return 0;
	}
	if (wait > 0) {
		usleep((useconds_t)(wait / 1000));
	}
	dev->due += REPORT_NS;
	if (dev->due < now_ns() - 10 * REPORT_NS) { // nobody read for a while
		dev->due = now_ns();
	}
	return input_report(dev, data, length);
}

int
hid_read(hid_device *dev, unsigned char *data, size_t length)
{
	return hid_read_timeout(dev, data, length, 0);
}

int
hid_set_nonblocking(hid_device *dev, int nonblock)
{
	(void)dev, (void)nonblock;
	return 0;
}

int
hid_send_feature_report(hid_device *dev, const unsigned char *data, size_t length)
{
	note(dev, "feature", data[0], (int)length);
	return (int)length;
}

int
hid_get_feature_report(hid_device *dev, unsigned char *data, size_t length)
{
	struct pssense_feature_report r = {.report_id = CALIBRATION_DATA_FEATURE_REPORT_ID};
	if (data[0] != CALIBRATION_DATA_FEATURE_REPORT_ID || length < sizeof(r)) {
		return -1;
	}
	const int16_t g = (int16_t)COUNTS_PER_G, turn = 540, turned = (int16_t)(turn * COUNTS_PER_DEG);
	const struct pssense_calibration_data c = {
	    .accel_plus_x = g, .accel_minus_x = -g, .accel_plus_y = g, .accel_minus_y = -g, .accel_plus_z = g, .accel_minus_z = -g,
	    .gyro_plus_x = turned, .gyro_minus_x = -turned, .gyro_plus_y = turned, .gyro_minus_y = -turned,
	    .gyro_plus_z = turned, .gyro_minus_z = -turned, .gyro_speed_ref1 = turn, .gyro_speed_ref2 = turn,
	};
	r.part_id = dev->part == 0 ? CALIBRATION_DATA_PART_ID_1 : CALIBRATION_DATA_PART_ID_2;
	memcpy(r.data, (const uint8_t *)&c + (size_t)dev->part * sizeof(r.data), sizeof(r.data));
	dev->part ^= 1;
	r.crc = __cpu_to_le32(checksum(FEATURE_REPORT_CRC32_SEED, (const uint8_t *)&r, sizeof(r) - 4));
	memcpy(data, &r, sizeof(r));
	return sizeof(r);
}
