// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: whether a program runs (hv_ready.hpp looks in /proc for it on Linux).
 */
#pragma once

#include "xrt/xrt_windows.h"

#include <tlhelp32.h>

#include <string>

namespace hv {

//! @p name without ".exe", in any case, as Windows compares file names.
inline bool
processRuns(const char *name)
{
	const HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (list == INVALID_HANDLE_VALUE) {
		return false;
	}
	const std::string file = std::string(name) + ".exe";
	PROCESSENTRY32 e = {};
	e.dwSize = sizeof(e);
	bool found = false;
	for (BOOL more = Process32First(list, &e); more && !found; more = Process32Next(list, &e)) {
		found = _stricmp(e.szExeFile, file.c_str()) == 0;
	}
	CloseHandle(list);
	return found;
}

} // namespace hv
