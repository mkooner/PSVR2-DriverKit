// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows only: checks SteamVR's two unpublished interfaces (ovrn_steamvr_internal.hpp) before the plugin uses
 *         them. Their layout is known from PSVR2Toolkit and from SteamVR on Linux; were it another one in the SteamVR that
 *         runs here, a camera picture could be written over vrserver's own memory.
 *
 * Each step runs only if the one before was right:
 *  1. Nothing is called: the objects are readable, and their function tables and the functions used lie in one loaded
 *     module.
 *  2. A queue under a name of our own, which nobody reads: made, a value set on it and read back, also into too little room.
 *     Everything SteamVR writes to is surrounded by a pattern that has to stay as it was.
 *  3. Its blocks: a whole picture has to be writable in each, and none may lie over another. Nothing is written there.
 * Step 2 has to call the functions: another order of them under the same version name could still do harm there.
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_log.hpp"
#include "ovrn_settings.hpp"
#include "ovrn_steamvr_internal.hpp"

#include "openvr_driver.h"
#include "xrt/xrt_windows.h"

#include <cstdint>
#include <cstring>
#include <string>

namespace ovrn::steamvr::check {

//! Whether all of [@p p, @p p + @p size) is memory in use that can be read, and written or run if asked.
inline bool
memory_ok(const void *p, size_t size, bool write = false, bool run = false)
{
	const uintptr_t end = (uintptr_t)p + size;
	if (p == nullptr || end < (uintptr_t)p) {
		return false;
	}
	for (uintptr_t at = (uintptr_t)p; at < end;) {
		MEMORY_BASIC_INFORMATION m = {};
		if (VirtualQuery(reinterpret_cast<const void *>(at), &m, sizeof(m)) != sizeof(m) || m.State != MEM_COMMIT ||
		    (m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0) {
			return false;
		}
		const DWORD all = m.Protect & 0xFF;
		const DWORD can_write = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		const DWORD can_run = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
		if (all == PAGE_EXECUTE || (write && (all & can_write) == 0) || (run && (all & can_run) == 0)) {
			return false;
		}
		at = (uintptr_t)m.BaseAddress + m.RegionSize;
	}
	return true;
}

//! The loaded module @p p lies in, or null.
inline void *
module_of(const void *p)
{
	MEMORY_BASIC_INFORMATION m = {};
	if (VirtualQuery(p, &m, sizeof(m)) != sizeof(m) || m.State != MEM_COMMIT || m.Type != MEM_IMAGE) {
		return nullptr;
	}
	return m.AllocationBase;
}

//! Where the piece of memory @p p lies in begins.
inline const void *
allocation_of(const void *p)
{
	MEMORY_BASIC_INFORMATION m = {};
	return VirtualQuery(p, &m, sizeof(m)) == sizeof(m) ? m.AllocationBase : nullptr;
}

//! Step 1 for one object: calls nothing. @p used: the slots of its function table that are used.
template <size_t N>
inline bool
object_ok(const void *object, const int (&used)[N], std::string *why)
{
	if (!memory_ok(object, sizeof(void *))) {
		*why = "the object isn't readable";
		return false;
	}
	void *const *table = *static_cast<void *const *const *>(object);
	void *const module = memory_ok(table, sizeof(void *)) ? module_of(table) : nullptr;
	if (module == nullptr) {
		*why = "its function table isn't in a loaded module";
		return false;
	}
	for (int slot : used) {
		if (!memory_ok(table + slot, sizeof(void *)) || module_of(table + slot) != module ||
		    !memory_ok(table[slot], 1, false, true) || module_of(table[slot]) != module) {
			*why = "function " + std::to_string(slot) + " isn't one of that module";
			return false;
		}
	}
	return true;
}

//! A value that SteamVR writes to, with a pattern around it that must stay.
template <typename T> struct Guarded
{
	static constexpr size_t kPad = 128;
	alignas(16) uint8_t bytes[kPad + sizeof(T) + kPad];

	explicit Guarded(const T &v)
	{
		memset(bytes, 0xA5, sizeof(bytes));
		memcpy(bytes + kPad, &v, sizeof(T));
	}
	T *
	ptr()
	{
		return reinterpret_cast<T *>(bytes + kPad);
	}
	T
	get() const
	{
		T v;
		memcpy(&v, bytes + kPad, sizeof(T));
		return v;
	}
	bool
	intact() const
	{
		for (size_t i = 0; i < kPad; i++) {
			if (bytes[i] != 0xA5 || bytes[kPad + sizeof(T) + i] != 0xA5) {
				return false;
			}
		}
		return true;
	}
};

inline constexpr int kBlocks = 8; //!< as the camera's queue

//! Steps 2 and 3 on a queue of our own; @p picture_bytes as the real one's.
inline bool
use_ok(FrameQueue *queue, Paths *paths, uint32_t picture_bytes, std::string *why)
{
	auto no = [&](const char *text) {
		*why = text;
		return false;
	};
	// Names: the same gives the same number, another one another.
	Guarded<PathHandle> width(0), again(0), height(0);
	if (paths->StringToHandle(width.ptr(), "/width") != vr::TrackedProp_Success ||
	    paths->StringToHandle(again.ptr(), "/width") != vr::TrackedProp_Success ||
	    paths->StringToHandle(height.ptr(), "/height") != vr::TrackedProp_Success) {
		return no("it gives no numbers for path names");
	}
	if (!width.intact() || !again.intact() || !height.intact()) {
		return no("it wrote beside a path's number");
	}
	if (width.get() == 0 || width.get() != again.get() || width.get() == height.get()) {
		return no("the numbers for path names are wrong");
	}

	Guarded<vr::PropertyContainerHandle_t> q(vr::k_ulInvalidPropertyContainer);
	if (queue->Create(q.ptr(), "/monado_psvr2/check", picture_bytes, 512, kBlocks) != QueueResult::Ok) {
		return no("it makes no queue");
	}
	const vr::PropertyContainerHandle_t handle = q.get();
	struct Down
	{
		FrameQueue *queue;
		vr::PropertyContainerHandle_t handle;
		~Down()
		{
			if (handle != vr::k_ulInvalidPropertyContainer) {
				queue->Destroy(handle);
			}
		}
	} down{queue, handle};
	if (!q.intact()) {
		return no("it wrote beside the queue's number");
	}
	if (handle == vr::k_ulInvalidPropertyContainer) {
		return no("the queue it made has no number");
	}

	Guarded<int32_t> value(0x12345678);
	PathWrite w = {};
	w.path = width.get();
	w.write_type = vr::PropertyWrite_Set;
	w.buffer = value.ptr();
	w.buffer_bytes = sizeof(int32_t);
	w.tag = vr::k_unInt32PropertyTag;
	Guarded<PathWrite> write(w);
	if (paths->WritePathBatch(handle, write.ptr(), 1) != vr::TrackedProp_Success ||
	    write.get().error != vr::TrackedProp_Success) {
		return no("a value can't be set on the queue");
	}
	Guarded<int32_t> back(0);
	PathRead r = {};
	r.path = width.get();
	r.buffer = back.ptr();
	r.buffer_bytes = sizeof(int32_t);
	Guarded<PathRead> read(r);
	if (paths->ReadPathBatch(handle, read.ptr(), 1) != vr::TrackedProp_Success ||
	    read.get().error != vr::TrackedProp_Success) {
		return no("the value set on the queue can't be read");
	}
	if (!value.intact() || !write.intact() || !back.intact() || !read.intact()) {
		return no("it wrote beside a value");
	}
	if (back.get() != 0x12345678 || read.get().tag != vr::k_unInt32PropertyTag ||
	    read.get().required_bytes != sizeof(int32_t)) {
		return no("the value read isn't the one set");
	}
	// A buffer that is too small for the value: nothing beside it.
	Guarded<uint16_t> small(0);
	r.buffer = small.ptr();
	r.buffer_bytes = sizeof(uint16_t);
	Guarded<PathRead> read_small(r);
	paths->ReadPathBatch(handle, read_small.ptr(), 1);
	if (!small.intact() || !read_small.intact()) {
		return no("it writes a value beside a buffer that is too small");
	}

	// Every block: room for a whole picture in one piece of memory, none over another. Nothing is written to them: were a
	// block smaller than asked for, that would be the harm this check is for.
	const uint8_t *blocks[kBlocks] = {};
	for (int i = 0; i < kBlocks; i++) {
		Guarded<vr::PropertyContainerHandle_t> block(vr::k_ulInvalidPropertyContainer);
		Guarded<void *> data(nullptr);
		if (queue->AcquireWriteOnlyBlock(handle, block.ptr(), data.ptr()) != QueueResult::Ok) {
			return no("it gives no block to write to");
		}
		const uint8_t *const p = static_cast<const uint8_t *>(data.get());
		bool fits = block.intact() && data.intact() && memory_ok(p, picture_bytes, true) &&
		            allocation_of(p) == allocation_of(p + picture_bytes - 1);
		for (int k = 0; k < i && fits; k++) {
			const uint8_t *const q = blocks[k];
			fits = p == q || (size_t)(p > q ? p - q : q - p) >= picture_bytes; // the same one again is fine
		}
		const QueueResult released = queue->ReleaseWriteOnlyBlock(handle, block.get());
		if (!fits) {
			return no("a picture doesn't fit into its block");
		}
		if (released != QueueResult::Ok) {
			return no("it doesn't take a block back");
		}
		blocks[i] = p;
	}
	Guarded<bool> reader(false);
	if (queue->QueueHasReader(handle, reader.ptr()) != QueueResult::Ok || !reader.intact()) {
		return no("it doesn't say whether the queue is read");
	}
	if (reader.get()) {
		return no("it says that our own queue is read, which nobody knows of");
	}
	down.handle = vr::k_ulInvalidPropertyContainer;
	if (queue->Destroy(handle) != QueueResult::Ok) {
		return no("the queue can't be taken down");
	}
	return true;
}

inline bool
all_ok(FrameQueue *queue, Paths *paths, uint32_t picture_bytes, std::string *why)
{
	static constexpr int queue_used[] = {0, 2, 3, 4, 8}, paths_used[] = {0, 1, 2};
	if (queue == nullptr || paths == nullptr) {
		*why = "this SteamVR doesn't have them";
		return false;
	}
	return object_ok(queue, queue_used, why) && object_ok(paths, paths_used, why) &&
	       use_ok(queue, paths, picture_bytes, why);
}

} // namespace ovrn::steamvr::check

namespace ovrn {

/*!
 * Whether the unpublished interfaces may be used: asked for (steamvr_internal_wanted) and right in this SteamVR. Checked
 * once per session, at the first call; only inside SteamVR (VRDriverContext).
 */
inline bool
steamvr_internal_usable()
{
	static const bool ok = [] {
		if (!steamvr_internal_wanted() || vr::VRDriverContext() == nullptr) {
			return false;
		}
		vr::EVRInitError e = vr::VRInitError_None;
		auto *queue =
		    static_cast<steamvr::FrameQueue *>(vr::VRDriverContext()->GetGenericInterface(steamvr::kFrameQueueVersion, &e));
		auto *paths = static_cast<steamvr::Paths *>(vr::VRDriverContext()->GetGenericInterface(steamvr::kPathsVersion, &e));
		// First, so that the log tells should SteamVR end in the check.
		log("ovrn: checking SteamVR's unpublished interfaces (OVRN_STEAMVR_INTERNAL=0 leaves them alone)\n");
		std::string why;
		const bool good = steamvr::check::all_ok(queue, paths, 2 * 1016 * 1016 * 3 / 2, &why);
		log("ovrn: check of SteamVR's unpublished interfaces: %s%s\n",
		    good ? "all right, Room View gets the cameras' picture" : "NOT used: ", why.c_str());
		return good;
	}();
	return ok;
}

} // namespace ovrn
