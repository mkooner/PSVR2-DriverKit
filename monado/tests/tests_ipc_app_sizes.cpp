// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A render size of its own for an app, and the apps seen (ipc_server_app_sizes.h).
 */

#include "server/ipc_server_app_sizes.h"

#include "util/u_json.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef __linux__
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifdef _WIN32
	#include <cerrno>
	#ifdef _MSC_VER
	#include <unistd.h> // mkdtemp, which MinGW has in <stdlib.h>
	#endif
	// The Windows CRT has no POSIX setenv. ConfigDir() below points XDG_CONFIG_HOME
	// at a fresh temp dir so ipc_app_sizes reads the test's file and never a real
	// config; provide a file-local shim with the same signature and semantics — the
	// pattern of psvr2_hand_tracking.c's driver shim. The write MUST go through
	// _putenv_s: it updates BOTH the Win32 process environment block and the CRT's
	// own environment copy that getenv reads — SetEnvironmentVariableA updates only
	// the former and would be invisible to the CRT-based reader here (T4b
	// CRITICAL-1, probe-verified under Wine). overwrite=0 checks getenv first
	// (POSIX no-clobber); failure sets errno=ENOMEM and returns -1.
	static int
	setenv(const char *name, const char *value, int overwrite)
	{
		if (overwrite == 0 && getenv(name) != NULL) {
			return 0;
		}
		if (_putenv_s(name, value) == 0) {
			return 0;
		}
		errno = ENOMEM;
		return -1;
	}
#endif

namespace fs = std::filesystem;

namespace {

//! A config dir of its own for a test.
struct ConfigDir
{
	fs::path base;
#ifdef _WIN32
	std::string saved_localappdata; //!< LOCALAPPDATA before the ctor set it; empty = wasn't set
#endif
	ConfigDir()
	{
		std::string t = (fs::temp_directory_path() / "app-sizes-XXXXXX").string();
		base = mkdtemp(t.data());
#ifdef _WIN32
		// Windows' fs::path is wide (value_type = wchar_t) while the CRT environment
		// and u_file's readers are narrow char*. path::string() is the native narrow
		// (ANSI) form — exactly what the CRT readers consume; the temp dir here is
		// ASCII, so the bytes are unambiguous. The shim below copies via _putenv_s.
		// The #else branch is the original line, byte-identical on Linux.
		// XDG_CONFIG_HOME is inert here: Windows' resolver is u_file.cpp's
		// get_config_path() (:59-69), which reads %LOCALAPPDATA% only and never XDG
		// (T12 §3.1-A) — so the isolation needs LOCALAPPDATA pointed at the temp dir
		// too (kept below), the old value saved and restored by the dtor; an empty
		// saved value means it wasn't set, and _putenv_s with "" removes it (T6
		// probe-verified). All writes go through the setenv shim above (_putenv_s,
		// T4b CRITICAL-1).
		setenv("XDG_CONFIG_HOME", base.string().c_str(), 1);
		const char *prev_localappdata = getenv("LOCALAPPDATA");
		saved_localappdata = prev_localappdata != nullptr ? prev_localappdata : "";
		setenv("LOCALAPPDATA", base.string().c_str(), 1);
#else
		setenv("XDG_CONFIG_HOME", base.c_str(), 1);
#endif
	}
	~ConfigDir()
	{
#ifdef _WIN32
		// Put the real LOCALAPPDATA back before the temp dir goes away (the empty
		// "wasn't set" value removes it — _putenv_s with "").
		setenv("LOCALAPPDATA", saved_localappdata.c_str(), 1);
#endif
		fs::remove_all(base);
	}
	fs::path
	file(const char *name) const
	{
		return base / "monado" / name;
	}
	void
	sizes(const std::string &text) const
	{
		fs::create_directories(base / "monado");
		std::ofstream(file(IPC_APP_SIZES_FILE)) << text;
	}
	std::string
	seen() const
	{
		std::stringstream s;
		s << std::ifstream(file(IPC_APPS_SEEN_FILE)).rdbuf();
		return s.str();
	}
};

int
percent_of(const char *name, int64_t pid = 0)
{
	uint32_t p = 0;
	return ipc_app_sizes_get(name, pid, &p) ? (int)p : -1;
}

} // namespace

TEST_CASE("an app's own render size")
{
	ConfigDir dir;
	CHECK(percent_of("A") == -1); // no file
	CHECK_FALSE(fs::exists(dir.base / "monado"));

	dir.sizes(R"({"version": 1, "apps": [{"name": "A", "percent": 70}, {"name": "The Wind Waker HD", "percent": 150},
	    {"name": "Ünïcode – 游戏", "percent": 50}, {"name": "low", "percent": 49}, {"name": "high", "percent": 201},
	    {"name": "text", "percent": "70"}, {"name": "none"}, {"percent": 70}, 3]})");
	CHECK(percent_of("A") == 70);
	CHECK(percent_of("The Wind Waker HD") == 150);
	CHECK(percent_of("Ünïcode – 游戏") == 50);
	for (const char *n : {"a", "A ", "", "B", "low", "high", "text", "none"}) {
		CAPTURE(n);
		CHECK(percent_of(n) == -1);
	}

	for (const char *bad : {"", "{", "[]", "null", "{\"apps\": 3}", "{\"apps\": {\"A\": 70}}", "\xff\xfe"}) {
		CAPTURE(bad);
		dir.sizes(bad);
		CHECK(percent_of("A") == -1);
	}
}

TEST_CASE("an app's own render size in its view config")
{
	ConfigDir dir;
	dir.sizes(R"({"apps": [{"name": "A", "percent": 70}, {"name": "B", "percent": 200}]})");

	struct xrt_hmd_parts hmd = {};
	struct xrt_device head = {};
	head.hmd = &hmd;
	hmd.view_count = 2;
	struct xrt_view_config vc = {};
	vc.view_count = 2;
	auto fill = [&](uint32_t max_w, uint32_t max_h) {
		for (int i = 0; i < 2; i++) {
			hmd.views[i].display.w_pixels = 2000;
			hmd.views[i].display.h_pixels = 2040;
			vc.views[i].recommended.width_pixels = 2000;
			vc.views[i].recommended.height_pixels = 2040;
			vc.views[i].max.width_pixels = max_w;
			vc.views[i].max.height_pixels = max_h;
		}
	};
	uint32_t p = 0;

	fill(4000, 4080);
	CHECK(ipc_app_sizes_apply("A", 0, &head, &vc, &p));
	CHECK(p == 70);
	for (int i = 0; i < 2; i++) {
		CHECK(vc.views[i].recommended.width_pixels == 1400);
		CHECK(vc.views[i].recommended.height_pixels == 1428);
	}
	CHECK(ipc_app_sizes_apply("B", 0, &head, &vc, &p));
	CHECK(vc.views[1].recommended.width_pixels == 4000);
	CHECK(vc.views[1].recommended.height_pixels == 4080);

	// 720 * 0.7 is a little under 504 in floating point.
	hmd.views[0].display.w_pixels = 640;
	hmd.views[0].display.h_pixels = 720;
	CHECK(ipc_app_sizes_apply("A", 0, &head, &vc, &p));
	CHECK(vc.views[0].recommended.width_pixels == 448);
	CHECK(vc.views[0].recommended.height_pixels == 504);

	fill(3000, 3060); // never over the most the compositor takes
	CHECK(ipc_app_sizes_apply("B", 0, &head, &vc, &p));
	CHECK(vc.views[0].recommended.width_pixels == 3000);
	CHECK(vc.views[0].recommended.height_pixels == 3060);

	fill(4000, 4080); // without one of its own the config stays what it was
	CHECK_FALSE(ipc_app_sizes_apply("C", 0, &head, &vc, &p));
	CHECK(vc.views[0].recommended.width_pixels == 2000);
	CHECK_FALSE(ipc_app_sizes_apply("A", 0, nullptr, &vc, &p));
}

#ifdef __linux__

namespace {

//! A process started as given, until the end of the scope.
struct Process
{
	pid_t pid = 0;
	Process(const fs::path &file, std::vector<std::string> argv, const fs::path &cwd = {}, std::vector<std::string> env = {})
	{
		int ready[2];
		REQUIRE(pipe2(ready, O_CLOEXEC) == 0);
		pid = fork();
		if (pid == 0) {
			if (!cwd.empty() && chdir(cwd.c_str()) != 0) {
				_exit(1);
			}
			std::vector<char *> a, e;
			for (auto &x : argv) {
				a.push_back(x.data());
			}
			for (auto &x : env) {
				e.push_back(x.data());
			}
			a.push_back(nullptr);
			e.push_back(nullptr);
			execve(file.c_str(), a.data(), e.data());
			_exit(1);
		}
		close(ready[1]);
		char c;
		CHECK(read(ready[0], &c, 1) == 0); // closed by the exec: it runs now
		close(ready[0]);
	}
	~Process()
	{
		kill(pid, SIGKILL);
		waitpid(pid, nullptr, 0);
	}
	//! The process it started itself (waits for it).
	pid_t
	child() const
	{
		const std::string p = "/proc/" + std::to_string(pid) + "/task/" + std::to_string(pid) + "/children";
		for (int i = 0; i < 500; i++) {
			pid_t c = 0;
			std::ifstream(p) >> c;
			if (c != 0) {
				return c;
			}
			usleep(10 * 1000);
		}
		return 0;
	}
};

} // namespace

TEST_CASE("an app's own render size by its file")
{
	ConfigDir dir;
	const fs::path games = dir.base / "My Games";
	fs::create_directories(games / "sub");
	auto program = [&](const char *name) {
		fs::copy_file("/bin/sleep", games / name);
		return games / name;
	};
	const fs::path game = program("game"), other = program("other"), inner = program("inner"), exe = program("Game & Co.exe");
	const fs::path launcher = games / "launcher.sh", appimage = games / "A.AppImage";
	std::ofstream(launcher) << "#!/bin/sh\n'" << inner.string() << "' 100\necho\n";
	fs::permissions(launcher, fs::perms::owner_all);
	std::ofstream(appimage) << "x";
	fs::create_symlink(game, games / "link");
	dir.sizes(R"({"apps": [{"name": "by name", "percent": 60}, {"percent": 55}, {"path": 3, "percent": 55}, {"path": "", "percent": 55},
	    {"path": ")" + games.string() + R"(", "percent": 55}, {"path": "/not/there", "percent": 55},
	    {"path": ")" + (games / "link").string() + R"(", "percent": 70}, {"path": ")" + launcher.string() + R"(", "percent": 80},
	    {"path": ")" + exe.string() + R"(", "percent": 90}, {"path": ")" + appimage.string() + R"(", "percent": 110}]})");

	// Itself, through a link in the list, whatever it calls itself.
	const Process a(game, {"something", "100"});
	CHECK(percent_of("Any Name", a.pid) == 70);
	CHECK(percent_of("", a.pid) == 70);
	CHECK(percent_of("by name", a.pid) == 60); // a name goes first
	// Not in the list, or gone, or not known.
	const Process b(other, {other.string(), "100"});
	CHECK(percent_of("x", b.pid) == -1);
	CHECK(percent_of("x", 0) == -1);
	CHECK(percent_of("x", -1) == -1);
	CHECK(percent_of("x", 0x7fffffff) == -1);

	// What a script started, and the script itself.
	const Process c(launcher, {launcher.string()});
	REQUIRE(c.child() != 0);
	CHECK(percent_of("x", c.pid) == 80);
	CHECK(percent_of("x", c.child()) == 80);
	// From its folder.
	const Process c2("/bin/sh", {"sh", "./launcher.sh"}, games);
	CHECK(percent_of("x", c2.child()) == 80);
	// A game with a size of its own under a launcher with one: the nearest.
	std::ofstream(launcher) << "#!/bin/sh\n'" << game.string() << "' 100\necho\n";
	const Process c3(launcher, {launcher.string()});
	REQUIRE(c3.child() != 0);
	CHECK(percent_of("x", c3.pid) == 80);
	CHECK(percent_of("x", c3.child()) == 70);

	// As Wine shows a Windows program: Z:, or a drive that is a link in its prefix.
	std::string win = exe.string();
	std::replace(win.begin(), win.end(), '/', '\\');
	const Process d(other, {"Z:" + win, "100"});
	CHECK(percent_of("x", d.pid) == 90);
	const fs::path prefix = dir.base / "pfx";
	fs::create_directories(prefix / "dosdevices");
	fs::create_directory_symlink(games, prefix / "dosdevices" / "s:");
	const Process e(other, {"S:\\Game & Co.exe", "100"}, {}, {"A=b", "WINEPREFIX=" + prefix.string()});
	CHECK(percent_of("x", e.pid) == 90);
	const Process e2(other, {"S:\\Game & Co.exe", "100"}); // no prefix to look in
	CHECK(percent_of("x", e2.pid) == -1);

	// From inside an AppImage.
	const Process f(other, {"/tmp/.mount_A/usr/bin/a", "100"}, {}, {"APPIMAGE=" + appimage.string()});
	CHECK(percent_of("x", f.pid) == 110);

	// The file given to another program as a relative name further on isn't what it runs.
	const Process g(other, {"viewer", "100", "0", "0", "My Games/game"}, dir.base);
	CHECK(percent_of("x", g.pid) == -1);
}

#endif

TEST_CASE("the apps seen")
{
	ConfigDir dir;
	auto names = [&] {
		std::string out;
		cJSON *root = cJSON_Parse(dir.seen().c_str());
		REQUIRE(root != nullptr);
		const cJSON *e = nullptr;
		cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(root, "apps"))
		{
			out += std::string(cJSON_GetObjectItemCaseSensitive(e, "name")->valuestring) + "@" +
			       std::to_string((long long)cJSON_GetObjectItemCaseSensitive(e, "last_seen")->valuedouble) + ";";
		}
		cJSON_Delete(root);
		return out;
	};

	ipc_app_sizes_note_seen("A", 1766190000); // makes the folder too
	ipc_app_sizes_note_seen("Say \"B\" \\ 游戏", 1766190001);
	CHECK(names() == "Say \"B\" \\ 游戏@1766190001;A@1766190000;");
	ipc_app_sizes_note_seen("A", 1766190002); // once each, the latest first
	CHECK(names() == "A@1766190002;Say \"B\" \\ 游戏@1766190001;");
	for (const char *bad : {"", "\xff", "a\xc0\x80", "a\xed\xa0\x80", "cut \xe6\xb8", "line\nbreak"}) {
		ipc_app_sizes_note_seen(bad, 1766190003);
	}
	CHECK(names() == "A@1766190002;Say \"B\" \\ 游戏@1766190001;");
	CHECK_FALSE(fs::exists(dir.file(IPC_APPS_SEEN_FILE ".new")));
	CHECK_FALSE(fs::exists(dir.file(IPC_APP_SIZES_FILE))); // never ours to write

	std::ofstream(dir.file(IPC_APPS_SEEN_FILE)) << "broken {";
	ipc_app_sizes_note_seen("C", 5);
	CHECK(names() == "C@5;");
	for (int i = 0; i < IPC_APPS_SEEN_MAX + 10; i++) {
		ipc_app_sizes_note_seen(("app " + std::to_string(i)).c_str(), i);
	}
	const std::string all = names();
	CHECK(std::count(all.begin(), all.end(), ';') == IPC_APPS_SEEN_MAX);
	CHECK(all.rfind("app 209@209;app 208@208;", 0) == 0);
}
