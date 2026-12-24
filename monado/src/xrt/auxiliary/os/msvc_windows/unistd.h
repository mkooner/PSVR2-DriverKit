// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The part of <unistd.h> and friends this tree uses, for MSVC (see xrt_msvc_compat_windows.h).
 *
 * access, close, getpid and unlink come from the CRT headers below. As with MinGW, there is no /tmp: a path starting
 * with it is \tmp on the current drive.
 */
#pragma once

#include "xrt/xrt_windows.h"

#include <direct.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <share.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifndef R_OK
#define F_OK 0
#define W_OK 2
#define R_OK 4
#endif

#ifndef S_ISDIR
#define S_ISDIR(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#endif

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1

//! CLOCK_MONOTONIC is os_monotonic_get_ns's clock, calculated the same way: their times are compared.
static __inline int
clock_gettime(int clock, struct timespec *ts)
{
	if (clock == CLOCK_REALTIME) {
		return timespec_get(ts, TIME_UTC) == TIME_UTC ? 0 : -1;
	}
	LARGE_INTEGER count, freq;
	QueryPerformanceCounter(&count);
	QueryPerformanceFrequency(&freq);
	const long long ns = count.QuadPart * (1000000000LL / freq.QuadPart);
	ts->tv_sec = (time_t)(ns / 1000000000LL);
	ts->tv_nsec = (long)(ns % 1000000000LL);
	return 0;
}

//! Whole milliseconds, rounded up: never shorter than asked.
static __inline int
nanosleep(const struct timespec *wanted, struct timespec *left)
{
	(void)left;
	Sleep((DWORD)(wanted->tv_sec * 1000 + (wanted->tv_nsec + 999999) / 1000000));
	return 0;
}

static __inline int
usleep(unsigned int us)
{
	Sleep((us + 999) / 1000);
	return 0;
}

//! Fills in the template's trailing XXXXXX and opens the new file; _mktemp_s only offers 26 names per process.
static __inline int
mkstemp(char *name)
{
	const size_t length = strlen(name);
	if (length < 6 || strcmp(name + length - 6, "XXXXXX") != 0) {
		errno = EINVAL;
		return -1;
	}
	char *x = name + length - 6;
	for (unsigned int i = 0; i < 1000; i++) {
		LARGE_INTEGER count;
		QueryPerformanceCounter(&count);
		unsigned int bits = (unsigned int)count.QuadPart * 2654435761u ^ GetCurrentProcessId() * 40503u ^ i;
		for (int c = 0; c < 6; c++, bits >>= 5) {
			x[c] = "abcdefghijklmnopqrstuvwxyz012345"[bits & 31];
		}
		int fd = -1;
		const errno_t e = _sopen_s(&fd, name, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY, _SH_DENYNO,
		                           _S_IREAD | _S_IWRITE);
		if (e == 0) {
			return fd;
		}
		if (e != EEXIST) {
			break;
		}
	}
	return -1;
}

static __inline char *
mkdtemp(char *name)
{
	const size_t length = strlen(name);
	if (length < 6 || strcmp(name + length - 6, "XXXXXX") != 0) {
		errno = EINVAL;
		return NULL;
	}
	char *x = name + length - 6;
	for (unsigned int i = 0; i < 1000; i++) {
		LARGE_INTEGER count;
		QueryPerformanceCounter(&count);
		unsigned int bits = (unsigned int)count.QuadPart * 2654435761u ^ GetCurrentProcessId() * 40503u ^ i;
		for (int c = 0; c < 6; c++, bits >>= 5) {
			x[c] = "abcdefghijklmnopqrstuvwxyz012345"[bits & 31];
		}
		if (_mkdir(name) == 0) {
			return name;
		}
		if (errno != EEXIST) {
			break;
		}
	}
	return NULL;
}

//! As localtime_s, which has its arguments the other way round.
static __inline struct tm *
localtime_r(const time_t *when, struct tm *out)
{
	return localtime_s(out, when) == 0 ? out : NULL;
}

static __inline int
fsync(int fd)
{
	return _commit(fd);
}

#ifdef __cplusplus
//! Beside the CRT's mkdir(path): Windows has no mode, a new folder takes its parent's permissions.
static __inline int
mkdir(const char *path, int mode)
{
	(void)mode;
	return _mkdir(path);
}
#endif
