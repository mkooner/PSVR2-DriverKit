// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//
// Drives the driver's own hand tracking module (psvr2_hand_tracking.c) with a PSVR2_RECORD_CAMERA recording in real
// time, as the USB thread would, with a stand-in head device at identity, and queries the hands as SteamVR would
// (every 11 ms). Reports how often each hand is active and the right wrist positions.
// The cameras come from the headset's calibration block, through the driver's own parser (the controller tracker's
// camera chain, exactly what the driver gives the hand tracker), not from a separate stereo file.
// Usage: driver_ht_replay recording.pv2c ~/.config/monado/psvr2-calibration-<serial>.bin
// Also reports each hand's active share in HT_REPLAY_HANDS=<from>-<to> s (default 2-35, the hands-over-the-desk part
// of camera-20261120-105225) and in HT_REPLAY_EMPTY=<from>-<to> s (default 37-43, no hands: false detections), and
// the CPU used (cores on average over the replay).
#include "xrt/xrt_device.h"
#include "os/os_time.h"
#include "math/m_api.h"
#include "util/u_device.h"
#include "util/u_json.h"
#include "util/u_time.h"
#include "tracking/t_tracking.h"
#include "psvr2_hand_tracking.h"
#include "psvr2_interface.h"
#include "tracking/t_hand_tracking.h"
#include "psvr2.h"
#include "psvr2_constellation_tracking.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <sys/resource.h>
#else
// Windows seams for this harness (task-10). Windows has no sys/resource.h/getrusage():
// the CPU accounting below (the harness's "CPU %.2f cores on average" line) uses
// GetProcessTimes() deltas instead — the same user+system CPU seconds, in FILETIME
// 100 ns ticks. If GetProcessTimes fails, 0.0 is left (the harness then prints
// 0 CPU cores — a documented tooling difference, not a driver one; task-10-report.md).
#include <windows.h>
static void
ht_replay_cpu_seconds(double *out_sec)
{
	FILETIME created, exited, kernel, user;
	ULONGLONG u, k;
	*out_sec = 0.0;
	if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
		return;
	u = ((ULONGLONG)user.dwHighDateTime << 32) | user.dwLowDateTime;
	k = ((ULONGLONG)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime;
	*out_sec = (double)(u + k) * 1e-7;
}
#endif

//! <recording>.head.csv: a line a record, when the picture was taken and where the head was (psvr2_camera_recorder.h).
struct head_note
{
	int64_t ns;
	struct xrt_pose head;
};
static struct head_note *g_notes;
static int g_notes_n;
static int64_t g_clock; //!< recording time - replay time

static void
read_notes(const char *recording)
{
	char path[1024];
	snprintf(path, sizeof(path), "%s.head.csv", recording);
	FILE *f = fopen(path, "r");
	if (f == NULL) {
		printf("no %s: the head stays where it is\n", path);
		return;
	}
	char line[1024];
	int room = 0;
	while (fgets(line, sizeof(line), f) != NULL) {
		long long host, ns;
		struct xrt_pose p;
		if (sscanf(line, "%lld,%lld,%f,%f,%f,%f,%f,%f,%f", &host, &ns, &p.position.x, &p.position.y, &p.position.z,
		           &p.orientation.x, &p.orientation.y, &p.orientation.z, &p.orientation.w) != 9) {
			continue;
		}
		if (g_notes_n == room) {
			room = room ? room * 2 : 4096;
			g_notes = realloc(g_notes, (size_t)room * sizeof(*g_notes));
			if (g_notes == NULL) {
				abort();
			}
		}
		g_notes[g_notes_n++] = (struct head_note){ns, p};
	}
	fclose(f);
	printf("%d head poses\n", g_notes_n);
}

//! Between the two notes around it; the first or the last one outside of them.
static struct xrt_pose
head_at(int64_t ns)
{
	int lo = 0, hi = g_notes_n - 1;
	if (ns <= g_notes[lo].ns) {
		return g_notes[lo].head;
	}
	if (ns >= g_notes[hi].ns) {
		return g_notes[hi].head;
	}
	while (hi - lo > 1) {
		const int mid = (lo + hi) / 2;
		*(g_notes[mid].ns <= ns ? &lo : &hi) = mid;
	}
	const struct head_note *a = &g_notes[lo], *b = &g_notes[hi];
	const float t = b->ns > a->ns ? (float)((double)(ns - a->ns) / (double)(b->ns - a->ns)) : 0.0f;
	struct xrt_pose p;
	math_quat_slerp(&a->head.orientation, &b->head.orientation, t, &p.orientation);
	p.position.x = a->head.position.x + (b->head.position.x - a->head.position.x) * t;
	p.position.y = a->head.position.y + (b->head.position.y - a->head.position.y) * t;
	p.position.z = a->head.position.z + (b->head.position.z - a->head.position.z) * t;
	return p;
}

static xrt_result_t
head_pose(struct xrt_device *xdev, enum xrt_input_name name, int64_t at, struct xrt_space_relation *out)
{
	*out = (struct xrt_space_relation)XRT_SPACE_RELATION_ZERO;
	out->pose.orientation.w = 1;
	if (g_notes_n > 0) {
		out->pose = head_at(at + g_clock);
	}
	out->relation_flags = (enum xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	                                                       XRT_SPACE_RELATION_POSITION_VALID_BIT |
	                                                       XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
	                                                       XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
	return XRT_SUCCESS;
}

static struct t_camera_calibration g_cams[2];
static struct xrt_pose g_poses[2];
static int g_have_cams;

//! The parser hands the bottom pair here (as psvr2.c's version passes it to the hand tracker).
void
psvr2_hmd_offer_hand_tracking_cameras(struct psvr2_hmd *hmd, const struct t_camera_calibration cams[2],
                                      const struct xrt_pose poses[2])
{
	(void)hmd;
	memcpy(g_cams, cams, sizeof(g_cams));
	memcpy(g_poses, poses, sizeof(g_poses));
	g_have_cams = 1;
}

static struct t_camera_calibration g_cams_all[4];
static struct xrt_pose g_poses_all[4];
static struct xrt_quat g_straight;
static int g_have_all;

//! The parser hands all four cameras here (the UmeTrack 4-camera path; psvr2.c's
//! version also forwards them to the hand tracker via psvr2_hand_tracking_set_all_cameras).
//! Like the pair hook above, this only stores: main hands them on.
void
psvr2_hmd_offer_all_hand_tracking_cameras(struct psvr2_hmd *hmd, const struct t_camera_calibration cams[4],
                                          const struct xrt_pose poses[4], const struct xrt_quat *straight)
{
	(void)hmd;
	memcpy(g_cams_all, cams, sizeof(g_cams_all));
	memcpy(g_poses_all, poses, sizeof(g_poses_all));
	g_straight = *straight;
	g_have_all = 1;
}

//! The hand tracker asks the headset for the camera images; here the recording is the headset.
void
psvr2_camera_want(struct xrt_device *xdev, enum psvr2_camera_user user, enum psvr2_camera_want want)
{
	(void)xdev;
	(void)user;
	(void)want;
}

int
main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s recording.pv2c psvr2-calibration-<serial>.bin\n", argv[0]);
		return 1;
	}
	FILE *cf = fopen(argv[2], "rb");
	if (cf == NULL) {
		fprintf(stderr, "can't open %s\n", argv[2]);
		return 1;
	}
	static uint8_t block[1 << 20];
	const uint32_t block_size = (uint32_t)fread(block, 1, sizeof(block), cf);
	fclose(cf);
	struct psvr2_hmd *hmd = calloc(1, sizeof(*hmd));
	hmd->log_level = U_LOGGING_WARN;
	psvr2_parse_gen_calibration_block(hmd, block, block_size);
	if (!g_have_cams) {
		fprintf(stderr, "no bottom camera pair in %s\n", argv[2]);
		return 1;
	}
	struct t_camera_calibration *cams = g_cams;
	struct xrt_pose *poses = g_poses;

	struct xrt_device *head = U_DEVICE_ALLOCATE(struct xrt_device, U_DEVICE_ALLOC_TRACKING_NONE, 1, 0);
	head->get_tracked_pose = head_pose;
	struct xrt_device *ht = psvr2_hand_tracking_create(head);
	psvr2_hand_tracking_set_cameras(ht, cams, poses);
	if (g_have_all) { // UmeTrack starts with these
		psvr2_hand_tracking_set_all_cameras(ht, g_cams_all, g_poses_all, &g_straight);
	}
	read_notes(argv[1]);
	psvr2_hand_tracking_set_active(ht, true);

	FILE *in = fopen(argv[1], "rb");
	char magic[8];
	if (fread(magic, 1, 8, in) != 8 || memcmp(magic, "PV2C", 4)) {
		fprintf(stderr, "not a PSVR2_RECORD_CAMERA file\n");
		return 1;
	}
	// Mercury loads on the worker when the first frame is offered; give it the first frame until it runs.
	static uint8_t buf[1040640];
	int64_t first_rec = 0, start = 0, next_query = 0;
	int queries = 0, act[2] = {0, 0}, pushed = 0;
	double h_lo = 2, h_hi = 35, e_lo = 37, e_hi = 43;
	if (getenv("HT_REPLAY_HANDS"))
		sscanf(getenv("HT_REPLAY_HANDS"), "%lf-%lf", &h_lo, &h_hi);
	if (getenv("HT_REPLAY_EMPTY"))
		sscanf(getenv("HT_REPLAY_EMPTY"), "%lf-%lf", &e_lo, &e_hi);
	int q_hands = 0, q_empty = 0, act_hands[2] = {0, 0}, act_empty[2] = {0, 0};
	double gap_start[2] = {-1, -1}, last_active[2] = {-1, -1}, gap_time[2][5] = {{0}};
	int gap_count[2][5] = {{0}}, held_hands[2][2] = {{0}};
#ifdef _WIN32
	double cpu_start = 0.0;
	ht_replay_cpu_seconds(&cpu_start);
#else
	struct rusage ru0;
	getrusage(RUSAGE_SELF, &ru0);
#endif
	double sx = 0, sy = 0, sz = 0;
	// HT_REPLAY_JOINTS=<file.csv>: every hand query: t_s,hand,active, then per joint (OpenXR order 0-25)
	// px,py,pz,qx,qy,qz,qw,radius in the head frame (the stand-in head is at identity).
	FILE *joints_csv = getenv("HT_REPLAY_JOINTS") ? fopen(getenv("HT_REPLAY_JOINTS"), "w") : NULL;
	// HT_REPLAY_GESTURES=<file.csv>: every hand query, the driver's gesture measurements
	// (psvr2_hand_tracking_get_gestures; needs MERCURY_MEDIAPIPE=1 MERCURY_MEDIAPIPE_GESTURES=1):
	// t_s,hand,have,valid,frame_ns,confidence,pinch_norm,extended_mask,category,category_score
	FILE *gestures_csv = getenv("HT_REPLAY_GESTURES") ? fopen(getenv("HT_REPLAY_GESTURES"), "w") : NULL;
	if (gestures_csv != NULL)
		fprintf(gestures_csv, "t,hand,have,valid,frame_ns,confidence,pinch_norm,extended_mask,category,score\n");
	// HT_REPLAY_QUERY_MS=<ms>: how often the hands are asked for (default 11, SteamVR's frame; the SteamVR plugin's
	// pose thread asks every 1 ms).
	const int64_t query_ns = (int64_t)((getenv("HT_REPLAY_QUERY_MS") ? atof(getenv("HT_REPLAY_QUERY_MS")) : 11.0) * 1e6);
	for (;;) {
		uint64_t ns;
		uint32_t len, dropped;
		if (fread(&ns, 8, 1, in) != 1 || fread(&len, 4, 1, in) != 1 || fread(&dropped, 4, 1, in) != 1 ||
		    len > sizeof(buf) || fread(buf, 1, len, in) != len)
			break;
		if (!first_rec) {
			first_rec = (int64_t)ns;
			// Wait for Mercury to start (the worker starts it on set_cameras).
			for (int w = 0; w < 300; w++) {
				struct xrt_hand_joint_set s;
				int64_t t;
				xrt_device_get_hand_tracking(ht, XRT_INPUT_HT_UNOBSTRUCTED_RIGHT, os_monotonic_get_ns(), &s, &t);
#ifdef _WIN32
				os_nanosleep(20 * 1000 * 1000LL); // 20 ms; no nanosleep/timespec in the MSVC CRT — Monado's portable sleep (os/os_time.h), same wait
#else
				struct timespec d = {0, 20 * 1000 * 1000};
				nanosleep(&d, NULL);
#endif
			}
			start = os_monotonic_get_ns();
			next_query = start;
			g_clock = first_rec - start;
			// Frames are offered with this replay's clock: recording time = replay time + this offset.
			printf("REPLAY_CLOCK_OFFSET_NS %lld\n", (long long)(first_rec - start));
			fflush(stdout);
		}
		int64_t due = start + ((int64_t)ns - first_rec);
		// Query hands every 11 ms (90 Hz) until this frame is due, then offer it.
		for (;;) {
			int64_t now = os_monotonic_get_ns();
			if (now >= next_query) {
				for (int h = 0; h < 2; h++) {
					struct xrt_hand_joint_set s;
					int64_t t;
					xrt_device_get_hand_tracking(ht,
					                             h ? XRT_INPUT_HT_UNOBSTRUCTED_RIGHT
					                               : XRT_INPUT_HT_UNOBSTRUCTED_LEFT,
					                             now, &s, &t);
					const double ts = (now - start) / 1e9;
					if (gestures_csv != NULL) {
						struct t_hand_gestures g;
						const bool have = psvr2_hand_tracking_get_gestures(ht, h, &g);
						fprintf(gestures_csv, "%.4f,%d,%d,%d,%lld,%.3f,%.4f,%u,%d,%.3f\n", ts, h, have ? 1 : 0,
						        g.valid ? 1 : 0, (long long)g.timestamp_ns, g.confidence,
						        g.pinch_distance_normalized, (unsigned)g.extended_mask, (int)g.category,
						        g.category_score);
					}
					if (joints_csv != NULL) {
						fprintf(joints_csv, "%.4f,%d,%d", ts, h, s.is_active ? 1 : 0);
						for (int jn = 0; jn < XRT_HAND_JOINT_COUNT; jn++) {
							struct xrt_pose p = {XRT_QUAT_IDENTITY, XRT_VEC3_ZERO};
							float r = 0.0f;
							if (s.is_active) {
								math_pose_transform(&s.hand_pose.pose,
								                    &s.values.hand_joint_set_default[jn].relation.pose, &p);
								r = s.values.hand_joint_set_default[jn].radius;
							}
							fprintf(joints_csv, ",%.5f,%.5f,%.5f,%.6f,%.6f,%.6f,%.6f,%.4f", p.position.x,
							        p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z,
							        p.orientation.w, r);
						}
						fputc('\n', joints_csv);
					}
					if (s.is_active && ts >= h_lo && ts <= h_hi)
						act_hands[h]++;
					// Gaps while hands are in view: how much lost time comes from short dropouts, and what holding
					// the last pose for 0.15 / 0.3 s after a loss would give.
					if (ts >= h_lo && ts <= h_hi) {
						if (s.is_active) {
							if (gap_start[h] >= 0) {
								const double g = ts - gap_start[h];
								const int b = g < 0.1 ? 0 : g < 0.25 ? 1 : g < 0.5 ? 2 : g < 1.0 ? 3 : 4;
								gap_time[h][b] += g;
								if (g >= 1.0 && getenv("HT_REPLAY_GAPS"))
									printf("GAP %s hand lost %.2f-%.2f s (%.2f s)\n", h ? "right" : "left",
									       gap_start[h], ts, g);
								gap_count[h][b]++;
								gap_start[h] = -1;
							}
							last_active[h] = ts;
						} else if (gap_start[h] < 0 && last_active[h] >= 0) {
							gap_start[h] = ts;
						}
						for (int k = 0; k < 2; k++) {
							const double hold = k ? 0.3 : 0.15;
							if (s.is_active || (last_active[h] >= 0 && ts - last_active[h] <= hold))
								held_hands[h][k]++;
						}
					}
					if (s.is_active && ts >= e_lo && ts <= e_hi)
						act_empty[h]++;
					if (s.is_active) {
						act[h]++;
						if (h == 1) {
							struct xrt_pose w;
							math_pose_transform(
							    &s.hand_pose.pose,
							    &s.values.hand_joint_set_default[XRT_HAND_JOINT_WRIST].relation.pose,
							    &w);
							sx += w.position.x;
							sy += w.position.y;
							sz += w.position.z;
						}
					}
				}
				queries++;
				{
					const double ts = (now - start) / 1e9;
					q_hands += ts >= h_lo && ts <= h_hi;
					q_empty += ts >= e_lo && ts <= e_hi;
				}
				next_query += query_ns;
			}
			if (now >= due)
				break;
#ifdef _WIN32
			os_nanosleep(500 * 1000LL); // 500 µs pacing wait; see the 20 ms site above
#else
			struct timespec d = {0, 500 * 1000};
			nanosleep(&d, NULL);
#endif
		}
		// As the headset's driver does: with the time the picture was taken.
		psvr2_hand_tracking_push_transfer(ht, buf, len, pushed < g_notes_n ? g_notes[pushed].ns - g_clock : os_monotonic_get_ns());
		pushed++;
	}
	static const char *const bucket[5] = {"<0.1 s", "0.1-0.25 s", "0.25-0.5 s", "0.5-1 s", ">1 s"};
	for (int h = 0; h < 2; h++) {
		printf("%s hand gaps in view (count, lost s):", h ? "right" : "left");
		for (int b = 0; b < 5; b++)
			printf(" %s %d/%.1f", bucket[b], gap_count[h][b], gap_time[h][b]);
		printf("; with a hold of 0.15 s %.0f%%, 0.3 s %.0f%%\n", q_hands ? 100.0 * held_hands[h][0] / q_hands : 0,
		       q_hands ? 100.0 * held_hands[h][1] / q_hands : 0);
	}
	printf("%d frames offered over %.1f s, %d queries: left active %.0f%%, right active %.0f%%",
	       pushed, (os_monotonic_get_ns() - start) / 1e9, queries, 100.0 * act[0] / queries,
	       100.0 * act[1] / queries);
	if (act[1])
		printf("; right wrist mean (head frame) %.3f %.3f %.3f m", sx / act[1], sy / act[1], sz / act[1]);
	printf("\n");
#ifdef _WIN32
	double cpu_end = 0.0;
	ht_replay_cpu_seconds(&cpu_end);
	const double cpu = cpu_end - cpu_start;
#else
	struct rusage ru1;
	getrusage(RUSAGE_SELF, &ru1);
	const double cpu = (ru1.ru_utime.tv_sec - ru0.ru_utime.tv_sec) + (ru1.ru_utime.tv_usec - ru0.ru_utime.tv_usec) / 1e6 +
	                   (ru1.ru_stime.tv_sec - ru0.ru_stime.tv_sec) + (ru1.ru_stime.tv_usec - ru0.ru_stime.tv_usec) / 1e6;
#endif
	printf("hands in view %.0f-%.0f s: left %.0f%%, right %.0f%%; no hands %.0f-%.0f s: false left %.0f%%, right %.0f%%; "
	       "CPU %.2f cores on average\n",
	       h_lo, h_hi, q_hands ? 100.0 * act_hands[0] / q_hands : 0, q_hands ? 100.0 * act_hands[1] / q_hands : 0, e_lo,
	       e_hi, q_empty ? 100.0 * act_empty[0] / q_empty : 0, q_empty ? 100.0 * act_empty[1] / q_empty : 0,
	       cpu / ((os_monotonic_get_ns() - start) / 1e9));
	xrt_device_destroy(&ht);
	if (joints_csv != NULL)
		fclose(joints_csv);
	if (gestures_csv != NULL)
		fclose(gestures_csv);
	return 0;
}
