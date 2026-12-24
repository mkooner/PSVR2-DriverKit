// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  When SteamVR's compositor starts its transfer ring buffer over, from its log: the only place it says so.
 *
 * SteamVR 2.18.4 sends what it uploads to the GPU through one 256 MB buffer. A picture that doesn't fit at the end goes
 * to the start ("Ring Buffer Wrapped!"); other data of 64 KB or more that doesn't fit aborts the compositor (-203). Read
 * in its code, 2026-11-29.
 * @ingroup st_ovrn
 */
#pragma once

#include <cjson/cJSON.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

//! For std::fopen: "e" (not for programs we start) isn't known to Windows' CRT, which ends the process over it.
#ifdef _WIN32
#include "os/os_path_windows.hpp"
#define OVRN_RING_LOG_READ "rb"
#else
#define OVRN_RING_LOG_READ "re"
#endif

namespace ovrn {

class RingLog
{
public:
	static constexpr double kRingBytes = 256.0 * 1024 * 1024;

	explicit RingLog(std::string path = {}) : m_path(std::move(path)) {}
	~RingLog()
	{
		close();
	}
	RingLog(const RingLog &) = delete;
	RingLog &
	operator=(const RingLog &) = delete;

	//! SteamVR's compositor log (empty: not found).
	static std::string
	defaultPath()
	{
		const std::string d = vrpath("log");
		return d.empty() ? d : d + "/vrcompositor.txt";
	}

	//! SteamVR's compositor itself (empty: not found).
	static std::string
	compositorPath()
	{
		const std::string d = vrpath("runtime");
#ifdef _WIN32
		return d.empty() ? d : d + "/bin/win64/vrcompositor.exe";
#else
		return d.empty() ? d : d + "/bin/linux64/vrcompositor";
#endif
	}

	enum class Aborts
	{
		No,
		Yes,
		Unknown, //!< It couldn't be read.
	};

	//! Whether this compositor aborts on a full buffer (2.18.4: the text is in it; 2.19.5 makes room, and it isn't).
	static Aborts
	aborts(const std::string &compositor)
	{
		static constexpr char kText[] = "transfer ring buffer overflow";
		FILE *f = compositor.empty() ? nullptr : std::fopen(compositor.c_str(), OVRN_RING_LOG_READ);
		if (f == nullptr) {
			return Aborts::Unknown;
		}
		std::string b(1 << 20, '\0'), tail;
		bool found = false, any = false;
		for (size_t n; !found && (n = std::fread(&b[0], 1, b.size(), f)) > 0;) {
			any = true;
			tail.append(b, 0, n);
			found = tail.find(kText) != std::string::npos;
			tail.erase(0, tail.size() - std::min(tail.size(), sizeof(kText)));
		}
		std::fclose(f);
		return found ? Aborts::Yes : (any ? Aborts::No : Aborts::Unknown);
	}

private:
	//! The first directory of a list in openvrpaths.vrpath (empty: none).
	static std::string
	vrpath(const char *list)
	{
#ifdef _WIN32
		const char *x = std::getenv("LOCALAPPDATA"), *h = nullptr;
#else
		const char *x = std::getenv("XDG_CONFIG_HOME"), *h = std::getenv("HOME");
#endif
		const std::string config = x != nullptr && *x ? x : std::string(h != nullptr ? h : "") + "/.config";
		std::string text, out;
		if (FILE *f = std::fopen((config + "/openvr/openvrpaths.vrpath").c_str(), OVRN_RING_LOG_READ)) {
			char b[4096];
			for (size_t n; (n = std::fread(b, 1, sizeof(b), f)) > 0 && text.size() < 65536;) {
				text.append(b, n);
			}
			std::fclose(f);
		}
		cJSON *json = cJSON_Parse(text.c_str());
		const cJSON *dir = cJSON_GetArrayItem(cJSON_GetObjectItem(json, list), 0);
		if (cJSON_IsString(dir)) {
#ifdef _WIN32
			out = xrt::auxiliary::os::path_from_utf8(dir->valuestring);
#else
			out = dir->valuestring;
#endif
		}
		cJSON_Delete(json);
		return out;
	}

public:

	void
	setPath(std::string path)
	{
		close();
		m_path = std::move(path);
	}

	//! From here on. False: no log to read.
	bool
	start()
	{
		close();
		m_file = m_path.empty() ? nullptr : std::fopen(m_path.c_str(), OVRN_RING_LOG_READ);
		if (m_file != nullptr && std::fseek(m_file, 0, SEEK_END) != 0) {
			close();
		}
		m_tail.clear();
		return m_file != nullptr;
	}

	//! Whether it started over since start(), or the last time this said so.
	bool
	wrapped()
	{
		if (m_file == nullptr) {
			return false;
		}
		std::clearerr(m_file); // past the end it reached last time
		char b[4096];
		bool found = false;
		for (size_t n; (n = std::fread(b, 1, sizeof(b), m_file)) > 0;) {
			m_tail.append(b, n);
			found = found || m_tail.find(kLine) != std::string::npos;
			// A line may have been written half.
			const size_t keep = std::strlen(kLine) - 1;
			if (m_tail.size() > keep) {
				m_tail.erase(0, m_tail.size() - keep);
			}
		}
		return found;
	}

	void
	close()
	{
		if (m_file != nullptr) {
			std::fclose(m_file);
			m_file = nullptr;
		}
	}

private:
	static constexpr const char *kLine = "Ring Buffer Wrapped!";
	std::string m_path, m_tail;
	FILE *m_file = nullptr;
};

} // namespace ovrn
