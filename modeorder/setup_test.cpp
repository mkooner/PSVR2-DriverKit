// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// Tests the driver's side of the display mode order layer (trial st_ovrn ovrn_mode_order.hpp) in a temp HOME:
// manifest written with the library next to the driver, rate written (SteamVR display) or removed (direct mode),
// manifest left alone when unchanged, nothing written without the library. Run by run.sh.
#include "ovrn_mode_order.hpp"
#include <sys/stat.h>
#include <cstdio>
#include <string>

static int fails = 0;
static void check(bool ok, const char *what) { printf("%s: %s\n", ok ? "PASS" : "FAIL", what); fails += ok ? 0 : 1; }
static bool exists(const std::string &p) { return access(p.c_str(), F_OK) == 0; }

int main(int argc, char **argv)
{
	const bool with_lib = argc > 1 && std::string(argv[1]) == "lib";
	const std::string manifest = ovrn::mode_order_manifest_path(), rate = ovrn::mode_order_rate_path();
	if (!with_lib) {
		ovrn::mode_order_setup(true, 119.88);
		check(!exists(manifest) && !exists(rate), "no library next to the driver: nothing written");
		return fails ? 1 : 0;
	}
	ovrn::mode_order_setup(true, 119.88);
	const std::string m = ovrn::mode_order_read(manifest);
	check(m.find("\"library_path\": \"" + ovrn::mode_order_layer_library() + "\"") != std::string::npos,
	      "manifest points at the library next to the driver");
	check(m.find("VK_LAYER_PSVR2_display_mode_order") != std::string::npos && m.find("disable_environment") != std::string::npos,
	      "manifest has the layer's name and its off switch");
	check(ovrn::mode_order_read(rate) == "119.880\n", "SteamVR display: rate written");
	struct stat a{}, b{};
	stat(manifest.c_str(), &a);
	ovrn::mode_order_setup(true, 89.91);
	stat(manifest.c_str(), &b);
	check(a.st_ino == b.st_ino && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec, "unchanged manifest not rewritten");
	check(ovrn::mode_order_read(rate) == "89.910\n", "new rate written");
	ovrn::mode_order_setup(false, 119.88);
	check(!exists(rate) && exists(manifest), "direct mode: rate removed, layer idle");
	printf(fails ? "FAILED\n" : "OK\n");
	return fails ? 1 : 0;
}
