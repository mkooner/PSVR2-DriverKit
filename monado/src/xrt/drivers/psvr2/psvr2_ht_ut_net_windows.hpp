// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: the few system calls psvr2_ht_ut_net.cpp makes, under the names it uses on Linux.
 *
 * No big pages (they need a right that ordinary Windows users don't have).
 * @ingroup drv_psvr2
 */
#pragma once

#ifndef _WIN32
#error "Windows only"
#endif

#include <immintrin.h>
#include <malloc.h>

#include <cstddef>
#include <thread>

//! Freed with _aligned_free.
static inline int
posix_memalign(void **out, size_t align, size_t bytes)
{
	*out = _aligned_malloc(bytes, align);
	return *out != nullptr ? 0 : 1;
}

// (a macro: a pthread library's sched.h may have declared the function)
#define sched_yield() std::this_thread::yield()

#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>

// MSVC compiles the AVX2 calls anywhere, without a switch for the whole file: the check below still runs on any processor.
#define UT_FAST
#define UT_FAST_INLINE __forceinline

//! Both AVX2 and FMA, and Windows keeps their registers (what __builtin_cpu_supports looks at too), whichever is asked for.
static inline bool
psvr2_ut_cpu_fast()
{
	int r[4];
	__cpuid(r, 0);
	if (r[0] < 7) {
		return false;
	}
	__cpuid(r, 1);
	const bool fma = (r[2] & (1 << 12)) != 0, kept = (r[2] & (1 << 27)) != 0;
	__cpuidex(r, 7, 0);
	return fma && kept && (r[1] & (1 << 5)) != 0 && (_xgetbv(0) & 6) == 6;
}
#define __builtin_cpu_supports(what) psvr2_ut_cpu_fast()
#endif
