// Copyright 2020, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Logger code.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup st_ovrn
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <stdarg.h>

#include "xrt/xrt_compiler.h"

#ifdef __cplusplus
}
#endif

#ifdef OVRN_LOG_SERVICE
// In monado-service: its log, no SteamVR.
#include "util/u_logging.h"

#include <stdio.h>
#include <string.h>

static inline void
ovrd_log(const char *fmt, ...) XRT_PRINTF_FORMAT(1, 2);

static inline void
ovrd_log(const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	char buf[1024];
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	buf[strcspn(buf, "\n")] = '\0';
	U_LOG_I("%s", buf);
}
#else

#include "openvr_driver.h"

static vr::IVRDriverLog *s_pLogFile = NULL;

static inline void
ovrd_log_init(vr::IVRDriverLog *pDriverLog)
{
	// Noop
	s_pLogFile = vr::VRDriverLog();
}

// Cannot use the XRT_PRINTF_FORMAT macro on a function definition.
static inline void
ovrd_log(const char *fmt, ...) XRT_PRINTF_FORMAT(1, 2);

static inline void
ovrd_log(const char *fmt, ...)
{
	va_list args;
	va_start(args, fmt);

	char buf[1024];
#if defined(WIN32)
	vsnprintf(buf, sizeof(buf), fmt, args); // cuts a long line; vsprintf_s ends the process
#else
	vsnprintf(buf, sizeof(buf), fmt, args);
#endif

	if (s_pLogFile)
		s_pLogFile->Log(buf);

	va_end(args);
}

static inline void
ovrd_log_cleanup()
{
	s_pLogFile = nullptr;
}

#endif
