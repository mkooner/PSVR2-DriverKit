// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Two SteamVR 2.x interfaces Valve doesn't publish in openvr_driver.h, as far as the passthrough needs them:
 *         the frame queue SteamVR's camera view (Room View) reads ("/lighthouse/camera/raw_frames") and the path
 *         properties that describe the queue and each frame on it.
 *
 * The layouts (function order, argument and struct layout, version names) were referenced from PSVR2Toolkit's
 * implementation (github.com/BnuuySolutions/PSVR2Toolkit, MIT); the function order also matches Monado's own
 * declarations in drivers/steamvr_lh/interfaces (blockqueue.hpp, paths.hpp). This file is our own: only the calls our camera code
 * makes are named; the other functions stay as placeholders so every call lands in the slot SteamVR's object has
 * for it. Both version names are in SteamVR's vrserver. SteamVR returns null for them when it doesn't offer them;
 * the camera code then stays on the published IVRCameraComponent.
 * @ingroup st_ovrn
 */

#pragma once

#include "openvr_driver.h"

#include <cstddef>
#include <cstdint>

namespace ovrn::steamvr {

//! What SteamVR's frame queue calls return; 0 is success, the other values only mean a failure to us.
enum class QueueResult : int32_t
{
	Ok = 0,
};

/*!
 * The frame queue (version "IVRBlockQueue_005"): the driver creates a named queue of fixed-size blocks, fills one
 * block per camera frame and hands it over; SteamVR's camera view reads them.
 */
class FrameQueue
{
public:
	//! New queue at @p path with @p block_count blocks of @p data_bytes (+ @p header_bytes each).
	virtual QueueResult
	Create(vr::PropertyContainerHandle_t *out_queue,
	       const char *path,
	       uint32_t data_bytes,
	       uint32_t header_bytes,
	       uint32_t block_count,
	       uint32_t flags = 0) = 0;
	virtual void
	unused_connect() = 0;
	virtual QueueResult
	Destroy(vr::PropertyContainerHandle_t queue) = 0;
	//! A free block to write a frame into; @p out_buffer points at its data.
	virtual QueueResult
	AcquireWriteOnlyBlock(vr::PropertyContainerHandle_t queue,
	                      vr::PropertyContainerHandle_t *out_block,
	                      void **out_buffer) = 0;
	//! Hands the written block to the readers.
	virtual QueueResult
	ReleaseWriteOnlyBlock(vr::PropertyContainerHandle_t queue, vr::PropertyContainerHandle_t block) = 0;
	virtual void
	unused_wait_and_acquire_read() = 0;
	virtual void
	unused_acquire_read() = 0;
	virtual void
	unused_release_read() = 0;
	//! Whether anything (SteamVR's camera view) reads the queue now.
	virtual QueueResult
	QueueHasReader(vr::PropertyContainerHandle_t queue, bool *out_has_reader) = 0;
};

inline constexpr const char *kFrameQueueVersion = "IVRBlockQueue_005";

using PathHandle = uint64_t;

//! One property write for Paths::WritePathBatch (SteamVR's layout: 48 bytes on 64-bit, checked below).
struct PathWrite
{
	PathHandle path;
	vr::EPropertyWriteType write_type;
	vr::ETrackedPropertyError set_error;
	void *buffer;
	uint32_t buffer_bytes;
	vr::PropertyTypeTag_t tag;
	vr::ETrackedPropertyError error;
	char *path_string;
};

static_assert(sizeof(void *) != 8 || sizeof(PathWrite) == 48, "PathWrite must match SteamVR's layout");
static_assert(sizeof(void *) != 8 || offsetof(PathWrite, buffer) == 16, "PathWrite must match SteamVR's layout");
static_assert(sizeof(void *) != 8 || offsetof(PathWrite, path_string) == 40, "PathWrite must match SteamVR's layout");

/*!
 * Path properties (version "IVRPaths_001"): values such as "/width" or "/frame_sequence" set on a queue or a block,
 * by path name.
 */
//! One property read for Paths::ReadPathBatch (OpenVR's PathRead_t, openvr_capi.h: 40 bytes on 64-bit). The type tag,
//! required size and error come back.
struct PathRead
{
	PathHandle path;
	void *buffer;
	uint32_t buffer_bytes;
	vr::PropertyTypeTag_t tag;
	uint32_t required_bytes;
	vr::ETrackedPropertyError error;
	char *path_string;
};

static_assert(sizeof(void *) != 8 || sizeof(PathRead) == 40, "PathRead must match SteamVR's layout");
static_assert(sizeof(void *) != 8 || offsetof(PathRead, tag) == 20, "PathRead must match SteamVR's layout");
static_assert(sizeof(void *) != 8 || offsetof(PathRead, error) == 28, "PathRead must match SteamVR's layout");

/*!
 * The container SteamVR keeps its playspace paths on ("/chaperone/standing/transform", "/chaperone/perimeter", ...):
 * vrserver 2.19's CVRChaperoneServer reads them with ReadPathBatch(0x600000003, ...) (disassembly, 2026-12-02). With
 * a driver-provided chaperone, SteamVR keeps a committed playspace only there ("Failed to presiste chaperone data but
 * still proceed to update VRPaths").
 */
inline constexpr vr::PropertyContainerHandle_t kChaperonePathContainer = 0x600000003ull;

class Paths
{
public:
	virtual vr::ETrackedPropertyError
	ReadPathBatch(vr::PropertyContainerHandle_t container, PathRead *reads, uint32_t count) = 0;
	virtual vr::ETrackedPropertyError
	WritePathBatch(vr::PropertyContainerHandle_t container, PathWrite *writes, uint32_t count) = 0;
	virtual vr::ETrackedPropertyError
	StringToHandle(PathHandle *out_handle, const char *path) = 0;
	virtual void
	unused_handle_to_string() = 0;
};

inline constexpr const char *kPathsVersion = "IVRPaths_001";

/*!
 * SteamVR's messages between its parts (version "IVRMailbox_002"): JSON text to a mailbox by name. Function order and
 * arguments from vrserver 2.19 (CVRMailboxServer, and its own caller, which passes a name buffer of 0x55 bytes).
 */
class Mailbox
{
public:
	//! 0 is success. @p out_name gets the mailbox's full name.
	virtual int32_t
	Register(const char *name, uint64_t *out_mailbox, char *out_name, uint32_t out_name_bytes) = 0;
	virtual int32_t
	Unregister(uint64_t mailbox) = 0;
	virtual int32_t
	Send(uint64_t mailbox, const char *to, const char *json) = 0;
	virtual void
	unused_get_next_message() = 0;
};

inline constexpr const char *kMailboxVersion = "IVRMailbox_002";
/*!
 * vrcompositor's mailbox. It takes {"type": "floor_detection_result", "pos": height}: the floor in the room setup's
 * frame (tracking through kRoomSetupTransform; taken as it is, 0x25e4f0, and committed through the same transform). While room setup is open and the user hasn't moved the
 * floor, SteamVR puts its floor there; without one it takes a default height (vrcompositor 2.19, 0x23f6a0, 0x25e4f0).
 */
inline constexpr const char *kCompositorMailbox = "vrcompositor_systemlayer";

/*!
 * The frame of SteamVR's room setup, from tracking: its floor heights are in it, and a commit takes them back through it.
 * As its room setup or Adjust Floor Height opens, SteamVR sets it to a fixed 1.6 m up (vrclient 2.19, 0x364f70): right for
 * a headset whose tracking starts at the eyes, while ours has its floor at 0. Room Setup makes up for it with a default
 * height, Adjust Floor Height starts at 0 in it: 1.6 m under the floor (saved as -1.600 m twice, 2026-12-30).
 */
inline constexpr const char *kRoomSetupTransform = "/chaperone/room_setup/transform";

namespace detail {
inline vr::PropertyTypeTag_t
tag_of(uint64_t)
{
	return vr::k_unUint64PropertyTag;
}
inline vr::PropertyTypeTag_t
tag_of(int32_t)
{
	return vr::k_unInt32PropertyTag;
}
inline vr::PropertyTypeTag_t
tag_of(double)
{
	return vr::k_unDoublePropertyTag;
}
inline vr::PropertyTypeTag_t
tag_of(bool)
{
	return vr::k_unBoolPropertyTag;
}
inline vr::PropertyTypeTag_t
tag_of(const vr::HmdMatrix34_t &)
{
	return vr::k_unHmdMatrix34PropertyTag;
}
} // namespace detail

//! Reads one path property into @p buffer: the error, with the type tag and the size it needs.
inline vr::ETrackedPropertyError
read_path(Paths *paths,
          vr::PropertyContainerHandle_t container,
          const char *path,
          void *buffer,
          uint32_t buffer_bytes,
          vr::PropertyTypeTag_t *out_tag,
          uint32_t *out_required)
{
	*out_tag = 0;
	*out_required = 0;
	if (paths == nullptr) {
		return vr::TrackedProp_NotYetAvailable;
	}
	PathHandle handle = 0;
	vr::ETrackedPropertyError e = paths->StringToHandle(&handle, path);
	if (e != vr::TrackedProp_Success) {
		return e;
	}
	PathRead r = {};
	r.path = handle;
	r.buffer = buffer;
	r.buffer_bytes = buffer_bytes;
	// r.error starts as Success, as in every read that worked (2026-12-02); a failed batch the entry doesn't report counts.
	const vr::ETrackedPropertyError batch = paths->ReadPathBatch(container, &r, 1);
	*out_tag = r.tag;
	*out_required = r.required_bytes;
	return batch != vr::TrackedProp_Success && r.error == vr::TrackedProp_Success ? batch : r.error;
}

//! Sets one path property (e.g. "/frame_sequence") on a queue or block; silently nothing without the interface.
template <typename T>
inline void
set_path(Paths *paths, vr::PropertyContainerHandle_t container, const char *path, T value)
{
	if (paths == nullptr || container == vr::k_ulInvalidPropertyContainer) {
		return;
	}
	PathHandle handle = 0;
	if (paths->StringToHandle(&handle, path) != vr::TrackedProp_Success) {
		return;
	}
	PathWrite w = {};
	w.path = handle;
	w.write_type = vr::PropertyWrite_Set;
	w.buffer = &value;
	w.buffer_bytes = sizeof(T);
	w.tag = detail::tag_of(value);
	paths->WritePathBatch(container, &w, 1);
}

} // namespace ovrn::steamvr
