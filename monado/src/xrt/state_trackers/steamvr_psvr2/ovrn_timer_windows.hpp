// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: 1 ms timers while the driver runs, and the pose thread's steady 1 ms sleep.
 *
 * Windows wakes sleeping threads every 15.6 ms unless a program asks for more, and Windows 11 ignores that wish from a
 * program without a visible window, which SteamVR's vrserver is. monado-service does the same for itself
 * (ipc_server_process.c); vrserver isn't ours, so here everything is put back at the end.
 * @ingroup st_ovrn
 */
#pragma once

#include "os/os_time.h"
#include "xrt/xrt_windows.h"

#include <timeapi.h>

#include <cstdint>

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
		return !m_on ? "refused by Windows" : m_throttling ? "on, also without a window" : "on";
	}

	void
	end()
	{
		if (m_throttling) {
			m_before.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
			SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &m_before, sizeof(m_before));
			m_throttling = false;
		}
		if (m_on) {
			timeEndPeriod(1);
			m_on = false;
		}
	}

private:
	PROCESS_POWER_THROTTLING_STATE m_before = {};
	bool m_on = false;
	bool m_throttling = false;
};

/*!
 * Sleeps until a time of os_monotonic_get_ns's clock (clock_nanosleep with TIMER_ABSTIME on Linux). One thread.
 *
 * Even the precise timer goes off only every 0.5 ms or so. With deadlines 1 ms apart that made some steps 1.5 ms, more
 * than 1 in 100 in a third of the seconds measured; neither a higher priority nor MMCSS changed it. So it is set kEarlyNs
 * early, which takes the tick nearest to the deadline, and what's left after an early one is waited for awake: 99 of 100
 * steps are then at most 1.38 ms, also on a busy PC, for 3 to 6 % of one core (2026-12-24).
 */
class SleepUntil
{
public:
	static constexpr int64_t kEarlyNs = 250000; //!< half a tick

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

} // namespace ovrn
