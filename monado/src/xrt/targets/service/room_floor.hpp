// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The stage (floor, middle, forward) from a playspace saved by the SteamVR driver, once the room is recognised.
 * @ingroup ipc
 */

#pragma once

#include "ovrn_room.hpp"

#include "xrt/xrt_defines.h"

#include <cmath>
#include <string>

/*!
 * The saved playspace @p universe_json's standing origin in this session's tracking frame, @p raw_from_saved as the room
 * recognition gives it. An origin {translation t, yaw a} is at -t (ovrd_room_universe_placed). False: not a valid one.
 */
static inline bool
service_room_stage(const std::string &universe_json,
                   const ovrd_room_transform &raw_from_saved,
                   struct xrt_pose *out_stage)
{
	const std::string placed = ovrd_room_universe_placed(universe_json, raw_from_saved, nullptr);
	ovrd_room_universe_info info;
	if (placed.empty() || !ovrd_room_check_universe(placed, &info) || !info.has_standing) {
		return false;
	}
	const struct xrt_vec3 t = info.standing.position;
	if (!std::isfinite(t.x) || !std::isfinite(t.y) || !std::isfinite(t.z) || !std::isfinite(info.standing.yaw)) {
		return false;
	}
	out_stage->orientation = ovrd_room_quat_from_yaw(info.standing.yaw);
	out_stage->position = {-t.x, -t.y, -t.z};
	return true;
}
