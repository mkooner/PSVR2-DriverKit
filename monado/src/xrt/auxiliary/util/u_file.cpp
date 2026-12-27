// Copyright 2019-2021, Collabora, Ltd.
// Copyright 2024-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Very simple file opening functions, mostly using std::filesystem for portability.
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Pete Black <pblack@collabora.com>
 * @ingroup aux_util
 */

#include "xrt/xrt_config_os.h"
#include "util/u_file.h"
#include "util/u_logging.h"

#ifndef XRT_OS_LINUX

#include "util/u_catch_guard.hpp"
#include "util/u_free_deleter.hpp"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <filesystem>
#include <memory>
namespace fs = std::filesystem;


/*
 *
 * Helpers
 *
 */

#ifdef XRT_OS_OSX
static inline errno_t
fopen_s(FILE **f, const char *name, const char *mode)
{
	FILE *file = nullptr;
	errno_t ret = 0;

	assert(f);

	file = fopen(name, mode);

	if (file == nullptr) {
		ret = errno;
	}

	*f = file;

	return ret;
}
#endif // XRT_OS_OSX

static inline fs::path
get_config_path()
{
#ifdef XRT_OS_WINDOWS
	char *raw_buffer = nullptr;
	errno_t ret = _dupenv_s(&raw_buffer, nullptr, "LOCALAPPDATA");
	if (ret != 0 || raw_buffer == nullptr) {
		return {};
	}

	std::unique_ptr<char, xrt::auxiliary::util::FreeDeleter> buffer(raw_buffer);

	auto local_app_data = fs::path{buffer.get()};

	return local_app_data / "monado";
#elif defined(XRT_OS_OSX)
	// The same folder as on Linux.
	const char *xdg_config = getenv("XDG_CONFIG_HOME");
	if (xdg_config != nullptr && xdg_config[0] != '\0') {
		return fs::path(xdg_config) / "monado";
	}
	const char *home_dir = getenv("HOME");
	if (home_dir != nullptr && home_dir[0] != '\0') {
		return fs::path(home_dir) / ".config" / "monado";
	}
	return {};
#else
	const char *xdg_home = getenv("XDG_CONFIG_HOME");
	const char *home = getenv("HOME");
	if (xdg_home != NULL) {
		return fs::path(xdg_home) / "monado";
	}
	if (home != NULL) {
		return fs::path(home) / "monado";
	}
	return {};
#endif
}


/*
 *
 * 'Exported' functions.
 *
 */

int
u_file_get_config_dir(char *out_path, size_t out_path_size)
try {
	auto config_path = get_config_path();
	if (config_path.empty()) {
		return -1;
	}
	auto config_path_string = config_path.string();
	return snprintf(out_path, out_path_size, "%s", config_path_string.c_str());
}
U_CATCH_GUARDS_WITH_RETURN(-1)

int
u_file_get_path_in_config_dir(const char *filename, char *out_path, size_t out_path_size)
try {
	auto config_path = get_config_path();
	if (config_path.empty()) {
		return -1;
	}
	auto path_string = (config_path / filename).string();
	return snprintf(out_path, out_path_size, "%s", path_string.c_str());
}
U_CATCH_GUARDS_WITH_RETURN(-1)

FILE *
u_file_open_file_in_config_dir(const char *filename, const char *mode)
try {
	auto config_path = get_config_path();
	if (config_path.empty()) {
		return NULL;
	}

	auto file_path_string = (config_path / filename).string();
	FILE *file = nullptr;
	errno_t ret = fopen_s(&file, file_path_string.c_str(), mode);
	if (ret == 0) {
		return file;
	}

	// Try creating the path, using error_code so it doesn't throw into C callers.
	auto directory = (config_path / filename).parent_path();
	std::error_code ec;
	fs::create_directories(directory, ec);
	if (ec) {
		U_LOG_E("Failed to create '%s': %s", directory.string().c_str(), ec.message().c_str());
	}

	// Do not report open error.
	ret = fopen_s(&file, file_path_string.c_str(), mode);
	if (ret == 0) {
		return file;
	}

	return nullptr;
}
U_CATCH_GUARDS_WITH_RETURN(nullptr)

FILE *
u_file_open_file_in_config_dir_subpath(const char *subpath, const char *filename, const char *mode)
try {
	auto path_string = (fs::path(subpath) / filename).string();
	return u_file_open_file_in_config_dir(path_string.c_str(), mode);
}
U_CATCH_GUARDS_WITH_RETURN(nullptr)

#endif // !XRT_OS_LINUX
