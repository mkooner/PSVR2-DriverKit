// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*
 * What our OpenXR layer (XR_APILAYER_psvr2) and our SteamVR driver tell each other, in POSIX shared memory
 * (/dev/shm/psvr2-xr-link, made by the driver). The same struct is in the driver:
 * monado/src/xrt/state_trackers/steamvr_psvr2/ovrn_xr_link.h. Change both together, and the version.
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
