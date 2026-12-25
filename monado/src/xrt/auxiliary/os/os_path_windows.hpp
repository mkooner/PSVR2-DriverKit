// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: file paths that come as UTF-8, for a user name like "José".
 *
 * The rule for this build: a path in a char string is in Windows' ANSI code page. getenv gives it so, and fopen,
 * std::ifstream, std::filesystem::path and Windows' ...A functions take it so. Text files are UTF-8 (SteamVR's
 * openvrpaths.vrpath, DriverKit's settings, an OpenXR manifest), so a path read from one goes through here once.
 * @ingroup aux_os
 */
#pragma once

#include "xrt/xrt_windows.h"

#include <string.h>
#include <string>
#include <vector>

namespace xrt::auxiliary::os {

/*!
 * @p s as it is when it isn't UTF-8 (it is in the code page already). A path with letters the code page doesn't have
 * becomes its short 8.3 name if the file is there and Windows keeps one; if not it stays as it was, and won't be found.
 */
inline std::string
path_from_utf8(const std::string &s)
{
	const auto wide = [](const std::string &t) {
		std::vector<wchar_t> w(t.size() + 1);
		const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, t.c_str(), -1, w.data(), (int)w.size());
		return n > 0 ? std::wstring(w.data()) : std::wstring();
	};
	const auto narrow = [](const std::wstring &w, bool *lost) {
		std::vector<char> a(w.size() * 2 + 1);
		BOOL missing = FALSE;
		const int n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.c_str(), -1, a.data(), (int)a.size(), nullptr,
		                                  &missing);
		*lost = n <= 0 || missing;
		return std::string(a.data());
	};
	const std::wstring w = wide(s);
	if (w.empty()) {
		return s;
	}
	bool lost = false;
	std::string out = narrow(w, &lost);
	if (lost) {
		wchar_t brief[MAX_PATH] = {};
		const DWORD n = GetShortPathNameW(w.c_str(), brief, MAX_PATH);
		if (n == 0 || n >= MAX_PATH) {
			return s;
		}
		out = narrow(brief, &lost);
	}
	return lost ? s : out;
}

//! Whether @p s says by itself where it is, with a drive or a server. Others depend on the folder a program was started in.
inline bool
is_full_path(const std::string &s)
{
	const auto slash = [&s](size_t i) { return s.size() > i && (s[i] == '\\' || s[i] == '/'); };
	return (slash(0) && slash(1)) || (s.size() > 1 && s[1] == ':' && slash(2));
}

/*!
 * Whether a folder in the environment has letters the code page doesn't have: getenv then gives question marks for them,
 * and nothing in that folder is found. For a log line; the cure would be wide paths everywhere.
 */
inline bool
env_path_lost(const char *name)
{
	std::vector<wchar_t> w(32768);
	const std::wstring wide_name(name, name + strlen(name)); // the names are ASCII
	if (GetEnvironmentVariableW(wide_name.c_str(), w.data(), (DWORD)w.size()) == 0) {
		return false;
	}
	BOOL missing = FALSE;
	WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w.data(), -1, nullptr, 0, nullptr, &missing);
	return missing != FALSE;
}

} // namespace xrt::auxiliary::os
