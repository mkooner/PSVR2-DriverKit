// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The real floor for monado-service: SteamVR's Room Setup as our SteamVR driver saved it, no SteamVR needed.
 *
 * The headset starts every session with a new zero point and doesn't know the floor. Our SteamVR driver saves what Room
 * Setup made (ovrd_playspace.json) and a map of the room beside it (ovrd_room_map.bin). Both are only read here: the room
 * is looked for in the headset's room pictures (ovrn_reloc.hpp), and the stage goes to the saved standing origin.
 * @ingroup ipc
 */

#include "room_windows.h"
#include "room_floor.hpp"

#include "ovrn_reloc.hpp"

#include "xrt/xrt_device.h"
#include "xrt/xrt_passthrough.h"
#include "xrt/xrt_space.h"
#include "xrt/xrt_tracking.h"
#include "math/m_space.h"
#include "util/u_file.h"
#include "util/u_json.h" // psvr2_interface.h uses cJSON
#include "util/u_logging.h"

#include "psvr2/psvr2_interface.h"

#include <memory>
#include <mutex>

namespace {

struct ServiceRoom
{
	struct xrt_device *head = nullptr;
	struct xrt_space_overseer *xso = nullptr;
	std::string universe;
	std::mutex mutex; //!< for recognition, the USB thread uses it
	std::unique_ptr<ovrn::RoomRecognition> recognition;
};

ServiceRoom g_room;

bool
headAt(int64_t ns, struct xrt_pose *out)
{
	struct xrt_device *d = g_room.head;
	struct xrt_space_relation r = XRT_SPACE_RELATION_ZERO;
	if (xrt_device_get_tracked_pose(d, XRT_INPUT_GENERIC_HEAD_POSE, ns, &r) != XRT_SUCCESS ||
	    (r.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT) == 0) {
		return false;
	}
	struct xrt_relation_chain chain = {};
	m_relation_chain_push_relation(&chain, &r);
	m_relation_chain_push_pose_if_not_identity(&chain, &d->tracking_origin->initial_offset);
	m_relation_chain_resolve(&chain, &r);
	*out = r.pose;
	// The pictures' pose is the headset's own, without what's added to it (as in the SteamVR driver).
	const struct xrt_vec3 added = psvr2_get_room_correction(d);
	out->position.x -= added.x;
	out->position.y -= added.y;
	out->position.z -= added.z;
	return true;
}

//! The recognition's thread; again when more pictures move the answer.
void
recognised(const ovrd_room_transform &raw_from_saved, const std::string &summary)
{
	ovrd_room_transform T = raw_from_saved;
	const struct xrt_vec3 added = psvr2_get_room_correction(g_room.head);
	T.translation.x += added.x;
	T.translation.y += added.y;
	T.translation.z += added.z;

	struct xrt_pose stage, was;
	if (!service_room_stage(g_room.universe, T, &stage) ||
	    xrt_space_overseer_get_reference_space_offset(g_room.xso, XRT_SPACE_REFERENCE_TYPE_STAGE, &was) != XRT_SUCCESS) {
		U_LOG_W("Room Setup: recognised, but the floor couldn't be placed");
		return;
	}
	// Re-centered by the user: the middle and forward stay theirs, the floor is the room's.
	const struct xrt_passthrough_source *source = g_room.head->hmd->passthrough;
	// (An atomic load as xrt_msvc_compat_windows.h does it for C.)
	const bool recentered = source != nullptr && *(const volatile bool *)&source->recentered;
	if (recentered) {
		was.position.y = stage.position.y;
		stage = was;
	}
	if (xrt_space_overseer_set_reference_space_offset(g_room.xso, XRT_SPACE_REFERENCE_TYPE_STAGE, &stage) != XRT_SUCCESS) {
		U_LOG_W("Room Setup: recognised, but the floor couldn't be set");
		return;
	}
	U_LOG_I("Room Setup: the room is recognised, its floor is used: %.2f m from the guessed one%s (%s)", stage.position.y,
	        recentered ? ", middle and forward as re-centered" : "", summary.c_str());
}

//! USB thread.
void
packet(void *, const uint8_t *data, size_t size, int64_t host_ns)
{
	std::lock_guard<std::mutex> lock(g_room.mutex);
	if (g_room.recognition) {
		g_room.recognition->push(data, size, host_ns);
	}
}

} // namespace

extern "C" void
service_room_start(struct xrt_device *head, struct xrt_space_overseer *xso)
{
	if (head == nullptr || head->name != XRT_DEVICE_PSVR2 || xso == nullptr) {
		return;
	}
	char playspace[1024], map[1024];
	if (u_file_get_path_in_config_dir("ovrd_playspace.json", playspace, sizeof(playspace)) <= 0 ||
	    u_file_get_path_in_config_dir("ovrd_room_map.bin", map, sizeof(map)) <= 0) {
		return;
	}
	struct xrt_pose stage;
	if (!ovrd_room_load_playspace(playspace, &g_room.universe) ||
	    !service_room_stage(g_room.universe, ovrd_room_transform_identity(), &stage)) {
		U_LOG_I("Room Setup: none saved, the floor's height is a guess");
		return;
	}
	g_room.head = head;
	g_room.xso = xso;
	std::unique_ptr<ovrn::RoomRecognition> r = ovrn::RoomRecognition::create(
	    map, headAt, recognised, [] { return psvr2_get_slam_reset_count(g_room.head); });
	if (!r || !r->has_map()) {
		U_LOG_I("Room Setup: saved, but without a map of the room: the floor's height is a guess");
		return;
	}
	{
		std::lock_guard<std::mutex> lock(g_room.mutex);
		g_room.recognition = std::move(r);
	}
	U_LOG_I("Room Setup: a saved one is there, looking for the room; until then the floor's height is a guess");
	psvr2_set_reloc_callback(head, packet, nullptr);
}

extern "C" void
service_room_stop(void)
{
	std::unique_ptr<ovrn::RoomRecognition> r;
	{
		std::lock_guard<std::mutex> lock(g_room.mutex);
		r = std::move(g_room.recognition);
	}
	if (r) {
		psvr2_set_reloc_callback(g_room.head, nullptr, nullptr);
	}
	r.reset(); // joins its thread; nothing is saved
}
