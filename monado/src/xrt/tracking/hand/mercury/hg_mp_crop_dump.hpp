// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The MediaPipe crop dump record: the fine-tuning dataset's harvest unit (C-phase design
 *         decision 7 — training crops come from replay, never re-implemented, so the training
 *         distribution is the inference distribution by construction).
 *
 *         MERCURY_MP_CROP_DUMP=<file> (unset = off, debug-only) appends one record per MediaPipe
 *         call in hg_model.cpp's mediapipe_run: the exact uint8 crop the contrast stretch consumed,
 *         its lo/hi percentiles (from which the float model input rebuilds bit-identically —
 *         mp_crop_stretch_value below), and the model's output summaries. dataset_build.py parses
 *         against the same layout.
 *
 *         Record layout, version 1, little-endian, no padding (the Python parser's format string
 *         '<4sHqbbffBB63f63f50176s' pins the same numbers; tests_hand_mp_crop_dump checks both):
 *
 *         | offset | size  | field                                        |
 *         |--------|-------|----------------------------------------------|
 *         | 0      | 4     | magic "MPCD"                                 |
 *         | 4      | 2     | version = 1 (uint16)                         |
 *         | 6      | 8     | ts int64 ns (hgt->current_frame_timestamp)   |
 *         | 14     | 1     | hand int8 (0/1)                              |
 *         | 15     | 1     | view int8 (0/1)                              |
 *         | 16     | 4     | presence float32 (Identity_1[0])             |
 *         | 20     | 4     | handedness float32 (Identity_2[0], right-hand score) |
 *         | 24     | 1     | lo uint8 (stretch low percentile)            |
 *         | 25     | 1     | hi uint8 (stretch high percentile)           |
 *         | 26     | 252   | landmarks 63×float32 (Identity: crop pixels) |
 *         | 278    | 252   | world 63×float32 (Identity_3: hand-centred metric points) |
 *         | 530    | 50176 | crop 224×224 uint8, row-major, post-tone-map PRE-stretch |
 *         | 50706  |       | total                                        |
 *
 *         The float input rebuild (hg_model.cpp's stretch block, verbatim): with n = 224*224,
 *         scale = 1.0f / fmaxf((float)(hi - lo), 1.0f) — a reciprocal multiply, not a divide —
 *         and v = clamp((px - lo) * scale, 0, 1) per pixel, the planar CHW tensor is
 *         data[i] = data[n+i] = data[2n+i] = v (all three channels identical).
 */
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace xrt::tracking::hand::mercury {

//! One dumped MediaPipe call. crop points at 224*224 bytes; landmarks/world at 63 floats each.
struct mp_crop_record {
	int64_t ts;        ///< Frame time ns (hgt->current_frame_timestamp).
	int8_t hand;       ///< 0/1.
	int8_t view;       ///< 0/1.
	float presence;    ///< Identity_1[0].
	float handedness;  ///< Identity_2[0] (right-hand score).
	uint8_t lo;        ///< Contrast stretch: 1st percentile.
	uint8_t hi;        ///< Contrast stretch: 99th percentile.
	const float *landmarks; ///< Identity: 21×(x, y, z) in crop pixels.
	const float *world;     ///< Identity_3: 21 hand-centred metric points.
	const uint8_t *crop;    ///< 224×224 uint8, row-major, pre-stretch.
};

constexpr size_t mp_crop_record_size = 4 + 2 + 8 + 1 + 1 + 4 + 4 + 1 + 1 + 63 * 4 + 63 * 4 + 224 * 224;
static_assert(mp_crop_record_size == 50706, "the layout table above and dataset_build.py pin 50706");

/*!
 * The stretch's per-pixel value, verbatim from hg_model.cpp's contrast-stretch block: a reciprocal
 * multiply (scale = 1/fmaxf(hi-lo, 1)) then clamp — so hi == lo cannot divide by zero (scale is 1)
 * and an inverted range clamps to 0. The Python rebuild must replicate the float32 arithmetic
 * exactly (reciprocal multiply, not divide) to match bit-for-bit.
 */
inline float
mp_crop_stretch_value(uint8_t px, uint8_t lo, uint8_t hi)
{
	const float scale = 1.0f / fmaxf((float)((int)hi - (int)lo), 1.0f);
	const float v = ((int)px - (int)lo) * scale;
	return fminf(fmaxf(v, 0.0f), 1.0f);
}

/*!
 * Append one record. Little-endian field-by-field (x86 today; the layout is LE-pinned and the
 * Python parser's '<' format string checks it). Returns nothing; check ferror() at the end.
 */
inline void
write_mp_crop_record(FILE *f, const mp_crop_record &r)
{
	static_assert(sizeof(r.ts) == 8 && sizeof(float) == 4 && sizeof(uint16_t) == 2);
	const char magic[4] = {'M', 'P', 'C', 'D'};
	fwrite(magic, 1, 4, f);
	const uint16_t version = 1;
	fwrite(&version, 2, 1, f);
	fwrite(&r.ts, 8, 1, f);
	fwrite(&r.hand, 1, 1, f);
	fwrite(&r.view, 1, 1, f);
	fwrite(&r.presence, 4, 1, f);
	fwrite(&r.handedness, 4, 1, f);
	fwrite(&r.lo, 1, 1, f);
	fwrite(&r.hi, 1, 1, f);
	fwrite(r.landmarks, 4, 63, f);
	fwrite(r.world, 4, 63, f);
	fwrite(r.crop, 1, 224 * 224, f);
}

} // namespace xrt::tracking::hand::mercury