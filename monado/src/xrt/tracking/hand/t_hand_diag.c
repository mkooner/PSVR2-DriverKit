// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Hand tracking diagnostics (see t_hand_diag.h): a lock-free ring filled by the tracking threads, a writer
 *         thread that keeps the last 15 s, spots failures and saves the time around them.
 * @ingroup aux_tracking
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "t_hand_diag.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
	// Windows CRT: directory creation is _mkdir (no mode argument), declared in <direct.h>.
	#include <direct.h>
#endif

#define RING_SIZE 16384u // records; ~300 a second are made, the writer empties it every 50 ms
#define HIST_SIZE 16384u // the writer's last 15 s or more
#define BEFORE_NS (10 * 1000000000LL)
#define AFTER_NS (5 * 1000000000LL)
#define KEEP_NS (15 * 1000000000LL)
#define POLL_NS (50 * 1000000LL)
#define MAX_FILES 60

//! A wrist step this large between two results less than STEP_NS apart is a jump (6 cm at 60 Hz is 3.6 m/s).
#define JUMP_M 0.06f
#define TURN_DEG 35.0f
#define STEP_NS (100 * 1000000LL)
//! Loss counts after this many found frames in a row (no file per flicker); found again after this many lost.
#define FOUND_FRAMES_FOR_LOSS 30
#define LOST_FRAMES_FOR_FOUND 6

struct slot
{
	_Atomic uint64_t seq; //!< index + 1 once written; 0 while being written
	struct t_hand_diag_rec rec;
};

static struct slot g_ring[RING_SIZE];
static _Atomic uint64_t g_head = 0;
static int g_on = -1; // -1 not read yet
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_t g_thread;
static _Atomic int g_running = 0;
static _Atomic int g_started = 0;

static int64_t
now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

bool
t_hand_diag_on(void)
{
	int on = __atomic_load_n(&g_on, __ATOMIC_RELAXED);
	if (on < 0) {
		const char *e = getenv("PSVR2_HT_DIAG");
		on = e != NULL && strcmp(e, "1") == 0;
		__atomic_store_n(&g_on, on, __ATOMIC_RELAXED);
	}
	return on != 0;
}

/*
 * The writer.
 */

struct writer
{
	struct t_hand_diag_rec hist[HIST_SIZE];
	uint64_t hist_n; //!< records ever kept (the newest is hist[(hist_n - 1) % HIST_SIZE])
	uint64_t tail;   //!< the next ring index to read
	uint64_t lost;   //!< records the writer missed (the ring wrapped first)
	// Failure watch, per hand.
	bool have_result[2];
	struct t_hand_diag_rec last_result[2];
	bool found[2];
	int found_run[2], lost_run[2];
	struct t_hand_diag_rec shown[2][2]; //!< the last two SHOWN records per hand
	int shown_n[2];
	// The window being collected (0: none).
	int64_t trigger_ns;
	char reason[48];
	int64_t quiet_until_ns; //!< no new window before this (the last one's end)
	int files;
	char dir[512];
	char request[512];
	FILE *all; //!< PSVR2_HT_DIAG_ALL=1: every record, as it comes (for whole-session measurements)
	int64_t all_t0;
};

static void
mkdirs(const char *path)
{
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s", path);
	for (char *p = tmp + 1; *p != '\0'; p++) {
		if (*p == '/') {
			*p = '\0';
#ifdef _WIN32
			_mkdir(tmp); // Windows CRT: no mode argument
#else
			mkdir(tmp, 0755);
#endif
			*p = '/';
		}
	}
#ifdef _WIN32
	_mkdir(tmp); // Windows CRT: no mode argument
#else
	mkdir(tmp, 0755);
#endif
}

static const char *
kind_name(uint8_t k)
{
	switch (k) {
	case T_HAND_DIAG_CAPTURE: return "capture";
	case T_HAND_DIAG_FRAME: return "frame";
	case T_HAND_DIAG_RESULT: return "result";
	case T_HAND_DIAG_EVENT: return "event";
	case T_HAND_DIAG_SHOWN: return "shown";
	case T_HAND_DIAG_MARKS: return "marks";
	case T_HAND_DIAG_PINCH: return "pinch";
	case T_HAND_DIAG_RULES: return "rules";
	default: return "?";
	}
}

static void
header(FILE *f, const char *reason, int64_t trigger, uint64_t lost);
static void
row(FILE *f, const struct t_hand_diag_rec *r, int64_t trigger);

//! Writes the kept records recorded in [from, to] to a new file named after @p reason.
static void
save(struct writer *w, int64_t trigger, int64_t from, int64_t to, const char *reason)
{
	if (w->files >= MAX_FILES) {
		return;
	}
	char stamp[32];
	const time_t t = time(NULL);
	struct tm tm;
#ifdef _WIN32
	// Windows CRT: localtime_s (result first, arguments swapped); the return value is
	// ignored here exactly as the POSIX call below is (pre-existing behavior).
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
	char path[700];
	snprintf(path, sizeof(path), "%s/hand-diag-%s-%s.csv", w->dir, stamp, reason);
	mkdirs(w->dir);
	FILE *f = fopen(path, "w");
	if (f == NULL) {
		fprintf(stderr, "PSVR2 hand diagnostics: can't write %s (%s)\n", path, strerror(errno));
		return;
	}
	w->files++;
	header(f, reason, trigger, w->lost);
	const uint64_t n = w->hist_n < HIST_SIZE ? w->hist_n : HIST_SIZE;
	for (uint64_t i = w->hist_n - n; i < w->hist_n; i++) {
		const struct t_hand_diag_rec *r = &w->hist[i % HIST_SIZE];
		if (r->now_ns >= from && r->now_ns <= to) {
			row(f, r, trigger);
		}
	}
	fclose(f);
	fprintf(stderr, "PSVR2 hand diagnostics: saved %s\n", path);
}

static void
header(FILE *f, const char *reason, int64_t trigger, uint64_t lost)
{
	fprintf(f, "# PSVR2 hand tracking diagnostics (PSVR2_HT_DIAG=1): %s\n", reason);
	fprintf(f, "# reference at CLOCK_MONOTONIC %lld ns; t_ms and frame_ms are relative to it; records missed so far: %llu\n",
	        (long long)trigger, (unsigned long long)lost);
	fprintf(f, "# capture: frame_ms = USB arrival, aux = the headset's exposure stamp (raw 32-bit us * 1000), flags 1 = "
	           "taken (0 = dropped, worker busy)\n");
	fprintf(f, "# frame (Mercury, before filters): flags 1 found, 2 view 0 marks, 4 view 1 marks; a = wrist, b = index "
	           "tip, c = index knuckle in camera 0 (m); f0/f1 MediaPipe presence per view (-1 none), f2 reprojection error, f3 frame ms; "
	           "code = Mercury's note (4 chars)\n");
	fprintf(f, "# result (published, after filter and glide): flags 1 filter gate fired (previous pose returned), 2 "
	           "older than the stored result, 4 held (hand lost); a = wrist, b = index tip, c = index knuckle in the room (m), q = wrist "
	           "orientation; f0 age ms at publication; aux = query time (ms, relative)\n");
	fprintf(f, "# event: code 1 = MediaPipe view rejected (not on the track's hand)\n");
	fprintf(f, "# marks: MediaPipe's raw landmarks in camera <view> as unit directions: a wrist, b index tip, c index "
	           "knuckle, qx/qy/qz little-finger knuckle; f0 presence, f1 1 = view in the fit\n");
	fprintf(f, "# shown: the pose a query returned (what SteamVR draws), every 11 ms per hand at most; fields as result, "
	           "frame_ms = the result shown, aux = query time\n");
	fprintf(f, "t_ms,kind,hand,view,flags,code,frame_ms,aux,ax,ay,az,bx,by,bz,cx,cy,cz,qx,qy,qz,qw,f0,f1,f2,f3\n");
}

static void
row(FILE *f, const struct t_hand_diag_rec *r, int64_t trigger)
{
	char code[8] = {0};
	if (r->kind == T_HAND_DIAG_FRAME) {
		memcpy(code, &r->code, 4);
		for (int k = 0; k < 4; k++) {
			code[k] = (code[k] == ',' || code[k] == '\n') ? '_' : code[k];
		}
	} else {
		snprintf(code, sizeof(code), "%d", r->code);
	}
	const double aux = (r->kind == T_HAND_DIAG_RESULT || r->kind == T_HAND_DIAG_SHOWN) ? (double)(r->aux_ns - trigger) / 1e6
	                                                                                  : (double)r->aux_ns;
	fprintf(f,
	        "%.3f,%s,%d,%d,%u,%s,%.3f,%.3f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.5f,%.3f,%.3f,%.3f,"
	        "%.3f\n",
	        (double)(r->now_ns - trigger) / 1e6, kind_name(r->kind), r->hand, r->view, r->flags, code,
	        (double)(r->frame_ns - trigger) / 1e6, aux, r->a[0], r->a[1], r->a[2], r->b[0], r->b[1], r->b[2], r->c[0],
	        r->c[1], r->c[2], r->q[0], r->q[1], r->q[2], r->q[3], r->f[0], r->f[1], r->f[2], r->f[3]);
}

static void
trigger(struct writer *w, int64_t at, const char *reason, int hand)
{
	if (w->trigger_ns != 0 || at < w->quiet_until_ns || w->files >= MAX_FILES) {
		return; // one window at a time; a failure inside it is in its file anyway
	}
	w->trigger_ns = at;
	snprintf(w->reason, sizeof(w->reason), "%s-%s", reason, hand == 0 ? "left" : hand == 1 ? "right" : "both");
}

static float
turn_deg(const float a[4], const float b[4])
{
	const float d = fabsf(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
	return 2.0f * acosf(fminf(d, 1.0f)) * 57.29578f;
}

//! Watches one kept record for failures.
static void
watch(struct writer *w, const struct t_hand_diag_rec *r)
{
	if (r->hand < 0 || r->hand > 1) {
		return;
	}
	const int h = r->hand;
	// A held hand or an older result ignored carries no new pose (the latter none at all): not a step.
	if (r->kind == T_HAND_DIAG_RESULT && (r->flags & (T_HAND_DIAG_RESULT_HELD | T_HAND_DIAG_RESULT_OLDER)) == 0) {
		if (w->have_result[h]) {
			const struct t_hand_diag_rec *p = &w->last_result[h];
			const int64_t dt = r->frame_ns - p->frame_ns;
			const float dx = r->a[0] - p->a[0], dy = r->a[1] - p->a[1], dz = r->a[2] - p->a[2];
			const float d = sqrtf(dx * dx + dy * dy + dz * dz);
			if (dt > 0 && dt < STEP_NS) {
				if (d > JUMP_M) {
					trigger(w, r->now_ns, "jump", h);
				} else if (turn_deg(r->q, p->q) > TURN_DEG) {
					trigger(w, r->now_ns, "turn", h);
				}
			}
		}
		w->last_result[h] = *r;
		w->have_result[h] = true;
	} else if (r->kind == T_HAND_DIAG_SHOWN && (r->flags & T_HAND_DIAG_RESULT_HELD) == 0) {
		// A kink in what's drawn (a detour A -> B -> C over 3 mm or 4 deg longer than A -> C): a twitch the user sees.
		if (w->shown_n[h] >= 2 && r->now_ns - w->shown[h][0].now_ns < 40 * 1000000LL) {
			const struct t_hand_diag_rec *a = &w->shown[h][0], *b = &w->shown[h][1];
			float detour = 0.0f;
			for (int k = 0; k < 2; k++) {
				const float *pa = k == 0 ? a->a : a->b, *pb = k == 0 ? b->a : b->b, *pc = k == 0 ? r->a : r->b;
				const float ab = sqrtf((pb[0] - pa[0]) * (pb[0] - pa[0]) + (pb[1] - pa[1]) * (pb[1] - pa[1]) +
				                       (pb[2] - pa[2]) * (pb[2] - pa[2]));
				const float bc = sqrtf((pc[0] - pb[0]) * (pc[0] - pb[0]) + (pc[1] - pb[1]) * (pc[1] - pb[1]) +
				                       (pc[2] - pb[2]) * (pc[2] - pb[2]));
				const float ac = sqrtf((pc[0] - pa[0]) * (pc[0] - pa[0]) + (pc[1] - pa[1]) * (pc[1] - pa[1]) +
				                       (pc[2] - pa[2]) * (pc[2] - pa[2]));
				detour = fmaxf(detour, ab + bc - ac);
			}
			const float rot = turn_deg(a->q, b->q) + turn_deg(b->q, r->q) - turn_deg(a->q, r->q);
			if (detour > 0.003f || rot > 4.0f) {
				trigger(w, r->now_ns, "twitch", h);
			}
		}
		w->shown[h][0] = w->shown[h][1];
		w->shown[h][1] = *r;
		w->shown_n[h] = w->shown_n[h] < 2 ? w->shown_n[h] + 1 : 2;
	} else if (r->kind == T_HAND_DIAG_FRAME) {
		const bool found = (r->flags & T_HAND_DIAG_FRAME_FOUND) != 0;
		if (found) {
			w->found_run[h]++;
			if (!w->found[h] && w->lost_run[h] >= LOST_FRAMES_FOR_FOUND) {
				trigger(w, r->now_ns, "found-again", h);
			}
			w->lost_run[h] = 0;
		} else {
			w->lost_run[h]++;
			if (w->found[h] && w->found_run[h] >= FOUND_FRAMES_FOR_LOSS) {
				trigger(w, r->now_ns, "lost", h);
			}
			w->found_run[h] = 0;
			w->have_result[h] = false; // a jump across a loss isn't a jump
		}
		w->found[h] = found;
	}
}

static void
drain(struct writer *w)
{
	const uint64_t head = atomic_load_explicit(&g_head, memory_order_acquire);
	if (head - w->tail > RING_SIZE) {
		w->lost += head - w->tail - RING_SIZE;
		w->tail = head - RING_SIZE;
	}
	while (w->tail < head) {
		struct slot *s = &g_ring[w->tail % RING_SIZE];
		const uint64_t want = w->tail + 1;
		const uint64_t s1 = atomic_load_explicit(&s->seq, memory_order_acquire);
		if (s1 == 0 || s1 < want) {
			break; // still being written: next time
		}
		struct t_hand_diag_rec rec = s->rec;
		atomic_thread_fence(memory_order_acquire);
		const uint64_t s2 = atomic_load_explicit(&s->seq, memory_order_relaxed);
		if (s1 != want || s2 != want) { // overwritten by a later record (the ring wrapped)
			w->lost++;
			w->tail++;
			continue;
		}
		w->hist[w->hist_n % HIST_SIZE] = rec;
		w->hist_n++;
		if (w->all != NULL) {
			row(w->all, &rec, w->all_t0);
		}
		w->tail++;
		watch(w, &rec);
	}
}

static void *
writer_main(void *arg)
{
	struct writer *w = (struct writer *)arg;
	while (atomic_load(&g_running)) {
		const struct timespec nap = {0, POLL_NS};
		nanosleep(&nap, NULL);
		drain(w);
		const int64_t now = now_ns();
		if (w->trigger_ns != 0 && now >= w->trigger_ns + AFTER_NS) {
			save(w, w->trigger_ns, w->trigger_ns - BEFORE_NS, w->trigger_ns + AFTER_NS, w->reason);
			w->quiet_until_ns = w->trigger_ns + AFTER_NS;
			w->trigger_ns = 0;
		}
		if (w->request[0] != '\0' && access(w->request, F_OK) == 0) {
			unlink(w->request);
			save(w, now, now - BEFORE_NS, now, "request");
		}
	}
	drain(w);
	if (w->trigger_ns != 0) {
		save(w, w->trigger_ns, w->trigger_ns - BEFORE_NS, w->trigger_ns + AFTER_NS, w->reason);
	}
	if (w->all != NULL) {
		fprintf(w->all, "# end; records missed: %llu\n", (unsigned long long)w->lost);
		fclose(w->all);
	}
	return NULL;
}

static void
start_once(void)
{
	struct writer *w = (struct writer *)calloc(1, sizeof(*w));
	if (w == NULL) {
		return;
	}
	const char *dir = getenv("PSVR2_HT_DIAG_DIR");
	const char *home = getenv("HOME");
	if (dir != NULL && dir[0] != '\0') {
		snprintf(w->dir, sizeof(w->dir), "%s", dir);
	} else {
		snprintf(w->dir, sizeof(w->dir), "%s/.local/share/PSVR2-DriverKit/kit/logs", home != NULL ? home : "/tmp");
	}
	const char *all = getenv("PSVR2_HT_DIAG_ALL");
	if (all != NULL && strcmp(all, "1") == 0) {
		char stamp[32], path[700];
		const time_t t = time(NULL);
		struct tm tm;
#ifdef _WIN32
		// Windows CRT: localtime_s (result first, arguments swapped); the return value is
		// ignored here exactly as the POSIX call below is (pre-existing behavior).
		localtime_s(&tm, &t);
#else
		localtime_r(&t, &tm);
#endif
		strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
		snprintf(path, sizeof(path), "%s/hand-diag-%s-all.csv", w->dir, stamp);
		mkdirs(w->dir);
		w->all = fopen(path, "w");
		w->all_t0 = now_ns();
		if (w->all != NULL) {
			header(w->all, "every record (PSVR2_HT_DIAG_ALL=1)", w->all_t0, 0);
			fprintf(stderr, "PSVR2 hand diagnostics: every record to %s\n", path);
		}
	}
	const char *run = getenv("XDG_RUNTIME_DIR");
	if (run != NULL && run[0] != '\0') {
		snprintf(w->request, sizeof(w->request), "%s/psvr2-ht-diag-dump", run);
	}
	atomic_store(&g_running, 1);
	if (pthread_create(&g_thread, NULL, writer_main, w) != 0) {
		atomic_store(&g_running, 0);
		return;
	}
#ifndef __APPLE__ // there a thread can only name itself
	pthread_setname_np(g_thread, "hand diag");
#endif
	atomic_store(&g_started, 1);
	fprintf(stderr, "PSVR2 hand diagnostics on (PSVR2_HT_DIAG=1): failures saved to %s%s%s\n", w->dir,
	        w->request[0] != '\0' ? "; touch " : "", w->request);
}

void
t_hand_diag_put(const struct t_hand_diag_rec *r)
{
	if (!t_hand_diag_on()) {
		return;
	}
	pthread_once(&g_once, start_once);
	const uint64_t i = atomic_fetch_add_explicit(&g_head, 1, memory_order_relaxed);
	struct slot *s = &g_ring[i % RING_SIZE];
	atomic_store_explicit(&s->seq, 0, memory_order_relaxed);
	atomic_thread_fence(memory_order_release);
	s->rec = *r;
	s->rec.now_ns = now_ns();
	atomic_store_explicit(&s->seq, i + 1, memory_order_release);
}

void
t_hand_diag_stop(void)
{
	if (!atomic_load(&g_started)) {
		return;
	}
	atomic_store(&g_running, 0);
	pthread_join(g_thread, NULL);
	atomic_store(&g_started, 0);
}
