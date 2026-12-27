// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests of Monado's config folder, its settings file and the PS VR2 calibration copy's name on macOS.
 */

#include "util/u_config_json.h"
#include "util/u_file.h"

#include "psvr2/psvr2_calibration_path_macos.h"

#include "catch_amalgamated.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

namespace fs = std::filesystem;

namespace {

//! An empty temporary home folder, so that the user's own is never touched.
struct TempHome
{
	fs::path home;

	TempHome()
	{
		std::string name = (fs::temp_directory_path() / "tests_macos_files.XXXXXX").string();
		REQUIRE(mkdtemp(name.data()) != nullptr);
		home = name;
		setenv("HOME", name.c_str(), 1);
		unsetenv("XDG_CONFIG_HOME");
	}

	~TempHome()
	{
		std::error_code ec;
		fs::remove_all(home, ec);
	}
};

std::string
config_dir()
{
	char path[1024] = {};
	REQUIRE(u_file_get_config_dir(path, sizeof(path)) > 0);
	return path;
}

std::string
calibration_path(const char *serial)
{
	char path[1024] = {};
	REQUIRE(psvr2_calibration_path_macos(serial, path, sizeof(path)));
	return path;
}

} // namespace

TEST_CASE("the config folder is the same as on Linux")
{
	TempHome temp;
	CHECK(config_dir() == (temp.home / ".config/monado").string());

	setenv("XDG_CONFIG_HOME", "", 1);
	CHECK(config_dir() == (temp.home / ".config/monado").string());

	setenv("XDG_CONFIG_HOME", (temp.home / "a/b").c_str(), 1);
	CHECK(config_dir() == (temp.home / "a/b/monado").string());

	// Created with its parents.
	FILE *f = u_file_open_file_in_config_dir("file", "w");
	REQUIRE(f != nullptr);
	fclose(f);
	CHECK(fs::exists(temp.home / "a/b/monado/file"));
}

TEST_CASE("the settings file is read")
{
	TempHome temp;
	struct u_config_json json = {};

	u_config_json_open_or_create_main_file(&json);
	CHECK_FALSE(json.file_loaded);
	u_config_json_close(&json);

	fs::create_directories(temp.home / ".config/monado");
	std::ofstream(temp.home / ".config/monado/config_v0.json") << R"({"active": "remote"})";

	u_config_json_open_or_create_main_file(&json);
	CHECK(json.file_loaded);
	enum u_config_json_active_config active = U_ACTIVE_CONFIG_NONE;
	u_config_json_get_active(&json, &active);
	CHECK(active == U_ACTIVE_CONFIG_REMOTE);
	u_config_json_close(&json);
}

TEST_CASE("the calibration copy's name doesn't hold the serial number")
{
	TempHome temp;
	const std::string one = calibration_path("MADEUP0000001");
	CHECK(one.find("MADEUP") == std::string::npos);
	CHECK(one.find("0000001") == std::string::npos);
	CHECK(fs::path(one).parent_path() == temp.home / ".config/monado");
	CHECK(one == calibration_path("MADEUP0000001"));
	CHECK(one != calibration_path("MADEUP0000002"));

	// The folder is there for the driver's fopen, the file isn't yet.
	CHECK(fs::is_directory(temp.home / ".config/monado"));
	CHECK_FALSE(fs::exists(one));
}
