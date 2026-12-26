// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
// Usage: test_record <empty folder for its files>
#include "check.h"
#include "packets.h"

#include "../probe_layout.h"
#include "../probe_record.h"

#include <errno.h>
#include <unistd.h>

static char path[1024];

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

static const struct probe_info INFO = {.speed = 4, .claim = {1, 1}, .firmware_known = true, .firmware = 0x06000102};
static const struct probe_end END = {.duration_ns = 1000000000, .reason = PROBE_END_TIME, .stream_failed = {false, true}};

//! Writes a recording of both streams and counts the same packets into @p s.
static void
write_recording(struct probe_stats *s, bool with_end)
{
	unlink(path);
	struct probe_recorder *r = probe_record_create(path);
	CHECK(r != NULL);
	probe_record_info(r, &INFO);
	uint8_t b[PROBE_XFER_SIZE] = {0};
	for (uint32_t i = 0; i < 200; i++) {
		size_t len = make_status(b, 2, 10, i * 10, 0, (uint16_t)(i / 3), 7);
		len = i == 50 ? 13 : i == 60 ? 0 : len; // damaged ones are kept too
		probe_record_packet(r, 7, i * 5000000ull, b, (uint32_t)len);
		probe_stats_push(s, 7, i * 5000000ull, b, len);
		if (i % 3 == 0) {
			len = make_slam(b, i * 5000, 3);
			probe_record_packet(r, 3, i * 5000000ull, b, (uint32_t)len);
			probe_stats_push(s, 3, i * 5000000ull, b, len);
		}
	}
	if (with_end) {
		probe_record_end(r, &END);
	}
	CHECK(probe_record_close(r));
}

static void
test_same_summary(void)
{
	struct probe_stats live = {0}, stats;
	struct probe_info info;
	struct probe_end end;
	write_recording(&live, true);
	CHECK(probe_record_read(path, &info, &stats, &end) == PROBE_READ_OK);
	char *a = summary(&INFO, &live, &END), *b = summary(&info, &stats, &end);
	CHECK(strcmp(a, b) == 0);
	free(a);
	free(b);

	// An existing recording is never overwritten.
	errno = 0;
	CHECK(probe_record_create(path) == NULL && errno == EEXIST);
}

static size_t
read_file(uint8_t **out)
{
	FILE *f = fopen(path, "rb");
	fseek(f, 0, SEEK_END);
	const size_t size = (size_t)ftell(f);
	rewind(f);
	*out = malloc(size);
	CHECK(fread(*out, 1, size, f) == size);
	fclose(f);
	return size;
}

static void
write_file(const uint8_t *data, size_t size)
{
	FILE *f = fopen(path, "wb");
	fwrite(data, 1, size, f);
	fclose(f);
}

static void
test_bad_files(void)
{
	struct probe_stats live = {0}, stats;
	struct probe_info info;
	struct probe_end end;

	write_recording(&live, false);
	CHECK(probe_record_read(path, &info, &stats, &end) == PROBE_READ_CUT_SHORT);
	CHECK(stats.imu == live.imu && end.reason == PROBE_END_UNKNOWN);

	uint8_t *data;
	write_recording(&live, true);
	const size_t size = read_file(&data);
	for (size_t cut = 0; cut < size; cut += cut < 200 ? 1 : 997) {
		write_file(data, cut);
		CHECK(probe_record_read(path, &info, &stats, &end) == (cut < 16 ? PROBE_READ_NOT_OURS : PROBE_READ_CUT_SHORT));
	}

	// A length no USB transfer of ours can have: stop there, don't believe it.
	uint8_t *bad = malloc(size);
	memcpy(bad, data, size);
	memset(bad + 16 + 12, 0xff, 4);
	write_file(bad, size);
	CHECK(probe_record_read(path, &info, &stats, &end) == PROBE_READ_DAMAGED);

	srandom(2);
	for (int i = 0; i < 300; i++) {
		memcpy(bad, data, size);
		for (int k = 0; k < 20; k++) {
			bad[16 + (size_t)random() % (size - 16)] = (uint8_t)random();
		}
		write_file(bad, size);
		probe_record_read(path, &info, &stats, &end);
		char *t = summary(&info, &stats, &end);
		CHECK(strlen(t) > 100);
		free(t);
	}

	bad[0] = 'X';
	write_file(bad, size);
	CHECK(probe_record_read(path, &info, &stats, &end) == PROBE_READ_NOT_OURS);
	memcpy(bad, data, size);
	bad[8] = 2; // a later version
	write_file(bad, size);
	CHECK(probe_record_read(path, &info, &stats, &end) == PROBE_READ_NOT_OURS);
	free(bad);
	free(data);

	unlink(path);
	CHECK(probe_record_read(path, &info, &stats, &end) == PROBE_READ_CANT_OPEN);
	CHECK(probe_record_create("/nonexistent/x") == NULL);
}

int
main(int argc, char **argv)
{
	if (argc != 2) {
		return 64;
	}
	snprintf(path, sizeof(path), "%s/test.psvr2", argv[1]);
	test_same_summary();
	test_bad_files();
	return CHECK_DONE("test_record");
}
