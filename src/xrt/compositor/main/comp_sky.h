// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  What the background draws itself: the round terrace underfoot, and a plain night sky with stars for builds
 *         that can't read the sky pictures (comp_sky_image.h).
 * @ingroup comp_main
 */

#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>

#define COMP_SKY_WIDTH 2048 //!< Equirectangular, all around.
#define COMP_SKY_HEIGHT 1024
#define COMP_SKY_TERRACE_SIZE 2048    //!< Pixels of the terrace's image.
#define COMP_SKY_TERRACE_METRES 6.2f  //!< Side of the terrace's image.
#define COMP_SKY_TERRACE_RADIUS 3.0f

static inline float
comp_sky_smooth(float a, float b, float x)
{
	float t = (x - a) / (b - a);
	t = t < 0 ? 0 : (t > 1 ? 1 : t);
	return t * t * (3 - 2 * t);
}

static inline uint32_t
comp_sky_random(uint32_t *state)
{
	*state = *state * 1664525u + 1013904223u;
	return *state >> 8;
}

//! Linear light to sRGB, dithered (the dark gradients show bands otherwise).
static inline uint8_t
comp_sky_to_srgb(float l, float dither)
{
	const float s = l <= 0.0031308f ? 12.92f * l : 1.055f * powf(l, 1 / 2.4f) - 0.055f;
	const float v = s * 255.0f + 0.5f + dither;
	return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

//! Linear light of the sky in a direction @p up (its y, -1 to 1).
static inline void
comp_sky_colour(float up, float out[3])
{
	static const float zenith[3] = {.0015f, .002f, .006f}, middle[3] = {.004f, .007f, .020f};
	static const float horizon[3] = {.022f, .036f, .075f}, ground[3] = {.002f, .003f, .007f};
	for (int i = 0; i < 3; i++) {
		if (up >= 0) {
			const float sky = middle[i] + (zenith[i] - middle[i]) * comp_sky_smooth(.10f, .85f, up);
			out[i] = horizon[i] + (sky - horizon[i]) * comp_sky_smooth(0, .34f, up);
		} else {
			// The ground runs into the horizon with distance, from standing height.
			const float distance = 1.65f * sqrtf(fmaxf(0, 1 - up * up)) / fmaxf(-up, 1e-4f);
			out[i] = ground[i] + (horizon[i] - ground[i]) * comp_sky_smooth(4, 30, distance);
		}
	}
}

//! COMP_SKY_WIDTH x COMP_SKY_HEIGHT, RGBA, sRGB.
static inline void
comp_sky_draw(uint8_t *rgba)
{
	uint32_t random = 7;
	for (uint32_t y = 0; y < COMP_SKY_HEIGHT; y++) {
		float c[3];
		comp_sky_colour(cosf((float)M_PI * (y + 0.5f) / COMP_SKY_HEIGHT), c);
		for (uint32_t x = 0; x < COMP_SKY_WIDTH; x++) {
			uint8_t *p = &rgba[4 * (y * COMP_SKY_WIDTH + x)];
			const float dither = (comp_sky_random(&random) & 0xffff) / 65536.0f - 0.5f;
			for (int i = 0; i < 3; i++) {
				p[i] = comp_sky_to_srgb(c[i], dither);
			}
			p[3] = 255;
		}
	}
	// Stars, spread evenly over the upper half.
	for (int s = 0; s < 420; s++) {
		const float up = 0.08f + 0.90f * ((comp_sky_random(&random) & 0xffff) / 65536.0f);
		const float bright = (comp_sky_random(&random) & 0xffff) / 65536.0f;
		const uint32_t cx = comp_sky_random(&random) % COMP_SKY_WIDTH;
		const float fy = acosf(up) / (float)M_PI * COMP_SKY_HEIGHT;
		const float level = 0.04f + 0.55f * bright * sqrtf(bright);
		// Wider near the zenith, where an equirectangular image's pixels get narrow; soft, so it doesn't shimmer.
		const float widen = 1.0f / fmaxf(sqrtf(1 - up * up), 0.2f);
		for (int dy = -2; dy <= 2; dy++) {
			const int y = (int)fy + dy;
			const int reach = (int)(2 * widen);
			for (int dx = -reach; y >= 0 && dx <= reach; dx++) {
				uint8_t *p = &rgba[4 * (y * COMP_SKY_WIDTH + (cx + dx + COMP_SKY_WIDTH) % COMP_SKY_WIDTH)];
				const float ex = dx / widen, ey = y + 0.5f - fy;
				const float l = level * expf(-(ex * ex + ey * ey) / 0.9f);
				for (int i = 0; i < 3; i++) {
					const uint8_t v = comp_sky_to_srgb(l, 0);
					p[i] = v > p[i] ? v : p[i];
				}
			}
		}
	}
}

static inline float
comp_sky_hash(int32_t x, int32_t y)
{
	uint32_t n = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + 7u * 974711u;
	n = (n ^ (n >> 13)) * 1274126177u;
	return ((n ^ (n >> 16)) & 0xffff) / 65535.0f;
}

//! Smooth noise, 0 to 1.
static inline float
comp_sky_noise(float x, float y)
{
	const int32_t i = (int32_t)floorf(x), j = (int32_t)floorf(y);
	const float u = x - i, v = y - j;
	const float f = u * u * (3 - 2 * u), g = v * v * (3 - 2 * v);
	const float a = comp_sky_hash(i, j) * (1 - f) + comp_sky_hash(i + 1, j) * f;
	const float b = comp_sky_hash(i, j + 1) * (1 - f) + comp_sky_hash(i + 1, j + 1) * f;
	return a * (1 - g) + b * g;
}

/*!
 * The terrace from above: slabs in four rings 75 cm wide, a lit rim. COMP_SKY_TERRACE_SIZE squared, RGBA, sRGB, colour
 * multiplied by alpha; @p stone and @p rim linear light.
 */
static inline void
comp_sky_draw_terrace(uint8_t *rgba, const float stone[3], const float rim[3])
{
	static const int slabs[4] = {1, 8, 16, 28};
	const float pixel = COMP_SKY_TERRACE_METRES / COMP_SKY_TERRACE_SIZE, tau = 6.28318531f;
	uint32_t random = 11;
	for (uint32_t y = 0; y < COMP_SKY_TERRACE_SIZE; y++) {
		for (uint32_t x = 0; x < COMP_SKY_TERRACE_SIZE; x++) {
			uint8_t *p = &rgba[4 * ((size_t)y * COMP_SKY_TERRACE_SIZE + x)];
			const float mx = (x + 0.5f) * pixel - COMP_SKY_TERRACE_METRES / 2;
			const float my = (y + 0.5f) * pixel - COMP_SKY_TERRACE_METRES / 2;
			const float r = hypotf(mx, my);
			const float cover = 1 - comp_sky_smooth(COMP_SKY_TERRACE_RADIUS - 0.006f, COMP_SKY_TERRACE_RADIUS + 0.006f, r);
			if (cover <= 0) {
				memset(p, 0, 4);
				continue;
			}
			const int ring = r >= 2.25f ? 3 : (int)(r / 0.75f);
			const float along = (atan2f(mx, -my) / tau + 0.5f + (ring % 2) * 0.5f / slabs[ring]) * slabs[ring];
			// Dark joints: between rings, and between a ring's slabs.
			float joint = 0;
			for (int k = 1; k < 4; k++) {
				joint = fmaxf(joint, 1 - comp_sky_smooth(.006f, .012f, fabsf(r - 0.75f * k)));
			}
			if (ring > 0) {
				const float d = fabsf(along - roundf(along)) / slabs[ring] * tau * r;
				joint = fmaxf(joint, 1 - comp_sky_smooth(.006f, .012f, d));
			}
			const int cell = ((int)floorf(along) % slabs[ring] + slabs[ring]) % slabs[ring];
			const float grain = 0.6f * comp_sky_noise(mx * 9, my * 9) + 0.4f * comp_sky_noise(mx * 23 + 5, my * 23);
			const float tone = (0.62f + 0.28f * comp_sky_hash(cell, ring * 131) + 0.30f * (grain - 0.5f)) * (1 - 0.62f * joint) *
			                   (1 - 0.45f * comp_sky_smooth(1.2f, 3.0f, r));
			const float edge = (r - (COMP_SKY_TERRACE_RADIUS - 0.06f)) / 0.045f;
			const float lit = 0.20f * expf(-edge * edge);
			const float dither = (comp_sky_random(&random) & 0xffff) / 65536.0f - 0.5f;
			for (int i = 0; i < 3; i++) {
				p[i] = comp_sky_to_srgb((stone[i] * tone + rim[i] * lit) * cover, dither);
			}
			p[3] = (uint8_t)(cover * 255.0f + 0.5f);
		}
	}
}
