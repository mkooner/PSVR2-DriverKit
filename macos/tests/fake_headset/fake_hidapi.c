// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * Stands in for libhidapi.0.dylib beside fake_libusb.c: a Mac with no HID device. The runtime's other drivers look for theirs
 * through hidapi; the tests must not open any real device that way either. Loaded, and kept out of normal runs, as fake_libusb.c.
 */
#include <hidapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

__attribute__((constructor)) static void
guard(void)
{
	const char *on = getenv("PSVR2_FAKE_HEADSET_TEST");
	if (on == NULL || strcmp(on, "1") != 0) {
		fprintf(stderr, "This hidapi is a stand-in for tests (macos/tests/fake_headset). Unset DYLD_LIBRARY_PATH. Stopping.\n");
		_exit(86);
	}
}

struct hid_device_info *
hid_enumerate(unsigned short vid, unsigned short pid)
{
	(void)vid;
	(void)pid;
	return NULL;
}

void
hid_free_enumeration(struct hid_device_info *devs)
{
	(void)devs;
}

hid_device *
hid_open_path(const char *path)
{
	(void)path;
	return NULL;
}

void
hid_close(hid_device *dev)
{
	(void)dev;
}

int
hid_write(hid_device *dev, const unsigned char *data, size_t length)
{
	(void)dev, (void)data, (void)length;
	return -1;
}

int
hid_read(hid_device *dev, unsigned char *data, size_t length)
{
	(void)dev, (void)data, (void)length;
	return -1;
}

int
hid_read_timeout(hid_device *dev, unsigned char *data, size_t length, int ms)
{
	(void)dev, (void)data, (void)length, (void)ms;
	return -1;
}

int
hid_set_nonblocking(hid_device *dev, int nonblock)
{
	(void)dev, (void)nonblock;
	return -1;
}

int
hid_send_feature_report(hid_device *dev, const unsigned char *data, size_t length)
{
	(void)dev, (void)data, (void)length;
	return -1;
}

int
hid_get_feature_report(hid_device *dev, unsigned char *data, size_t length)
{
	(void)dev, (void)data, (void)length;
	return -1;
}
