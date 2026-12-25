// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The driver's own log file: every Monado log line (headset, controllers, LED tracker) also written to a file in
 *         DriverKit's logs folder, however SteamVR was started.
 * @ingroup st_ovrn
 *
 * Started directly, SteamVR's vrserver inherits the start script's output, which the script saves as the session log
 * (steamvr-<stamp>.log). Started through Steam (DriverKit's normal start since 2026-12-09), that output goes to Steam
 * instead and the session log stayed empty: no tracker reports, loss log or headset lines in users' reports. Monado's
 * log sink (u_log_set_sink) gets a copy of every line, so the driver writes them itself, in Monado's own format
 * (" INFO [function] message"), to <PSVR2_DRIVER_LOG_DIR>/driver-<date>-<time>.log. PSVR2_DRIVER_LOG_DIR comes from
 * DriverKit's kept settings (driver-settings.env); unset or empty: no file (the script's direct start sets it empty, as
 * it saves the output itself).
 */

#pragma once

#include "util/u_logging.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

#include <sys/stat.h>
#ifdef _WIN32
#include <unistd.h> // S_ISDIR, localtime_r
#endif

namespace ovrn {

//! Monado's prefix for a level, as its plain (no colour) output prints it.
inline const char *
driver_log_level_prefix(enum u_logging_level level)
{
	switch (level) {
	case U_LOGGING_TRACE: return "TRACE ";
	case U_LOGGING_DEBUG: return "DEBUG ";
	case U_LOGGING_INFO: return " INFO ";
	case U_LOGGING_WARN: return " WARN ";
	case U_LOGGING_ERROR: return "ERROR ";
	default: return "";
	}
}

//! One log line as Monado prints it, without the newline.
inline std::string
driver_log_format(enum u_logging_level level, const char *func, const char *format, va_list args)
{
	char msg[4096];
	vsnprintf(msg, sizeof(msg), format, args);
	std::string line = driver_log_level_prefix(level);
	if (level != U_LOGGING_RAW && func != nullptr) {
		line += '[';
		line += func;
		line += "] ";
	}
	line += msg;
	while (!line.empty() && line.back() == '\n') {
		line.pop_back();
	}
	return line;
}

/*!
 * The file and the sink. Lines are written whole under the lock and flushed per line (a crash keeps everything up to
 * it). Stopping takes the sink out first, then closes the file under the same lock, so a line being written finishes.
 */
class DriverLog
{
public:
	//! Opens <dir>/driver-<YYYYmmdd-HHMMSS>.log and installs the sink. False (and nothing done) without a usable dir.
	bool
	start(const char *dir, std::string *out_path)
	{
		if (dir == nullptr || *dir == '\0') {
			return false;
		}
		struct stat st;
		if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
			return false;
		}
		char stamp[32];
		const time_t now = time(nullptr);
		struct tm tmv;
		localtime_r(&now, &tmv);
		strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tmv);
		const std::string path = std::string(dir) + "/driver-" + stamp + ".log";
		{
			std::lock_guard<std::mutex> lock(m_lock);
			if (m_file != nullptr) {
				return false;
			}
			m_file = fopen(path.c_str(), "w");
			if (m_file == nullptr) {
				return false;
			}
#ifndef _WIN32 // no line buffering there: sink() flushes
			setvbuf(m_file, nullptr, _IOLBF, 0);
#endif
		}
		u_log_set_sink(&DriverLog::sink, this);
		if (out_path != nullptr) {
			*out_path = path;
		}
		return true;
	}

	void
	stop()
	{
		u_log_set_sink(nullptr, nullptr);
		std::lock_guard<std::mutex> lock(m_lock);
		if (m_file != nullptr) {
			fclose(m_file);
			m_file = nullptr;
		}
	}

	~DriverLog()
	{
		stop();
	}

	static void
	sink(const char *file, int line, const char *func, enum u_logging_level level, const char *format, va_list args,
	     void *data)
	{
		(void)file;
		(void)line;
		auto *self = static_cast<DriverLog *>(data);
		const std::string text = driver_log_format(level, func, format, args);
		std::lock_guard<std::mutex> lock(self->m_lock);
		if (self->m_file != nullptr) {
			fputs(text.c_str(), self->m_file);
			fputc('\n', self->m_file);
#ifdef _WIN32
			fflush(self->m_file);
#endif
		}
	}

private:
	std::mutex m_lock;
	FILE *m_file = nullptr;
};

} // namespace ovrn
