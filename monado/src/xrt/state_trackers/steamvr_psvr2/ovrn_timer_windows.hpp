// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: 1 ms timers while the driver runs, the pose thread's steady 1 ms sleep, and its start ahead of time.
 *
 * Windows wakes sleeping threads every 15.6 ms unless a program asks for more, and Windows 11 ignores that wish from a
 * program without a visible window, which SteamVR's vrserver is. monado-service does the same for itself
 * (ipc_server_process.c); vrserver isn't ours, so here everything is put back at the end.
 *
 * The published call goes down to 1 ms, and between those ticks the pose thread's precise timer came late now and then.
 * With ticks of 0.5 ms it doesn't. Only ntdll's NtSetTimerResolution can ask for them, which Microsoft doesn't document:
 * looked up by name, and without it the 1 ms stays.
 * @ingroup st_ovrn
 */
#pragma once

#include "os/os_time.h"
#include "xrt/xrt_windows.h"

#include <timeapi.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

namespace ovrn {

class TimerResolution
{
public:
	TimerResolution() = default;
	TimerResolution(const TimerResolution &) = delete;
	TimerResolution &
	operator=(const TimerResolution &) = delete;
	~TimerResolution()
	{
		end();
	}

	//! What was done, for the log.
	const char *
	begin()
	{
		if (m_on) {
			return "already on";
		}
		m_on = timeBeginPeriod(1) == TIMERR_NOERROR;
		m_half = m_on && ask(5000);
		m_before = {};
		m_before.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
		// Windows before 11 has no such switch, and needs none.
		m_throttling = GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &m_before, sizeof(m_before));
		if (m_throttling) {
			PROCESS_POWER_THROTTLING_STATE s = m_before;
			s.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
			s.ControlMask |= PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
			s.StateMask &= ~(ULONG)PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
			m_throttling = SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof(s));
		}
		return !m_on ? "refused by Windows" : m_half ? (m_throttling ? "on, with 0.5 ms ticks, also without a window" : "on, with 0.5 ms ticks")
		                                             : (m_throttling ? "on, also without a window" : "on");
	}

	void
	end()
	{
		if (m_throttling) {
			m_before.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
			SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &m_before, sizeof(m_before));
			m_throttling = false;
		}
		if (m_half) {
			// Windows keeps one wish per process, and vrserver can have asked for 1 ms itself: back to that, not to none.
			ask(10000);
			m_half = false;
		}
		if (m_on) {
			timeEndPeriod(1);
			m_on = false;
		}
	}

private:
	//! Ticks of this many 100 ns for this process.
	static bool
	ask(ULONG ticks)
	{
		const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
		const auto set = ntdll == nullptr ? nullptr
		                                  : reinterpret_cast<LONG(NTAPI *)(ULONG, BOOLEAN, ULONG *)>(
		                                        GetProcAddress(ntdll, "NtSetTimerResolution"));
		ULONG now = 0;
		return set != nullptr && set(ticks, TRUE, &now) >= 0;
	}

	PROCESS_POWER_THROTTLING_STATE m_before = {};
	bool m_on = false;
	bool m_half = false;
	bool m_throttling = false;
};

/*!
 * Sleeps until a time of os_monotonic_get_ns's clock (clock_nanosleep with TIMER_ABSTIME on Linux). One thread.
 *
 * Even the precise timer goes off only every 0.5 ms or so. With deadlines 1 ms apart that made some steps 1.5 ms; neither
 * a higher priority nor MMCSS changed it. So it is set kEarlyNs early, and what's left after an early tick is waited for
 * awake. Measured on a busy PC (2026-12-24, 25 seconds each): with TimerResolution's 0.5 ms ticks 1 step in 100 was longer
 * than 1.23 ms in the worst second, for 6 % of one core; with 1 ms ticks 1.51 ms and 12 %. The ticks aren't regular enough
 * to line our steps up with them instead.
 */
class SleepUntil
{
public:
	static constexpr int64_t kTickNs = 500000;
	static constexpr int64_t kEarlyNs = 350000;

	SleepUntil()
	{
		// The precise kind is from Windows 10 1803 on; the plain one goes by timeBeginPeriod.
		m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
		if (m_timer == nullptr) {
			m_timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
		}
	}
	~SleepUntil()
	{
		if (m_timer != nullptr) {
			CloseHandle(m_timer);
		}
	}
	SleepUntil(const SleepUntil &) = delete;
	SleepUntil &
	operator=(const SleepUntil &) = delete;

	void
	operator()(int64_t at_ns)
	{
		const int64_t left = at_ns - kEarlyNs - os_monotonic_get_ns();
		if (left > 0) {
			LARGE_INTEGER due;
			due.QuadPart = -((left + 99) / 100); // in 100 ns, negative: from now
			if (m_timer != nullptr && SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)) {
				WaitForSingleObject(m_timer, INFINITE);
			} else {
				Sleep((DWORD)(left / 1000000));
			}
		}
		while (os_monotonic_get_ns() < at_ns) {
			YieldProcessor();
		}
	}

private:
	HANDLE m_timer = nullptr;
};

/*!
 * A thread that is through Windows' own start before there is work for it.
 *
 * A new thread first calls into every loaded DLL, one thread of the program at a time (the loader's lock). Measured for the
 * pose thread on 2026-12-24, 24 processors with 60 busy threads: 1 to 30 ms until its first line ran, also when a thread was
 * raised to the highest priority before it was let go; 0.07 to 0.09 ms, every time, for one that skipped the DLLs. So it isn't
 * its own turn it waits for, but that lock (whoever has it, probably, waits for a processor). Skipping the DLLs isn't for real
 * use (they'd miss what they set up for each thread), so the wait is had early instead.
 */
class ReadyThread
{
public:
	ReadyThread() = default;
	ReadyThread(const ReadyThread &) = delete;
	ReadyThread &
	operator=(const ReadyThread &) = delete;
	~ReadyThread()
	{
		stop();
	}

	void
	start(int priority)
	{
		stop();
		m_in = m_go = false;
		m_job = nullptr;
		m_thread = std::thread([this] {
			std::unique_lock<std::mutex> l(m_mutex);
			m_in = true;
			m_cv.notify_all();
			m_cv.wait(l, [this] { return m_go; });
			const std::function<void()> job = std::move(m_job);
			l.unlock();
			if (job) {
				job();
			}
		});
		SetThreadPriority((HANDLE)m_thread.native_handle(), priority);
	}

	//! Waits until it is through its start; false: not within @p ms.
	bool
	in(int ms)
	{
		std::unique_lock<std::mutex> l(m_mutex);
		return m_cv.wait_for(l, std::chrono::milliseconds(ms), [this] { return m_in; });
	}

	//! @p job runs on it now, or as soon as it is through its start.
	void
	go(std::function<void()> job)
	{
		{
			std::lock_guard<std::mutex> l(m_mutex);
			m_job = std::move(job);
			m_go = true;
		}
		m_cv.notify_all();
	}

	//! Waits for its end: that of its job, which the caller has asked to end, or at once if it never got one.
	void
	stop()
	{
		if (!m_thread.joinable()) {
			return;
		}
		{
			std::lock_guard<std::mutex> l(m_mutex);
			m_go = true;
		}
		m_cv.notify_all();
		m_thread.join();
	}

private:
	std::thread m_thread;
	std::mutex m_mutex;
	std::condition_variable m_cv;
	std::function<void()> m_job;
	bool m_in = false, m_go = false;
};

} // namespace ovrn
