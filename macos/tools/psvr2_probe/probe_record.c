// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
#include "probe_record.h"

#include "probe_layout.h"

#include <stdlib.h>
#include <string.h>

#define KIND_INFO 0xF0
#define KIND_END 0xF1
#define FILE_HDR 16
#define BLOCK_HDR 16

static const uint8_t MAGIC[FILE_HDR] = {'P', 'S', 'V', 'R', '2', 'P', 'R', 'B', 1};

struct probe_recorder
{
	FILE *f;
	bool failed;
};

static void
put(uint8_t *p, uint64_t v, int bytes)
{
	for (int i = 0; i < bytes; i++) {
		p[i] = (uint8_t)(v >> (8 * i));
	}
}

static uint64_t
get(const uint8_t *p, int bytes)
{
	uint64_t v = 0;
	for (int i = 0; i < bytes; i++) {
		v |= (uint64_t)p[i] << (8 * i);
	}
	return v;
}

struct probe_recorder *
probe_record_create(const char *path)
{
	struct probe_recorder *r = calloc(1, sizeof(*r));
	if (r == NULL) {
		return NULL;
	}
	r->f = fopen(path, "wbx"); // x: fails if the file exists
	if (r->f == NULL) {
		free(r);
		return NULL;
	}
	r->failed = fwrite(MAGIC, sizeof(MAGIC), 1, r->f) != 1;
	return r;
}

static void
block(struct probe_recorder *r, uint8_t kind, uint64_t t_ns, const uint8_t *data, uint32_t len)
{
	uint8_t h[BLOCK_HDR] = {0};
	put(h, t_ns, 8);
	h[8] = kind;
	put(h + 12, len, 4);
	if (r->failed || fwrite(h, sizeof(h), 1, r->f) != 1 || (len > 0 && fwrite(data, len, 1, r->f) != 1)) {
		r->failed = true;
	}
}

void
probe_record_info(struct probe_recorder *r, const struct probe_info *info)
{
	uint8_t b[8] = {info->speed, info->claim[0], info->claim[1], info->firmware_known ? 1 : 0};
	put(b + 4, info->firmware, 4);
	block(r, KIND_INFO, 0, b, sizeof(b));
}

void
probe_record_packet(struct probe_recorder *r, uint8_t interface_no, uint64_t t_ns, const uint8_t *data, uint32_t len)
{
	block(r, interface_no, t_ns, data, len);
}

void
probe_record_end(struct probe_recorder *r, const struct probe_end *end)
{
	const uint8_t b[4] = {end->reason, end->stream_failed[0] ? 1 : 0, end->stream_failed[1] ? 1 : 0};
	block(r, KIND_END, end->duration_ns, b, sizeof(b));
}

bool
probe_record_close(struct probe_recorder *r)
{
	const bool closed = fclose(r->f) == 0; // the last bytes are only written here
	const bool ok = closed && !r->failed;
	free(r);
	return ok;
}

static enum probe_read_result
read_blocks(FILE *f, struct probe_info *info, struct probe_stats *stats, struct probe_end *end)
{
	for (;;) {
		uint8_t h[BLOCK_HDR], data[PROBE_XFER_SIZE];
		if (fread(h, sizeof(h), 1, f) != 1) {
			return PROBE_READ_CUT_SHORT;
		}
		const uint64_t t_ns = get(h, 8);
		const size_t len = (size_t)get(h + 12, 4);
		if (len > sizeof(data)) {
			return PROBE_READ_DAMAGED;
		}
		if (len > 0 && fread(data, len, 1, f) != 1) {
			return PROBE_READ_CUT_SHORT;
		}
		if (h[8] == KIND_INFO && len >= 8) {
			info->speed = data[0];
			info->claim[0] = data[1];
			info->claim[1] = data[2];
			info->firmware_known = data[3] != 0;
			info->firmware = (uint32_t)get(data + 4, 4);
		} else if (h[8] == KIND_END && len >= 4) {
			end->duration_ns = t_ns;
			end->reason = data[0];
			end->stream_failed[0] = data[1] != 0;
			end->stream_failed[1] = data[2] != 0;
			return PROBE_READ_OK;
		} else if (h[8] == KIND_INFO || h[8] == KIND_END) {
			return PROBE_READ_DAMAGED;
		} else {
			probe_stats_push(stats, h[8], t_ns, data, len);
		}
	}
}

enum probe_read_result
probe_record_read(const char *path, struct probe_info *info, struct probe_stats *stats, struct probe_end *end)
{
	memset(info, 0, sizeof(*info));
	memset(stats, 0, sizeof(*stats));
	memset(end, 0, sizeof(*end));
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return PROBE_READ_CANT_OPEN;
	}
	uint8_t h[FILE_HDR];
	enum probe_read_result res = PROBE_READ_NOT_OURS;
	if (fread(h, sizeof(h), 1, f) == 1 && memcmp(h, MAGIC, sizeof(h)) == 0) {
		res = read_blocks(f, info, stats, end);
	}
	fclose(f);
	return res;
}
