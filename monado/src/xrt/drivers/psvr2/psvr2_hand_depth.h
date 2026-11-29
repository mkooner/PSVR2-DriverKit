// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Smooths a hand's distance from the head more than its sideways movement.
 * @ingroup drv_psvr2
 */
#pragma once

#include "xrt/xrt_defines.h"

#include <math.h>

/*!
 * One filter step towards @p target, from @p pos: by @p a across the line of sight from @p head, by @p a_depth along
 * it. The two bottom cameras are 79 mm apart, so the distance is the noisiest part of a hand's position.
 */
static inline struct xrt_vec3
psvr2_ht_step_split(
    struct xrt_vec3 pos, struct xrt_vec3 target, struct xrt_vec3 head, float a, float a_depth)
{
	const struct xrt_vec3 d = {target.x - pos.x, target.y - pos.y, target.z - pos.z};
	struct xrt_vec3 sight = {pos.x - head.x, pos.y - head.y, pos.z - head.z};
	const float len = sqrtf(sight.x * sight.x + sight.y * sight.y + sight.z * sight.z);
	float k = 0.0f; // what the depth part gets less (or more) than the rest
	if (len > 0.01f) {
		sight.x /= len, sight.y /= len, sight.z /= len;
		k = (a_depth - a) * (d.x * sight.x + d.y * sight.y + d.z * sight.z);
	}
	struct xrt_vec3 out = {pos.x + a * d.x + k * sight.x, pos.y + a * d.y + k * sight.y,
	                       pos.z + a * d.z + k * sight.z};
	return out;
}
