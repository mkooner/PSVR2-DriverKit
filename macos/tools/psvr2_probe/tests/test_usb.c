// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
// Usage: test_usb <empty folder for its files>. SIMULATED: runs against tests/fake_libusb.c, no headset.
#include "check.h"
#include "fake_libusb.h"

#include "../probe_record.h"
#include "../probe_usb.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static struct probe_usb_result r;
static char *said;
static double took;

static int
run(uint32_t ms, const char *record)
{
	free(said);
	said = NULL;
	size_t size = 0;
	FILE *log = open_memstream(&said, &size);
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	const int code = probe_usb_run(ms, record, log, &r);
	clock_gettime(CLOCK_MONOTONIC, &b);
	took = (double)(b.tv_sec - a.tv_sec) + (double)(b.tv_nsec - a.tv_nsec) / 1e9;
	fclose(log);

	// Always, whatever went wrong:
	CHECK(fake.bad == 0);
	CHECK(strstr(fake.log, "type=42") == NULL && strstr(fake.log, "type=02") == NULL); // no vendor write
	CHECK(strstr(said, "SECRETSERIAL") == NULL);
	const char *control = strstr(fake.log, "control");
	CHECK(control == NULL || strstr(control + 1, "control") == NULL); // at most one request
	static const char only[] = "control type=c2 req=01 value=81 index=0 len=92 report=81 sub=01 size=84;";
	CHECK(control == NULL || strncmp(control, only, strlen(only)) == 0);
	for (int i = 0; i < 16; i++) {
		CHECK(!fake.claimed[i]);
		CHECK(fake.alt[i] == 0 || fake.unplug_after != 0);
	}
	CHECK(fake.lists == 0);
	return code;
}

static void
check_clean(void)
{
	CHECK(fake.transfers == 0 && fake.in_flight == 0 && fake.open_handles == 0 && fake.contexts == 0);
}

int
main(int argc, char **argv)
{
	if (argc != 2) {
		return 64;
	}
	char path[1024];
	snprintf(path, sizeof(path), "%s/run.psvr2", argv[1]);

	// No headset.
	fake_reset();
	fake.present = false;
	CHECK(run(500, path) == PROBE_EXIT_NO_HEADSET && !r.started && took < 1);
	CHECK(strstr(said, "No PS VR2") && fake.log[0] == '\0' && access(path, F_OK) != 0);
	check_clean();

	// There, but macOS doesn't let us. Not permitted comes as OTHER from libusb on macOS.
	const int errors[2] = {LIBUSB_ERROR_ACCESS, LIBUSB_ERROR_OTHER};
	for (int i = 0; i < 2; i++) {
		fake_reset();
		fake.open_error = errors[i];
		CHECK(run(500, path) == PROBE_EXIT_REFUSED && !r.started && took < 1);
		CHECK(strstr(said, "was found, but") && strstr(said, "No PS VR2") == NULL && access(path, F_OK) != 0);
		check_clean();
	}

	// Opens, but another program holds both interfaces: that's how it looks on macOS.
	fake_reset();
	fake.claim_error[3] = fake.claim_error[7] = LIBUSB_ERROR_ACCESS;
	CHECK(run(500, NULL) == PROBE_EXIT_REFUSED && !r.started && strstr(said, "refused"));
	CHECK(strcmp(fake.log, "open;close;") == 0);
	check_clean();

	// A normal run, recorded: the exact sequence, and the recording gives the same summary.
	fake_reset();
	CHECK(run(300, path) == PROBE_EXIT_OK && r.started && r.end.reason == PROBE_END_TIME);
	CHECK(strncmp(fake.log, "open;claim 7;alt 7=1;claim 3;alt 3=0;control", 44) == 0);
	const char *stop = strstr(fake.log, "submit 88;submit 83;");
	CHECK(stop && strcmp(stop, "submit 88;submit 83;cancel 88;cancel 83;alt 7=0;release 7;release 3;close;") == 0);
	CHECK(r.info.firmware_known && r.info.firmware == 0x06000102 && r.info.speed == 4);
	CHECK(r.stats.stream[0].usable > 20 && r.stats.stream[1].usable > 1 && r.stats.frames > 0);
	check_clean();
	{
		struct probe_info info;
		struct probe_stats stats;
		struct probe_end end;
		CHECK(probe_record_read(path, &info, &stats, &end) == PROBE_READ_OK);
		char *a = NULL, *b = NULL;
		size_t n;
		FILE *f = open_memstream(&a, &n);
		probe_summary_print(f, &r.info, &r.stats, &r.end);
		fclose(f);
		f = open_memstream(&b, &n);
		probe_summary_print(f, &info, &stats, &end);
		fclose(f);
		CHECK(strcmp(a, b) == 0 && strstr(a, "SECRETSERIAL") == NULL);
		free(a);
		free(b);
	}

	// The recording is there already: say so before touching the headset's interfaces.
	fake_reset();
	CHECK(run(100, path) == PROBE_EXIT_ERROR && !r.started && strcmp(fake.log, "open;close;") == 0);
	check_clean();

	// SLAM silent: a finding, not an error.
	fake_reset();
	fake.slam_silent = true;
	CHECK(run(100, NULL) == PROBE_EXIT_OK && r.stats.stream[1].packets == 0 && r.stats.stream[0].packets > 0);
	check_clean();

	// Everything silent, and the version request fails.
	fake_reset();
	fake.slam_silent = fake.status_silent = true;
	fake.control_error = LIBUSB_ERROR_TIMEOUT;
	CHECK(run(100, NULL) == PROBE_EXIT_OK && !r.info.firmware_known);
	check_clean();

	// Only one of the two can be had.
	fake_reset();
	fake.claim_error[3] = LIBUSB_ERROR_NOT_FOUND;
	CHECK(run(100, NULL) == PROBE_EXIT_OK && r.info.claim[1] == PROBE_CLAIM_MISSING && r.stats.stream[0].packets > 0);
	CHECK(strstr(fake.log, "alt 7=0;release 7;close;") && strstr(fake.log, "release 3") == NULL);
	check_clean();

	// The status stream can't be switched on: it's put back at once, SLAM goes on.
	fake_reset();
	fake.alt_error = LIBUSB_ERROR_PIPE;
	CHECK(run(100, NULL) == PROBE_EXIT_OK && r.info.claim[0] == PROBE_CLAIM_FAILED);
	CHECK(strstr(fake.log, "claim 7;alt 7=1;alt 7=0;release 7;claim 3;"));
	check_clean();

	// Ctrl-C, long before the time is up.
	fake_reset();
	fake.stop_after = 30;
	CHECK(run(20000, NULL) == PROBE_EXIT_OK && r.end.reason == PROBE_END_USER && took < 2);
	CHECK(strstr(fake.log, "cancel 88;cancel 83;alt 7=0;release 7;release 3;close;"));
	check_clean();

	// Unplugged at several moments, also straight after the start.
	for (int at = 1; at < 40; at += 13) {
		fake_reset();
		fake.unplug_after = at;
		CHECK(run(20000, NULL) == PROBE_EXIT_LOST && r.end.reason == PROBE_END_UNPLUGGED && took < 3);
		CHECK(strstr(fake.log, "release 7;release 3;close;"));
		check_clean();
	}

	// The same, with macOS never telling that it left.
	fake_reset();
	fake.unplug_after = 10;
	fake.unplug_no_event = true;
	CHECK(run(20000, NULL) == PROBE_EXIT_LOST && r.end.reason == PROBE_END_STREAMS_STOPPED && took < 3);
	check_clean();

	// One stream ends by itself: the other goes on, and the summary knows.
	fake_reset();
	fake.stall_status_after = 20;
	CHECK(run(200, NULL) == PROBE_EXIT_LOST && r.end.reason == PROBE_END_TIME && r.end.stream_failed[0] && !r.end.stream_failed[1]);
	check_clean();

	// A transfer that can't be asked for: the first one, and one in the middle of the run.
	for (int at = 1; at < 30; at += 14) {
		fake_reset();
		fake.submit_error_at = at;
		CHECK(run(100, NULL) == PROBE_EXIT_LOST && (r.end.stream_failed[0] || r.end.stream_failed[1]));
		check_clean();
	}

	// Cancelling doesn't work: give up after a second, still put the interfaces back, never free what USB still uses.
	fake_reset();
	fake.cancel_ignored = true;
	run(100, NULL);
	CHECK(took < 3 && strstr(fake.log, "alt 7=0;release 7;release 3;") && fake.transfers == 2);

	// The event loop itself fails: no busy loop, still a clean end.
	fake_reset();
	fake.events_error = LIBUSB_ERROR_IO;
	run(100, NULL);
	CHECK(took < 3 && strstr(fake.log, "alt 7=0;release 7;release 3;"));

	free(said);
	return CHECK_DONE("test_usb (simulated headset)");
}
