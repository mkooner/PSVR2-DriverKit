// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * What the packets say, counted, and the summary of it. Knows nothing about USB: the live run and --decode both feed it.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum probe_stream
{
	PROBE_STATUS = 0,
	PROBE_SLAM = 1,
	PROBE_STREAMS = 2,
};

// The values below are stored in recordings: don't renumber them.

enum probe_claim
{
	PROBE_CLAIM_NOT_TRIED = 0,
	PROBE_CLAIM_OPEN = 1,
	PROBE_CLAIM_REFUSED = 2, //!< macOS said no, mostly because another program has it
	PROBE_CLAIM_MISSING = 3, //!< the headset doesn't have this interface now
	PROBE_CLAIM_FAILED = 4,
};

enum probe_end_reason
{
	PROBE_END_UNKNOWN = 0, //!< a recording that was cut short
	PROBE_END_TIME = 1,
	PROBE_END_USER = 2,
	PROBE_END_UNPLUGGED = 3,
	PROBE_END_STREAMS_STOPPED = 4,
};

//! What was known when the streams were started.
struct probe_info
{
	uint8_t speed; //!< as enum libusb_speed: 2 = 12 Mbit/s, 3 = 480, 4 = 5000, 5 = 10000, 6 = 20000
	uint8_t claim[PROBE_STREAMS];
	bool firmware_known;
	uint32_t firmware;
};

//! How the run ended.
struct probe_end
{
	uint64_t duration_ns;
	uint8_t reason;
	bool stream_failed[PROBE_STREAMS]; //!< USB ended this stream before we did
};

//! Follows a headset clock (32 bit microseconds) through one stream.
struct probe_clock
{
	bool have;
	uint32_t last_us;
	uint64_t last_host_ns;
	uint64_t span_us;    //!< headset time covered, without the jumps
	uint32_t jumps;      //!< steps back, or ahead by more than the time that passed here
	uint32_t gaps;
	uint32_t longest_us; //!< longest step that wasn't a jump
};

struct probe_stream_stats
{
	uint64_t packets; //!< all that came, usable or not
	uint64_t usable;
	uint64_t first_ns, last_ns; //!< since the start of the run
};

struct probe_stats
{
	struct probe_stream_stats stream[PROBE_STREAMS];
	uint64_t unknown_packets; //!< from an interface that isn't ours to read

	// Status
	uint64_t status_short;    //!< smaller than the header
	uint64_t status_trailing; //!< bytes left over after the last whole IMU record
	uint64_t dprx_seen[256];
	uint8_t dprx_last;
	uint64_t worn; //!< reports with the wear sensor triggered
	uint8_t ipd_mm;

	// IMU
	uint64_t imu;
	struct probe_clock imu_clock;
	double accel_sum;

	// Display counters, from the IMU records
	uint16_t frame_last;
	uint64_t frames;      //!< how far dp_frame_cnt advanced
	uint32_t frame_jumps; //!< steps no display makes
	uint16_t line_max;

	// SLAM
	uint64_t slam_wrong_size, slam_wrong_header, slam_odd_size_field;
	uint64_t slam_tracking;
	struct probe_clock slam_clock;
};

//! One packet that arrived @p t_ns after the start of the run. Any content and length is fine.
void
probe_stats_push(struct probe_stats *s, uint8_t interface_no, uint64_t t_ns, const uint8_t *data, size_t len);

//! Readings a second on the headset's clock, or 0 if that can't be told.
double
probe_clock_rate(const struct probe_clock *c, uint64_t readings);

//! Pictures a second by the headset's own counter, or 0.
double
probe_frame_rate(const struct probe_stats *s);

void
probe_summary_print(FILE *out, const struct probe_info *info, const struct probe_stats *s, const struct probe_end *end);
