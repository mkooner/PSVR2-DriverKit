// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Renaming a file onto one that may exist, as writing a file safely does (a new file, then renamed over the old).
 * @ingroup aux_os
 */
#pragma once

#include "xrt/xrt_config_os.h"

#ifdef XRT_OS_WINDOWS
#include "xrt/xrt_windows.h"

/*!
 * Windows' rename() refuses when the new name exists. This one is refused too while another program has either file open,
 * which virus scanners and indexers do for a moment after a file was written (seen in 2 of 50 runs of tests_ovrn_room):
 * tried again for up to 0.2 s. 0: done, as rename().
 */
static inline int
os_rename_over(const char *from, const char *to)
{
	for (int i = 0;; i++) {
		if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING)) {
			return 0;
		}
		const DWORD error = GetLastError();
		if ((error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) || i == 20) {
			return -1;
		}
		Sleep(10);
	}
}
#define XRT_RENAME(from, to) os_rename_over(from, to)
#elif defined(XRT_OS_OSX)
#include <stdio.h>
#define XRT_RENAME(from, to) rename(from, to) // POSIX, as on Linux: replaces an existing file
#else
#include <stdio.h>
#define XRT_RENAME(from, to) rename(from, to)
#endif
