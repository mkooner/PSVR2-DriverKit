// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A render size of its own for an app, and the apps seen (ipc_server_app_sizes.h).
 */

#include "server/ipc_server_app_sizes.h"

#include "util/u_json.h"

#include "catch_amalgamated.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;

namespace {

//! A config dir of its own for a test.
struct ConfigDir
{
	fs::path base;
	ConfigDir()
	{
		std::string t = (fs::temp_directory_path() / "app-sizes-XXXXXX").string();
		base = mkdtemp(t.data());
		setenv("XDG_CONFIG_HOME", base.c_str(), 1);
	}
	~ConfigDir()
	{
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
percent_of(const char *name)
{
	uint32_t p = 0;
	return ipc_app_sizes_get(name, &p) ? (int)p : -1;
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
	CHECK(ipc_app_sizes_apply("A", &head, &vc, &p));
	CHECK(p == 70);
	for (int i = 0; i < 2; i++) {
		CHECK(vc.views[i].recommended.width_pixels == 1400);
		CHECK(vc.views[i].recommended.height_pixels == 1428);
	}
	CHECK(ipc_app_sizes_apply("B", &head, &vc, &p));
	CHECK(vc.views[1].recommended.width_pixels == 4000);
	CHECK(vc.views[1].recommended.height_pixels == 4080);

	// 720 * 0.7 is a little under 504 in floating point.
	hmd.views[0].display.w_pixels = 640;
	hmd.views[0].display.h_pixels = 720;
	CHECK(ipc_app_sizes_apply("A", &head, &vc, &p));
	CHECK(vc.views[0].recommended.width_pixels == 448);
	CHECK(vc.views[0].recommended.height_pixels == 504);

	fill(3000, 3060); // never over the most the compositor takes
	CHECK(ipc_app_sizes_apply("B", &head, &vc, &p));
	CHECK(vc.views[0].recommended.width_pixels == 3000);
	CHECK(vc.views[0].recommended.height_pixels == 3060);

	fill(4000, 4080); // without one of its own the config stays what it was
	CHECK_FALSE(ipc_app_sizes_apply("C", &head, &vc, &p));
	CHECK(vc.views[0].recommended.width_pixels == 2000);
	CHECK_FALSE(ipc_app_sizes_apply("A", nullptr, &vc, &p));
}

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
