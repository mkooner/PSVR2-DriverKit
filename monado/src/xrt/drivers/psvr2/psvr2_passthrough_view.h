// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The pixel work of the passthrough view: BC4 decoding and the fisheye to equirectangular lookup.
 * @ingroup drv_psvr2
 */

#pragma once

#include "xrt/xrt_defines.h"
#include "tracking/t_camera_models.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define PSVR2_PT_STRIDE 1024 //!< Pixels per row of a BC4 image.
#define PSVR2_PT_ROWS 1016   //!< Rows of a BC4 image, also the pixels per row that are picture.
#define PSVR2_PT_IMAGE_BYTES (PSVR2_PT_STRIDE * PSVR2_PT_ROWS / 2)

#define PSVR2_PT_WIDTH 1024 //!< One eye's output.
#define PSVR2_PT_HEIGHT 1024
//! The cameras see 75 degrees to every side.
#define PSVR2_PT_H_ANGLE ((float)(M_PI * 150.0 / 180.0))
#define PSVR2_PT_V_ANGLE ((float)(M_PI * 150.0 / 180.0))
#define PSVR2_PT_EDGE 24.0f //!< Pixels over which the picture fades to black at the image circle.

//! Where an output pixel comes from; weight 0: outside the picture.
struct psvr2_pt_map
{
	uint32_t index; //!< Upper left of the four source pixels.
	uint8_t fx, fy; //!< How far to the next one, /256.
	uint16_t weight; //!< /256
};

//! One BC4 block (unsigned) to 4x4 pixels.
static inline void
psvr2_pt_decode_block(const uint8_t *b, uint8_t *dst, size_t stride)
{
	const int a = b[0], c = b[1];
	uint8_t pal[8];
	pal[0] = (uint8_t)a;
	pal[1] = (uint8_t)c;
	if (a > c) {
		for (int i = 1; i < 7; i++) {
			pal[i + 1] = (uint8_t)(((7 - i) * a + i * c + 3) / 7);
		}
	} else {
		for (int i = 1; i < 5; i++) {
			pal[i + 1] = (uint8_t)(((5 - i) * a + i * c + 2) / 5);
		}
		pal[6] = 0;
		pal[7] = 255;
	}
	uint64_t bits = 0;
	for (int i = 0; i < 6; i++) {
		bits |= (uint64_t)b[2 + i] << (8 * i);
	}
	for (int y = 0; y < 4; y++) {
		for (int x = 0; x < 4; x++) {
			dst[y * stride + x] = pal[bits & 7];
			bits >>= 3;
		}
	}
}

//! A whole image, PSVR2_PT_STRIDE pixels per row.
static inline void
psvr2_pt_decode(const uint8_t *bc4, uint8_t *dst)
{
	for (size_t by = 0; by < PSVR2_PT_ROWS / 4; by++) {
		for (size_t bx = 0; bx < PSVR2_PT_STRIDE / 4; bx++) {
			psvr2_pt_decode_block(bc4, dst + by * 4 * PSVR2_PT_STRIDE + bx * 4, PSVR2_PT_STRIDE);
			bc4 += 8;
		}
	}
}

//! The direction an output pixel looks in, camera space, OpenXR axes (as the compositor's equirect2 layers).
static inline struct xrt_vec3
psvr2_pt_direction(uint32_t x, uint32_t y)
{
	const float lon = ((x + 0.5f) / PSVR2_PT_WIDTH - 0.5f) * PSVR2_PT_H_ANGLE;
	const float lat = (0.5f - (y + 0.5f) / PSVR2_PT_HEIGHT) * PSVR2_PT_V_ANGLE;
	const struct xrt_vec3 d = {cosf(lat) * sinf(lon), sinf(lat), -cosf(lat) * cosf(lon)};
	return d;
}

//! Fill @p map (PSVR2_PT_WIDTH * PSVR2_PT_HEIGHT) for a camera.
static inline void
psvr2_pt_build_map(const struct t_camera_model_params *model, struct psvr2_pt_map *map)
{
	const float centre = 0.5f * PSVR2_PT_ROWS;
	for (uint32_t y = 0; y < PSVR2_PT_HEIGHT; y++) {
		for (uint32_t x = 0; x < PSVR2_PT_WIDTH; x++) {
			struct psvr2_pt_map *m = &map[y * PSVR2_PT_WIDTH + x];
			memset(m, 0, sizeof(*m));
			const struct xrt_vec3 d = psvr2_pt_direction(x, y);
			float u, v;
			if (!t_camera_models_flip_and_project(model, d.x, d.y, d.z, &u, &v) || !isfinite(u) ||
			    !isfinite(v)) {
				continue;
			}
			// Half a pixel in from every side: four source pixels, and none of the padding.
			if (u < 0 || v < 0 || u >= PSVR2_PT_ROWS - 1 || v >= PSVR2_PT_ROWS - 1) {
				continue;
			}
			const float inside = centre - hypotf(u - centre, v - centre);
			if (inside <= 0) {
				continue;
			}
			const uint32_t iu = (uint32_t)u, iv = (uint32_t)v;
			m->index = iv * PSVR2_PT_STRIDE + iu;
			m->fx = (uint8_t)((u - iu) * 256.0f);
			m->fy = (uint8_t)((v - iv) * 256.0f);
			m->weight = (uint16_t)(256.0f * (inside >= PSVR2_PT_EDGE ? 1.0f : inside / PSVR2_PT_EDGE));
		}
	}
}

#define PSVR2_PT_LENS 257 //!< Points of the lens map along the image.

//! Fill @p lens (2 * PSVR2_PT_LENS * PSVR2_PT_LENS): where the image's directions are in the camera's picture.
static inline void
psvr2_pt_build_lens(const struct t_camera_model_params *model, float *lens)
{
	for (uint32_t y = 0; y < PSVR2_PT_LENS; y++) {
		for (uint32_t x = 0; x < PSVR2_PT_LENS; x++) {
			const float lon = (x / (PSVR2_PT_LENS - 1.0f) - 0.5f) * PSVR2_PT_H_ANGLE;
			const float lat = (0.5f - y / (PSVR2_PT_LENS - 1.0f)) * PSVR2_PT_V_ANGLE;
			float *o = &lens[(y * PSVR2_PT_LENS + x) * 2];
			if (!t_camera_models_flip_and_project(model, cosf(lat) * sinf(lon), sinf(lat), -cosf(lat) * cosf(lon),
			                                      &o[0], &o[1]) ||
			    !isfinite(o[0]) || !isfinite(o[1]) || fabsf(o[0]) > 4000 || fabsf(o[1]) > 4000) {
				o[0] = o[1] = -1e6f;
			}
		}
	}
}

//! Grey level to linear light, 16 bit, brightened: the cameras expose for the controllers' LEDs (average ~25/255).
static inline void
psvr2_pt_build_levels(float gamma, uint16_t lut[256])
{
	for (int i = 0; i < 256; i++) {
		const float s = powf(i / 255.0f, gamma);
		const float l = s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
		lut[i] = (uint16_t)lroundf(65535.0f * l);
	}
}

//! One eye's output, @p dst_stride pixels from row to row.
static inline void
psvr2_pt_warp(const struct psvr2_pt_map *map,
              const uint8_t *src,
              const uint16_t lut[256],
              uint16_t *dst,
              size_t dst_stride)
{
	for (uint32_t y = 0; y < PSVR2_PT_HEIGHT; y++) {
		for (uint32_t x = 0; x < PSVR2_PT_WIDTH; x++) {
			const struct psvr2_pt_map *m = &map[y * PSVR2_PT_WIDTH + x];
			if (m->weight == 0) {
				dst[x] = 0;
				continue;
			}
			const uint8_t *p = src + m->index;
			const uint32_t top = lut[p[0]] * (256u - m->fx) + lut[p[1]] * (uint32_t)m->fx;
			const uint32_t bottom =
			    lut[p[PSVR2_PT_STRIDE]] * (256u - m->fx) + lut[p[PSVR2_PT_STRIDE + 1]] * (uint32_t)m->fx;
			const uint32_t value = ((top >> 8) * (256u - m->fy) + (bottom >> 8) * (uint32_t)m->fy) >> 8;
			dst[x] = (uint16_t)((value * m->weight) >> 8);
		}
		dst += dst_stride;
	}
}
