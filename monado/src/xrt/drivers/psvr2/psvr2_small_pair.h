// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The headset's 640x640 camera pictures (camera mode 0xa) at the size of the cameras' own ones.
 *
 * Mode 0xa sends all four cameras, two to a transfer side by side after a 256 byte header, the bottom and the top pair in
 * turn. It's the mode while hands are tracked, with the room shown too, so everything that draws or searches the full-size
 * pictures (mode 0x10, the bottom pair only) also takes these, in the same pixel coordinates.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PSVR2_SMALL_SIDE 640                                         //!< A picture's width and height.
#define PSVR2_SMALL_PAIR_BYTES (2 * PSVR2_SMALL_SIDE * PSVR2_SMALL_SIDE) //!< Both pictures, without the header.
#define PSVR2_SMALL_FULL 1016                                        //!< The cameras' own width and height.
//! Pixel in the small picture = pixel in the camera's own one times this, plus the offset.
#define PSVR2_SMALL_SCALE ((float)PSVR2_SMALL_SIDE / (float)PSVR2_SMALL_FULL)
#define PSVR2_SMALL_OFFSET 0.0f

//! Whether the transfer with this header has the top pair.
static inline bool
psvr2_small_is_top(const uint8_t *header)
{
	return (header[0x10] & 1) != 0;
}

//! One row of the small picture at @p n points, times 256.
static inline void
psvr2_small_row(const uint8_t *src, const uint16_t *x0, const uint16_t *wx, uint32_t n, uint16_t *out)
{
	for (uint32_t x = 0; x < n; x++) {
		out[x] = (uint16_t)(src[x0[x]] * (256 - wx[x]) + src[x0[x] + 1] * wx[x]);
	}
}

/*!
 * Picture @p which (0 left, 1 right) of the pair @p pair (after the header) into @p dst, @p n x @p n pixels, @p stride
 * bytes per row, through @p lut (NULL: as it is). @p n is PSVR2_SMALL_FULL or half of it.
 */
static inline void
psvr2_small_expand(const uint8_t *pair, int which, uint8_t *dst, size_t stride, uint32_t n, const uint8_t *lut)
{
	const uint8_t *src = pair + (size_t)which * PSVR2_SMALL_SIDE;
	const float step = (float)PSVR2_SMALL_FULL / (float)n;
	uint16_t at[PSVR2_SMALL_FULL], w[PSVR2_SMALL_FULL], rows[2][PSVR2_SMALL_FULL];
	for (uint32_t i = 0; i < n; i++) {
		// A half-size pixel is the middle of its two.
		float s = (i * step + 0.5f * (step - 1.0f)) * PSVR2_SMALL_SCALE + PSVR2_SMALL_OFFSET;
		s = s < 0.0f ? 0.0f : s > PSVR2_SMALL_SIDE - 1 ? PSVR2_SMALL_SIDE - 1 : s;
		at[i] = (uint16_t)(s >= PSVR2_SMALL_SIDE - 1 ? PSVR2_SMALL_SIDE - 2 : s);
		w[i] = (uint16_t)((s - at[i]) * 256.0f);
	}
	uint32_t have = UINT32_MAX;
	uint16_t *a = rows[0], *b = rows[1];
	for (uint32_t y = 0; y < n; y++) {
		if (at[y] != have) {
			if (have != UINT32_MAX && at[y] == have + 1) {
				uint16_t *t = a;
				a = b;
				b = t;
			} else {
				psvr2_small_row(src + (size_t)at[y] * 2 * PSVR2_SMALL_SIDE, at, w, n, a);
			}
			psvr2_small_row(src + (size_t)(at[y] + 1) * 2 * PSVR2_SMALL_SIDE, at, w, n, b);
			have = at[y];
		}
		uint8_t *out = dst + (size_t)y * stride;
		const uint32_t wy = w[y];
		for (uint32_t x = 0; x < n; x++) {
			out[x] = (uint8_t)((a[x] * (256 - wy) + b[x] * wy + (1u << 15)) >> 16);
		}
		for (uint32_t x = 0; lut != NULL && x < n; x++) {
			out[x] = lut[out[x]];
		}
	}
}
