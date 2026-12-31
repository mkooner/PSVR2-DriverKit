// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Room recognition from the PS VR2's RelocPre packets, so a saved playspace comes back where it was drawn.
 *
 * The headset doesn't keep its tracking frame across power cycles (each power-up starts at 0,0,0). Sony's driver
 * remembers the room from the headset's RelocPre stream (USB interface 9): a 640x640 room picture per packet from one of
 * the four cameras, with the camera's pinhole model and pose "B" (one reference on the headset, in the headset's
 * tracking frame) at the moment of the picture. Read from Sony's driver and from recordings 2026-12-02 (see the
 * room-reloc notes): B maps onto SteamVR's tracking frame as H = S * B * L (H the head pose, S per session, L fixed),
 * fitted to 0.05 deg / 0.1-1 cm.
 *
 * Here, on a worker thread (never the pose or USB thread):
 *  - every session builds a map: SIFT features of packets taken while the head turns slowly (< 50 deg/s; faster ones
 *    blur), matched with recent ones and triangulated with their camera poses (B and each camera's mount);
 *  - save(): the map goes to disk in the playspace's saved frame (as the playspace itself is saved);
 *  - with a saved map, packets are located in it (PnP); once enough agree, one gravity-aligned transform (yaw and
 *    shift) is fitted to all of them: saved frame -> this session's tracking frame, handed to the room code.
 * Offline on the 2026-12-02 19:14/19:16 sessions (power cycle between): the two directions agree to 0.2 deg / 2.5 cm.
 *
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_room.hpp"
#include "xrt/xrt_defines.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace ovrn {

class RoomRecognition
{
public:
	//! SteamVR's head pose (tracking frame) at host monotonic time @p ns; false if there's none.
	using HeadAt = std::function<bool(int64_t ns, struct xrt_pose *out)>;
	/*!
	 * The room was recognised: @p raw_from_saved places the saved playspace in this session (worker thread). Called
	 * again when more packets move the answer by 2 deg / 5 cm or more.
	 */
	using Recognised = std::function<void(const ovrd_room_transform &raw_from_saved, const std::string &summary)>;
	/*!
	 * How often the headset's own world moved while SteamVR's head pose went on from where the head was
	 * (psvr2_get_slam_reset_count; any thread). Poses from before and after don't belong together.
	 */
	using Restarts = std::function<uint32_t()>;

	/*!
	 * The floor was measured (ovrn_floor.hpp): its height in SteamVR's tracking frame, as @p HeadAt's poses (worker
	 * thread). Called again when it moves by 1 cm or more.
	 */
	using Floor = std::function<void(double y, const std::string &summary)>;

	/*!
	 * @p map_path the saved map (loaded if there, recognition runs only then), @p head the head poses, @p done called
	 * once when the room is recognised.
	 */
	static std::unique_ptr<RoomRecognition>
	create(const std::string &map_path,
	       HeadAt head,
	       Recognised done,
	       Restarts restarts = nullptr,
	       Floor floor = nullptr);

	virtual ~RoomRecognition() = default;

	//! A RelocPre transfer (USB thread): the parts needed are copied, the worker takes the newest.
	virtual void
	push(const uint8_t *packet, size_t size, int64_t host_ns) = 0;

	/*!
	 * The playspace was saved with @p raw_from_saved (saved frame -> this session's tracking frame): save this
	 * session's map in the saved frame too (worker thread, also again when the session ends).
	 */
	virtual void
	save(const ovrd_room_transform &raw_from_saved) = 0;

	//! A saved map was loaded (recognition is running or done).
	virtual bool
	has_map() const = 0;

	//! The worker has something to do (for the replay tool, which waits on it instead of the session's clock).
	virtual bool
	busy() = 0;
};

} // namespace ovrn
