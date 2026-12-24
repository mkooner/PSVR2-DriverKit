// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Listing a directory's names as <dirent.h> does, for MSVC (see xrt_msvc_compat_windows.h).
 */
#pragma once

#include "xrt/xrt_windows.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

struct dirent
{
	char d_name[MAX_PATH];
};

typedef struct
{
	HANDLE find;
	WIN32_FIND_DATAA data;
	BOOL have; //!< data holds an entry not returned yet
	struct dirent entry;
} DIR;

static __inline DIR *
opendir(const char *path)
{
	char pattern[MAX_PATH];
	const int n = snprintf(pattern, sizeof(pattern), "%s/*", path);
	if (n < 0 || n >= (int)sizeof(pattern)) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	DIR *d = (DIR *)calloc(1, sizeof(*d));
	if (d == NULL) {
		return NULL;
	}
	d->find = FindFirstFileA(pattern, &d->data);
	if (d->find == INVALID_HANDLE_VALUE) {
		free(d);
		errno = ENOENT;
		return NULL;
	}
	d->have = TRUE;
	return d;
}

static __inline struct dirent *
readdir(DIR *d)
{
	if (!d->have) {
		return NULL;
	}
	snprintf(d->entry.d_name, sizeof(d->entry.d_name), "%s", d->data.cFileName);
	d->have = FindNextFileA(d->find, &d->data);
	return &d->entry;
}

static __inline int
closedir(DIR *d)
{
	FindClose(d->find);
	free(d);
	return 0;
}
