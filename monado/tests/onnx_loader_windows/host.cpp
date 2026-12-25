// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  For tests_onnx_loader_windows: vrserver.exe's part. host.exe <plugin DLL> <model>; with "-" the model is opened by
 *         the program's own copy of the code.
 */
#include <windows.h>

#include <cstdio>
#include <cstring>

extern "C" int
open_model(const char *model);

int
main(int argc, char **argv)
{
	if (argc != 3) {
		return 2;
	}
	auto open = &open_model;
	if (strcmp(argv[1], "-") != 0) {
		const HMODULE plugin = LoadLibraryExA(argv[1], nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		open = plugin != nullptr ? (decltype(open))GetProcAddress(plugin, "open_model") : nullptr;
		if (open == nullptr) {
			printf("plugin not loaded: %lu\n", GetLastError());
			return 2;
		}
	}
	return open(argv[2]);
}
