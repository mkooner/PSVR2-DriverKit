// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: the POSIX calls the SteamVR driver's tests use beside the driver's own (ovrn_settings.hpp has setenv).
 */
#pragma once

#include "../src/xrt/state_trackers/steamvr_psvr2/ovrn_settings.hpp"

#include <unistd.h>

#include <BaseTsd.h>

typedef SSIZE_T ssize_t;

static inline int
unsetenv(const char *name)
{
	return _putenv_s(name, "");
}

//! SteamVR where Steam installs it, for the tests that also run with Valve's hand (empty: not there).
static inline std::string
windows_steamvr()
{
	const char *programs = getenv("ProgramFiles(x86)");
	return programs == nullptr ? std::string() : std::string(programs) + "/Steam/steamapps/common/SteamVR";
}
