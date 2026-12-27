// Copyright (c) Meta Platforms, Inc. and affiliates.
// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: CC-BY-NC-4.0
// Ported from UmeTrack (https://github.com/facebookresearch/UmeTrack), changed: for non-commercial use, see models/umetrack/NOTICE.
/*!
 * @file
 * @brief  UmeTrack backend core geometry — pure math, no Monado/ONNX dependency.
 *
 * A faithful C++ port of the UmeTrack pipeline's geometry that the staged ONNX graphs do
 * NOT cover, taken verbatim from the code path verify_numerics.py proved equal to PyTorch
 * (end to end, 0.0007 mm on 300 synthetic hands):
 *
 *   - the pinhole camera model and its world/eye/window transforms   (lib/common/camera.py)
 *   - the affine helpers and the look-at crop-camera construction    (lib/common/affine.py,
 *                                                                     lib/common/crop.py)
 *   - the view->crop bilinear warp                                    (lib/tracker/tracker.py _warp_image)
 *   - the SVD Procrustes wrist decode, R = V W U^T with V = Vh^T      (verify_numerics.py np_procrustes)
 *   - the 21 UmeTrack landmarks -> 26 XRT joint mapping               (verified XR2MP, hg_joint_map.hpp)
 *
 * Everything here is deterministic and side-effect free, so it is unit-testable on its own
 * against the Python references (see psvr2_ht_ut_core_test). The neural chain that consumes
 * these lives in psvr2_ht_umetrack.cpp.
 *
 * Conventions (pinned by the investigation, do not change without re-verifying):
 *   - World = the head frame, millimetres. Eye = OpenCV camera axes (x right, y down, z forward).
 *   - OpenXR camera axes (x right, y up, -z forward) relate to OpenCV by F = diag(1,-1,-1).
 *   - Matrices are row-major; a rigid/affine 4x4 has bottom row [0,0,0,1].
 *   - UmeTrack landmark order (lib/common/hand.py LANDMARK): 0-4 fingertips (thumb,index,middle,
 *     ring,pinky), 5 wrist, 6-7 thumb intermediate/distal frames, 8-19 finger proximal/intermediate/
 *     distal frames (index,middle,ring,pinky), 20 palm center.
 * @ingroup drv_psvr2
 */

#pragma once

#include <cstdint>

namespace psvr2_ut {

//! A 3D point/vector.
struct Vec3
{
	float x, y, z;
};

//! A row-major 3x3 matrix.
struct Mat3
{
	float m[9];
};

//! A row-major 4x4 matrix. Rigid/affine uses have bottom row [0,0,0,1].
struct Mat4
{
	float m[16];
};

//! A pinhole camera (NoDistortion). camera_to_world maps eye -> world (world in mm).
struct Camera
{
	int width = 0;
	int height = 0;
	float fx = 0, fy = 0; //!< focal lengths in pixels
	float cx = 0, cy = 0; //!< principal point in pixels
	Mat4 c2w;             //!< camera_to_world_xf = [R|t; 0 1]
	//! A lens instead of the pinhole (f, c unused): eye space (x right, y down, z ahead) to pixels. False: not on the picture.
	bool (*project)(const void *lens, float x, float y, float z, float *u, float *v) = nullptr;
	const void *lens = nullptr;
};

// ------------------------------------------------------------------ 4x4 / 3x3 basics

Mat4 mat4_identity();
//! a @ b (apply b then a).
Mat4 mat4_mul(const Mat4 &a, const Mat4 &b);
//! a @ [p;1], returns the xyz (rotation + translation).
Vec3 mat4_xform_point(const Mat4 &a, Vec3 p);
//! a @ [p;0], returns the xyz (rotation only — the translation is dropped).
Vec3 mat4_xform_dir(const Mat4 &a, Vec3 p);
//! Exact inverse of an affine 4x4 whose bottom row is [0,0,0,1] (closed form, adj/det).
//! Port of inv_decomp.affine_inv4 — no approximation.
Mat4 mat4_inv_affine(const Mat4 &a);

// ------------------------------------------------------------------ camera model

//! world -> eye: R^T (v - t).  (camera.py world_to_eye)
Vec3 cam_world_to_eye(const Camera &c, Vec3 v);
//! eye -> world: R v + t.  (camera.py eye_to_world)
Vec3 cam_eye_to_world(const Camera &c, Vec3 v);
//! eye -> window (pixel). Returns false when the point is behind the camera (z <= 0).
//! p = (x/z, y/z); window = p * f + c.  (camera.py eye_to_window / PerspectiveProjection.project)
bool cam_eye_to_window(const Camera &c, Vec3 eye, float &u, float &v);
//! window -> eye: a UNIT-LENGTH ray. q = (w - c)/f; normalize([q.x, q.y, 1]).
//! (camera.py window_to_eye / PerspectiveProjection.unproject — note the renormalization)
Vec3 cam_window_to_eye(const Camera &c, float u, float v);
//! The 3x3 intrinsics K (row-major), as fed to the model's "intrinsics" input.
//! (PinholePlaneCameraModel.uv_to_window_matrix)
Mat3 cam_intrinsics_k(const Camera &c);

// ------------------------------------------------------------------ affine helpers

//! Rotation mapping unit(a) onto unit(b) (Rodrigues via cross/dot).  (affine.py from_two_vectors)
Mat3 ut_from_two_vectors(Vec3 a, Vec3 b);
//! The crop camera's world_to_eye: same position as @p world_to_eye, rotated to look at
//! @p center, then rotated about its local z by @p angle_deg.  (affine.py make_look_at_matrix)
Mat4 ut_make_look_at(const Mat4 &world_to_eye, Vec3 center, float angle_deg);

// ------------------------------------------------------------------ crop generation

//! Result of crop-camera generation.
struct CropCam
{
	Camera cam; //!< the crop camera (world in mm, same units as the input points)
	bool ok = false; //!< false on a degenerate input (points behind the camera, focal < min)
};

/*!
 * Build the crop camera that makes every point in @p pts (world, mm) project inside the
 * new_w x new_h image. Port of crop.py gen_crop_parameters_from_points +
 * gen_intrinsics_from_bounding_pts:
 *   - center = (min+max)/2 of the points; look-at it from the original camera's position;
 *   - if @p mirror_x, the crop's x axis is flipped (right-hand crops are mirrored);
 *   - focal = focal_multiplier * ((dim-1)/2) / max|ndc| over the points in the new eye space;
 *   - principal point = ((new_w-1)/2, (new_h-1)/2).
 * @p n_pts is the number of points (UmeTrack uses 21 landmarks; the tracker's 63-point variant
 * concatenates neutral/open-hand skins — same function, more points).
 */
CropCam gen_crop_parameters(const Camera &orig, const Vec3 *pts, int n_pts, int new_w, int new_h,
                            bool mirror_x, float angle_deg, float focal_multiplier);

// ------------------------------------------------------------------ warp

/*!
 * Resample the source view into the crop camera's image (bilinear), the way the tracker's
 * _warp_image does: for each destination (crop) pixel, unproject to a unit ray, take it to the
 * world, into the source view's eye, project to the source window, and bilinear-sample.
 * Source pixels behind the camera (eye z < 0) or outside the source image become 0.0 (the
 * depth check + cv2.remap's constant-0 border). Output is float [0,1] (the caller divides the
 * uint8 source by 255 before, or pass pre-scaled). @p dst_img must hold new_w*new_h floats.
 *
 * This matches cv2.remap(INTER_LINEAR) for in-bounds samples; the offline test pins the
 * border behaviour against the Python reference.
 */
void warp_view_to_crop(const Camera &src, const uint8_t *src_img, int src_w, int src_h, int src_stride,
                       const Camera &dst, float *dst_img, int dst_w, int dst_h);

/*!
 * Spreads the brightnesses of a cut-out of @p n pixels (0 .. 1, 0 outside the picture) evenly from dark to light, at most 3 times as
 * steep as they were (a histogram equalisation with a limit).
 *
 * A hand low in front of an ordinary room has 15 to 30 of 255 in the headset's pictures, and UmeTrack makes a dark hand out too small and
 * too far away. Until 2026-12-26 one factor brightened the whole cut-out by its middle brightness. With a bright screen behind the hand
 * that did nothing for it: the hand stayed a dark shape, and coming nearer it was lost in a quarter of the pictures.
 */
void even_contrast(float *img, int n);

//! What UmeTrack gets of a hand: camera @p dst's cut-out of @p src 's picture, its contrast evened out.
void cut_out_hand(const Camera &src, const uint8_t *src_img, int src_stride, const Camera &dst, float *dst_img);

// ------------------------------------------------------------------ Procrustes / Kabsch

/*!
 * Rigid-align @p from (7x3) onto @p to (7x3): the 4x4 [R|t] with
 *   H = from_c^T @ to_c;  H = U S Vh;  V = Vh^T;  R = V diag(1,1,det(V U^T)) U^T;
 *   t = to_mean - R from_mean.
 * Port of verify_numerics.np_procrustes (the convention pinned empirically against torch's
 * procrustes_align: R = V W U^T with V = Vh^T, NOT Vh W U^T). Uses float64 internally like the
 * reference. Returns identity-only translation if the input is degenerate.
 */
Mat4 procrustes_kabsch(const float from[21], const float to[21]);

/*!
 * What the tracker frames a hand's crop around (perspective_crop.py _get_crop_points_from_hand_pose): its 21 landmarks and
 * those of the open and the relaxed hand at the same wrist, so a closed hand isn't magnified more than an open one: the
 * network was trained on that. @p open_hand and @p relaxed_hand are in the (left) wrist's frame, @p scale their size. The
 * wrist is where the open hand's palm (wrist, four knuckles, palm centre) fits @p lm best. @p out: 63 points.
 */
void crop_points(const float lm[21][3], const float open_hand[63], const float relaxed_hand[63], float scale, bool is_right,
                 Vec3 out[63]);

// ------------------------------------------------------------------ 21 landmarks -> 26 XRT joints

/*!
 * Map 21 UmeTrack landmarks (any consistent frame, mm) to the 26 XRT hand-joint POSITIONS.
 * The 21 observed joints come from the verified XR2MP correspondence; the five UmeTrack does not
 * observe (PALM, and the four finger METACARPALS) are geometric estimates:
 *   - PALM(0)            <- UmeTrack palm-center landmark (20)
 *   - finger metacarpals <- lerp(wrist, that finger's proximal joint, ~0.4)
 * Orientations are not produced here (the driver fills them; positions drive the hand model's
 * bone directions). @p out is 26 x 3.
 */
void landmarks_to_xrt26(const float lm[21][3], float out[26][3]);

//! The XRT hand-joint indices this mapping fills geometrically (not observed by UmeTrack).
extern const int k_ut_unobserved_joints[5];

//! UmeTrack landmark -> XRT hand-joint index, for the 21 observed joints (landmarks_to_xrt26's
//! table). Used to seed UmeTrack from another tracker's joints (pick joint k_ut_lm_to_xr[i] for
//! UmeTrack landmark i).
extern const int k_ut_lm_to_xr[21];

/*!
 * How far a followed hand is, from two cameras' pictures alone: points all over its skin, laid around the tracked joints, are looked
 * up in both pictures with the hand a little nearer or farther, and where the two are most alike is the distance. Returns the true
 * distance over the tracked one, both from distance_from(), 0 when the pictures don't tell (many distances fit alike, or none does).
 *
 * The network's distance is up to 5 % off, differently for each pose of the hand and the same every time (2026-12-23), and goes with
 * the hand size it's given. With true hands put in, 13 recordings of 7 people from UmeTrack's test set: 0.974 to 1.014.
 */
float
picture_distance(const Camera &ca, const uint8_t *img_a, int stride_a, const Camera &cb, const uint8_t *img_b, int stride_b, const float lm[21][3]);

//! Where picture_distance() measures from: the middle between the cameras.
Vec3
distance_from(const Camera &a, const Camera &b);

/*!
 * What a followed hand's distance is corrected by, from the readings of picture_distance(). A reading is about 2 % off by itself, which
 * would shake the hand; what the network is off by goes with the pose. So a hand that's still takes the readings in slowly, and one
 * that moves quickly. A hand lost for less than half a second goes on where it was: starting over with one reading made it jump.
 */
class DistanceFix
{
public:
	//! After each result, its joints' @p middle as the network has it (mm) and the reading (0: none). Returns the factor.
	float
	next(int64_t now, Vec3 middle, float reading);

private:
	static constexpr int k_places = 5;
	float m_by = 1.0f;
	int m_read = 0, m_n = 0;
	int64_t m_ns = 0, m_at_ns[k_places] = {0};
	Vec3 m_at[k_places] = {};
};

} // namespace psvr2_ut
