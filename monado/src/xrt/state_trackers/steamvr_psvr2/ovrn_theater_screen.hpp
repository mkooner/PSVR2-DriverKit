// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Whether a flat game is on Steam's theater screen now, for the Sense controllers as its gamepad (ovrn_gamepad.hpp).
 *
 * The layer in SteamVR's compositor (theater_feed.c, screen_tell) keeps a file while the screen's images exist; those outlive
 * the game. So the game itself has to run too: Steam starts each game under a "reaper SteamLaunch AppId=..." process, which
 * ends with it. Its pictures alone can't tell: a game that shows a still one (a menu waiting for a press) sends none.
 * @ingroup st_ovrn
 */

#pragma once

#include <dirent.h>
#include <sys/stat.h>

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <utility>

namespace ovrn {

/*!
 * Whether SteamVR's scene application @p pid (0: none) is a VR game: anything but SteamVR's own programs (SteamVR Home, the
 * room setup, the tutorial: <SteamVR>/tools/...). One that can't be looked up counts as a game. @p proc: see TheaterScreen.
 */
inline bool
scene_is_vr_game(uint32_t pid, const std::string &proc = "/proc")
{
	if (pid == 0) {
		return false;
	}
	std::ifstream f(proc + "/" + std::to_string(pid) + "/cmdline", std::ios::binary);
	std::string program;
	std::getline(f, program, '\0');
	return program.find("/SteamVR/tools/") == std::string::npos;
}

//! RunFrame's thread.
class TheaterScreen
{
public:
	//! @p file the layer's; @p proc is "/proc" (tests: a folder made like it).
	explicit TheaterScreen(std::string file, std::string proc = "/proc") : m_file(std::move(file)), m_proc(std::move(proc)) {}

	//! Whether a game is on the screen; @p now_ns only paces the search for its process.
	bool
	up(int64_t now_ns)
	{
		struct stat st = {};
		// The layer touches it every second; an old one is a compositor's that's gone.
		if (stat(m_file.c_str(), &st) != 0 || std::llabs((long long)(time(nullptr) - st.st_mtime)) > 3) {
			m_key.clear();
			return false;
		}
		std::ifstream f(m_file);
		std::string key;
		int seen = 0;
		if (!std::getline(f, key) || !(f >> seen)) {
			return false;
		}
		if (key != m_key) {
			m_key = key;
			m_pid.clear();
			m_found = false;
			m_tries = 0;
			m_nextNs = 0;
			size_t i = key.size();
			while (i > 0 && isdigit((unsigned char)key[i - 1])) {
				i--;
			}
			m_app = key.substr(i);
		}
		if (!m_pid.empty() && isGame(m_pid)) {
			return true;
		}
		m_pid.clear();
		// Not running, or started again. A game Steam runs some other way isn't found: then what the layer sees counts.
		if (seen != 0 && now_ns >= m_nextNs && (m_found || m_tries < 5)) {
			m_nextNs = now_ns + 1000000000;
			m_tries++;
			search();
		}
		return !m_pid.empty() || (seen != 0 && !m_found);
	}

private:
	bool
	isGame(const std::string &pid) const
	{
		std::ifstream f(m_proc + "/" + pid + "/cmdline", std::ios::binary);
		std::string arg;
		std::string before;
		for (int i = 0; i < 4 && std::getline(f, arg, '\0'); i++) { // .../reaper, SteamLaunch, AppId=<id>
			if (before == "SteamLaunch" && arg == "AppId=" + m_app) {
				return true;
			}
			before = arg;
		}
		return false;
	}

	void
	search()
	{
		DIR *dir = m_app.empty() ? nullptr : opendir(m_proc.c_str());
		if (dir == nullptr) {
			return;
		}
		for (const dirent *e = readdir(dir); e != nullptr && m_pid.empty(); e = readdir(dir)) {
			if (isdigit((unsigned char)e->d_name[0]) && isGame(e->d_name)) {
				m_pid = e->d_name;
				m_found = true;
			}
		}
		closedir(dir);
	}

	const std::string m_file, m_proc;
	std::string m_key; //!< the screen's, ends in the game's app ID
	std::string m_app;
	std::string m_pid;    //!< the game's reaper
	bool m_found = false; //!< it was found once: without it the game has ended
	int m_tries = 0;
	int64_t m_nextNs = 0;
};

} // namespace ovrn
