// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The tracked hands in shared memory: the driver writes, the hand renderer (targets/steamvr_hand_view) reads.
 *
 * One sequence lock a hand: the writer never waits and takes no lock, so no reader can hold the driver up; a reader that
 * meets a write in progress tries again. Positions are in SteamVR's raw tracking universe (the room transform applied).
 * @ingroup st_ovrn
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#ifdef _WIN32
#include "ovrn_shared_memory_windows.hpp"

#include <unistd.h> // clock_gettime
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

namespace ovrn::share {

constexpr uint32_t kMagic = 0x48325650;
constexpr uint32_t kVersion = 5;
constexpr int kJoints = 26; //!< OpenXR's hand joints

struct Hand
{
	uint32_t active = 0;
	uint32_t valid = 0;    //!< a bit a joint
	int64_t seen_ns = 0;   //!< the tracker's time of the joints (monotonic)
	int64_t stored_ns = 0; //!< when the driver stored them (monotonic)
	int64_t at_ns = 0;     //!< the moment they're for: when they're seen (monotonic)
	float pos[kJoints][3] = {};
	float ray_pos[3] = {}; //!< the dashboard laser
	float ray_dir[3] = {}; //!< all 0: none
	uint32_t ray_held = 0;   //!< it's held still for a click
	uint32_t click_down = 0; //!< the dashboard's click
	uint32_t pinch_down = 0; //!< the pinch (the trigger)
	uint32_t lock_down = 0;  //!< the dashboard's pointer is asked to stay
	uint32_t held = 0;       //!< not seen now: the tracker's last hand, kept for a moment
	uint32_t unused = 0;
};
constexpr size_t kWords = sizeof(Hand) / 4;
static_assert(sizeof(Hand) % 4 == 0);

struct Slot
{
	std::atomic<uint32_t> seq;
	std::atomic<uint32_t> words[kWords];
};

struct Block
{
	std::atomic<uint32_t> magic;
	std::atomic<uint32_t> version;
	std::atomic<int64_t> alive_ns;
	Slot hand[2];
};
static_assert(std::atomic<uint32_t>::is_always_lock_free && std::atomic<int64_t>::is_always_lock_free);

inline int64_t
nowNs()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

inline std::string
defaultName()
{
#ifdef _WIN32
	return "/psvr2_hands"; // (each user's session has names of its own)
#else
	return "/psvr2_hands_" + std::to_string(getuid());
#endif
}

//! @p p moved by the room transform: turned by @p q (any struct with x, y, z, w, by name), then shifted by @p t.
template <typename Q, typename V>
inline void
toWorld(const Q &q, const V &t, const V &p, float out[3])
{
	const double tx = 2 * (q.y * p.z - q.z * p.y), ty = 2 * (q.z * p.x - q.x * p.z), tz = 2 * (q.x * p.y - q.y * p.x);
	out[0] = (float)(p.x + q.w * tx + (q.y * tz - q.z * ty) + t.x);
	out[1] = (float)(p.y + q.w * ty + (q.z * tx - q.x * tz) + t.y);
	out[2] = (float)(p.z + q.w * tz + (q.x * ty - q.y * tx) + t.z);
}

inline void
store(Slot &s, const Hand &h)
{
	uint32_t w[kWords];
	std::memcpy(w, &h, sizeof(h));
	const uint32_t seq = s.seq.load(std::memory_order_relaxed);
	s.seq.store(seq + 1, std::memory_order_relaxed);
	std::atomic_thread_fence(std::memory_order_release);
	for (size_t i = 0; i < kWords; i++) {
		s.words[i].store(w[i], std::memory_order_relaxed);
	}
	s.seq.store(seq + 2, std::memory_order_release);
}

//! False: a write was in progress every time.
inline bool
load(const Slot &s, Hand &out)
{
	for (int tries = 0; tries < 100; tries++) {
		const uint32_t before = s.seq.load(std::memory_order_acquire);
		if (before & 1) {
			continue;
		}
		uint32_t w[kWords];
		for (size_t i = 0; i < kWords; i++) {
			w[i] = s.words[i].load(std::memory_order_relaxed);
		}
		std::atomic_thread_fence(std::memory_order_acquire);
		if (s.seq.load(std::memory_order_relaxed) == before) {
			std::memcpy(&out, w, sizeof(out));
			return true;
		}
	}
	return false;
}

//! The driver's end. One thread writes.
class Writer
{
public:
	explicit Writer(std::string name = defaultName()) : m_name(std::move(name))
	{
#ifdef _WIN32
		m_block = static_cast<Block *>(createMemory(m_name, sizeof(Block), &m_handle));
		if (m_block == nullptr) {
			return;
		}
		// Another writer's if there is one (Linux makes a fresh one): as new, also when that one ended in a write.
		m_block->magic.store(0);
		m_block->alive_ns.store(0);
		for (Slot &s : m_block->hand) {
			s.seq.store(0);
			store(s, Hand{});
		}
#else
		// A fresh one each time: a reader still holding an old driver's sees it go stale and opens this one.
		shm_unlink(m_name.c_str());
		const int fd = shm_open(m_name.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
		if (fd < 0) {
			return;
		}
		if (ftruncate(fd, sizeof(Block)) == 0) {
			void *p = mmap(nullptr, sizeof(Block), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			m_block = p == MAP_FAILED ? nullptr : static_cast<Block *>(p);
		}
		close(fd);
		if (m_block == nullptr) {
			shm_unlink(m_name.c_str());
			return;
		}
#endif
		m_block->version.store(kVersion);
		m_block->magic.store(kMagic, std::memory_order_release);
	}
	~Writer()
	{
		if (m_block != nullptr) {
			m_block->alive_ns.store(0);
#ifdef _WIN32
			closeMemory(m_block, m_handle);
#else
			munmap(m_block, sizeof(Block));
			shm_unlink(m_name.c_str());
#endif
		}
	}
	Writer(const Writer &) = delete;
	Writer &
	operator=(const Writer &) = delete;

	bool
	ok() const
	{
		return m_block != nullptr;
	}

	void
	put(int hand, const Hand &h)
	{
		if (m_block != nullptr) {
			store(m_block->hand[hand], h);
			m_block->alive_ns.store(h.stored_ns, std::memory_order_release);
		}
	}

private:
	std::string m_name;
	Block *m_block = nullptr;
#ifdef _WIN32
	HANDLE m_handle = nullptr;
#endif
};

//! The renderer's end, read only.
class Reader
{
public:
	explicit Reader(std::string name = defaultName()) : m_name(std::move(name)) {}
	~Reader()
	{
		drop();
	}
	Reader(const Reader &) = delete;
	Reader &
	operator=(const Reader &) = delete;

	//! Whether a driver is writing; opens (again) when there is none.
	bool
	alive(int64_t now, int64_t stale_ns = 1000000000)
	{
		if (m_block != nullptr && now - m_block->alive_ns.load(std::memory_order_acquire) > stale_ns) {
			drop();
		}
		if (m_block == nullptr && now >= m_next) {
			m_next = now + 250000000;
			open();
		}
		return m_block != nullptr && now - m_block->alive_ns.load(std::memory_order_acquire) <= stale_ns;
	}

	bool
	get(int hand, Hand &out) const
	{
		return m_block != nullptr && load(m_block->hand[hand], out);
	}

private:
	void
	open()
	{
#ifdef _WIN32
		m_block = static_cast<const Block *>(openMemory(m_name, sizeof(Block)));
#else
		const int fd = shm_open(m_name.c_str(), O_RDONLY | O_CLOEXEC, 0);
		if (fd < 0) {
			return;
		}
		struct stat st = {};
		if (fstat(fd, &st) == 0 && st.st_uid == getuid() && st.st_size == (off_t)sizeof(Block)) {
			void *p = mmap(nullptr, sizeof(Block), PROT_READ, MAP_SHARED, fd, 0);
			m_block = p == MAP_FAILED ? nullptr : static_cast<const Block *>(p);
		}
		close(fd);
#endif
		if (m_block != nullptr && (m_block->magic.load(std::memory_order_acquire) != kMagic ||
		                           m_block->version.load() != kVersion)) {
			drop();
		}
	}
	void
	drop()
	{
		if (m_block != nullptr) {
#ifdef _WIN32
			closeMemory(m_block);
#else
			munmap(const_cast<Block *>(m_block), sizeof(Block));
#endif
			m_block = nullptr;
		}
	}

	std::string m_name;
	const Block *m_block = nullptr;
	int64_t m_next = 0;
};

/*!
 * The other way: what the hand renderer, a client of SteamVR, can ask and the driver can't. Its own memory, so each end
 * writes only its own.
 */
struct BackBlock
{
	std::atomic<uint32_t> magic;
	std::atomic<uint32_t> version;
	std::atomic<int64_t> alive_ns;
	std::atomic<uint32_t> laser; //!< the device with the dashboard's laser; kNoDevice: none
	std::atomic<uint32_t> menus; //!< 1: that laser is on the dashboard's own panels (not a flat game's screen, not beside them)
};
constexpr uint32_t kNoDevice = 0xffffffffu;
constexpr uint32_t kBackVersion = 2;

inline std::string
backName()
{
#ifdef _WIN32
	return "/psvr2_hands_back";
#else
	return "/psvr2_hands_back_" + std::to_string(getuid());
#endif
}

//! The renderer's end.
class BackWriter
{
public:
	explicit BackWriter(std::string name = backName()) : m_name(std::move(name))
	{
#ifdef _WIN32
		m_block = static_cast<BackBlock *>(createMemory(m_name, sizeof(BackBlock), &m_handle));
		if (m_block == nullptr) {
			return;
		}
		m_block->magic.store(0); // perhaps another's, as in Writer
		m_block->alive_ns.store(0);
		m_block->menus.store(0);
#else
		shm_unlink(m_name.c_str());
		const int fd = shm_open(m_name.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
		if (fd < 0) {
			return;
		}
		if (ftruncate(fd, sizeof(BackBlock)) == 0) {
			void *p = mmap(nullptr, sizeof(BackBlock), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			m_block = p == MAP_FAILED ? nullptr : static_cast<BackBlock *>(p);
		}
		close(fd);
		if (m_block == nullptr) {
			shm_unlink(m_name.c_str());
			return;
		}
#endif
		m_block->laser.store(kNoDevice);
		m_block->version.store(kBackVersion);
		m_block->magic.store(kMagic, std::memory_order_release);
	}
	~BackWriter()
	{
		if (m_block != nullptr) {
			m_block->alive_ns.store(0);
#ifdef _WIN32
			closeMemory(m_block, m_handle);
#else
			munmap(m_block, sizeof(BackBlock));
			shm_unlink(m_name.c_str());
#endif
		}
	}
	BackWriter(const BackWriter &) = delete;
	BackWriter &
	operator=(const BackWriter &) = delete;

	void
	put(int64_t now, uint32_t laser, bool menus = false)
	{
		if (m_block != nullptr) {
			m_block->laser.store(laser, std::memory_order_relaxed);
			m_block->menus.store(menus ? 1 : 0, std::memory_order_relaxed);
			m_block->alive_ns.store(now, std::memory_order_release);
		}
	}

private:
	std::string m_name;
	BackBlock *m_block = nullptr;
#ifdef _WIN32
	HANDLE m_handle = nullptr;
#endif
};

//! The driver's end, read only. Never waits; without a renderer it looks for one now and then.
class BackReader
{
public:
	explicit BackReader(std::string name = backName()) : m_name(std::move(name)) {}
	~BackReader()
	{
		drop();
	}
	BackReader(const BackReader &) = delete;
	BackReader &
	operator=(const BackReader &) = delete;

	//! The device with the laser; kNoDevice: none, or nobody says (any more).
	uint32_t
	laser(int64_t now)
	{
		return fresh(now) ? m_block->laser.load(std::memory_order_relaxed) : kNoDevice;
	}

	//! Whether the laser is on the dashboard's own panels; false too when nobody says.
	bool
	menus(int64_t now)
	{
		return fresh(now) && m_block->menus.load(std::memory_order_relaxed) != 0;
	}

private:
	static constexpr int64_t kStaleNs = 150000000;

	bool
	fresh(int64_t now)
	{
		if (m_block != nullptr && now - m_block->alive_ns.load(std::memory_order_acquire) > kStaleNs) {
			if (now >= m_next) {
				drop(); // perhaps a new one has taken its place
			} else {
				return false;
			}
		}
		if (m_block == nullptr) {
			if (now < m_next) {
				return false;
			}
			m_next = now + 500000000;
			open();
			if (m_block == nullptr || now - m_block->alive_ns.load(std::memory_order_acquire) > kStaleNs) {
				return false;
			}
		}
		return true;
	}

	void
	open()
	{
#ifdef _WIN32
		m_block = static_cast<const BackBlock *>(openMemory(m_name, sizeof(BackBlock)));
#else
		const int fd = shm_open(m_name.c_str(), O_RDONLY | O_CLOEXEC, 0);
		if (fd < 0) {
			return;
		}
		struct stat st = {};
		if (fstat(fd, &st) == 0 && st.st_uid == getuid() && st.st_size == (off_t)sizeof(BackBlock)) {
			void *p = mmap(nullptr, sizeof(BackBlock), PROT_READ, MAP_SHARED, fd, 0);
			m_block = p == MAP_FAILED ? nullptr : static_cast<const BackBlock *>(p);
		}
		close(fd);
#endif
		if (m_block != nullptr && (m_block->magic.load(std::memory_order_acquire) != kMagic ||
		                           m_block->version.load() != kBackVersion)) {
			drop();
		}
	}
	void
	drop()
	{
		if (m_block != nullptr) {
#ifdef _WIN32
			closeMemory(m_block);
#else
			munmap(const_cast<BackBlock *>(m_block), sizeof(BackBlock));
#endif
			m_block = nullptr;
		}
	}

	std::string m_name;
	const BackBlock *m_block = nullptr;
	int64_t m_next = 0;
};

} // namespace ovrn::share
