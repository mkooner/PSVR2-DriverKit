// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
// Adds one screen mode to a copy of the PS VR2's EDID. No I/O here, so it can be tested without a headset.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct vr_mode
{
	const char *name, *hz;
	uint32_t clock_10khz, w, h_front, h_sync, h_back, h, v_front, v_sync, v_back;
	bool v_positive; // vertical sync
};

// From macos/tools/vr-timing.py (CVT 1.2, reduced blanking version 2), the first is the headset's own size.
static const struct vr_mode vr_modes[] = {
    {"4000", "60", 51359, 4000, 8, 32, 40, 2040, 44, 8, 6, false}, // 12.33 of the 12.96 Gbit/s of two HBR3 lanes
    {"3200", "89.91", 50222, 3200, 8, 32, 40, 1632, 57, 8, 6, false},
    {"2000", "89.91", 19917, 2000, 8, 32, 40, 1020, 31, 8, 6, false},
    // Not from there: the headset's own 89.91 Hz timing (its DisplayID block) with half the pixel clock, all else the same.
    {"4000half", "44.96", 44506, 4000, 88, 44, 368, 2040, 8, 10, 142, true},
    // Its 119.88 Hz timing with a third of the pixel clock: slow enough for 10-bit colour on two HBR3 lanes (11.87 Gbit/s).
    {"4000third", "39.96", 39560, 4000, 88, 44, 368, 2040, 8, 10, 142, true},
};

static inline bool
edid_sum_ok(const uint8_t *block)
{
	uint8_t sum = 0;
	for (int i = 0; i < 128; i++) {
		sum += block[i];
	}
	return sum == 0;
}

// SNY, product 0xC207, whole and undamaged.
static inline bool
edid_is_psvr2(const uint8_t *e, size_t size)
{
	static const uint8_t head[12] = {0, 255, 255, 255, 255, 255, 255, 0, 0x4d, 0xd9, 0x07, 0xc2};
	if (size < 128 || size % 128 != 0 || memcmp(e, head, 12) != 0 || size != 128 * ((size_t)e[126] + 1)) {
		return false;
	}
	for (size_t at = 0; at < size; at += 128) {
		if (!edid_sum_ok(e + at)) {
			return false;
		}
	}
	return true;
}

static inline void
edid_timing(const struct vr_mode *m, const uint8_t *size_from, uint8_t out[18])
{
	const uint32_t hb = m->h_front + m->h_sync + m->h_back, vb = m->v_front + m->v_sync + m->v_back;
	const uint8_t d[12] = {
	    m->clock_10khz & 255,
	    m->clock_10khz >> 8,
	    m->w & 255,
	    hb & 255,
	    (m->w >> 8) << 4 | hb >> 8,
	    m->h & 255,
	    vb & 255,
	    (m->h >> 8) << 4 | vb >> 8,
	    m->h_front & 255,
	    m->h_sync & 255,
	    (m->v_front & 15) << 4 | (m->v_sync & 15),
	    (m->h_front >> 8) << 6 | (m->h_sync >> 8) << 4 | (m->v_front >> 4) << 2 | m->v_sync >> 4,
	};
	memcpy(out, d, 12);
	memcpy(out + 12, size_from + 12, 3); // the picture's size in mm, as in the headset's own timing
	out[15] = out[16] = 0;
	out[17] = m->v_positive ? 0x1e : 0x1a; // separate sync, across +
}

// The second descriptor is an empty one in the headset's EDID, or a mode this function put there before.
static inline bool
edid_add_mode(uint8_t *e, size_t size, const struct vr_mode *m)
{
	uint8_t *slot = e + 72, ours[18];
	bool is_free = slot[0] == 0 && slot[1] == 0 && slot[3] == 0x10;
	if (!edid_is_psvr2(e, size)) {
		return false;
	}
	for (size_t i = 0; i < sizeof(vr_modes) / sizeof(vr_modes[0]); i++) {
		edid_timing(&vr_modes[i], e + 54, ours);
		is_free |= memcmp(slot, ours, 18) == 0;
	}
	if (!is_free) {
		return false;
	}
	edid_timing(m, e + 54, slot);
	uint8_t sum = 0;
	for (int i = 0; i < 127; i++) {
		sum += e[i];
	}
	e[127] = (uint8_t)-sum;
	return true;
}
