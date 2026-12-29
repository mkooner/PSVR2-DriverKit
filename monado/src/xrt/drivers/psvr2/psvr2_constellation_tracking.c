// Copyright 2026, Conner Bondurant
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PSVR2 implementation of constellation tracking and camera mosaic
 *
 * @author Conner Bondurant <conner.bondurant@triptych.me>
 * @ingroup drv_psvr2
 */

#include "util/u_startup_log.h"
#include "constellation/t_constellation_tracker.h"

#include "math/m_api.h"
#include "psvr2.h"
#include "psvr2_interface.h"
#ifdef XRT_OS_OSX
#include "xrt/xrt_config_drivers.h" // whether PS Sense is built
#endif
#include "tracking/t_tracking.h"
#include "tracking/t_camera_models.h"
#include "util/u_sink.h"
#include "xrt/xrt_byte_order.h"
#include "xrt/xrt_defines.h"
#include <string.h>
#include "psvr2_constellation_tracking.h"
#include "psvr2_cam_mount.h"
#include "psvr2_small_pair.h"
#include "util/u_debug.h"

#include <stdio.h>
#include <math.h>

/*
 * Camera 0 (bottom left) mount on the headset, relative to the head/SLAM body frame (x right, y up, -z forward):
 * "pitch yaw roll" in degrees, applied after converting the OpenCV camera axes (x right, y down, +z forward).
 * Negative pitch tilts the camera down, positive yaw turns it left (outward for the left camera).
 * Not in the headset's calibration blocks, so it is configurable while it is being verified on hardware.
 */
/*!
 * The camera 0 mount as before 2026-11-17 (transposed calibration matrix, OpenCV-axes manual angles). Default on: the
 * camera chain below inverts the mount (the tracker's recorded camera 0 pose is the inverse of the mount computed here,
 * 0.08 deg), so the corrected mount must go in with the chain fixed, not on its own. Work in progress, see
 * psvr2-test/analysis/harness/mount_check.c.
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_cam0_mount_legacy, "PSVR2_CAM0_MOUNT_LEGACY", true)
DEBUG_GET_ONCE_OPTION(psvr2_cam0_mount, "PSVR2_CAM0_MOUNT", NULL)
/*
 * Align the finished camera chain to camera 0's measured mount (default on). The chain builds its 4x4 matrices from
 * math_matrix_3x3_from_quat (row-major) through math_matrix_4x4_isometry_from_rt, which maps the 3x3 column-major:
 * every rotation goes in transposed, i.e. inverted. With the legacy mount that left camera 0 looking 0.5 deg up
 * instead of the measured 28.9 deg down (a 29.7 deg error on hardware), which put the controllers higher and further
 * out than they are: on a desk 75 cm away, ~0.5 m up at head height while the passthrough showed them on the desk
 * (2026-11-19). The cameras' relative poses from the chain were fitted to recorded data (see below) and are kept;
 * the whole rig is turned so camera 0 has the calibration's mount (Rx(-15) * R as stored, 1.5 deg from the mount
 * measured from motion), the same the passthrough uses. PSVR2_CAM_ALIGN=0 leaves the chain as it was.
 */
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_cam_align, "PSVR2_CAM_ALIGN", true)

/*
 * Camera rig position relative to the head pose origin, "x y z" in cm (head frame: x right, y up, -z forward), added to
 * every camera. Sony's driver takes the camera positions from its own config (PSVR2Toolkit hmd_device_hooks.cpp,
 * cam0Cfg->position), not from the calibration block, which leaves camera 0 at the head origin in the chain. The
 * default is the fitted offset applied after the alignment (see there); this replaces it.
 */
DEBUG_GET_ONCE_OPTION(psvr2_cam_rig_offset, "PSVR2_CAM_RIG_OFFSET", NULL)

//! The head pose at the picture's time for the controllers (psvr2_head_at.h); 0: the headset's newest.
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_tracker_head_at, "PSVR2_TRACKER_HEAD_AT", true)

/*!
 * Offset in the calibration block of camera 0's camera-to-head rotation (row-major 3x3 floats); camera 1's is at
 * 0x7dc. PSVR2Toolkit reads the same offsets from Sony's driver and builds SteamVR's camera-to-head transform as
 * Rx(-15 deg) * R (hmd_device_hooks.cpp). Verified on hardware: R0^T * R1 matches the block's cam0->cam1 relation
 * to 0.01 deg.
 */
#include "../pssense/pssense_interface.h"

// Version of the camera relation data that is easier to work with for determining final orientation of all cameras
struct camera_relation_internal
{
	uint8_t parent_id;
	uint8_t camera_id;
	struct xrt_quat orientation;
	struct xrt_vec3 position;
};



void
psvr2_constellation_tracking_source_create(struct psvr2_hmd *hmd, struct psvr2_constellation_tracking_source **out_src)
{
	struct psvr2_constellation_tracking_source *src = U_TYPED_CALLOC(struct psvr2_constellation_tracking_source);
	src->base.get_tracked_pose = psvr2_constellation_get_tracked_pose;
	src->hmd = hmd;
	m_relation_history_create(&src->history);
	*out_src = src;
}

void
psvr2_constellation_tracking_source_destroy(struct psvr2_constellation_tracking_source **src_ptr)
{
	struct psvr2_constellation_tracking_source *src = *src_ptr;
	if (src == NULL) {
		return;
	}
	m_relation_history_destroy(&src->history);
	free(src);
	*src_ptr = NULL;
}

void
psvr2_constellation_tracking_source_push(struct psvr2_constellation_tracking_source *src,
                                         const struct xrt_space_relation *cam0_relation,
                                         timepoint_ns vts_ns)
{
	src->current_pose = *cam0_relation;
	const struct xrt_vec3 sensor = m_vec3_inverse(src->hmd->T_imu_head.position); // T_imu_head doesn't turn
	os_mutex_lock(&src->hmd->data_lock);
	psvr2_head_at_push(&src->head_at, vts_ns, &cam0_relation->pose, &sensor, src->hmd->ff_accel);
	os_mutex_unlock(&src->hmd->data_lock);
	m_relation_history_push(src->history, cam0_relation, vts_ns);
}

void
psvr2_constellation_get_tracked_pose(struct t_constellation_tracker_tracking_source *src,
                                     int64_t when_ns,
                                     struct xrt_space_relation *out_relation)
{
	struct psvr2_constellation_tracking_source *source = (struct psvr2_constellation_tracking_source *)src;

	/*
	 * The tracker asks in host monotonic time (blob timestamps are converted from the headset VTS clock), while
	 * SLAM poses are stored in VTS time, so convert back with the same offset. An int64 read, so no lock needed
	 * here (and taking data_lock could deadlock if the tracker calls in from a USB callback).
	 */
	timepoint_ns vts_ns = when_ns - source->hmd->hw2mono_vts;

	enum m_relation_history_result res = m_relation_history_get(source->history, vts_ns, out_relation);
	if (res == M_RELATION_HISTORY_RESULT_INVALID) {
		*out_relation = source->current_pose;
	}
	/*
	 * Newer than the headset's newest pose, as every picture is (the slow search keeps the pose its picture got): the
	 * lookup above gave that one as it is.
	 * The lock: the USB thread adds gyro samples under it. It never holds it while calling into the tracker.
	 * The time: a picture's was made with ld_offset_ns, which is about 1.07 ms less than hw2mono_vts, so this is the head
	 * that much before the picture's own time (up to 44 ms while USB data comes late). Left so on purpose: the lights of
	 * controllers lying still fit the head 0.45 +- 0.18 ms before it best, so neither offset is shown to be the better one
	 * (recording of 2026-12-24 16:28).
	 */
	if (debug_get_bool_option_psvr2_tracker_head_at()) {
		struct xrt_pose now;
		os_mutex_lock(&source->hmd->data_lock);
		const bool have = psvr2_head_at_get(&source->head_at, source->hmd->ff_gyro, vts_ns, &now);
		os_mutex_unlock(&source->hmd->data_lock);
		if (have) {
			out_relation->pose = now;
		}
	}

	// The head pose each camera sample was placed from, paired with the pssense "OPT" log by timestamp.
	if (source->hmd->record_file != NULL) {
		const struct xrt_pose *p = &out_relation->pose;
		fprintf(source->hmd->record_file, "O,%" PRId64 ",%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f\n", (int64_t)when_ns,
		        p->position.x, p->position.y, p->position.z, p->orientation.x, p->orientation.y,
		        p->orientation.z, p->orientation.w);
	}
}


static struct calibration_camera_distortion *
psvr2_gen_calibration_block_get_camera_calibration(struct gen_calibration_block *block)
{
	return (struct calibration_camera_distortion *)block->data;
}

static struct calibration_camera_relation *
psvr2_gen_calibration_block_get_camera_relations(struct gen_calibration_block *block)
{
	return (struct calibration_camera_relation *)(block->data + block->camera_distortion_calibration_count *
	                                                                sizeof(struct calibration_camera_distortion));
}

void
psvr2_parse_gen_calibration_block(struct psvr2_hmd *hmd, uint8_t *data, uint32_t size)
{
	if (size < sizeof(struct gen_calibration_block)) {
		PSVR2_ERROR(hmd, "Calibration block too small");
		return;
	}

	/*
	 * The block arrives twice at startup, and the first time the builder often hasn't attached the controllers yet.
	 * It's parsed even then (hand tracking needs the bottom cameras), but only counts as done once the LED tracker
	 * exists: marking it done on the first arrival left the second one ignored and the controllers never tracked
	 * (22:53 run: block parsed once before the controllers were attached, no LED tracker, no optical fix all run).
	 */
	if (hmd->led_tracker != NULL) {
		return;
	}

	struct gen_calibration_block *block = (struct gen_calibration_block *)data;

	if (memcmp(block->magic, "SIE\x01", 4) != 0) {
		PSVR2_ERROR(hmd, "Invalid calibration block magic");
		return;
	}

	if (block->block_size != size) {
		PSVR2_ERROR(hmd, "Calibration block size mismatch, expected %u, got %u", block->block_size, size);
		return;
	}

	struct calibration_camera_distortion *calibrations = psvr2_gen_calibration_block_get_camera_calibration(block);
	struct calibration_camera_relation *relations = psvr2_gen_calibration_block_get_camera_relations(block);

	struct t_constellation_tracker_params constellation_tracker_params = {
	    .num_mosaics = 1,
	};

	struct t_constellation_tracker_camera_mosaic *mosaic = &constellation_tracker_params.mosaics[0];

	mosaic->tracking_origin = (struct t_constellation_tracker_tracking_source *)hmd->constellation_origin_source;

	for (int i = 0; i < block->camera_distortion_calibration_count && i < PSVR2_MOSAIC_COUNT; i++) {
		struct calibration_camera_distortion *calib = &calibrations[i];

		PSVR2_DEBUG(hmd, "Camera %d calibration: resolution %dx%d", calib->camera_id, calib->width_pixels,
		            calib->height_pixels);

		mosaic->cameras[mosaic->num_cameras++] = (struct t_constellation_tracker_camera){
		    .calibration =
		        (struct t_camera_calibration){
		            // NOTE: These values are normally 1016x1016,
		            // but the values returned from the ld endpoint are only within the range of 0-507
		            .image_size_pixels.w = calib->width_pixels,
		            .image_size_pixels.h = calib->height_pixels,
		            .distortion_model = T_DISTORTION_PSVR2,
		        },
		    .has_concrete_pose = true,
		    // Only correct for cam zero, we need to derive the rest in the next step
		    .pose_in_origin = {.position = XRT_VEC3_ZERO, .orientation = {.x = 0, .y = 1, .z = 0, .w = 0}},
		};

		for (int j = 0; j < 20; j++) {
			mosaic->cameras[i].calibration.psvr2.params[j] = __lef64_to_cpu(calib->distortion_coeffs[j]);
		}

		// intrinsics is double[3][3], pixel_matrix is float[3][3], we have to unpack in a way
		// that converts between them.
		for (int j = 0; j < 3; j++)
			for (int k = 0; k < 3; k++)
				mosaic->cameras[i].calibration.intrinsics[j][k] =
				    __lef32_to_cpu(calib->pixel_matrix[j][k]);

		/*
		 * This headset's own lens values, once at start: each unit has its own, and a lens model that's slightly
		 * off for one unit's values moves every LED blob by a few pixels (more towards the edges) while the LEDs
		 * still match, which is what one user's losses looked like (2026-12-08). With these, the model can be
		 * checked offline against the values of other units.
		 */
		const double *p = mosaic->cameras[i].calibration.psvr2.params;
		double(*K)[3] = mosaic->cameras[i].calibration.intrinsics;
		PSVR2_INFO(hmd,
		           "Camera %d lens: %dx%d, fx %.3f fy %.3f cx %.3f cy %.3f skew %.4f; distortion %.6g %.6g %.6g %.6g "
		           "%.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g %.6g",
		           calib->camera_id, calib->width_pixels, calib->height_pixels, K[0][0], K[1][1], K[0][2], K[1][2],
		           K[0][1], p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13],
		           p[14], p[15], p[16], p[17], p[18], p[19]);
	}

	// The order we get the relations in isn't very nice to work with by default.
	// need to convert them into a more usable form to apply them.
	struct xrt_matrix_4x4 camera_relative_poses[4] = {0};

	// Track the parent
	int parent_ids[4] = {0};
	parent_ids[0] = -1;

	// Camera 0 relative to the head pose the origin source reports.
	struct xrt_quat q_cv_to_head, q_mount;
	// OpenCV camera axes (x right, y down, z forward) into OpenVR/OpenXR camera axes (y up, -z forward).
	math_quat_from_angle_vector((float)M_PI, &(struct xrt_vec3){1, 0, 0}, &q_cv_to_head);

	float pitch_deg = 0, yaw_deg = 0, roll_deg = 0;
	const char *mount = debug_get_option_psvr2_cam0_mount();
	const bool legacy = debug_get_bool_option_psvr2_cam0_mount_legacy();
	bool have_mount = false;
	// The calibration's camera-to-head rotation is already in OpenXR camera axes, see below.
	bool mount_in_xr_axes = false;

	if (mount != NULL && sscanf(mount, "%f %f %f", &pitch_deg, &yaw_deg, &roll_deg) >= 2) {
		// Manual override.
		struct xrt_quat q_yaw, q_pitch, q_roll;
		(void)q_yaw;
		(void)q_pitch;
		(void)q_roll;
		psvr2_cam0_mount_from_angles(pitch_deg, yaw_deg, roll_deg, &q_mount);
		mount_in_xr_axes = !legacy; // legacy: OpenCV axes, flipped below (it faced the camera backwards)
		PSVR2_INFO(hmd, "Camera 0 mount from PSVR2_CAM0_MOUNT: pitch %.1f yaw %.1f roll %.1f deg", pitch_deg,
		           yaw_deg, roll_deg);
		have_mount = true;
	} else if (psvr2_cam0_mount_from_block(data, size, -15.0f, legacy, &q_mount)) {
		/*
		 * Rx(-15 deg) * R_cam0_to_head with the matrix as stored. Checked against camera 0's mount measured from
		 * motion (camera rotation vs gyro over 865 frame pairs, psvr2-test/vio/cam_imu_rot.cpp; the two bottom
		 * cameras 31.7 deg apart vs the calibration's 30.2), running this code on the recorded block
		 * (psvr2-test/analysis/harness/mount_check.c): 1.5 deg off, camera looking 28.9 deg down and 17.4 left
		 * (measured 28.2 down, 16.1 left). The previous transposed matrix was 41 deg off (level, looking right);
		 * PSVR2_CAM0_MOUNT_LEGACY=1 brings it back.
		 */
		PSVR2_INFO(hmd, "Camera 0 mount from the headset calibration (cam-to-head at 0x%x)%s",
		           PSVR2_CALIB_CAM0_TO_HEAD_OFFSET, legacy ? ", legacy transposed matrix" : "");
		have_mount = true;
		mount_in_xr_axes = true;
	}

	if (!have_mount) {
		PSVR2_WARN(hmd, "No camera 0 mount in the calibration block, using an estimate (set PSVR2_CAM0_MOUNT)");
		struct xrt_quat q_yaw, q_pitch;
		(void)q_yaw;
		(void)q_pitch;
		psvr2_cam0_mount_from_angles(-29.0f, 17.0f, 0.0f, &q_mount);
		mount_in_xr_axes = !legacy;
	}
	/*
	 * The tracker takes camera poses in OpenXR camera axes (Txr_origin_cam, converted to OpenCV internally). The
	 * calibration's rotations R0..R3 and its camera relations share one convention (R0^T * R1 matches the cam0->cam1
	 * relation to 0.01 deg), so camera i is Rx(-15) * R0 * (R0^T * Ri) = Rx(-15) * Ri, Sony's camera-to-head for
	 * SteamVR (OpenVR camera axes, as OpenXR). Applying the OpenCV -> OpenXR flip on top put it inside every
	 * camera's chain, Rx(-15) * R0 * F * R0^T * Ri: the tracker saw the cameras facing backwards and upside down,
	 * and on hardware put the controllers behind the head (impossible for forward facing cameras) in 87% of solves
	 * and above it in 99%; without it, 99% below and 87-96% in front. The manual and estimated mounts are given
	 * after converting OpenCV axes, so they keep it.
	 */
	if (!mount_in_xr_axes) {
		math_quat_rotate(&q_mount, &q_cv_to_head, &q_mount);
	}
	{
		float vp, vy;
		psvr2_cam_mount_view_angles(&q_mount, &vp, &vy);
		PSVR2_INFO(hmd, "Camera 0 looks %.1f deg %s, %.1f deg %s (measured from motion: 28 down, 16 left)", fabsf(vp),
		           vp < 0 ? "down" : "up", fabsf(vy), vy > 0 ? "left" : "right");
	}

	struct xrt_matrix_3x3 scratch_3x3;
	math_matrix_3x3_from_quat(&q_mount, &scratch_3x3);
	math_matrix_4x4_isometry_from_rt(&scratch_3x3, &(struct xrt_vec3){0, 0, 0}, &camera_relative_poses[0]);

	struct xrt_matrix_4x4 scratch;
	for (int i = 0; i < block->camera_relation_count; i++) {
		struct calibration_camera_relation *relation = &relations[i];
		/*
		 * A relation is the "to" camera's pose in the "from" camera, in OpenCV camera axes, with the rotation stored
		 * in the other matrix order (as the mount above): in the OpenXR axes the chain uses that is F O^T F, F t
		 * (F = diag(1, -1, -1)). Used as stored (O, t), cameras 2 and 3 never solved: with camera 0's controller
		 * poses, their predicted LEDs landed hundreds of pixels from their blobs, and cameras 0 and 1 disagreed by a
		 * fixed 3.9-4.2cm. Fitting each camera's pose from the recorded datasets (psvr2-test/analysis/fit_camera2.py,
		 * which recovers camera 1 from random starts to 0.25cm) and searching conventions over all cameras at once
		 * (chain_unify.py), this one explains them all, with the storage directions the block actually has (1->0 and
		 * 3->2 reversed, 0->2 not): camera 0's LEDs within 3px of each camera's blobs, camera 1 94.7% (was 3.3%),
		 * camera 2 within 0.9 deg / 0.2cm of its fitted pose (was 72 deg / 12cm), camera 3 61.4% (was 0%). For
		 * camera 1's pure yaw F O^T F is O, which is why its rotation looked right used as stored.
		 */
		struct xrt_matrix_3x3 stored = __le_matrix_3x3_to_cpu(relation->orientation);
		struct xrt_vec3 translation = __levec3_to_cpu(relation->translation);
		struct xrt_matrix_3x3 orientation;
		math_matrix_3x3_transpose(&stored, &orientation);
		orientation.v[1] = -orientation.v[1];
		orientation.v[2] = -orientation.v[2];
		orientation.v[3] = -orientation.v[3];
		orientation.v[6] = -orientation.v[6];
		translation.y = -translation.y;
		translation.z = -translation.z;
		PSVR2_DEBUG(hmd, "camera relation %d: to %d from %d", i, relation->to_camera_id, relation->from_camera_id);
		math_matrix_4x4_isometry_from_rt(&orientation, &translation, &scratch);

		// write the inverse of the pose if pointing in the wrong direction.
		if (relation->from_camera_id > relation->to_camera_id) {
			math_matrix_4x4_inverse(&scratch, &camera_relative_poses[relation->from_camera_id]);
			parent_ids[relation->from_camera_id] = relation->to_camera_id;
		} else {
			memcpy(&camera_relative_poses[relation->to_camera_id], &scratch, sizeof(struct xrt_matrix_4x4));
			parent_ids[relation->to_camera_id] = relation->from_camera_id;
		}
	}

	for (int i = 1; i < 4; i++) {
		PSVR2_DEBUG(hmd, "camera %d parent %d", i, parent_ids[i]);
	}

	// Write final poses
	for (size_t i = 0; i < mosaic->num_cameras; i++) {
		struct xrt_matrix_4x4 result;
		memcpy(&result, &camera_relative_poses[i], sizeof(struct xrt_matrix_4x4));

		int parent_id = parent_ids[i];
		while (parent_id != -1) {
			// this does internal copies before multiplying, input and output can be the same safely
			math_matrix_4x4_multiply(&camera_relative_poses[parent_id], &result, &result);
			parent_id = parent_ids[parent_id];
		}
		math_pose_from_isometry(&result, &mosaic->cameras[i].pose_in_origin);
		PSVR2_DEBUG(hmd, "camera %zu pose position: (%f, %f, %f)", i,
		            mosaic->cameras[i].pose_in_origin.position.x, mosaic->cameras[i].pose_in_origin.position.y,
		            mosaic->cameras[i].pose_in_origin.position.z);
	}

	struct xrt_quat q_measured;
	if (debug_get_bool_option_psvr2_cam_align() && mosaic->num_cameras >= 1 &&
	    psvr2_cam0_mount_from_block(data, size, -15.0f, false, &q_measured)) {
		// E = measured * camera0^-1, applied to the whole rig (camera 0 sits at the origin, so it turns in place).
		struct xrt_quat c0 = mosaic->cameras[0].pose_in_origin.orientation;
		struct xrt_quat c0_inv = {-c0.x, -c0.y, -c0.z, c0.w};
		struct xrt_quat e;
		math_quat_rotate(&q_measured, &c0_inv, &e);
		math_quat_normalize(&e);
		for (size_t i = 0; i < mosaic->num_cameras; i++) {
			struct xrt_pose *p = &mosaic->cameras[i].pose_in_origin;
			math_quat_rotate(&e, &p->orientation, &p->orientation);
			math_quat_normalize(&p->orientation);
			math_quat_rotate_vec3(&e, &p->position, &p->position);
		}
		/*
		 * Where the rig is relative to the head pose origin: the chain puts camera 0 at the origin itself. Fitted on
		 * hardware (2026-11-19, 28 s with both controllers resting on a desk while the head turned 46 deg in yaw and 70
		 * in pitch): with camera 0 at (-2.9, -1.6, -11.3) cm in the head frame (left, down, forward, the bottom-left
		 * camera at the front of the visor) the resting controllers held still to 1.0-1.1 cm, from 4.1-4.3 cm (each
		 * half of the run alone: -3.4 -0.7 -10.9 and -3.1 -1.7 -11.1 cm). PSVR2_CAM_RIG_OFFSET "x y z" (cm) instead.
		 */
		float rx = -2.9f, ry = -1.6f, rz = -11.3f;
		const char *rig = debug_get_option_psvr2_cam_rig_offset();
		if (rig != NULL && sscanf(rig, "%f %f %f", &rx, &ry, &rz) != 3) {
			rx = -2.9f, ry = -1.6f, rz = -11.3f;
		}
		for (size_t i = 0; i < mosaic->num_cameras; i++) {
			mosaic->cameras[i].pose_in_origin.position.x += rx / 100.0f;
			mosaic->cameras[i].pose_in_origin.position.y += ry / 100.0f;
			mosaic->cameras[i].pose_in_origin.position.z += rz / 100.0f;
		}
		PSVR2_INFO(hmd, "Camera rig placed with camera 0 at (%.1f, %.1f, %.1f) cm from the head origin", rx, ry, rz);
		const float e_deg = 2.0f * acosf(fminf(1.0f, fabsf(e.w))) * 180.0f / (float)M_PI;
		for (size_t i = 0; i < mosaic->num_cameras; i++) {
			float vp = 0, vy = 0;
			psvr2_cam_mount_view_angles(&mosaic->cameras[i].pose_in_origin.orientation, &vp, &vy);
			PSVR2_INFO(hmd, "Camera %zu aligned to the measured mount (rig turned %.1f deg): looks %.1f deg %s, %.1f deg %s",
			           i, e_deg, fabsf(vp), vp < 0 ? "down" : "up", fabsf(vy), vy > 0 ? "left" : "right");
		}
	}

	if (mosaic->num_cameras >= 2) {
		psvr2_hmd_offer_hand_tracking_cameras(
		    hmd, (struct t_camera_calibration[2]){mosaic->cameras[0].calibration, mosaic->cameras[1].calibration},
		    (struct xrt_pose[2]){mosaic->cameras[0].pose_in_origin, mosaic->cameras[1].pose_in_origin});
		/*
		 * All four cameras for the UmeTrack 4-camera path (psvr2_hand_tracking_set_all_cameras). The mosaic order
		 * is bottom-left, bottom-right, top-left, top-right; hand tracking uses cameras [0..1] for Mercury and
		 * [0..3] for UmeTrack. Harmless when UmeTrack is off (it is stored, not used).
		 */
		struct t_camera_calibration cams_all[4] = {{0}};
		struct xrt_pose poses_all[4] = {{0}};
		const uint32_t n_all = mosaic->num_cameras < 4 ? mosaic->num_cameras : 4;
		for (uint32_t i = 0; i < n_all; i++) {
			cams_all[i] = mosaic->cameras[i].calibration;
			poses_all[i] = mosaic->cameras[i].pose_in_origin;
		}
		/*
		 * Which way the headset's straightened bottom pictures look (psvr2_small_pair.h): the block's rotation turns
		 * camera 0 there, so it's found from camera 0's pose as it came out above.
		 */
		struct xrt_quat straight, m, m_inv;
		const struct xrt_vec3 x_axis = {1, 0, 0};
		math_quat_from_angle_vector(-PSVR2_SMALL_DOWN_DEG * (float)M_PI / 180.0f, &x_axis, &straight);
		if (psvr2_cam0_mount_from_block(data, size, -PSVR2_SMALL_DOWN_DEG, false, &m)) {
			math_quat_invert(&m, &m_inv);
			math_quat_rotate(&m_inv, &straight, &straight);
			math_quat_rotate(&poses_all[0].orientation, &straight, &straight);
		}
		psvr2_hmd_offer_all_hand_tracking_cameras(hmd, cams_all, poses_all, &straight);
	}

	// The LED tracker only with controllers (as before hand tracking needed the parse above).
	if (hmd->pssense_left == NULL && hmd->pssense_right == NULL) {
		return;
	}

	t_constellation_tracker_create(&hmd->xfctx, &constellation_tracker_params, &hmd->led_tracker);
	u_startup_mark("controllers: LED tracker created");

	// Controller poses are in the headset's SLAM space, so give them the same floor offset as the head.
	t_constellation_tracker_get_tracking_origin(hmd->led_tracker)->initial_offset =
	    hmd->base.tracking_origin->initial_offset;
	// Write blob sinks into the blobwatch
	for (size_t i = 0; i < mosaic->num_cameras; i++) {
		hmd->blob_sinks[i] = mosaic->cameras[i].blob_sink;
		// u_sink_blob_visualizer_create(&hmd->xfctx, hmd->blob_sinks[i], &hmd->debug_sinks[i], 600, 600,
		//                               &hmd->blob_sinks[i]);
	}


	struct t_camera_model_params camera_models[PSVR2_MOSAIC_COUNT] = {0};
	for (size_t i = 0; i < mosaic->num_cameras; i++) {
		// Same model the tracker builds from this calibration; the LD x bias is applied to the blobs.
		t_camera_model_params_from_t_camera_calibration(&mosaic->cameras[i].calibration, &camera_models[i]);
	}

	psvr2_blobwatch_create(
	    &hmd->xfctx,
	    (struct t_blob_sink *[]){hmd->blob_sinks[0], hmd->blob_sinks[1], hmd->blob_sinks[2], hmd->blob_sinks[3]},
	    camera_models, &hmd->blobwatch);

#if !defined(XRT_OS_OSX) || defined(XRT_BUILD_DRIVER_PSSENSE) // a macOS build without PS Sense: the pointers stay NULL
	if (hmd->pssense_left) {
		pssense_add_to_constellation_tracker(hmd->pssense_left, hmd->led_tracker);
	}
	if (hmd->pssense_right) {
		pssense_add_to_constellation_tracker(hmd->pssense_right, hmd->led_tracker);
	}
#endif
}

bool
psvr2_hmd_add_late_controller(struct xrt_device *hmd_xdev, struct xrt_device *pssense_xdev, bool left)
{
	struct psvr2_hmd *hmd = (struct psvr2_hmd *)hmd_xdev;
	// Under calib_lock, as the USB thread creates the LED tracker (and adds pssense_left/right) under it.
	os_mutex_lock(&hmd->calib_lock);
	struct xrt_device **slot = left ? &hmd->pssense_left : &hmd->pssense_right;
	if (*slot != NULL) {
		os_mutex_unlock(&hmd->calib_lock);
		return false;
	}
	*slot = pssense_xdev;
	if (hmd->led_tracker != NULL) {
		// The tracker takes devices while running (its device lock).
#if !defined(XRT_OS_OSX) || defined(XRT_BUILD_DRIVER_PSSENSE) // see the block above
		pssense_add_to_constellation_tracker(pssense_xdev, hmd->led_tracker);
		PSVR2_INFO(hmd, "Late %s Sense controller added to the running LED tracker", left ? "left" : "right");
#endif
	} else if (hmd->calib_block != NULL) {
		PSVR2_INFO(hmd, "Late %s Sense controller: creating the LED tracker from the calibration block",
		           left ? "left" : "right");
		psvr2_parse_gen_calibration_block(hmd, hmd->calib_block, hmd->calib_block_size);
	}
	os_mutex_unlock(&hmd->calib_lock);
	return true;
}
