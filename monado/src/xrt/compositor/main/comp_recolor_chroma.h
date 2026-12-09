// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Recolor's colour for camera pictures someone else shows: the SteamVR driver's, which SteamVR draws itself.
 *
 * SteamVR draws its camera views (Room View, games showing the room) from the NV12 pictures the driver sends it, in
 * direct mode too, so the compositor's coloured picture never reaches the headset there. While the driver asks for it
 * (comp_recolor_chroma_request, every picture), recolor runs as for a mixed reality app and each coloured picture is
 * also turned into U and V at the cameras' own pixels, which the driver puts into its pictures' chroma.
 * @ingroup comp_main
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Colour is wanted for the coming pictures (call for each one; it stops a while after the last call). Any thread.
void
comp_recolor_chroma_request(void);

//! Whether someone asked within the last fraction of a second.
bool
comp_recolor_chroma_wanted(void);

/*!
 * The newest chroma: NV12's interleaved U, V plane for both cameras side by side, at half the cameras' pixels each way
 * (@p out_w pairs per row, @p out_h rows), copied into @p uv (@p size bytes, at least out_w * 2 * out_h), with the
 * exposure it was made from. False: none yet (or too small a buffer). Any thread.
 */
bool
comp_recolor_chroma_get(uint8_t *uv, size_t size, uint32_t *out_w, uint32_t *out_h, int64_t *out_exposure_ns);

#ifdef __cplusplus
}
#endif
