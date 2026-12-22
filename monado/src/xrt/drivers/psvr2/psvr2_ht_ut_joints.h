// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  UmeTrack's 21 points as an OpenXR hand: the 26 joints' places and, from the points alone, their directions.
 * @ingroup drv_psvr2
 */
#pragma once

#include "xrt/xrt_defines.h"
#include "math/m_api.h"
#include "math/m_vec3.h"
#include "util/u_hand_tracking.h"

#include "psvr2_ht_umetrack.h"

//! OpenXR joint axes: -z along the bone to the tip, y out of the back of the hand; x follows @p side as near as it can.
static inline struct xrt_quat
psvr2_ht_ut_axes(struct xrt_vec3 along, struct xrt_vec3 side)
{
	const struct xrt_vec3 z = m_vec3_mul_scalar(m_vec3_normalize(along), -1.0f);
	const struct xrt_vec3 x = m_vec3_normalize(m_vec3_sub(side, m_vec3_mul_scalar(z, m_vec3_dot(side, z))));
	struct xrt_quat q;
	math_quat_from_plus_x_z(&x, &z, &q);
	return q;
}

//! @p lm: room, millimetres. The hand pose is the palm; the joints are relative to it.
static inline void
psvr2_ht_ut_joint_set(const float lm[21][3], bool is_right, struct xrt_hand_joint_set *out)
{
	float mm[XRT_HAND_JOINT_COUNT][3];
	psvr2_ht_ut_landmarks_to_xrt26(&lm[0][0], &mm[0][0]);
	struct xrt_vec3 p[XRT_HAND_JOINT_COUNT];
	for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
		p[j] = (struct xrt_vec3){mm[j][0] * 0.001f, mm[j][1] * 0.001f, mm[j][2] * 0.001f};
	}
	// Across the knuckles, to the wearer's right with the palm down: the fingers' hinges.
	struct xrt_vec3 side = m_vec3_sub(p[XRT_HAND_JOINT_LITTLE_PROXIMAL], p[XRT_HAND_JOINT_INDEX_PROXIMAL]);
	if (!is_right) {
		side = m_vec3_mul_scalar(side, -1.0f);
	}
	const struct xrt_vec3 forward = m_vec3_sub(p[XRT_HAND_JOINT_MIDDLE_PROXIMAL], p[XRT_HAND_JOINT_WRIST]);
	struct xrt_quat q[XRT_HAND_JOINT_COUNT];
	q[XRT_HAND_JOINT_PALM] = q[XRT_HAND_JOINT_WRIST] = psvr2_ht_ut_axes(forward, side);

	struct xrt_vec3 right = {1, 0, 0}, up = {0, 1, 0};
	math_quat_rotate_vec3(&q[XRT_HAND_JOINT_PALM], &right, &right);
	math_quat_rotate_vec3(&q[XRT_HAND_JOINT_PALM], &up, &up);
	// The thumb lies turned about its length: its nail faces away from the fingers, its hinge up out of the palm.
	const float turn = is_right ? 1.0f : -1.0f;
	const struct xrt_vec3 thumb_side =
	    m_vec3_add(m_vec3_mul_scalar(right, 0.5f), m_vec3_mul_scalar(up, 0.866f * turn));
	for (int j = XRT_HAND_JOINT_THUMB_METACARPAL; j < XRT_HAND_JOINT_COUNT; j++) {
		const bool tip = j == XRT_HAND_JOINT_THUMB_TIP || j == XRT_HAND_JOINT_INDEX_TIP ||
		                 j == XRT_HAND_JOINT_MIDDLE_TIP || j == XRT_HAND_JOINT_RING_TIP ||
		                 j == XRT_HAND_JOINT_LITTLE_TIP;
		const struct xrt_vec3 along = tip ? m_vec3_sub(p[j], p[j - 1]) : m_vec3_sub(p[j + 1], p[j]);
		q[j] = psvr2_ht_ut_axes(along, j <= XRT_HAND_JOINT_THUMB_TIP ? thumb_side : side);
	}

	const enum xrt_space_relation_flags flags =
	    (enum xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
	                                    XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT |
	                                    XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
	const struct xrt_pose palm = {q[XRT_HAND_JOINT_PALM], p[XRT_HAND_JOINT_PALM]};
	struct xrt_pose from_room;
	math_pose_invert(&palm, &from_room);
	U_ZERO(out);
	out->is_active = true;
	out->hand_pose.pose = palm;
	out->hand_pose.relation_flags = flags;
	for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
		const struct xrt_pose at = {q[j], p[j]};
		struct xrt_hand_joint_value *v = &out->values.hand_joint_set_default[j];
		math_pose_transform(&from_room, &at, &v->relation.pose);
		v->relation.relation_flags = flags;
	}
	u_hand_joints_apply_joint_width(out);
}
