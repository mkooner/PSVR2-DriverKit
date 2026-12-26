// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * The recording: raw packets as they came, with interface, time and length. All numbers are little endian.
 *
 *   file:   "PSVR2PRB", u32 version (1), u32 0, then blocks
 *   block:  u64 nanoseconds since the start, u8 kind, 3 bytes 0, u32 length, then that many bytes
 *   kind:   3 or 7 = a packet from that interface; 0xF0 = what was known at the start; 0xF1 = how it ended
 */
#pragma once

#include "probe_decode.h"

struct probe_recorder;

//! Never overwrites a file. NULL with errno set when it can't be made.
struct probe_recorder *
probe_record_create(const char *path);

void
probe_record_info(struct probe_recorder *r, const struct probe_info *info);

void
probe_record_packet(struct probe_recorder *r, uint8_t interface_no, uint64_t t_ns, const uint8_t *data, uint32_t len);

void
probe_record_end(struct probe_recorder *r, const struct probe_end *end);

//! Returns whether everything reached the file. Frees @p r.
bool
probe_record_close(struct probe_recorder *r);

enum probe_read_result
{
	PROBE_READ_OK = 0,
	PROBE_READ_CUT_SHORT, //!< ends in the middle or without an end; what came before is in the results
	PROBE_READ_DAMAGED,   //!< likewise
	PROBE_READ_NOT_OURS,
	PROBE_READ_CANT_OPEN, //!< see errno
};

enum probe_read_result
probe_record_read(const char *path, struct probe_info *info, struct probe_stats *stats, struct probe_end *end);
