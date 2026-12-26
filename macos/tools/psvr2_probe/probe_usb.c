// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * HEADSET SAFETY. Asking the headset for a report it doesn't have can hang it (0x80 does), so:
 *  - ALLOWED_GETS below is every report this program can ask for. It is chosen by name; there is no way to ask for a number.
 *  - Nothing is ever sent to the headset with a vendor request: no setting, no camera mode, no brightness. The two streams
 *    need none, they run when the interface is in the right alternate setting (USB's own SET_INTERFACE).
 *  - Every way out goes through session_stop, which puts the status interface back to 0 and releases both. A program that
 *    left without that made the headset stay grey until it was turned off and on (P/psvr2.c, psvr2_hmd_destroy).
 * P = monado/src/xrt/drivers/psvr2, line numbers at commit 8052f3ee7.
 */
#include "probe_usb.h"

#include "probe_layout.h"
#include "probe_record.h"

#include <errno.h>
#include <libusb.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MS 1000000ull

//! USB calls that hang are ended by SIGALRM after this long; macOS then closes everything.
#define GUARD_SECONDS 10

enum allowed_get
{
	GET_FIRMWARE = 0,
};
static const struct
{
	uint16_t report, subcommand, size;
} ALLOWED_GETS[] = {
    // Firmware information. P/psvr2.c:2613, get_firmware_info; the driver asks it at every start.
    [GET_FIRMWARE] = {0x81, 1, FIRMWARE_SIZE},
};

// As the driver's interface_list (P/psvr2.c:2403), without the interfaces not needed here, and in its order.
static const struct
{
	const char *name;
	int interface_no, alt;
	uint8_t endpoint, type;
} STREAMS[PROBE_STREAMS] = {
    [PROBE_STATUS] = {"status", PROBE_STATUS_INTERFACE, 1, PROBE_STATUS_ENDPOINT, LIBUSB_TRANSFER_TYPE_INTERRUPT}, // :2725
    [PROBE_SLAM] = {"SLAM", PROBE_SLAM_INTERFACE, 0, PROBE_SLAM_ENDPOINT, LIBUSB_TRANSFER_TYPE_BULK},              // :2792
};

struct session;

struct stream
{
	struct session *session;
	enum probe_stream which;
	struct libusb_transfer *xfer;
	bool claimed;
	bool flying; //!< USB has the transfer and its buffer
	uint8_t buffer[PROBE_XFER_SIZE];
};

struct session
{
	libusb_context *ctx;
	libusb_device_handle *dev;
	libusb_hotplug_callback_handle hotplug;
	bool have_hotplug;
	struct probe_recorder *recorder;
	struct probe_usb_result *out;
	FILE *log;
	uint64_t start_ns;
	bool stopping, left;
	struct stream streams[PROBE_STREAMS];
};

static volatile sig_atomic_t stop_asked;

void
probe_usb_stop(void)
{
	stop_asked = 1;
}

static uint64_t
now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000 * MS + (uint64_t)t.tv_nsec;
}

/*
 *
 * Streams.
 *
 */

static void
stream_submit(struct stream *st)
{
	const int res = libusb_submit_transfer(st->xfer);
	st->flying = res == 0;
	if (res != 0) {
		st->session->out->end.stream_failed[st->which] = true;
		fprintf(st->session->log, "The %s stream can't be read: %s\n", STREAMS[st->which].name, libusb_error_name(res));
	}
}

static void LIBUSB_CALL
stream_cb(struct libusb_transfer *xfer)
{
	struct stream *st = xfer->user_data;
	struct session *s = st->session;
	st->flying = false;

	if (xfer->status == LIBUSB_TRANSFER_COMPLETED) {
		const uint64_t t_ns = now_ns() - s->start_ns;
		const uint8_t no = (uint8_t)STREAMS[st->which].interface_no;
		const size_t len = (size_t)xfer->actual_length;
		probe_stats_push(&s->out->stats, no, t_ns, xfer->buffer, len);
		if (s->recorder != NULL) {
			probe_record_packet(s->recorder, no, t_ns, xfer->buffer, (uint32_t)len);
		}
		if (!s->stopping) {
			stream_submit(st);
		}
	} else if (!s->stopping) {
		// Not started again, as in the driver (psvr2_usb_xfer_continue). An unplugged headset gets here too: libusb on
		// macOS says "error" or "cancelled" for it, and then sends the event that ends in device_left_cb.
		s->out->end.stream_failed[st->which] = true;
		fprintf(s->log, "The %s stream stopped by itself (USB status %d)\n", STREAMS[st->which].name, (int)xfer->status);
	}
}

static int LIBUSB_CALL
device_left_cb(libusb_context *ctx, libusb_device *dev, libusb_hotplug_event event, void *user_data)
{
	(void)ctx;
	(void)event;
	struct session *s = user_data;
	if (dev == libusb_get_device(s->dev)) {
		s->left = true;
	}
	return 0;
}

//! Lets libusb work for at most @p ms.
static void
handle_events(struct session *s, int ms)
{
	struct timeval wait = {0, ms * 1000};
	const int res = libusb_handle_events_timeout(s->ctx, &wait);
	if (res != 0 && res != LIBUSB_ERROR_INTERRUPTED) {
		nanosleep(&(struct timespec){0, 10 * (long)MS}, NULL); // it may have returned at once
	}
}

static int
streams_flying(const struct session *s)
{
	int n = 0;
	for (int i = 0; i < PROBE_STREAMS; i++) {
		n += s->streams[i].flying ? 1 : 0;
	}
	return n;
}

/*
 *
 * Start and stop.
 *
 */

//! Finds the headset. NULL with @p error 0: it isn't there.
static libusb_device *
find_headset(libusb_context *ctx, int *error)
{
	libusb_device **list = NULL, *found = NULL;
	const ssize_t n = libusb_get_device_list(ctx, &list);
	*error = n < 0 ? (int)n : 0;
	for (ssize_t i = 0; i < n && found == NULL; i++) {
		struct libusb_device_descriptor d;
		if (libusb_get_device_descriptor(list[i], &d) == 0 && d.idVendor == PROBE_VID && d.idProduct == PROBE_PID) {
			found = libusb_ref_device(list[i]);
		}
	}
	if (n >= 0) {
		libusb_free_device_list(list, 1);
	}
	return found;
}

static uint8_t
claim_result(int res)
{
	switch (res) {
	case 0: return PROBE_CLAIM_OPEN;
	case LIBUSB_ERROR_ACCESS: // on macOS also when another program has it
	case LIBUSB_ERROR_BUSY: return PROBE_CLAIM_REFUSED;
	case LIBUSB_ERROR_NOT_FOUND: return PROBE_CLAIM_MISSING;
	default: return PROBE_CLAIM_FAILED;
	}
}

static void
stream_release(struct session *s, struct stream *st)
{
	const int no = STREAMS[st->which].interface_no;
	if (!st->claimed) {
		return;
	}
	st->claimed = false;
	// As psvr2_release_interfaces (P/psvr2.c:2418).
	const int alt = STREAMS[st->which].alt == 0 || s->left ? 0 : libusb_set_interface_alt_setting(s->dev, no, 0);
	const int res = libusb_release_interface(s->dev, no);
	if (!s->left && (alt != 0 || res != 0)) {
		fprintf(s->log, "Letting go of the %s interface: %s. If the headset stays grey, turn it off and on.\n",
		        STREAMS[st->which].name, libusb_error_name(alt != 0 ? alt : res));
	}
}

static void
stream_claim(struct session *s, struct stream *st)
{
	const int no = STREAMS[st->which].interface_no;
	int res = libusb_claim_interface(s->dev, no);
	uint8_t claim = claim_result(res);
	if (res == 0) {
		st->claimed = true;
		res = libusb_set_interface_alt_setting(s->dev, no, STREAMS[st->which].alt); // P/psvr2.c:2465
		if (res != 0) {
			claim = PROBE_CLAIM_FAILED;
			stream_release(s, st);
		}
	}
	if (res != 0) {
		fprintf(s->log, "Interface %d (%s) %s: %s\n", no, STREAMS[st->which].name,
		        claim == PROBE_CLAIM_REFUSED ? "refused by macOS" : "can't be used", libusb_error_name(res));
	}
	s->out->info.claim[st->which] = claim;
}

//! Asks for one of the allowed reports, as get_psvr2_control (P/psvr2.c:2476). @p out gets its first @p size bytes.
static bool
get_report(struct session *s, enum allowed_get which, uint8_t *out, size_t size)
{
	uint8_t pkt[8 + 504] = {0}; // struct sie_ctrl_pkt: report, subcommand, length, data
	const uint16_t len = ALLOWED_GETS[which].size;
	pkt[0] = (uint8_t)ALLOWED_GETS[which].report;
	pkt[2] = (uint8_t)ALLOWED_GETS[which].subcommand;
	pkt[4] = (uint8_t)(len & 0xff);
	pkt[5] = (uint8_t)(len >> 8);
	const int res = libusb_control_transfer(
	    s->dev, (uint8_t)LIBUSB_ENDPOINT_IN | (uint8_t)LIBUSB_REQUEST_TYPE_VENDOR | (uint8_t)LIBUSB_RECIPIENT_ENDPOINT, 0x1,
	    ALLOWED_GETS[which].report, 0, pkt, (uint16_t)(len + 8), 100);
	if (res < (int)(8 + size)) {
		fprintf(s->log, "The headset didn't answer the question for its firmware version: %s\n",
		        res < 0 ? libusb_error_name(res) : "too short");
		return false;
	}
	memcpy(out, pkt + 8, size);
	return true;
}

static void
read_firmware_version(struct session *s)
{
	// Only the version leaves get_report: the rest of the answer holds a serial number.
	uint8_t v[FIRMWARE_VERSION + 4];
	if (get_report(s, GET_FIRMWARE, v, sizeof(v))) {
		s->out->info.firmware_known = true;
		s->out->info.firmware = (uint32_t)v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24;
	}
}

//! Stops both streams and puts the headset back as it was. Returns whether USB is done with everything of ours.
static bool
session_stop(struct session *s)
{
	s->stopping = true;
	for (int i = 0; i < PROBE_STREAMS; i++) {
		if (s->streams[i].flying) {
			libusb_cancel_transfer(s->streams[i].xfer);
		}
	}
	const uint64_t give_up_ns = now_ns() + 1000 * MS;
	while (streams_flying(s) > 0 && now_ns() < give_up_ns) {
		handle_events(s, 50);
	}
	for (int i = 0; i < PROBE_STREAMS; i++) {
		stream_release(s, &s->streams[i]);
	}
	return streams_flying(s) == 0;
}

/*
 *
 * The run.
 *
 */

static void
listen(struct session *s, uint32_t duration_ms)
{
	struct probe_end *end = &s->out->end;
	const uint64_t end_ns = duration_ms * MS;
	uint64_t said_ns = 0, silent_ns = 0;
	for (;;) {
		handle_events(s, 100);
		const uint64_t t = now_ns() - s->start_ns;
		end->duration_ns = t;
		if (s->left) {
			end->reason = PROBE_END_UNPLUGGED;
			return;
		}
		if (stop_asked) {
			end->reason = PROBE_END_USER;
			return;
		}
		if (streams_flying(s) == 0) {
			// Half a second for the news that it was unplugged.
			silent_ns = silent_ns == 0 ? t : silent_ns;
			if (t - silent_ns > 500 * MS) {
				end->reason = PROBE_END_STREAMS_STOPPED;
				return;
			}
		} else if (t >= end_ns) {
			end->reason = PROBE_END_TIME;
			return;
		}
		if (t - said_ns >= 1000 * MS) {
			said_ns = t;
			const struct probe_stats *st = &s->out->stats;
			fprintf(s->log, "%4.0f s: %llu status, %llu motion, %llu SLAM, dprx_status %u, %llu pictures\n", (double)t / 1e9,
			        (unsigned long long)st->stream[PROBE_STATUS].packets, (unsigned long long)st->imu,
			        (unsigned long long)st->stream[PROBE_SLAM].packets, st->dprx_last, (unsigned long long)st->frames);
		}
	}
}

//! From an open headset to a released one.
static int
session_run(struct session *s, uint32_t duration_ms, bool *out_quiet)
{
	struct probe_usb_result *out = s->out;
	if (libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG)) {
		s->have_hotplug = libusb_hotplug_register_callback(s->ctx, LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT, 0, PROBE_VID, PROBE_PID,
		                                                   LIBUSB_HOTPLUG_MATCH_ANY, device_left_cb, s, &s->hotplug) == 0;
	}
	for (int i = 0; i < PROBE_STREAMS; i++) {
		stream_claim(s, &s->streams[i]);
	}
	if (!s->streams[PROBE_STATUS].claimed && !s->streams[PROBE_SLAM].claimed) {
		fprintf(s->log, "The PS VR2 was found, but neither of its two data interfaces could be used. Close other programs "
		                "that use the headset, or unplug it and plug it in again.\n");
		return PROBE_EXIT_REFUSED;
	}
	read_firmware_version(s);
	if (s->recorder != NULL) {
		probe_record_info(s->recorder, &out->info);
	}

	out->started = true;
	s->start_ns = now_ns();
	for (int i = 0; i < PROBE_STREAMS; i++) {
		struct stream *st = &s->streams[i];
		if (!st->claimed) {
			continue;
		}
		st->xfer = libusb_alloc_transfer(0);
		if (st->xfer == NULL) {
			out->end.stream_failed[i] = true;
			continue;
		}
		libusb_fill_bulk_transfer(st->xfer, s->dev, STREAMS[i].endpoint, st->buffer, sizeof(st->buffer), stream_cb, st, 0);
		st->xfer->type = STREAMS[i].type;
		stream_submit(st);
	}
	alarm(0);
	listen(s, duration_ms);
	alarm(GUARD_SECONDS);
	*out_quiet = session_stop(s);
	if (!*out_quiet) {
		fprintf(s->log, "USB didn't give the streams back. If the headset stays grey, turn it off and on.\n");
	}
	const bool lost = out->end.reason == PROBE_END_UNPLUGGED || out->end.stream_failed[0] || out->end.stream_failed[1];
	return lost ? PROBE_EXIT_LOST : PROBE_EXIT_OK;
}

int
probe_usb_run(uint32_t duration_ms, const char *record_path, FILE *log, struct probe_usb_result *out)
{
	memset(out, 0, sizeof(*out));
	stop_asked = 0;

	libusb_context *ctx = NULL;
	int res = libusb_init(&ctx);
	if (res != 0) {
		fprintf(log, "USB can't be used: %s\n", libusb_error_name(res));
		return PROBE_EXIT_ERROR;
	}
	libusb_device *headset = find_headset(ctx, &res);
	if (headset == NULL) {
		if (res == 0) {
			fprintf(log, "No PS VR2 headset found on USB. Is it plugged in and turned on (light on)?\n");
		} else {
			fprintf(log, "The list of USB devices can't be read: %s\n", libusb_error_name(res));
		}
		libusb_exit(ctx);
		return res == 0 ? PROBE_EXIT_NO_HEADSET : PROBE_EXIT_ERROR;
	}

	// On the heap: if USB never gives a transfer back, this must outlive the function.
	struct session *s = calloc(1, sizeof(*s));
	int code = PROBE_EXIT_ERROR;
	bool quiet = true;
	if (s == NULL) {
		libusb_unref_device(headset);
		libusb_exit(ctx);
		return code;
	}
	s->ctx = ctx;
	s->out = out;
	s->log = log;
	for (int i = 0; i < PROBE_STREAMS; i++) {
		s->streams[i].session = s;
		s->streams[i].which = (enum probe_stream)i;
	}
	out->info.speed = (uint8_t)libusb_get_device_speed(headset);

	alarm(GUARD_SECONDS);
	res = libusb_open(headset, &s->dev);
	libusb_unref_device(headset);
	if (res != 0) {
		fprintf(log, "The PS VR2 was found, but macOS didn't let this program open it: %s. Close other programs that use the "
		             "headset, or unplug it and plug it in again.\n",
		        libusb_error_name(res));
		code = PROBE_EXIT_REFUSED;
	} else if (record_path != NULL && (s->recorder = probe_record_create(record_path)) == NULL) {
		fprintf(log, "The recording %s can't be made: %s\n", record_path, strerror(errno));
	} else {
		code = session_run(s, duration_ms, &quiet);
	}

	if (s->recorder != NULL) {
		probe_record_end(s->recorder, &out->end);
		if (!probe_record_close(s->recorder)) {
			fprintf(log, "The recording is not complete: writing to %s failed.\n", record_path);
			code = PROBE_EXIT_ERROR;
		}
	}
	/*
	 * The driver never calls libusb_close (P/psvr2.c:286, libusb issue 1605). That crash is about closing while transfers or
	 * threads are still busy; here there are no threads, and it is only closed when both transfers have come back.
	 */
	if (quiet) {
		for (int i = 0; i < PROBE_STREAMS; i++) {
			libusb_free_transfer(s->streams[i].xfer);
		}
		if (s->have_hotplug) {
			libusb_hotplug_deregister_callback(ctx, s->hotplug);
		}
		if (s->dev != NULL) {
			libusb_close(s->dev);
		}
		libusb_exit(ctx);
		free(s);
	}
	alarm(0);
	return code;
}
