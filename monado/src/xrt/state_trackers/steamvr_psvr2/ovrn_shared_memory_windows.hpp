// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: the named memory two of our programs share (ovrn_hand_share.hpp has what is in it).
 *
 * Unlike POSIX shared memory it has no file: the name goes with the last open handle, the memory with the last program
 * that has it mapped, so nothing is left behind and there's nothing to unlink. "Local\": this user's session, where
 * SteamVR and the hand renderer both run.
 * @ingroup st_ovrn
 */
#pragma once

#include "xrt/xrt_windows.h"

#include <cstddef>
#include <string>

namespace ovrn::share {

//! POSIX's "/name" as Windows wants it.
inline std::string
windowsName(const std::string &name)
{
	return "Local\\" + name.substr(!name.empty() && name[0] == '/' ? 1 : 0);
}

/*!
 * For the writer; nullptr when it can't be had. @p out_handle keeps the name: closed with the memory. New memory is all 0;
 * another writer's by the same name comes back as it is, and the caller resets it.
 */
inline void *
createMemory(const std::string &name, size_t size, HANDLE *out_handle)
{
	const HANDLE h =
	    CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)size, windowsName(name).c_str());
	if (h == nullptr) {
		return nullptr;
	}
	void *p = MapViewOfFile(h, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, size);
	if (p == nullptr) {
		CloseHandle(h);
		return nullptr;
	}
	*out_handle = h;
	return p;
}

//! For a reader; nullptr when there's no writer, or its memory is smaller.
inline const void *
openMemory(const std::string &name, size_t size)
{
	const HANDLE h = OpenFileMappingA(FILE_MAP_READ, FALSE, windowsName(name).c_str());
	if (h == nullptr) {
		return nullptr;
	}
	const void *p = MapViewOfFile(h, FILE_MAP_READ, 0, 0, size);
	CloseHandle(h); // the view keeps the memory
	return p;
}

//! @p handle: the writer's.
inline void
closeMemory(const void *p, HANDLE handle = nullptr)
{
	UnmapViewOfFile(p);
	if (handle != nullptr) {
		CloseHandle(handle);
	}
}

} // namespace ovrn::share
