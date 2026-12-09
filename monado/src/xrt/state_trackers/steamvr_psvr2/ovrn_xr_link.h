// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*
 * What our OpenXR layer (XR_APILAYER_psvr2) and our SteamVR driver tell each other, in POSIX shared memory
 * (/dev/shm/psvr2-xr-link, made by the driver). The same struct is in the layer:
 * tools/xr_layer/psvr2_xr_link.h (DriverKit). Change both together, and the version.
 *
 * Passthrough on SteamVR: SteamVR's OpenXR runtime offers games only OPAQUE. While the driver says it can put the
 * cameras behind a game (direct mode, cameras there: offer_ns kept fresh), the layer adds ALPHA_BLEND to what the game
 * is offered. A game that picks it is handed to SteamVR as OPAQUE (which SteamVR takes), and the layer says so here
 * (wants_ns, pid, the game's projection layer flags), so the driver blends the game's picture over the cameras.
 */
#pragma once

#include <stdint.h>

#ifndef PSVR2_XR_LINK_NAME // (tests use their own)
#define PSVR2_XR_LINK_NAME "/psvr2-xr-link"
#endif
#define PSVR2_XR_LINK_MAGIC 0x52583250u // "P2XR"
#define PSVR2_XR_LINK_VERSION 1u
//! The driver's offer counts this long after its last word (it renews it with every frame).
#define PSVR2_XR_LINK_OFFER_NS (2000LL * 1000 * 1000)
//! A game's wish counts this long after its last frame.
#define PSVR2_XR_LINK_WANTS_NS (250LL * 1000 * 1000)

struct psvr2_xr_link
{
	uint32_t magic;
	uint32_t version;
	//! Driver: CLOCK_MONOTONIC ns when it last said it can put the cameras behind a game.
	int64_t offer_ns;
	//! Layer: CLOCK_MONOTONIC ns of the last frame a game submitted with ALPHA_BLEND (given to SteamVR as OPAQUE).
	int64_t wants_ns;
	//! Layer: that game's process id.
	int32_t pid;
	//! Layer: XrCompositionLayerFlags of that frame's first projection layer (whether its alpha is premultiplied).
	uint32_t flags;
	//! Layer: frames handed over that way so far (all games, for the driver's log).
	uint64_t frames;
};

#ifdef __cplusplus
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace ovrn {

/*!
 * The driver's end of psvr2_xr_link: made when first used, kept for the process's life (the layer only opens it; a
 * stale offer_ns tells it the driver is gone).
 */
class XrLink
{
public:
	~XrLink()
	{
		if (m_mem != nullptr) {
			munmap((void *)m_mem, sizeof(*m_mem));
		}
	}

	//! We can put the cameras behind a game now (called with every frame).
	void
	offer(int64_t now_ns)
	{
		if (open()) {
			__atomic_store_n(&m_mem->offer_ns, now_ns, __ATOMIC_RELEASE);
		}
	}

	//! A game submitted ALPHA_BLEND frames until a moment ago (its layer flags, pid).
	bool
	wanted(int64_t now_ns, uint32_t *out_flags, int32_t *out_pid)
	{
		if (!open()) {
			return false;
		}
		const int64_t t = __atomic_load_n(&m_mem->wants_ns, __ATOMIC_ACQUIRE);
		if (t == 0 || now_ns - t > PSVR2_XR_LINK_WANTS_NS) {
			return false;
		}
		*out_flags = __atomic_load_n(&m_mem->flags, __ATOMIC_RELAXED);
		*out_pid = __atomic_load_n(&m_mem->pid, __ATOMIC_RELAXED);
		return true;
	}

	uint64_t
	frames()
	{
		return open() ? __atomic_load_n(&m_mem->frames, __ATOMIC_RELAXED) : 0;
	}

private:
	bool
	open()
	{
		if (m_mem != nullptr || m_failed) {
			return m_mem != nullptr;
		}
		m_failed = true;
		const int fd = shm_open(PSVR2_XR_LINK_NAME, O_RDWR | O_CREAT, 0600);
		if (fd < 0) {
			return false;
		}
		void *m = MAP_FAILED;
		if (ftruncate(fd, sizeof(struct psvr2_xr_link)) == 0) {
			m = mmap(nullptr, sizeof(struct psvr2_xr_link), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		}
		::close(fd);
		if (m == MAP_FAILED) {
			return false;
		}
		m_mem = static_cast<struct psvr2_xr_link *>(m);
		// A new driver: the last one's game is no game of ours (wants_ns 0); the layer checks the version first.
		__atomic_store_n(&m_mem->wants_ns, (int64_t)0, __ATOMIC_RELAXED);
		m_mem->version = PSVR2_XR_LINK_VERSION;
		__atomic_store_n(&m_mem->magic, PSVR2_XR_LINK_MAGIC, __ATOMIC_RELEASE);
		m_failed = false;
		return true;
	}

	struct psvr2_xr_link *m_mem = nullptr;
	bool m_failed = false;
};

} // namespace ovrn
#endif
