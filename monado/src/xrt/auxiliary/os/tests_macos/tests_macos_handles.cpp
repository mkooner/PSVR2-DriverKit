// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests of the graphics buffer handles on macOS: file descriptors, or Metal textures.
 */

#include "util/u_handles.h"

#include "catch_amalgamated.hpp"

#ifdef XRT_MACOS_METAL_HANDLES

#ifndef XRT_GRAPHICS_BUFFER_HANDLE_IS_METAL_TEXTURE
#error "XRT_MACOS_METAL_HANDLES must choose Metal texture handles"
#endif

#include <CoreFoundation/CoreFoundation.h>

TEST_CASE("a Metal handle holds a reference of its own")
{
	// Any object does: the functions only retain and release. No GPU needed.
	CFMutableDataRef object = CFDataCreateMutable(kCFAllocatorDefault, 0);
	REQUIRE(CFGetRetainCount(object) == 1);

	xrt_graphics_buffer_handle_t handle = u_graphics_buffer_ref((void *)object);
	CHECK(handle == (void *)object);
	CHECK(xrt_graphics_buffer_is_valid(handle));
	CHECK(CFGetRetainCount(object) == 2);

	u_graphics_buffer_unref(&handle);
	CHECK_FALSE(xrt_graphics_buffer_is_valid(handle));
	CHECK(CFGetRetainCount(object) == 1);

	u_graphics_buffer_unref(&handle); // Again: nothing more to release.
	CHECK(CFGetRetainCount(object) == 1);
	CFRelease(object);
}

#else

#include <fcntl.h>
#include <unistd.h>

TEST_CASE("a file descriptor handle is a duplicate of its own")
{
	const int fd = open("/dev/null", O_RDONLY);
	REQUIRE(fd >= 0);

	xrt_graphics_buffer_handle_t handle = u_graphics_buffer_ref(fd);
	const int copy = handle;
	CHECK(copy != fd);
	CHECK(fcntl(copy, F_GETFD) != -1);

	u_graphics_buffer_unref(&handle);
	CHECK_FALSE(xrt_graphics_buffer_is_valid(handle));
	CHECK(fcntl(copy, F_GETFD) == -1);
	CHECK(fcntl(fd, F_GETFD) != -1);
	close(fd);
}

#endif

TEST_CASE("invalid and missing handles are left alone")
{
	xrt_graphics_buffer_handle_t handle = XRT_GRAPHICS_BUFFER_HANDLE_INVALID;
	CHECK_FALSE(xrt_graphics_buffer_is_valid(handle));
	CHECK_FALSE(xrt_graphics_buffer_is_valid(u_graphics_buffer_ref(handle)));
	u_graphics_buffer_unref(&handle);
	u_graphics_buffer_unref(nullptr);
	CHECK_FALSE(xrt_graphics_buffer_is_valid(handle));
}
