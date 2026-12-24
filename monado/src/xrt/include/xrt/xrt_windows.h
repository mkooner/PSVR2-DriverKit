// Copyright 2020, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A minimal way to include Windows.h.
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @ingroup xrt_iface
 */

#pragma once

#include "xrt_config_os.h"

#ifdef XRT_OS_WINDOWS
#ifndef NOBITMAP
#define NOBITMAP
#endif // !NOBITMAP

#ifndef NODRAWTEXT
#define NODRAWTEXT
#endif // !NODRAWTEXT

#ifndef NOHELP
#define NOHELP
#endif // !NOHELP

#ifndef NOMCX
#define NOMCX
#endif // !NOMCX

#ifndef NOMINMAX
#define NOMINMAX
#endif // !NOMINMAX

#ifndef NOSERVICE
#define NOSERVICE
#endif // !NOSERVICE

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif // !WIN32_LEAN_AND_MEAN

#include <Windows.h>

// Windows.h macro hygiene: winerror.h's ERROR (0L) breaks Ceres miniglog's `const int ERROR`
// (glog compatibility); minwindef.h's near/far (empty 16-bit relics) and its C-only min/max
// function-like macros break identifiers this tree uses (`int near`, `float max`, ...). Monado
// uses none of these macros — C min/max are spelled MIN/MAX (m_api.h) — and winerror.h/
// minwindef.h's include guards mean a later <windows.h> would not restore them once dropped.
// This is the tree's Windows.h wrapper, so the macros go here for every translation unit that
// reaches Windows.h through it; u_time.h and os_time.h carry the same block around their
// direct <windows.h> includes (MinGW).
#ifdef ERROR
#undef ERROR
#endif
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif
#ifdef _MSC_VER
// The Windows SDK defines NEAR/FAR as near/far, and headers included after this one still use them.
#undef NEAR
#define NEAR
#undef FAR
#define FAR
#endif
#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#endif // XRT_OS_WINDOWS
