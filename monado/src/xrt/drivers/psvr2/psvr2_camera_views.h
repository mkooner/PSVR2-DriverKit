// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Which way the headset's 640x640 pictures look, kept from one session to the next.
 *
 * It is measured from the pictures (psvr2_top_turn.h), which takes seconds of looking around, and belongs to the headset: it
 * doesn't change. Kept in the configuration folder, so all four cameras are used from a session's first pictures on. One
 * file for each headset, named after where its calibration block has the cameras.
 * @ingroup drv_psvr2
 */
#pragma once

#include "xrt/xrt_defines.h"
#include "util/u_file.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

// The header must be self-contained, so the platform check is the compiler-predefined
// _WIN32 (what xrt_config_os.h itself keys XRT_OS_WINDOWS off); the include stays inside
// the guard so the other OSes preprocess this file to exactly what it was before.
#if defined(_WIN32)
#include "xrt/xrt_windows.h" // Windows.h (MoveFileExA) + XRT_OS_WINDOWS; the tree's wrapper
// Windows' rename() refuses to replace an existing destination (MS's rename() doc:
// EACCES when the new name exists; CERT FIO10-C), but writing to a .new file and
// renaming it into place needs replace. MoveFileEx with MOVEFILE_REPLACE_EXISTING
// replaces; the ternary maps its nonzero-for-success BOOL onto rename()'s
// zero-for-success, so the save below reads the same on both platforms.
#define XRT_RENAME(from, to) ((MoveFileExA((from), (to), MOVEFILE_REPLACE_EXISTING)) ? 0 : -1)
#else
// POSIX rename() replaces the destination atomically.
#define XRT_RENAME(from, to) rename(from, to)
#endif

//! Each from its own axes to the straight ones (OpenXR camera axes).
struct psvr2_camera_views
{
	bool bottom_known[2];
	struct xrt_quat bottom[2];
	bool top_known;
	bool top_swapped; //!< the top pair's pictures come right one first
	struct xrt_quat top[2];
};

//! The headset, from its cameras' places in the head.
static inline uint64_t
psvr2_camera_views_key(const struct xrt_pose pose[4], const struct xrt_quat *straight)
{
	uint64_t key = 1469598103934665603ull;
	for (int i = 0; i < 4 * 7 + 4; i++) {
		const struct xrt_pose *p = i < 28 ? &pose[i / 7] : NULL;
		const float v[7] = {p ? p->position.x : straight->x,    p ? p->position.y : straight->y,
		                    p ? p->position.z : straight->z,    p ? p->orientation.x : straight->w,
		                    p ? p->orientation.y : 0.0f,        p ? p->orientation.z : 0.0f,
		                    p ? p->orientation.w : 0.0f};
		const int64_t q = llroundf(v[i % 7] * 1e5f); // 10 um, 0.001 degrees
		for (int b = 0; b < 8; b++) {
			key = (key ^ (uint64_t)((q >> (b * 8)) & 0xff)) * 1099511628211ull;
		}
	}
	return key;
}

//! How far apart two directions of looking are (degrees).
static inline float
psvr2_camera_views_apart(const struct xrt_quat *a, const struct xrt_quat *b)
{
	const float s = a->x * b->x + a->y * b->y + a->z * b->z + a->w * b->w < 0.0f ? -1.0f : 1.0f;
	const float dx = a->x - s * b->x, dy = a->y - s * b->y, dz = a->z - s * b->z, dw = a->w - s * b->w;
	const float half = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz + dw * dw); // of the chord; exact for small angles, unlike acos
	return 4.0f * asinf(half < 1.0f ? half : 1.0f) * 57.29578f;
}

static inline bool
psvr2_camera_views_quat_ok(const struct xrt_quat *q)
{
	const float n = q->x * q->x + q->y * q->y + q->z * q->z + q->w * q->w;
	return n > 0.999f && n < 1.001f; // false for NaN
}

static inline void
psvr2_camera_views_name(uint64_t key, char *out, size_t len)
{
	snprintf(out, len, "psvr2-camera-views-%016llx.txt", (unsigned long long)key);
}

//! False, and nothing known in @p out: no file, or not a whole and sensible one.
static inline bool
psvr2_camera_views_load(uint64_t key, struct psvr2_camera_views *out)
{
	const struct xrt_quat none = {0.0f, 0.0f, 0.0f, 1.0f};
#ifdef _MSC_VER
	*out = XRT_C11_COMPOUND(struct psvr2_camera_views){.bottom = {none, none}, .top = {none, none}};
#else
	*out = (struct psvr2_camera_views){.bottom = {none, none}, .top = {none, none}};
#endif
	char name[64];
	psvr2_camera_views_name(key, name, sizeof(name));
	FILE *f = u_file_open_file_in_config_dir(name, "r");
	if (f == NULL) {
		return false;
	}
	struct psvr2_camera_views v = *out;
	int version = 0, bottom[2] = {0, 0}, top = 0, swapped = 0;
	bool ok = fscanf(f, "views %d", &version) == 1 && version == 1;
	for (int c = 0; c < 2 && ok; c++) {
		ok = fscanf(f, " bottom %d %f %f %f %f", &bottom[c], &v.bottom[c].x, &v.bottom[c].y, &v.bottom[c].z, &v.bottom[c].w) == 5 &&
		     psvr2_camera_views_quat_ok(&v.bottom[c]) && psvr2_camera_views_apart(&v.bottom[c], &none) < 3.0f;
		v.bottom_known[c] = bottom[c] != 0;
	}
	ok = ok && fscanf(f, " top %d %d", &top, &swapped) == 2;
	for (int c = 0; c < 2 && ok; c++) {
		ok = fscanf(f, " %f %f %f %f", &v.top[c].x, &v.top[c].y, &v.top[c].z, &v.top[c].w) == 4 &&
		     psvr2_camera_views_quat_ok(&v.top[c]);
	}
	char end[8] = {0};
	ok = ok && fscanf(f, " %7s", end) == 1 && end[0] == 'e'; // written to its end
	fclose(f);
	if (!ok) {
		return false;
	}
	v.top_known = top != 0;
	v.top_swapped = swapped != 0;
	*out = v;
	return true;
}

static inline bool
psvr2_camera_views_save(uint64_t key, const struct psvr2_camera_views *v)
{
	char name[64], tmp[72], from[1024], to[1024];
	psvr2_camera_views_name(key, name, sizeof(name));
	snprintf(tmp, sizeof(tmp), "%s.new", name);
	FILE *f = u_file_open_file_in_config_dir(tmp, "w");
	if (f == NULL) {
		return false;
	}
	fprintf(f, "views 1\n");
	for (int c = 0; c < 2; c++) {
		fprintf(f, "bottom %d %.8f %.8f %.8f %.8f\n", v->bottom_known[c], v->bottom[c].x, v->bottom[c].y, v->bottom[c].z,
		        v->bottom[c].w);
	}
	fprintf(f, "top %d %d\n", v->top_known, v->top_swapped);
	for (int c = 0; c < 2; c++) {
		fprintf(f, "%.8f %.8f %.8f %.8f\n", v->top[c].x, v->top[c].y, v->top[c].z, v->top[c].w);
	}
	fprintf(f, "end\n");
	const bool written = ferror(f) == 0;
	return fclose(f) == 0 && written && u_file_get_path_in_config_dir(tmp, from, sizeof(from)) > 0 &&
	       u_file_get_path_in_config_dir(name, to, sizeof(to)) > 0 && XRT_RENAME(from, to) == 0;
}
