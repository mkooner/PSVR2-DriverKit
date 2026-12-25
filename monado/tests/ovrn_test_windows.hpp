// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: the POSIX calls the SteamVR driver's tests use beside the driver's own (ovrn_settings.hpp has setenv).
 */
#pragma once

#include "../src/xrt/state_trackers/steamvr_psvr2/ovrn_settings.hpp"

#include <unistd.h>

#include <BaseTsd.h>

typedef SSIZE_T ssize_t;

static inline int
unsetenv(const char *name)
{
	return _putenv_s(name, "");
}

/*!
 * Windows' loader, taken by the calling thread: a thread that starts now waits before its first line until this is released.
 * Windows itself takes it while a DLL loads and while a thread starts or ends. (ntdll, not documented by Microsoft.)
 */
class LoaderTaken
{
public:
	explicit LoaderTaken(bool take = true)
	{
		const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
		const auto lock = reinterpret_cast<LONG(NTAPI *)(ULONG, ULONG *, ULONG_PTR *)>(GetProcAddress(ntdll, "LdrLockLoaderLock"));
		m_unlock = reinterpret_cast<LONG(NTAPI *)(ULONG, ULONG_PTR)>(GetProcAddress(ntdll, "LdrUnlockLoaderLock"));
		m_taken = take && lock != nullptr && m_unlock != nullptr && lock(0, nullptr, &m_cookie) >= 0;
	}
	~LoaderTaken()
	{
		release();
	}
	LoaderTaken(const LoaderTaken &) = delete;
	LoaderTaken &
	operator=(const LoaderTaken &) = delete;

	bool
	taken() const
	{
		return m_taken;
	}
	void
	release()
	{
		if (m_taken) {
			m_unlock(0, m_cookie);
			m_taken = false;
		}
	}

private:
	LONG(NTAPI *m_unlock)(ULONG, ULONG_PTR) = nullptr;
	ULONG_PTR m_cookie = 0;
	bool m_taken = false;
};

//! SteamVR where Steam installs it, for the tests that also run with Valve's hand (empty: not there).
static inline std::string
windows_steamvr()
{
	const char *programs = getenv("ProgramFiles(x86)");
	return programs == nullptr ? std::string() : std::string(programs) + "/Steam/steamapps/common/SteamVR";
}
