// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Opening a DLL and finding which one an address is in as <dlfcn.h> does, for MSVC (see
 *         xrt_msvc_compat_windows.h).
 */
#pragma once

#include "xrt/xrt_windows.h"

#include <stdio.h>
#include <string.h>

#define RTLD_LAZY 1
#define RTLD_NOW 2
#define RTLD_GLOBAL 0
#define RTLD_LOCAL 0

typedef struct
{
	const char *dli_fname; //!< with forward slashes, as the shared code cuts paths; valid until this thread's next dladdr
} Dl_info;

//! A DLL named by its whole path also finds the DLLs it needs in its own folder.
static __inline void *
dlopen(const char *name, int flags)
{
	char path[MAX_PATH];
	const int n = snprintf(path, sizeof(path), "%s", name);
	(void)flags;
	if (n <= 0 || n >= (int)sizeof(path)) {
		SetLastError(ERROR_FILENAME_EXCED_RANGE);
		return NULL;
	}
	for (char *c = path; *c != '\0'; c++) {
		*c = *c == '/' ? '\\' : *c;
	}
	if (path[1] == ':' || path[0] == '\\') {
		return (void *)LoadLibraryExA(path, NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR);
	}
	return (void *)LoadLibraryA(path);
}

static __inline void *
dlsym(void *library, const char *name)
{
	return (void *)GetProcAddress((HMODULE)library, name);
}

static __inline int
dlclose(void *library)
{
	return FreeLibrary((HMODULE)library) ? 0 : -1;
}

//! The last error's number and text. Unlike POSIX's it isn't cleared, so only call it after a failure.
static __inline char *
dlerror(void)
{
	static __declspec(thread) char text[320];
	const DWORD error = GetLastError();
	const int n = snprintf(text, sizeof(text), "error %lu: ", error);
	const DWORD m = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error, 0, text + n,
	                               (DWORD)(sizeof(text) - n), NULL);
	text[n + m] = '\0';
	for (char *end = text + n + m; end > text && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ');) {
		*--end = '\0';
	}
	return text;
}

//! Not 0: found, as POSIX's.
static __inline int
dladdr(const void *address, Dl_info *info)
{
	static __declspec(thread) char path[MAX_PATH];
	HMODULE module = NULL;
	if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                        (const char *)address, &module)) {
		return 0;
	}
	const DWORD n = GetModuleFileNameA(module, path, sizeof(path));
	if (n == 0 || n >= sizeof(path)) {
		return 0;
	}
	for (char *c = path; *c != '\0'; c++) {
		*c = *c == '\\' ? '/' : *c;
	}
	info->dli_fname = path;
	return 1;
}
