// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  When SteamVR is far enough to connect to.
 *
 * A connecting overlay starts whatever of SteamVR isn't running yet. While SteamVR itself is still starting that is its
 * window (vrmonitor) and web helpers, as our children and in our environment instead of SteamVR's (2026-11-29 19:20: we
 * connected 0.4 s into the start). So: the driver writes, and the compositor and the window have run for a while.
 */
#pragma once

#include <cstdint>
#include <string>

#ifndef _WIN32
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#endif

namespace hv {

class Ready
{
public:
	static constexpr int64_t kSettleNs = 5000000000;

	bool
	update(int64_t now, bool driver, bool compositor, bool window)
	{
		if (!driver || !compositor || !window) {
			m_since = -1;
			return false;
		}
		if (m_since < 0) {
			m_since = now;
		}
		return now - m_since >= kSettleNs;
	}

private:
	int64_t m_since = -1;
};

#ifdef _WIN32
} // namespace hv
#include "hv_processes_windows.hpp"
#else

//! Whether a process by this name runs (as pgrep -x). @p proc for the tests.
inline bool
processRuns(const char *name, const char *proc = "/proc")
{
	DIR *d = opendir(proc);
	if (d == nullptr) {
		return false;
	}
	bool found = false;
	while (!found) {
		const dirent *e = readdir(d);
		if (e == nullptr) {
			break;
		}
		if (!isdigit((unsigned char)e->d_name[0])) {
			continue;
		}
		FILE *f = fopen((std::string(proc) + "/" + e->d_name + "/comm").c_str(), "re");
		char line[64] = {};
		if (f != nullptr) {
			if (fgets(line, sizeof(line), f) != nullptr) {
				line[strcspn(line, "\n")] = 0;
				found = strcmp(line, name) == 0;
			}
			fclose(f);
		}
	}
	closedir(d);
	return found;
}

} // namespace hv
#endif // _WIN32
