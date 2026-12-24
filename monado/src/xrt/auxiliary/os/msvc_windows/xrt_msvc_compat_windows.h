// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  GCC spellings this tree uses that MSVC lacks.
 *
 * Force-included (/FI) into every translation unit by CompilerFlags.cmake's if(MSVC) branch, and by nothing else: no
 * other compiler ever sees this directory. Here so the shared sources don't have to change. It includes nothing, so
 * that what a source defines before its own first #include still works.
 *
 * __attribute__ is deliberately not defined away: on the packed USB structs that would compile and misread the data.
 */
#pragma once

//! For M_PI. Empty, as in m_mathinclude.h, so that defining it again there is no redefinition.
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif

//! std::stable_sort's buffer aligned as its elements need (Eigen types, rig_calibration.cpp): the STL asks to be told.
#ifndef _ENABLE_EXTENDED_ALIGNED_STORAGE
#define _ENABLE_EXTENDED_ALIGNED_STORAGE
#endif

#define __thread __declspec(thread)

//! GNU extension: memcpy returning the end of the copy. Evaluates size twice.
#define mempcpy(dst, src, size) ((void *)((char *)memcpy(dst, src, size) + (size)))

#ifndef __cplusplus

/*
 * The __atomic builtins, for the C sources that use them. An aligned access of up to 8 bytes is a single one on x64,
 * and /volatile:ms (cl's default there) makes a volatile load an acquire and a volatile store a release. That covers
 * every order defined below; SEQ_CST is left out, so that using it fails to compile. Not for C++, where headers of
 * other projects take __ATOMIC_* for a sign of GCC.
 */
#if !defined(_M_X64) || defined(_ISO_VOLATILE)
#error "These rely on x64's memory model and on /volatile:ms"
#endif

char _InterlockedExchange8(char volatile *, char);
long _InterlockedExchangeAdd(long volatile *, long);
#pragma intrinsic(_InterlockedExchange8, _InterlockedExchangeAdd)

#define __ATOMIC_RELAXED 0
#define __ATOMIC_ACQUIRE 2
#define __ATOMIC_RELEASE 3
#define __ATOMIC_ACQ_REL 4

//! Fails to compile (negative array size) unless *p has this size.
#define XRT_MSVC_ATOMIC_SIZE(p, size) ((void)sizeof(char[sizeof(*(p)) == (size) ? 1 : -1]))

#define __atomic_load_n(p, order) ((void)(order), *(volatile __typeof__(*(p)) *)(p))
#define __atomic_store_n(p, v, order) ((void)(order), (void)(*(volatile __typeof__(*(p)) *)(p) = (v)))
//! Only for bool.
#define __atomic_exchange_n(p, v, order)                                                                               \
	(XRT_MSVC_ATOMIC_SIZE(p, 1), (void)(order), _InterlockedExchange8((volatile char *)(p), (v) ? 1 : 0) != 0)
//! Only for uint32_t.
#define __atomic_add_fetch(p, n, order)                                                                                \
	(XRT_MSVC_ATOMIC_SIZE(p, 4), (void)(order),                                                                    \
	 (unsigned int)_InterlockedExchangeAdd((volatile long *)(p), (long)(n)) + (unsigned int)(n))

#endif
