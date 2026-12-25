// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows only: the headset driver's side of tests_psvr2_tracking_source_windows. In C, as the driver's header is.
 */

#include "psvr2_tracking_source_windows.h"

#include "psvr2_constellation_tracking.h"
#include "../pssense/pssense_interface.h"

#include <stdlib.h>

struct tracking_source_rig
{
	struct psvr2_hmd *hmd;
	struct psvr2_constellation_tracking_source *source;
};

struct tracking_source_rig *
tracking_source_rig_create(int64_t hw2host_ns)
{
	struct tracking_source_rig *rig = U_TYPED_CALLOC(struct tracking_source_rig);
	rig->hmd = U_TYPED_CALLOC(struct psvr2_hmd);
	os_mutex_init(&rig->hmd->data_lock);
	m_ff_vec3_f32_alloc(&rig->hmd->ff_gyro, 1000);
	m_ff_vec3_f32_alloc(&rig->hmd->ff_accel, 1000);
	rig->hmd->T_imu_head = (struct xrt_pose){.orientation = XRT_QUAT_IDENTITY, .position = {0, 0, 0.105f}};
	// The driver has two for the same thing, about 1 ms apart. Which one is used isn't what this test is about.
	rig->hmd->hw2mono_vts = hw2host_ns;
	rig->hmd->ld_offset_ns = hw2host_ns;
	rig->hmd->ld_offset_valid = hw2host_ns != 0;
	psvr2_constellation_tracking_source_create(rig->hmd, &rig->source);
	return rig;
}

void
tracking_source_rig_destroy(struct tracking_source_rig *rig)
{
	psvr2_constellation_tracking_source_destroy(&rig->source);
	m_ff_vec3_f32_free(&rig->hmd->ff_gyro);
	m_ff_vec3_f32_free(&rig->hmd->ff_accel);
	os_mutex_destroy(&rig->hmd->data_lock);
	free(rig->hmd);
	free(rig);
}

void
tracking_source_rig_gyro(struct tracking_source_rig *rig, int64_t vts_ns, const struct xrt_vec3 *gyro)
{
	os_mutex_lock(&rig->hmd->data_lock);
	m_ff_vec3_f32_push(rig->hmd->ff_gyro, gyro, (uint64_t)vts_ns);
	os_mutex_unlock(&rig->hmd->data_lock);
}

void
tracking_source_rig_pose(struct tracking_source_rig *rig, int64_t vts_ns, const struct xrt_pose *pose)
{
	const struct xrt_space_relation relation = {
	    .pose = *pose,
	    .relation_flags = (enum xrt_space_relation_flags)(
	        XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
	        XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT),
	};
	psvr2_constellation_tracking_source_push(rig->source, &relation, vts_ns);
}

struct xrt_space_relation
tracking_source_rig_ask(struct tracking_source_rig *rig, int64_t host_ns)
{
	struct xrt_space_relation out = XRT_SPACE_RELATION_ZERO;
	t_constellation_tracker_tracking_source_get_tracked_pose(&rig->source->base, host_ns, &out);
	return out;
}


/*
 *
 * What the source's file needs for reading the calibration block, which isn't done here.
 *
 */

int
t_constellation_tracker_create(struct xrt_frame_context *xfctx,
                               struct t_constellation_tracker_params *params,
                               struct t_constellation_tracker **out_tracker)
{
	abort();
}

struct xrt_tracking_origin *
t_constellation_tracker_get_tracking_origin(struct t_constellation_tracker *tracker)
{
	abort();
}

void
psvr2_blobwatch_create(struct xrt_frame_context *xfctx,
                       struct t_blob_sink *blob_sink[4],
                       const struct t_camera_model_params camera_models[PSVR2_MOSAIC_COUNT],
                       struct psvr2_blobwatch **out_blobwatch)
{
	abort();
}

int
pssense_add_to_constellation_tracker(struct xrt_device *xdev, struct t_constellation_tracker *tracker)
{
	abort();
}

void
psvr2_hmd_offer_hand_tracking_cameras(struct psvr2_hmd *hmd,
                                      const struct t_camera_calibration cams[2],
                                      const struct xrt_pose poses[2])
{
	abort();
}

void
psvr2_hmd_offer_all_hand_tracking_cameras(struct psvr2_hmd *hmd,
                                          const struct t_camera_calibration cams[4],
                                          const struct xrt_pose poses[4],
                                          const struct xrt_quat *straight)
{
	abort();
}
