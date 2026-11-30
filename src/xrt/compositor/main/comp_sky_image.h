// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The skies that can be chosen (PSVR2_SKYBOX): 360 degree pictures built into the program.
 * @ingroup comp_main
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct comp_sky_choice
{
	const char *name;
	//! The terrace's stone and its rim, linear light.
	float stone[3], rim[3];
};

#define COMP_SKY_COUNT 4

//! Whether no sky at all was chosen: black, without the terrace.
bool
comp_sky_is_none(const char *name);

//! The sky called @p name, the default (still lake) if there's none of that name or it's NULL.
const struct comp_sky_choice *
comp_sky_find(const char *name);

//! All of them, the default first.
const struct comp_sky_choice *
comp_sky_get(uint32_t index);

/*!
 * Its picture, equirectangular, RGBA, sRGB: free it. NULL if it can't be read or this build has no JPEG reader; the
 * caller draws a plain sky then (comp_sky.h).
 */
uint8_t *
comp_sky_load(const struct comp_sky_choice *sky, uint32_t *out_width, uint32_t *out_height);

#ifdef __cplusplus
}
#endif
