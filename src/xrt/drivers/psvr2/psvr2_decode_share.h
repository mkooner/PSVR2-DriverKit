// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The bottom camera pair decoded once for passthrough and hand tracking.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum psvr2_decode_user
{
	PSVR2_DECODE_PASSTHROUGH = 0,
	PSVR2_DECODE_HANDS = 1,
};

/*!
 * Decodes a pair of BC4 images (PSVR2_PT_IMAGE_BYTES each, back to back) into @p out (PSVR2_PT_STRIDE x PSVR2_PT_ROWS
 * each), exactly as psvr2_pt_decode. While the other one decodes the cameras too, the same pair is decoded once: whoever
 * is later copies the pixels, or waits for them if they're being made. Any thread.
 */
void
psvr2_decode_pair(enum psvr2_decode_user who, const uint8_t *bc4_pair, uint8_t *const out[2]);

//! Whether the other one has decoded within the last 100 ms (then this one should come here too).
bool
psvr2_decode_shared(enum psvr2_decode_user who);

#ifdef __cplusplus
}
#endif
