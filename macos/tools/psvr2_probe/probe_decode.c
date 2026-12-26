// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
#include "probe_decode.h"

#include "probe_layout.h"

#include <inttypes.h>
#include <math.h>

static uint16_t
rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t
rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/*
 *
 * Counting.
 *
 */

//! Returns the headset time since the last reading, or -1 for the first one and after a jump.
static int64_t
clock_push(struct probe_clock *c, uint32_t now_us, uint64_t host_ns, uint32_t gap_us)
{
	const int32_t step = (int32_t)(now_us - c->last_us); // the clock runs over every 71 minutes
	const uint64_t passed_us = host_ns > c->last_host_ns ? (host_ns - c->last_host_ns) / 1000 : 0;
	const bool had = c->have;
	c->have = true;
	c->last_us = now_us;
	c->last_host_ns = host_ns;
	if (!had) {
		return -1;
	}
	// Up to a second more than passed here: packets can wait in USB before we get them.
	if (step < 0 || (uint64_t)step > passed_us + 1000000) {
		c->jumps++;
		return -1;
	}
	c->span_us += (uint64_t)step;
	if ((uint32_t)step > c->longest_us) {
		c->longest_us = (uint32_t)step;
	}
	if ((uint32_t)step > gap_us) {
		c->gaps++;
	}
	return step;
}

static void
push_imu(struct probe_stats *s, uint64_t t_ns, const uint8_t rec[IMU_SIZE])
{
	const bool had = s->imu_clock.have;
	const int64_t step_us = clock_push(&s->imu_clock, rd32(rec + IMU_VTS_US), t_ns, IMU_GAP_US);

	const uint16_t frame = rd16(rec + IMU_FRAME_CNT), line = rd16(rec + IMU_LINE_CNT);
	const uint16_t ahead = (uint16_t)(frame - s->frame_last);
	if (had && ahead != 0) {
		// No display mode has more than 120 pictures a second, so more than 250 is damage or a restarted counter.
		if (step_us >= 0 && ahead <= step_us / 4000 + 2) {
			s->frames += ahead;
		} else {
			s->frame_jumps++;
		}
	}
	s->frame_last = frame;
	s->line_max = line > s->line_max ? line : s->line_max;

	double sum = 0;
	for (int i = 0; i < 3; i++) {
		const double a = (int16_t)rd16(rec + IMU_ACCEL + 2 * i) * ACCEL_M_S2;
		sum += a * a;
	}
	s->accel_sum += sqrt(sum);
	s->imu++;
}

static bool
push_status(struct probe_stats *s, uint64_t t_ns, const uint8_t *data, size_t len)
{
	if (len < STATUS_HDR_SIZE) {
		s->status_short++;
		return false;
	}
	s->dprx_last = data[STATUS_DPRX];
	s->dprx_seen[s->dprx_last]++;
	s->worn += data[STATUS_PROX] != 0 ? 1 : 0;
	s->ipd_mm = data[STATUS_IPD];

	size_t at = STATUS_HDR_SIZE;
	for (; len - at >= IMU_SIZE; at += IMU_SIZE) {
		push_imu(s, t_ns, data + at);
	}
	s->status_trailing += len - at;
	return true;
}

static bool
push_slam(struct probe_stats *s, uint64_t t_ns, const uint8_t *data, size_t len)
{
	if (len != SLAM_SIZE) {
		s->slam_wrong_size++;
		return false;
	}
	if (data[0] != 'S' || data[1] != 'L' || data[2] != 'A') {
		s->slam_wrong_header++;
		return false;
	}
	s->slam_odd_size_field += rd32(data + SLAM_PKT_SIZE) != SLAM_SIZE ? 1 : 0;
	const uint8_t *state = data + SLAM_STATE;
	s->slam_tracking += state[0] == 3 || state[2] == 1 || state[1] == 5 ? 1 : 0; // P/psvr2_slam_watch.h, psvr2_slam_tracked
	clock_push(&s->slam_clock, rd32(data + SLAM_VTS_US), t_ns, SLAM_GAP_US);
	return true;
}

void
probe_stats_push(struct probe_stats *s, uint8_t interface_no, uint64_t t_ns, const uint8_t *data, size_t len)
{
	struct probe_stream_stats *st;
	bool usable;
	if (interface_no == PROBE_STATUS_INTERFACE) {
		st = &s->stream[PROBE_STATUS];
		usable = push_status(s, t_ns, data, len);
	} else if (interface_no == PROBE_SLAM_INTERFACE) {
		st = &s->stream[PROBE_SLAM];
		usable = push_slam(s, t_ns, data, len);
	} else {
		s->unknown_packets++;
		return;
	}
	if (st->packets++ == 0) {
		st->first_ns = t_ns;
	}
	st->last_ns = t_ns;
	st->usable += usable ? 1 : 0;
}

double
probe_clock_rate(const struct probe_clock *c, uint64_t readings)
{
	// n readings have n - 1 steps between them, and the steps that were jumps aren't in the span.
	if (c->span_us == 0 || readings < (uint64_t)c->jumps + 2) {
		return 0;
	}
	return (double)(readings - 1 - c->jumps) * 1e6 / (double)c->span_us;
}

double
probe_frame_rate(const struct probe_stats *s)
{
	return s->imu_clock.span_us == 0 ? 0 : (double)s->frames * 1e6 / (double)s->imu_clock.span_us;
}

/*
 *
 * Summary.
 *
 */

#define OK "[ok]   "
#define NOTE "[note] "
#define BAD "[!!]   "

static const char *
end_name(uint8_t reason)
{
	switch (reason) {
	case PROBE_END_TIME: return "ran for the whole time";
	case PROBE_END_USER: return "stopped by you";
	case PROBE_END_UNPLUGGED: return "the headset was unplugged or turned off";
	case PROBE_END_STREAMS_STOPPED: return "the headset's streams stopped by themselves";
	default: return "unknown, the recording has no end";
	}
}

static const char *
claim_name(uint8_t claim)
{
	switch (claim) {
	case PROBE_CLAIM_OPEN: return "opened";
	case PROBE_CLAIM_REFUSED: return "macOS refused access (does another program use the headset?)";
	case PROBE_CLAIM_MISSING: return "the headset doesn't offer it now";
	case PROBE_CLAIM_FAILED: return "couldn't be opened";
	default: return "not tried";
	}
}

static void
print_speed(FILE *out, uint8_t speed)
{
	switch (speed) {
	case 1: fprintf(out, BAD "USB link: only 1.5 Mbit/s. Check the cable and the port.\n"); break;
	case 2:
		fprintf(out, BAD "USB link: only 12 Mbit/s. Others saw this without USB 3, and no motion data then. "
		                 "Check the cable and the port.\n");
		break;
	case 3: fprintf(out, NOTE "USB link: 480 Mbit/s (USB 2). Enough for this test, too slow for the cameras.\n"); break;
	case 4: fprintf(out, OK "USB link: 5 Gbit/s (USB 3).\n"); break;
	case 5: fprintf(out, OK "USB link: 10 Gbit/s (USB 3).\n"); break;
	case 6: fprintf(out, OK "USB link: 20 Gbit/s (USB 3).\n"); break;
	default: fprintf(out, NOTE "USB link: speed unknown.\n"); break;
	}
}

static void
print_verdicts(FILE *out, const struct probe_info *info, const struct probe_stats *s)
{
	const struct probe_stream_stats *status = &s->stream[PROBE_STATUS], *slam = &s->stream[PROBE_SLAM];
	const double imu_rate = probe_clock_rate(&s->imu_clock, s->imu);
	const double frame_rate = probe_frame_rate(s);

	print_speed(out, info->speed);

	if (info->claim[PROBE_STATUS] != PROBE_CLAIM_OPEN) {
		fprintf(out, BAD "Headset status: %s. So nothing is known about motion and video.\n",
		        claim_name(info->claim[PROBE_STATUS]));
	} else if (status->usable == 0) {
		fprintf(out, BAD "Headset status: %s. Turn the headset off and on, then try again.\n",
		        status->packets == 0 ? "nothing came" : "only damaged packets came");
	} else {
		fprintf(out, OK "Headset status: arriving.\n");
		if (s->imu == 0) {
			fprintf(out, BAD "Motion sensor: no readings in the status packets.\n");
		} else if (fabs(imu_rate - 2000) <= 40) {
			fprintf(out, OK "Motion sensor: %.0f readings a second, as on Linux.\n", imu_rate);
		} else {
			fprintf(out, NOTE "Motion sensor: %.0f readings a second; on Linux it is 2000.\n", imu_rate);
		}
		if (s->imu == 0) {
			fprintf(out, NOTE "Video signal: can't be told without motion readings, which carry the picture counter.\n");
		} else if (s->frames >= 2) {
			fprintf(out,
			        OK "Video signal: the headset counts pictures, about %.0f a second. Whether they can be seen, only "
			           "a person can tell.\n",
			        frame_rate);
		} else {
			fprintf(out, NOTE "Video signal: the headset's picture counter stands still, so probably no video arrives.\n");
		}
	}

	if (info->claim[PROBE_SLAM] != PROBE_CLAIM_OPEN) {
		fprintf(out, BAD "Head tracking (SLAM): %s.\n", claim_name(info->claim[PROBE_SLAM]));
	} else if (slam->packets == 0) {
		fprintf(out, NOTE "Head tracking (SLAM): silent. This is a result, not a fault: it may not run in the 1080p mode%s.\n",
		        status->usable > 0 && s->worn == 0 ? ", or only when the headset is worn, which it wasn't" : "");
	} else if (slam->usable == 0) {
		fprintf(out, BAD "Head tracking (SLAM): packets came, but none that we understand.\n");
	} else {
		fprintf(out, OK "Head tracking (SLAM): %.0f positions a second, %.0f%% of them while tracking.\n",
		        probe_clock_rate(&s->slam_clock, slam->usable), 100.0 * (double)s->slam_tracking / (double)slam->usable);
	}
}

static void
print_stream(FILE *out, const struct probe_stream_stats *st, const struct probe_end *end, uint64_t duration_ns, bool failed)
{
	fprintf(out, "%" PRIu64 " packets, %" PRIu64 " usable", st->packets, st->usable);
	if (st->packets > 0) {
		if (duration_ns > 0) {
			fprintf(out, ", %.1f a second over the run", (double)st->packets * 1e9 / (double)duration_ns);
		}
		fprintf(out, "; first after %.2f s", (double)st->first_ns / 1e9);
		if (end->reason != PROBE_END_UNKNOWN && duration_ns > st->last_ns && duration_ns - st->last_ns > 500000000) {
			fprintf(out, ", LAST ONE %.1f s BEFORE THE END", (double)(duration_ns - st->last_ns) / 1e9);
		}
	}
	fprintf(out, "%s\n", failed ? "; USB ended this stream early" : "");
}

static void
print_clock(FILE *out, const char *what, const struct probe_clock *c, uint64_t readings, uint32_t gap_us, uint32_t period_us)
{
	const double rate = probe_clock_rate(c, readings);
	const double expected = 1e6 / period_us;
	fprintf(out, "  %-22s %" PRIu64 " readings, %.1f a second on the headset's clock", what, readings, rate);
	if (rate > 0 && rate < expected * 0.999) {
		fprintf(out, " (%.1f%% fewer than %.0f)", 100 * (1 - rate / expected), expected);
	}
	fprintf(out, "\n  %-22s %" PRIu32 " longer than %.1f ms, longest step %.1f ms", "  gaps", c->gaps, gap_us / 1000.0,
	        c->longest_us / 1000.0);
	if (c->jumps > 0) {
		fprintf(out, "; the clock jumped %" PRIu32 " times", c->jumps);
	}
	fprintf(out, "\n");
}

static void
print_details(FILE *out, const struct probe_info *info, const struct probe_stats *s, const struct probe_end *end, uint64_t duration_ns)
{
	if (info->firmware_known) {
		fprintf(out, "  %-22s %08" PRIx32 "%s\n", "headset firmware", info->firmware,
		        info->firmware == 0 ? " (the headset wasn't ready yet)" : "");
	} else {
		fprintf(out, "  %-22s the headset didn't answer\n", "headset firmware");
	}
	fprintf(out, "  %-22s %s\n", "interface 7, status", claim_name(info->claim[PROBE_STATUS]));
	fprintf(out, "  %-22s %s\n", "interface 3, SLAM", claim_name(info->claim[PROBE_SLAM]));

	fprintf(out, "  %-22s ", "status packets");
	print_stream(out, &s->stream[PROBE_STATUS], end, duration_ns, end->stream_failed[PROBE_STATUS]);
	if (s->status_short > 0 || s->status_trailing > 0) {
		fprintf(out, "  %-22s %" PRIu64 " packets too short, %" PRIu64 " bytes left over after the readings\n", "  odd packets",
		        s->status_short, s->status_trailing);
	}
	if (s->stream[PROBE_STATUS].usable > 0) {
		// The meanings are the driver's own guesses (P/psvr2_protocol.h).
		fprintf(out, "  %-22s last %u; seen:", "dprx_status", s->dprx_last);
		for (int i = 0; i < 256; i++) {
			if (s->dprx_seen[i] > 0) {
				fprintf(out, " %d (%" PRIu64 "x)", i, s->dprx_seen[i]);
			}
		}
		fprintf(out, "\n  %-22s 0 = not ready, 1 = unknown, 2 = perhaps cinematic mode (the driver's guesses)\n", "");
		fprintf(out, "  %-22s sensor on in %.0f%% of the reports; eye distance dial at %u mm\n", "worn",
		        100.0 * (double)s->worn / (double)s->stream[PROBE_STATUS].usable, s->ipd_mm);
	}
	if (s->imu > 0) {
		print_clock(out, "motion sensor (IMU)", &s->imu_clock, s->imu, IMU_GAP_US, IMU_PERIOD_US);
		fprintf(out, "  %-22s %.1f m/s2 on average (9.8 when it lies still)\n", "  acceleration", s->accel_sum / (double)s->imu);
		fprintf(out, "  %-22s %s: %" PRIu64 " pictures, %.2f a second; highest line %u", "dp_frame_cnt",
		        s->frames >= 2 ? "advances" : "stands still", s->frames, probe_frame_rate(s), s->line_max);
		if (s->frame_jumps > 0) {
			fprintf(out, "; jumped %" PRIu32 " times", s->frame_jumps);
		}
		fprintf(out, "\n");
	}

	fprintf(out, "  %-22s ", "SLAM packets");
	print_stream(out, &s->stream[PROBE_SLAM], end, duration_ns, end->stream_failed[PROBE_SLAM]);
	if (s->slam_wrong_size > 0 || s->slam_wrong_header > 0 || s->slam_odd_size_field > 0) {
		fprintf(out, "  %-22s %" PRIu64 " of a wrong size, %" PRIu64 " with a wrong header, %" PRIu64 " with an odd size field\n",
		        "  odd packets", s->slam_wrong_size, s->slam_wrong_header, s->slam_odd_size_field);
	}
	if (s->stream[PROBE_SLAM].usable > 0) {
		print_clock(out, "  positions", &s->slam_clock, s->stream[PROBE_SLAM].usable, SLAM_GAP_US, SLAM_PERIOD_US);
	}
	if (s->unknown_packets > 0) {
		fprintf(out, "  %-22s %" PRIu64 " packets from other interfaces, not looked at\n", "unknown", s->unknown_packets);
	}
}

void
probe_summary_print(FILE *out, const struct probe_info *info, const struct probe_stats *s, const struct probe_end *end)
{
	uint64_t duration_ns = end->duration_ns;
	if (end->reason == PROBE_END_UNKNOWN) {
		for (int i = 0; i < PROBE_STREAMS; i++) {
			duration_ns = s->stream[i].last_ns > duration_ns ? s->stream[i].last_ns : duration_ns;
		}
	}
	fprintf(out, "PS VR2 USB probe: %.1f s, %s\n\nIN SHORT\n", (double)duration_ns / 1e9, end_name(end->reason));
	print_verdicts(out, info, s);
	fprintf(out, "\nDETAILS\n");
	print_details(out, info, s, end, duration_ns);
}
