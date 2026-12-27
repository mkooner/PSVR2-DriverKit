// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The size of the hands UmeTrack has learned, kept for the next start.
 * @ingroup drv_psvr2
 */
#pragma once

#include "util/u_file.h"
#include "os/os_rename.h"

#include <stdbool.h>
#include <stdio.h>

#define PSVR2_HAND_SIZE_FILE "psvr2-hand-size.txt"

static inline bool
psvr2_hand_size_ok(float size)
{
	return size > 0.7f && size < 1.4f;
}

//! The size over the generic hand's, 0: none kept.
static inline float
psvr2_hand_size_load(void)
{
	FILE *f = u_file_open_file_in_config_dir(PSVR2_HAND_SIZE_FILE, "r");
	if (f == NULL) {
		return 0.0f;
	}
	int version = 0;
	float size = 0.0f;
	const bool ok = fscanf(f, "size %d %f", &version, &size) == 2 && version == 1 && psvr2_hand_size_ok(size);
	fclose(f);
	return ok ? size : 0.0f;
}

static inline bool
psvr2_hand_size_save(float size)
{
	char from[1024], to[1024];
	FILE *f = u_file_open_file_in_config_dir(PSVR2_HAND_SIZE_FILE ".new", "w");
	if (f == NULL) {
		return false;
	}
	fprintf(f, "size 1 %.4f\n", size);
	const bool written = ferror(f) == 0;
	return fclose(f) == 0 && written && u_file_get_path_in_config_dir(PSVR2_HAND_SIZE_FILE ".new", from, sizeof(from)) > 0 &&
	       u_file_get_path_in_config_dir(PSVR2_HAND_SIZE_FILE, to, sizeof(to)) > 0 && XRT_RENAME(from, to) == 0;
}
