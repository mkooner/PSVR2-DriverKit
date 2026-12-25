// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for DriverKit's kept settings file put into the environment (ovrn_settings.hpp apply_kept_settings).
 */
#include "ovrn_settings.hpp"

#include "catch_amalgamated.hpp"

#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include "ovrn_test_windows.hpp"
#endif

using namespace ovrn;

namespace {

std::string
write_file(const char *text)
{
	char path[] = "/tmp/ovrn-kept-settings-XXXXXX";
	const int fd = mkstemp(path);
	REQUIRE(fd >= 0);
	REQUIRE(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
	close(fd);
	return path;
}

} // namespace

TEST_CASE("kept settings: applied where unset, the start's own values win")
{
	unsetenv("OVRN_TEST_KEPT_A");
	unsetenv("OVRN_TEST_KEPT_B");
	unsetenv("OVRN_TEST_KEPT_SPACES");
	setenv("OVRN_TEST_KEPT_SET", "from-start", 1);
	const std::string path = write_file("# Written by launch-steamvr.sh\n"
	                                    "OVRN_TEST_KEPT_A=1\n"
	                                    "\n"
	                                    "OVRN_TEST_KEPT_SET=from-file\n"
	                                    "OVRN_TEST_KEPT_SPACES=all, framerate\r\n"
	                                    "lower_case=1\n"
	                                    "=nokey\n"
	                                    "NO_EQUALS_SIGN\n"
	                                    "OVRN_TEST_KEPT_B=a=b\n");
	std::string skipped;
	const std::string applied = apply_kept_settings(path, &skipped);
	unlink(path.c_str());

	CHECK(applied == "OVRN_TEST_KEPT_A OVRN_TEST_KEPT_SPACES OVRN_TEST_KEPT_B");
	CHECK(skipped == "OVRN_TEST_KEPT_SET");
	CHECK(std::string(getenv("OVRN_TEST_KEPT_A")) == "1");
	CHECK(std::string(getenv("OVRN_TEST_KEPT_SET")) == "from-start");
	CHECK(std::string(getenv("OVRN_TEST_KEPT_SPACES")) == "all, framerate");
	CHECK(std::string(getenv("OVRN_TEST_KEPT_B")) == "a=b");
	CHECK(getenv("lower_case") == nullptr);
	CHECK(getenv("NO_EQUALS_SIGN") == nullptr);
}

TEST_CASE("kept settings: no file changes nothing")
{
	std::string skipped;
	CHECK(apply_kept_settings("/nonexistent/driver-settings.env", &skipped).empty());
	CHECK(apply_kept_settings("", nullptr).empty());
	CHECK(skipped.empty());
}

TEST_CASE("kept settings: next to settings.conf in DriverKit's config folder")
{
#ifdef _WIN32
	const char *const config = "LOCALAPPDATA"; // its counterpart there
#else
	const char *const config = "XDG_CONFIG_HOME";
#endif
	const char *old = getenv(config);
	const std::string saved = old != nullptr ? old : "";
	setenv(config, "/cfg", 1);
	CHECK(driverkit_kept_settings_path() == "/cfg/PSVR2-DriverKit/driver-settings.env");
	CHECK(driverkit_settings_path() == "/cfg/PSVR2-DriverKit/settings.conf");
	if (old != nullptr) {
		setenv(config, saved.c_str(), 1);
	} else {
		unsetenv(config);
	}
}

TEST_CASE("hand tracking modes: from settings.conf, and a start's own value wins")
{
#ifdef _WIN32
	static const char config[] = "LOCALAPPDATA";
#else
	static const char config[] = "XDG_CONFIG_HOME";
#endif
	const char *old = getenv(config);
	const std::string saved = old != nullptr ? old : "";
	char dir[] = "/tmp/ovrn-rate-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string kit = std::string(dir) + "/PSVR2-DriverKit", file = kit + "/settings.conf";
	REQUIRE(mkdir(kit.c_str(), 0700) == 0);
	setenv(config, dir, 1);
	auto applied = [&](const char *line) {
		FILE *f = fopen(file.c_str(), "w");
		REQUIRE(f != nullptr);
		fprintf(f, "HAND_TRACKING=1\n%s\n", line);
		fclose(f);
		return apply_hand_modes();
	};
	auto is = [](const char *key, const char *value) { return getenv(key) != nullptr && std::string(getenv(key)) == value; };
	unsetenv("PSVR2_HAND_RATE");
	unsetenv("PSVR2_HAND_CAMERAS");
	CHECK(applied("").empty());
	CHECK(applied("PSVR2_HAND_RATE=\nPSVR2_HAND_CAMERAS=").empty());
	CHECK(applied("PSVR2_HAND_RATE=7\nPSVR2_HAND_CAMERAS=3").empty());
	CHECK(getenv("PSVR2_HAND_RATE") == nullptr);
	CHECK(getenv("PSVR2_HAND_CAMERAS") == nullptr);
	CHECK(applied("PSVR2_HAND_RATE=30\nPSVR2_HAND_CAMERAS=4") == "PSVR2_HAND_RATE=30 PSVR2_HAND_CAMERAS=4");
	CHECK(is("PSVR2_HAND_RATE", "30"));
	CHECK(is("PSVR2_HAND_CAMERAS", "4"));
	unsetenv("PSVR2_HAND_CAMERAS");
	CHECK(applied("PSVR2_HAND_RATE=60\nPSVR2_HAND_CAMERAS=2") == "PSVR2_HAND_CAMERAS=2"); // the environment's 30 stays
	CHECK(is("PSVR2_HAND_RATE", "30"));
	CHECK(is("PSVR2_HAND_CAMERAS", "2"));
	unsetenv("PSVR2_HAND_RATE");
	unsetenv("PSVR2_HAND_CAMERAS");
	unlink(file.c_str());
	rmdir(kit.c_str());
	rmdir(dir);
	if (old != nullptr) {
		setenv(config, saved.c_str(), 1);
	} else {
		unsetenv(config);
	}
}
