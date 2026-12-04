// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Finds SteamVR's Facet renderer's event-query slots that are left unimplemented (C, header only).
 *
 * With a direct-mode driver SteamVR's compositor draws with its Facet renderer (CFacetVRRenderer). In SteamVR 2.19.6
 * Facet creates event queries (slot 59: an empty placeholder object) but leaves inserting one (slot 60) and asking if
 * it's done (slot 61) as stubs that only raise ASSERT "NOIMPL" and abort. SteamVR's tracked camera, which Room View
 * runs on, uses all three, so Room View aborted SteamVR in direct mode (2026-11-24, SteamVR-for-Linux #909). The
 * normal Vulkan renderer (CVulkanVRRenderer) has the same slots: 58 release, 59 create (vkCreateEvent), 60 insert
 * (vkCmdSetEvent), 61 complete (vkGetEventStatus == VK_EVENT_SET); measured in vrcompositor 2.19.6.
 *
 * The same check runs on the compositor file (the driver: offer SteamVR the camera in direct mode only if the layer will
 * patch this SteamVR) and on the running compositor (the layer: patch the slots). Found only when the type name, its
 * vtable and both stubs are where expected; a SteamVR that implements them, or lays them out differently, is left
 * alone.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OVRN_FACET_SLOT_INSERT 60
#define OVRN_FACET_SLOT_COMPLETE 61

struct ovrn_facet_seg
{
	uint64_t va;         //!< virtual address (relative to the image's base)
	uint64_t size;       //!< bytes readable at data
	const uint8_t *data; //!< the bytes at va
	int exec;
};

struct ovrn_facet_image
{
	struct ovrn_facet_seg seg[16];
	int nseg;
	/*!
	 * File: the R_X86_64_RELATIVE relocations (offset, addend; sorted by offset), since a pointer's bytes in the file
	 * are only filled in at load. Memory (nrel 0): pointers are read as they are, minus @ref base.
	 */
	const uint64_t *rel_off, *rel_add;
	size_t nrel;
	uint64_t base;
};

static inline const struct ovrn_facet_seg *
ovrn_facet_seg_of(const struct ovrn_facet_image *im, uint64_t va, uint64_t len)
{
	for (int i = 0; i < im->nseg; i++) {
		const struct ovrn_facet_seg *s = &im->seg[i];
		if (va >= s->va && va + len <= s->va + s->size) {
			return s;
		}
	}
	return NULL;
}

//! The pointer stored at @p va, as a virtual address (0: none).
static inline uint64_t
ovrn_facet_ptr(const struct ovrn_facet_image *im, uint64_t va)
{
	if (im->nrel != 0) {
		size_t lo = 0, hi = im->nrel;
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			if (im->rel_off[mid] < va) {
				lo = mid + 1;
			} else {
				hi = mid;
			}
		}
		return lo < im->nrel && im->rel_off[lo] == va ? im->rel_add[lo] : 0;
	}
	const struct ovrn_facet_seg *s = ovrn_facet_seg_of(im, va, 8);
	if (s == NULL) {
		return 0;
	}
	uint64_t v;
	memcpy(&v, s->data + (va - s->va), 8);
	return v >= im->base ? v - im->base : 0;
}

//! The first @p len bytes equal to @p pat in a non-executable segment (0: none).
static inline uint64_t
ovrn_facet_bytes(const struct ovrn_facet_image *im, const char *pat, size_t len)
{
	for (int i = 0; i < im->nseg; i++) {
		const struct ovrn_facet_seg *s = &im->seg[i];
		if (s->exec || s->size < len) {
			continue;
		}
		for (uint64_t o = 0; o + len <= s->size; o++) {
			if (s->data[o] == (uint8_t)pat[0] && memcmp(s->data + o, pat, len) == 0) {
				return s->va + o;
			}
		}
	}
	return 0;
}

/*!
 * The next place after @p after (0: from the start) that holds a pointer to @p target, 8-byte aligned, outside code
 * (0: none).
 */
static inline uint64_t
ovrn_facet_next_ref(const struct ovrn_facet_image *im, uint64_t target, uint64_t after)
{
	if (im->nrel != 0) {
		for (size_t i = 0; i < im->nrel; i++) {
			if (im->rel_add[i] == target && im->rel_off[i] > after) {
				return im->rel_off[i];
			}
		}
		return 0;
	}
	for (int i = 0; i < im->nseg; i++) {
		const struct ovrn_facet_seg *s = &im->seg[i];
		if (s->exec || s->size < 8) {
			continue;
		}
		const uint64_t want = target + im->base;
		for (uint64_t o = (8 - (s->va & 7)) & 7; o + 8 <= s->size; o += 8) {
			if (s->va + o <= after) {
				continue;
			}
			uint64_t v;
			memcpy(&v, s->data + o, 8);
			if (v == want) {
				return s->va + o;
			}
		}
	}
	return 0;
}

//! Whether the function at @p fn is one of Facet's stubs: `lea r9, [rip + "NOIMPL"]` in its first bytes.
static inline int
ovrn_facet_is_stub(const struct ovrn_facet_image *im, uint64_t fn, uint64_t noimpl)
{
	const struct ovrn_facet_seg *s = ovrn_facet_seg_of(im, fn, 96);
	if (s == NULL || !s->exec) {
		return 0;
	}
	const uint8_t *p = s->data + (fn - s->va);
	for (int i = 0; i + 7 <= 96; i++) {
		if (p[i] == 0x4c && p[i + 1] == 0x8d && p[i + 2] == 0x0d) {
			int32_t rel;
			memcpy(&rel, p + i + 3, 4);
			if (fn + (uint64_t)i + 7 + (int64_t)rel == noimpl) {
				return 1;
			}
		}
		if (p[i] == 0xc3 && i > 8) { // ret: the stub is over
			break;
		}
	}
	return 0;
}

/*!
 * CFacetVRRenderer's vtable (the address of its slot 0) if its insert and complete event-query slots are both the
 * NOIMPL stubs; 0 otherwise (not this SteamVR's layout, or already implemented or patched).
 */
static inline uint64_t
ovrn_facet_find(const struct ovrn_facet_image *im)
{
	const char name[] = "16CFacetVRRenderer"; // with its terminating zero
	const char noimpl_s[] = "\0NOIMPL";       // with its zeros on both sides
	const uint64_t name_va = ovrn_facet_bytes(im, name, sizeof(name));
	const uint64_t noimpl_at = ovrn_facet_bytes(im, noimpl_s, sizeof(noimpl_s));
	if (name_va == 0 || noimpl_at == 0) {
		return 0;
	}
	const uint64_t noimpl = noimpl_at + 1;
	// typeinfo: {vtable of its kind, name}; vtable: {offset to top, typeinfo, slot 0, ...}.
	for (uint64_t r = ovrn_facet_next_ref(im, name_va, 0); r != 0; r = ovrn_facet_next_ref(im, name_va, r)) {
		const uint64_t ti = r - 8;
		for (uint64_t v = ovrn_facet_next_ref(im, ti, 0); v != 0; v = ovrn_facet_next_ref(im, ti, v)) {
			const uint64_t vt = v + 8;
			const uint64_t ins = ovrn_facet_ptr(im, vt + 8 * OVRN_FACET_SLOT_INSERT);
			const uint64_t done = ovrn_facet_ptr(im, vt + 8 * OVRN_FACET_SLOT_COMPLETE);
			if (ins != 0 && done != 0 && ovrn_facet_is_stub(im, ins, noimpl) && ovrn_facet_is_stub(im, done, noimpl)) {
				return vt;
			}
		}
	}
	return 0;
}

#ifdef __cplusplus
}
#endif
