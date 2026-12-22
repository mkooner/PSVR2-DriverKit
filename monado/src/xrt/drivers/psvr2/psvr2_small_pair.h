// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The headset's 640x640 camera pictures (camera mode 0xa) where they are in the cameras' own ones.
 *
 * Mode 0xa sends all four cameras, two to a transfer side by side after a 256 byte header, the bottom and the top pair in
 * turn (both taken at one moment). Each picture is cut out of the middle of the camera's own one, not shrunk: taken as
 * shrunk, hands came out 10 to 30 cm off (2026-12-22). It's the mode while hands are tracked, with the room shown too, so
 * everything that draws or searches the full-size pictures (mode 0x10, the bottom pair only) also takes these, in the
 * same pixel coordinates; what was cut off is black.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PSVR2_SMALL_SIDE 640                                         //!< A picture's width and height.
#define PSVR2_SMALL_PAIR_BYTES (2 * PSVR2_SMALL_SIDE * PSVR2_SMALL_SIDE) //!< Both pictures, without the header.
#define PSVR2_SMALL_FULL 1016                                        //!< The cameras' own width and height.
//! The camera's own pixel (column and row) that is the picture's first.
#define PSVR2_SMALL_FIRST ((PSVR2_SMALL_FULL - PSVR2_SMALL_SIDE) / 2)

//! Whether the transfer with this header has the top pair.
static inline bool
psvr2_small_is_top(const uint8_t *header)
{
	return (header[0x10] & 1) != 0;
}

//! Whether the camera's own pixel at @p x, @p y and its right and lower neighbours are in the picture.
static inline bool
psvr2_small_has(float x, float y)
{
	const float last = PSVR2_SMALL_FIRST + PSVR2_SMALL_SIDE - 1;
	return x >= PSVR2_SMALL_FIRST && y >= PSVR2_SMALL_FIRST && x < last && y < last;
}

/*!
 * Picture @p which (0 left, 1 right) of the pair @p pair (after the header) into @p dst, @p n x @p n pixels, @p stride
 * bytes per row, through @p lut (NULL: as it is). @p n is PSVR2_SMALL_FULL or half of it (the mean of each 2x2).
 */
static inline void
psvr2_small_expand(const uint8_t *pair, int which, uint8_t *dst, size_t stride, uint32_t n, const uint8_t *lut)
{
	const uint8_t *src = pair + (size_t)which * PSVR2_SMALL_SIDE;
	const size_t row = 2 * PSVR2_SMALL_SIDE;
	const uint32_t by = PSVR2_SMALL_FULL / n, first = PSVR2_SMALL_FIRST / by, side = PSVR2_SMALL_SIDE / by;
	const uint8_t black = lut != NULL ? lut[0] : 0;
	for (uint32_t y = 0; y < n; y++) {
		uint8_t *out = dst + (size_t)y * stride;
		if (y < first || y >= first + side) {
			memset(out, black, n);
			continue;
		}
		memset(out, black, first);
		memset(out + first + side, black, n - first - side);
		const uint8_t *a = src + (size_t)(y - first) * by * row, *b = a + row;
		out += first;
		if (by == 1) {
			memcpy(out, a, side);
		} else {
			for (uint32_t x = 0; x < side; x++) {
				out[x] = (uint8_t)((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) / 4);
			}
		}
		for (uint32_t x = 0; lut != NULL && x < side; x++) {
			out[x] = lut[out[x]];
		}
	}
}
