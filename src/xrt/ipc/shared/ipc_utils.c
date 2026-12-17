// Copyright 2022, Magic Leap, Inc.
// Copyright 2020-2023, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  IPC util helpers.
 * @author Julian Petrov <jpetrov@magicleap.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup ipc_shared
 */

#include "ipc_utils.h"

#ifdef XRT_OS_WINDOWS
#include "util/u_windows.h"
#endif

#if defined(XRT_OS_LINUX) && !defined(XRT_OS_ANDROID)
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#endif


/*
 *
 * Misc utils 'exported' functions.
 *
 */

#ifdef XRT_OS_WINDOWS
const char *
ipc_winerror(DWORD err)
{
	static char s_buf[4096]; // N.B. Not thread-safe. If needed, use a thread var
	return u_winerror(s_buf, sizeof(s_buf), err, false);
}
#else
void
_a_function_to_not_create_an_empty_compile_unit(void)
{
	// To avoid warnings.
}
#endif

#if defined(XRT_OS_LINUX) && !defined(XRT_OS_ANDROID)
size_t
ipc_abstract_socket_address(const char *socket_filename, struct sockaddr_un *out_addr)
{
	memset(out_addr, 0, sizeof(*out_addr));
	out_addr->sun_family = AF_UNIX;
	// sun_path[0] stays 0: an abstract name, the rest of the address (not NUL terminated) is the name.
	const int n = snprintf(out_addr->sun_path + 1, sizeof(out_addr->sun_path) - 1, "%s-%u", socket_filename,
	                       (unsigned)getuid());
	if (n <= 0 || (size_t)n >= sizeof(out_addr->sun_path) - 1) {
		return 0;
	}
	return offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)n;
}
#endif
