// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: one job at a time on a thread of its own (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <pthread.h>

namespace xrt::tracking::hand::mercury {

/*!
 * Owned by one thread (the tracker's), which starts a job, goes on, and later takes it. The job's data belongs to the
 * job from start() until take() or discard() returned true / returned. Ends with the job it's running.
 */
class BackgroundJob
{
public:
	BackgroundJob() = default;
	BackgroundJob(const BackgroundJob &) = delete;
	BackgroundJob &
	operator=(const BackgroundJob &) = delete;

	~BackgroundJob()
	{
		stop();
	}

	//! False: one is running, or done and not taken yet, or stopped.
	bool
	start(std::function<void()> job)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_quit || m_state != State::Idle) {
			return false;
		}
		if (!m_thread.joinable()) {
			m_thread = std::thread(&BackgroundJob::loop, this);
		}
		m_job = std::move(job);
		m_state = State::Running;
		m_changed.notify_all();
		return true;
	}

	//! True, once, when the job started last is done: its data is the owner's again.
	bool
	take()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_state != State::Done) {
			return false;
		}
		m_state = State::Idle;
		return true;
	}

	//! Waits for a running job; its result is forgotten. After this nothing runs.
	void
	discard()
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		m_changed.wait(lock, [&] { return m_state != State::Running; });
		m_state = State::Idle;
	}

	//! As discard, and no more jobs.
	void
	stop()
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_quit = true;
			m_changed.notify_all();
		}
		if (m_thread.joinable()) {
			m_thread.join();
		}
	}

private:
	enum class State
	{
		Idle,
		Running,
		Done,
	};

	void
	loop()
	{
#ifdef __APPLE__
		pthread_setname_np("HT bg job"); // it names the calling thread
#else
		pthread_setname_np(pthread_self(), "HT bg job");
#endif
		std::unique_lock<std::mutex> lock(m_mutex);
		while (true) {
			m_changed.wait(lock, [&] { return m_quit || m_state == State::Running; });
			if (m_state != State::Running) {
				return; // quit, nothing left to do
			}
			std::function<void()> job = std::move(m_job);
			m_job = nullptr;
			lock.unlock();
			try {
				job();
			} catch (...) {
				// The job's own outputs say it failed (they're cleared before it starts).
			}
			job = nullptr;
			lock.lock();
			m_state = State::Done;
			m_changed.notify_all();
		}
	}

	std::mutex m_mutex;
	std::condition_variable m_changed;
	State m_state = State::Idle;
	bool m_quit = false;
	std::function<void()> m_job;
	std::thread m_thread;
};

} // namespace xrt::tracking::hand::mercury
