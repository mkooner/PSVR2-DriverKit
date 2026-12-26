// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
#include "fake_libusb.h"

#include "packets.h"

#include "../probe_usb.h"

#include <stdarg.h>
#include <stdio.h>
#include <time.h>

struct fake fake;

struct libusb_context
{
	int x;
};
struct libusb_device
{
	int refs;
};
struct libusb_device_handle
{
	int x;
};
static struct libusb_context the_context;
static struct libusb_device the_device, other_device;
static struct libusb_device_handle the_handle;

static struct libusb_transfer *flying[8];
static bool cancelled[8];
static libusb_hotplug_callback_fn left_cb;
static void *left_cb_data;
static bool gone;
static uint32_t status_count, slam_count;

//! For the whole program linked with this file (test_cli.sh): with FAKE_LOG there is a headset, and the calls go to that file.
__attribute__((constructor)) static void
fake_from_environment(void)
{
	fake.present = getenv("FAKE_LOG") != NULL;
}

void
fake_reset(void)
{
	memset(&fake, 0, sizeof(fake));
	fake.present = true;
	memset(flying, 0, sizeof(flying));
	memset(cancelled, 0, sizeof(cancelled));
	left_cb = NULL;
	gone = false;
	status_count = slam_count = 0;
	the_device.refs = other_device.refs = 0;
}

__attribute__((format(printf, 1, 2))) static void
note(const char *fmt, ...)
{
	const size_t at = strlen(fake.log);
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(fake.log + at, sizeof(fake.log) - at, fmt, ap);
	va_end(ap);
}

int
libusb_init(libusb_context **ctx)
{
	*ctx = &the_context;
	fake.contexts++;
	return 0;
}

void
libusb_exit(libusb_context *ctx)
{
	(void)ctx;
	fake.bad += fake.open_handles != 0 || fake.in_flight != 0;
	fake.contexts--;
	const char *path = getenv("FAKE_LOG");
	FILE *f = path != NULL ? fopen(path, "w") : NULL;
	if (f != NULL) {
		fprintf(f, "%s bad=%d\n", fake.log, fake.bad);
		fclose(f);
	}
}

const char *
libusb_error_name(int code)
{
	(void)code;
	return "FAKE_ERROR";
}

ssize_t
libusb_get_device_list(libusb_context *ctx, libusb_device ***list)
{
	(void)ctx;
	libusb_device **l = calloc(3, sizeof(*l));
	int n = 0;
	l[n++] = &other_device;
	other_device.refs++;
	if (fake.present) {
		l[n++] = &the_device;
		the_device.refs++;
	}
	*list = l;
	fake.lists++;
	return n;
}

void
libusb_free_device_list(libusb_device **list, int unref)
{
	for (int i = 0; unref && list[i] != NULL; i++) {
		list[i]->refs--;
	}
	free(list);
	fake.lists--;
}

int
libusb_get_device_descriptor(libusb_device *dev, struct libusb_device_descriptor *d)
{
	memset(d, 0, sizeof(*d));
	d->idVendor = 0x054c;
	d->idProduct = dev == &the_device ? 0x0cde : 0x0ce6; // the other one is a DualSense
	return 0;
}

int
libusb_get_device_speed(libusb_device *dev)
{
	(void)dev;
	return LIBUSB_SPEED_SUPER;
}

int
libusb_open(libusb_device *dev, libusb_device_handle **h)
{
	fake.bad += dev != &the_device;
	if (fake.open_error != 0) {
		return fake.open_error;
	}
	note("open;");
	dev->refs++;
	fake.open_handles++;
	*h = &the_handle;
	return 0;
}

void
libusb_close(libusb_device_handle *h)
{
	(void)h;
	for (int i = 0; i < 16; i++) {
		fake.bad += fake.claimed[i];
	}
	fake.bad += fake.in_flight != 0;
	note("close;");
	the_device.refs--;
	fake.open_handles--;
}

libusb_device *
libusb_get_device(libusb_device_handle *h)
{
	(void)h;
	return &the_device;
}

int
libusb_claim_interface(libusb_device_handle *h, int no)
{
	(void)h;
	if (fake.claim_error[no] != 0) {
		return fake.claim_error[no];
	}
	note("claim %d;", no);
	fake.claimed[no] = true;
	return 0;
}

int
libusb_release_interface(libusb_device_handle *h, int no)
{
	(void)h;
	fake.bad += !fake.claimed[no];
	note("release %d;", no);
	fake.claimed[no] = false;
	return gone ? LIBUSB_ERROR_NO_DEVICE : 0;
}

int
libusb_set_interface_alt_setting(libusb_device_handle *h, int no, int alt)
{
	(void)h;
	fake.bad += !fake.claimed[no];
	note("alt %d=%d;", no, alt);
	if (gone) {
		return LIBUSB_ERROR_NO_DEVICE;
	}
	if (alt != 0 && fake.alt_error != 0) {
		return fake.alt_error;
	}
	fake.alt[no] = alt;
	return 0;
}

int
libusb_control_transfer(libusb_device_handle *h, uint8_t type, uint8_t req, uint16_t value, uint16_t index, unsigned char *data,
                        uint16_t len, unsigned int timeout)
{
	(void)h;
	(void)timeout;
	note("control type=%02x req=%02x value=%02x index=%x len=%u report=%02x sub=%02x size=%u;", type, req, value, index, len,
	     data[0] | data[1] << 8, data[2] | data[3] << 8, data[4] | data[5] << 8);
	if (fake.control_error != 0) {
		return fake.control_error;
	}
	struct sie_ctrl_pkt p = {.report_id = 0x81, .subcmd = 1, .len = 84};
	struct pkt_firmware_info fw = {.version = 0x06000102, .pcb_id = "SECRETSERIAL123"};
	memcpy(p.data, &fw, sizeof(fw));
	memcpy(data, &p, len);
	return len;
}

int
libusb_has_capability(uint32_t capability)
{
	return capability == LIBUSB_CAP_HAS_HOTPLUG;
}

int
libusb_hotplug_register_callback(libusb_context *ctx, int events, int flags, int vid, int pid, int dev_class,
                                 libusb_hotplug_callback_fn fn, void *user_data, libusb_hotplug_callback_handle *handle)
{
	(void)ctx;
	(void)flags;
	(void)dev_class;
	fake.bad += events != LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT || vid != 0x054c || pid != 0x0cde;
	left_cb = fn;
	left_cb_data = user_data;
	*handle = 1;
	return 0;
}

void
libusb_hotplug_deregister_callback(libusb_context *ctx, libusb_hotplug_callback_handle handle)
{
	(void)ctx;
	(void)handle;
	left_cb = NULL;
}

struct libusb_transfer *
libusb_alloc_transfer(int iso)
{
	(void)iso;
	fake.transfers++;
	return calloc(1, sizeof(struct libusb_transfer));
}

void
libusb_free_transfer(struct libusb_transfer *x)
{
	for (int i = 0; i < 8; i++) {
		fake.bad += x != NULL && flying[i] == x;
	}
	fake.transfers -= x != NULL;
	free(x);
}

int
libusb_submit_transfer(struct libusb_transfer *x)
{
	if (++fake.submits == fake.submit_error_at) {
		return LIBUSB_ERROR_OTHER;
	}
	if (gone) {
		return LIBUSB_ERROR_NO_DEVICE;
	}
	if (fake.submits <= 2) {
		note("submit %02x;", x->endpoint);
	}
	for (int i = 0; i < 8; i++) {
		if (flying[i] == NULL) {
			flying[i] = x;
			cancelled[i] = false;
			fake.in_flight++;
			return 0;
		}
	}
	return LIBUSB_ERROR_NO_MEM;
}

int
libusb_cancel_transfer(struct libusb_transfer *x)
{
	for (int i = 0; i < 8; i++) {
		if (flying[i] == x) {
			note("cancel %02x;", x->endpoint);
			cancelled[i] = true;
			return 0;
		}
	}
	return LIBUSB_ERROR_NOT_FOUND;
}

static void
finish(int i, enum libusb_transfer_status status, int len)
{
	struct libusb_transfer *x = flying[i];
	flying[i] = NULL;
	fake.in_flight--;
	x->status = status;
	x->actual_length = len;
	x->callback(x);
}

static void
serve(int i)
{
	struct libusb_transfer *x = flying[i];
	fake.bad += x->length != 1024;
	if (cancelled[i]) {
		if (!fake.cancel_ignored) {
			finish(i, LIBUSB_TRANSFER_CANCELLED, 0);
		}
	} else if (gone) {
		finish(i, LIBUSB_TRANSFER_ERROR, 0); // macOS never says "no device" here
	} else if (x->endpoint == 0x88) {
		fake.bad += fake.alt[7] != 1 || x->type != LIBUSB_TRANSFER_TYPE_INTERRUPT;
		if (fake.stall_status_after != 0 && fake.rounds > fake.stall_status_after) {
			finish(i, LIBUSB_TRANSFER_STALL, 0);
		} else if (!fake.status_silent) {
			const uint32_t n = status_count++;
			finish(i, LIBUSB_TRANSFER_COMPLETED, (int)make_status(x->buffer, 2, 2, n * 2, 0, (uint16_t)(n / 16), 1100));
		}
	} else if (x->endpoint == 0x83) {
		fake.bad += x->type != LIBUSB_TRANSFER_TYPE_BULK;
		if (!fake.slam_silent && fake.rounds % 16 == 0) {
			finish(i, LIBUSB_TRANSFER_COMPLETED, (int)make_slam(x->buffer, slam_count++ * 16667, 3));
		}
	} else {
		fake.bad++; // an endpoint nobody may read
	}
}

int
libusb_handle_events_timeout(libusb_context *ctx, struct timeval *tv)
{
	fake.bad += tv->tv_sec != 0 || tv->tv_usec > 100000; // Ctrl-C must never wait longer than this
	nanosleep(&(struct timespec){0, 1000000}, NULL);
	if (fake.events_error != 0) {
		return fake.events_error;
	}
	fake.rounds++;
	if (fake.stop_after != 0 && fake.rounds == fake.stop_after) {
		probe_usb_stop();
	}
	if (fake.unplug_after != 0 && fake.rounds == fake.unplug_after) {
		gone = true;
	}
	for (int i = 0; i < 8; i++) {
		if (flying[i] != NULL) {
			serve(i);
		}
	}
	// The event comes some time after the transfers have failed.
	if (gone && !fake.unplug_no_event && fake.rounds == fake.unplug_after + 20 && left_cb != NULL) {
		left_cb(ctx, &the_device, LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT, left_cb_data);
	}
	return 0;
}

libusb_device *
libusb_ref_device(libusb_device *dev)
{
	dev->refs++;
	return dev;
}

void
libusb_unref_device(libusb_device *dev)
{
	fake.bad += dev->refs <= 0;
	dev->refs--;
}
