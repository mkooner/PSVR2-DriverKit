// Copyright (c) Meta Platforms, Inc. and affiliates.
// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: CC-BY-NC-4.0
// Ported from UmeTrack (https://github.com/facebookresearch/UmeTrack), changed: for non-commercial use, see models/umetrack/NOTICE.
/*!
 * @file
 * @brief  UmeTrack backend core geometry — implementation (see psvr2_ht_ut_core.hpp).
 * @ingroup drv_psvr2
 */

#include "psvr2_ht_ut_core.hpp"
#include "psvr2_ht_umetrack.h"

#include "tracking/t_hand_tracking.h"
#include "hand/mercury/hg_gesture_geometry.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace psvr2_ut {

// ------------------------------------------------------------------ 4x4 / 3x3 basics

Mat4
mat4_identity()
{
	Mat4 a = {};
	a.m[0] = a.m[5] = a.m[10] = a.m[15] = 1.0f;
	return a;
}

Mat4
mat4_mul(const Mat4 &a, const Mat4 &b)
{
	Mat4 r = {};
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			float s = 0;
			for (int k = 0; k < 4; k++) {
				s += a.m[i * 4 + k] * b.m[k * 4 + j];
			}
			r.m[i * 4 + j] = s;
		}
	}
	return r;
}

Vec3
mat4_xform_point(const Mat4 &a, Vec3 p)
{
	return {a.m[0] * p.x + a.m[1] * p.y + a.m[2] * p.z + a.m[3],
	        a.m[4] * p.x + a.m[5] * p.y + a.m[6] * p.z + a.m[7],
	        a.m[8] * p.x + a.m[9] * p.y + a.m[10] * p.z + a.m[11]};
}

Vec3
mat4_xform_dir(const Mat4 &a, Vec3 p)
{
	return {a.m[0] * p.x + a.m[1] * p.y + a.m[2] * p.z,
	        a.m[4] * p.x + a.m[5] * p.y + a.m[6] * p.z,
	        a.m[8] * p.x + a.m[9] * p.y + a.m[10] * p.z};
}

Mat4
mat4_inv_affine(const Mat4 &a)
{
	// Exact inverse of [[A, b], [0, 0, 0, 1]]: [[A^-1, -A^-1 b], [0, 0, 0, 1]].
	// Port of inv_decomp.affine_inv4 (closed form adj/det, no approximation).
	const float *m = a.m;
	const double a00 = m[0], a01 = m[1], a02 = m[2];
	const double a10 = m[4], a11 = m[5], a12 = m[6];
	const double a20 = m[8], a21 = m[9], a22 = m[10];
	const double b0 = m[3], b1 = m[7], b2 = m[11];

	const double c00 = a11 * a22 - a12 * a21;
	const double c01 = a12 * a20 - a10 * a22;
	const double c02 = a10 * a21 - a11 * a20;
	const double c10 = a02 * a21 - a01 * a22;
	const double c11 = a00 * a22 - a02 * a20;
	const double c12 = a01 * a20 - a00 * a21;
	const double c20 = a01 * a12 - a02 * a11;
	const double c21 = a02 * a10 - a00 * a12;
	const double c22 = a00 * a11 - a01 * a10;

	const double det = a00 * c00 + a01 * c01 + a02 * c02;
	const double id = 1.0 / det;

	const double i00 = c00 * id, i01 = c10 * id, i02 = c20 * id;
	const double i10 = c01 * id, i11 = c11 * id, i12 = c21 * id;
	const double i20 = c02 * id, i21 = c12 * id, i22 = c22 * id;

	const double t0 = -(i00 * b0 + i01 * b1 + i02 * b2);
	const double t1 = -(i10 * b0 + i11 * b1 + i12 * b2);
	const double t2 = -(i20 * b0 + i21 * b1 + i22 * b2);

	Mat4 r = {};
	r.m[0] = i00; r.m[1] = i01; r.m[2] = i02; r.m[3] = t0;
	r.m[4] = i10; r.m[5] = i11; r.m[6] = i12; r.m[7] = t1;
	r.m[8] = i20; r.m[9] = i21; r.m[10] = i22; r.m[11] = t2;
	r.m[15] = 1.0f;
	return r;
}

// ------------------------------------------------------------------ camera model

Vec3
cam_world_to_eye(const Camera &c, Vec3 v)
{
	// R^T (v - t): the rotation part of c2w transposed, applied to (v - t).
	const float *m = c.c2w.m;
	const float dx = v.x - m[3], dy = v.y - m[7], dz = v.z - m[11];
	return {m[0] * dx + m[4] * dy + m[8] * dz,
	        m[1] * dx + m[5] * dy + m[9] * dz,
	        m[2] * dx + m[6] * dy + m[10] * dz};
}

Vec3
cam_eye_to_world(const Camera &c, Vec3 v)
{
	return mat4_xform_point(c.c2w, v);
}

bool
cam_eye_to_window(const Camera &c, Vec3 eye, float &u, float &v)
{
	if (c.project != nullptr) {
		return c.project(c.lens, eye.x, eye.y, eye.z, &u, &v);
	}
	if (eye.z <= 0.0f) {
		return false;
	}
	u = c.fx * (eye.x / eye.z) + c.cx;
	v = c.fy * (eye.y / eye.z) + c.cy;
	return true;
}

Vec3
cam_window_to_eye(const Camera &c, float u, float v)
{
	// q = (w - c)/f; unproject normalizes [qx, qy, 1] to unit length.
	float qx = (u - c.cx) / c.fx;
	float qy = (v - c.cy) / c.fy;
	float iz = 1.0f / sqrtf(qx * qx + qy * qy + 1.0f);
	return {qx * iz, qy * iz, iz};
}

Mat3
cam_intrinsics_k(const Camera &c)
{
	Mat3 k = {};
	k.m[0] = c.fx;
	k.m[4] = c.fy;
	k.m[2] = c.cx;
	k.m[5] = c.cy;
	k.m[8] = 1.0f;
	return k;
}

// ------------------------------------------------------------------ affine helpers

static Vec3
vec_normalize(Vec3 v)
{
	const float n = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
	if (n <= 0) {
		return {0, 0, 0};
	}
	return {v.x / n, v.y / n, v.z / n};
}

Mat3
ut_from_two_vectors(Vec3 a, Vec3 b)
{
	a = vec_normalize(a);
	b = vec_normalize(b);
	// v = cross(a, b); s = |v|; c = dot(a, b); rot = I + [v]_x + [v]_x^2 (1-c)/max(s^2, eps).
	const Vec3 v = {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
	const float s = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
	const float c = a.x * b.x + a.y * b.y + a.z * b.z;
	// skew(v)
	const float vx = v.x, vy = v.y, vz = v.z;
	const float sk[9] = {0, -vz, vy, vz, 0, -vx, -vy, vx, 0};
	// skew^2
	float sk2[9];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			sk2[i * 3 + j] = sk[i * 3 + 0] * sk[0 * 3 + j] + sk[i * 3 + 1] * sk[1 * 3 + j] +
			                 sk[i * 3 + 2] * sk[2 * 3 + j];
		}
	}
	const float f = (1.0f - c) / fmaxf(s * s, 1e-15f);
	Mat3 r = {};
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			float ident = (i == j) ? 1.0f : 0.0f;
			r.m[i * 3 + j] = ident + sk[i * 3 + j] + sk2[i * 3 + j] * f;
		}
	}
	return r;
}

Mat4
ut_make_look_at(const Mat4 &world_to_eye, Vec3 center, float angle_deg)
{
	// center_local = world_to_eye @ center (R @ center + t).
	const Vec3 center_local = mat4_xform_point(world_to_eye, center);
	const Vec3 z_dir = vec_normalize(center_local);
	// delta_r_local: rotation from +z (the camera's forward) to z_dir, in the camera's local frame.
	const Mat3 delta = ut_from_two_vectors({0, 0, 1}, z_dir);

	const Mat4 eye_to_world = mat4_inv_affine(world_to_eye);
	// new_eye_to_world rotation = eye_to_world.rot @ delta.
	Mat4 new_e2w = eye_to_world;
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			float s = 0;
			for (int k = 0; k < 3; k++) {
				s += eye_to_world.m[i * 4 + k] * delta.m[k * 3 + j];
			}
			new_e2w.m[i * 4 + j] = s;
		}
	}
	// Local z rotation by angle_deg (camera_angle): rot = rot @ Rz(angle). The driver uses 0.
	if (angle_deg != 0.0f) {
		const float a = angle_deg * (float)M_PI / 180.0f;
		const float ca = cosf(a), sa = sinf(a);
		// Rz = [[ca, -sa, 0], [sa, ca, 0], [0, 0, 1]]
		for (int i = 0; i < 3; i++) {
			const float r0 = new_e2w.m[i * 4 + 0], r1 = new_e2w.m[i * 4 + 1];
			new_e2w.m[i * 4 + 0] = ca * r0 + sa * r1;
			new_e2w.m[i * 4 + 1] = -sa * r0 + ca * r1;
		}
	}
	return mat4_inv_affine(new_e2w);
}

// ------------------------------------------------------------------ crop generation

CropCam
gen_crop_parameters(const Camera &orig, const Vec3 *pts, int n_pts, int new_w, int new_h, bool mirror_x,
                    float angle_deg, float focal_multiplier)
{
	CropCam out;
	if (n_pts <= 0) {
		return out;
	}
	const Mat4 orig_w2e = mat4_inv_affine(orig.c2w);

	// Bounding-box centre of the points (world).
	float minx = pts[0].x, miny = pts[0].y, minz = pts[0].z;
	float maxx = pts[0].x, maxy = pts[0].y, maxz = pts[0].z;
	for (int i = 1; i < n_pts; i++) {
		minx = fminf(minx, pts[i].x);
		miny = fminf(miny, pts[i].y);
		minz = fminf(minz, pts[i].z);
		maxx = fmaxf(maxx, pts[i].x);
		maxy = fmaxf(maxy, pts[i].y);
		maxz = fmaxf(maxz, pts[i].z);
	}
	const Vec3 center = {(minx + maxx) * 0.5f, (miny + maxy) * 0.5f, (minz + maxz) * 0.5f};

	Mat4 new_w2e = ut_make_look_at(orig_w2e, center, angle_deg);
	if (mirror_x) {
		// mirrorx = diag(-1, 1, 1, 1); new_w2e = mirrorx @ new_w2e (flips the x axis).
		for (int j = 0; j < 4; j++) {
			new_w2e.m[j] = -new_w2e.m[j];
		}
	}

	// Intrinsics from the bounding points in the new eye space.
	const float cx = (new_w - 1) * 0.5f, cy = (new_h - 1) * 0.5f;
	float max_ndc = 0.0f;
	for (int i = 0; i < n_pts; i++) {
		const Vec3 pe = mat4_xform_point(new_w2e, pts[i]);
		if (pe.z < 0.0001f) {
			return out; // ok = false: a point is behind (or at) the crop camera.
		}
		max_ndc = fmaxf(max_ndc, fabsf(pe.x / pe.z));
		max_ndc = fmaxf(max_ndc, fabsf(pe.y / pe.z));
	}
	if (max_ndc <= 0.0f) {
		return out;
	}
	const float fx = focal_multiplier * cx / max_ndc;
	const float fy = focal_multiplier * cy / max_ndc;
	if (fx < 5.0f || fy < 5.0f) {
		return out; // ok = false: min_focal.
	}

	out.cam.width = new_w;
	out.cam.height = new_h;
	out.cam.fx = fx;
	out.cam.fy = fy;
	out.cam.cx = cx;
	out.cam.cy = cy;
	out.cam.c2w = mat4_inv_affine(new_w2e);
	out.ok = true;
	return out;
}

// ------------------------------------------------------------------ warp

static float
bilinear_uint8(const uint8_t *img, int w, int h, int stride, float u, float v)
{
	// Bilinear sample; taps outside the image contribute 0 (matches cv2.remap's constant-0
	// border for the depth-masked / out-of-view pixels the crop warp produces).
	const int ix = (int)floorf(u), iy = (int)floorf(v);
	const float fx = u - ix, fy = v - iy;
	auto tap = [&](int x, int y) -> float {
		if (x < 0 || x >= w || y < 0 || y >= h) {
			return 0.0f;
		}
		return img[y * stride + x];
	};
	const float top = tap(ix, iy) * (1 - fx) + tap(ix + 1, iy) * fx;
	const float bot = tap(ix, iy + 1) * (1 - fx) + tap(ix + 1, iy + 1) * fx;
	return top * (1 - fy) + bot * fy;
}

/*!
 * The same through a lens: its (slow) model at every 2nd pixel, straight lines between; a crop is a small, smooth part of
 * the picture. (Every 5th, as before, moved the joints by 0.4 mm.) A cell with a corner off the picture is done pixel by pixel.
 */
static void
warp_lens_to_crop(const Camera &src, const uint8_t *src_img, int src_w, int src_h, int src_stride, const Camera &dst,
                  float *dst_img, int dst_w, int dst_h)
{
	struct At
	{
		float u, v;
		bool on;
	};
	const auto at = [&](float x, float y) {
		const Vec3 e = cam_world_to_eye(src, cam_eye_to_world(dst, cam_window_to_eye(dst, x, y)));
		At a = {0, 0, false};
		a.on = src.project(src.lens, e.x, e.y, e.z, &a.u, &a.v);
		return a;
	};
	const auto pixel = [&](const At &a) {
		return a.on ? roundf(bilinear_uint8(src_img, src_w, src_h, src_stride, a.u, a.v)) / 255.0f : 0.0f;
	};
	constexpr int step = 2;
	for (int y0 = 0; y0 < dst_h; y0 += step) {
		At c00 = at(0, (float)y0), c01 = at(0, (float)(y0 + step));
		for (int x0 = 0; x0 < dst_w; x0 += step) {
			const At c10 = at((float)(x0 + step), (float)y0), c11 = at((float)(x0 + step), (float)(y0 + step));
			const bool whole = c00.on && c01.on && c10.on && c11.on;
			for (int y = y0; y < y0 + step && y < dst_h; y++) {
				for (int x = x0; x < x0 + step && x < dst_w; x++) {
					At a;
					if (whole) {
						const float fx = (float)(x - x0) / step, fy = (float)(y - y0) / step;
						a.u = (c00.u * (1 - fx) + c10.u * fx) * (1 - fy) + (c01.u * (1 - fx) + c11.u * fx) * fy;
						a.v = (c00.v * (1 - fx) + c10.v * fx) * (1 - fy) + (c01.v * (1 - fx) + c11.v * fx) * fy;
						a.on = true;
					} else {
						a = at((float)x, (float)y);
					}
					dst_img[y * dst_w + x] = pixel(a);
				}
			}
			c00 = c10;
			c01 = c11;
		}
	}
}

void
warp_view_to_crop(const Camera &src, const uint8_t *src_img, int src_w, int src_h, int src_stride,
                  const Camera &dst, float *dst_img, int dst_w, int dst_h)
{
	if (src.project != nullptr) {
		warp_lens_to_crop(src, src_img, src_w, src_h, src_stride, dst, dst_img, dst_w, dst_h);
		return;
	}
	// Both cameras are in one place (a cut-out's camera is the picture's, turned), so one matrix takes a pixel of the one to the other's.
	float m[9];
	for (int r = 0; r < 3; r++) {
		float k[3]; // the source's axes from the cut-out's
		for (int c = 0; c < 3; c++) {
			k[c] = src.c2w.m[r] * dst.c2w.m[c] + src.c2w.m[4 + r] * dst.c2w.m[4 + c] + src.c2w.m[8 + r] * dst.c2w.m[8 + c];
		}
		m[r * 3 + 0] = k[0] / dst.fx;
		m[r * 3 + 1] = k[1] / dst.fy;
		m[r * 3 + 2] = k[2] - k[0] * dst.cx / dst.fx - k[1] * dst.cy / dst.fy;
	}
	for (int y = 0; y < dst_h; y++) {
		for (int x = 0; x < dst_w; x++) {
			const float ex = m[0] * x + m[1] * y + m[2], ey = m[3] * x + m[4] * y + m[5], ez = m[6] * x + m[7] * y + m[8];
			float val = 0.0f; // behind it (the Python sets these to -1 -> remap border 0)
			if (ez > 0.0f) {
				const float u = src.fx * (ex / ez) + src.cx, v = src.fy * (ey / ez) + src.cy;
				// Round to uint8 like cv2.remap(INTER_LINEAR) on a uint8 image, then to [0,1].
				val = u > -2.0f && v > -2.0f && u < src_w + 1.0f && v < src_h + 1.0f ? bilinear_uint8(src_img, src_w, src_h, src_stride, u, v) : 0.0f;
			}
			dst_img[y * dst_w + x] = roundf(val) / 255.0f;
		}
	}
}

void
even_contrast(float *img, int n)
{
	int count[256] = {0}, all = 0;
	for (int i = 0; i < n; i++) {
		const int v = (int)(img[i] * 255.0f + 0.5f);
		if (v > 0) { // not what's outside the picture
			count[v < 255 ? v : 255]++;
			all++;
		}
	}
	if (all == 0) {
		return;
	}
	// How much of the picture is as dark as each brightness or darker; what's above the cap is shared out over all of them.
	const float cap = 3.0f * all / 256.0f;
	float over = 0.0f, sum = 0.0f, to[256];
	for (int v = 1; v < 256; v++) {
		over += fmaxf(count[v] - cap, 0.0f);
	}
	for (int v = 0; v < 256; v++) {
		sum += (v > 0 ? fminf((float)count[v], cap) : 0.0f) + over / 256.0f;
		to[v] = sum / all;
	}
	for (int i = 0; i < n; i++) {
		if (img[i] > 0.0f) {
			const int v = (int)(img[i] * 255.0f + 0.5f);
			img[i] = fminf(to[v < 255 ? v : 255], 1.0f);
		}
	}
}

/*!
 * The view's part for a cut-out, each pixel the mean of what it covers: 3 x 3 points. A cut-out is 2 to 5 times coarser than the
 * picture: with one point for each pixel, as the reference does it, most of the picture was skipped, and the least shift gave the
 * network another one. As the cut-out follows the last result, a hand shook even in a picture that stood still (2026-12-27: with this a
 * sixth less at the palm, four parts of a recording). Where a point is in the picture is worked out for every 2nd pixel's corner,
 * straight lines between.
 */
static void
warp_mean(const Camera &src, const uint8_t *img, int stride, const Camera &dst, float *out)
{
	struct At
	{
		float u, v;
		bool on;
	};
	constexpr int n = 3, cell = 2, across = n * cell;
	const auto at = [&](float x, float y) {
		At a = {0, 0, false};
		a.on = cam_eye_to_window(src, cam_world_to_eye(src, cam_eye_to_world(dst, cam_window_to_eye(dst, x, y))), a.u, a.v);
		return a;
	};
	const float right = (float)(src.width - 1), low = (float)(src.height - 1);
	const auto inside = [&](const At &a) { return a.on && a.u >= 0.0f && a.v >= 0.0f && a.u < right && a.v < low; };
	std::vector<At> above(dst.width / cell + 2), below(dst.width / cell + 2);
	const int cells = (dst.width + cell - 1) / cell;
	for (int i = 0; i <= cells; i++) {
		below[i] = at((float)(i * cell) - 0.5f, -0.5f);
	}
	for (int y0 = 0; y0 < dst.height; y0 += cell) {
		std::swap(above, below);
		for (int i = 0; i <= cells; i++) {
			below[i] = at((float)(i * cell) - 0.5f, (float)(y0 + cell) - 0.5f);
		}
		for (int i = 0; i < cells; i++) {
			const At &a = above[i], &b = above[i + 1], &c = below[i], &d = below[i + 1];
			const bool whole = inside(a) && inside(b) && inside(c) && inside(d);
			float sum[cell][cell] = {};
			for (int k = 0; k < across; k++) {
				const float t = (k + 0.5f) / across;
				const float lu = a.u + (c.u - a.u) * t, lv = a.v + (c.v - a.v) * t;
				const float su = (b.u + (d.u - b.u) * t - lu) / across, sv = (b.v + (d.v - b.v) * t - lv) / across;
				for (int j = 0; j < across; j++) {
					float &to = sum[k / n][j / n];
					if (whole) {
						const float u = lu + su * (j + 0.5f), v = lv + sv * (j + 0.5f);
						const int iu = (int)u, iv = (int)v;
						const float fu = u - iu, fv = v - iv;
						const uint8_t *p = img + (size_t)iv * stride + iu, *q = p + stride;
						const float top = p[0] + (p[1] - p[0]) * fu, bot = q[0] + (q[1] - q[0]) * fu;
						to += top + (bot - top) * fv;
						continue;
					}
					// At the picture's edge each point by itself; nothing beyond it.
					const At one = at(i * cell - 0.5f + (j + 0.5f) / n, y0 - 0.5f + (k + 0.5f) / n);
					if (one.on && one.u > -2.0f && one.v > -2.0f && one.u < src.width + 1.0f && one.v < src.height + 1.0f) {
						to += bilinear_uint8(img, src.width, src.height, stride, one.u, one.v);
					}
				}
			}
			for (int y = 0; y < cell && y0 + y < dst.height; y++) {
				for (int x = 0; x < cell && i * cell + x < dst.width; x++) {
					out[(y0 + y) * dst.width + i * cell + x] = sum[y][x] / (n * n * 255.0f);
				}
			}
		}
	}
}

void
cut_out_hand(const Camera &src, const uint8_t *src_img, int src_stride, const Camera &dst, float *dst_img)
{
	warp_mean(src, src_img, src_stride, dst, dst_img);
	even_contrast(dst_img, dst.width * dst.height);
}

// ------------------------------------------------------------------ Procrustes / Kabsch

namespace {

//! Cyclic-Jacobi eigen decomposition of a symmetric 3x3 (double precision).
//! On output @p evals are the eigenvalues (unsorted) and @p evec columns are the unit eigenvectors.
void
jacobi3(double A[3][3], double evals[3], double evec[3][3])
{
	double W[3][3];
	memcpy(W, A, sizeof(W));
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			evec[i][j] = (i == j) ? 1.0 : 0.0;
		}
	}
	for (int sweep = 0; sweep < 64; sweep++) {
		// Largest off-diagonal magnitude.
		int p = 0, q = 1;
		double maxoff = fabs(W[0][1]);
		if (fabs(W[0][2]) > maxoff) {
			p = 0;
			q = 2;
			maxoff = fabs(W[0][2]);
		}
		if (fabs(W[1][2]) > maxoff) {
			p = 1;
			q = 2;
			maxoff = fabs(W[1][2]);
		}
		if (maxoff < 1e-15) {
			break;
		}
		const double app = W[p][p], aqq = W[q][q], apq = W[p][q];
		const double tau = (aqq - app) / (2.0 * apq);
		const double tt = (tau >= 0 ? 1.0 : -1.0) / (fabs(tau) + sqrt(tau * tau + 1.0));
		const double cc = 1.0 / sqrt(tt * tt + 1.0);
		const double ss = tt * cc;

		for (int r = 0; r < 3; r++) {
			if (r != p && r != q) {
				const double wrp = W[r][p], wrq = W[r][q];
				W[r][p] = W[p][r] = cc * wrp - ss * wrq;
				W[r][q] = W[q][r] = ss * wrp + cc * wrq;
			}
		}
		const double wpp = cc * cc * app - 2 * ss * cc * apq + ss * ss * aqq;
		const double wqq = ss * ss * app + 2 * ss * cc * apq + cc * cc * aqq;
		W[p][p] = wpp;
		W[q][q] = wqq;
		// The rotation angle (tau/t/c/s above) is chosen so J^T W J zeroes the (p,q) element
		// exactly; set it rather than recomputing it (a recomputation had a sign error and kept
		// the off-diagonal alive, so the sweep never converged).
		W[p][q] = W[q][p] = 0.0;

		for (int r = 0; r < 3; r++) {
			const double vp = evec[r][p], vq = evec[r][q];
			evec[r][p] = cc * vp - ss * vq;
			evec[r][q] = ss * vp + cc * vq;
		}
	}
	for (int i = 0; i < 3; i++) {
		evals[i] = W[i][i];
	}
}

double
det3(const double m[3][3])
{
	return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
	       m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
	       m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

} // namespace

Mat4
procrustes_kabsch(const float from[21], const float to[21])
{
	// Means.
	double fm[3] = {0, 0, 0}, tm[3] = {0, 0, 0};
	for (int i = 0; i < 7; i++) {
		fm[0] += from[i * 3 + 0];
		fm[1] += from[i * 3 + 1];
		fm[2] += from[i * 3 + 2];
		tm[0] += to[i * 3 + 0];
		tm[1] += to[i * 3 + 1];
		tm[2] += to[i * 3 + 2];
	}
	fm[0] /= 7;
	fm[1] /= 7;
	fm[2] /= 7;
	tm[0] /= 7;
	tm[1] /= 7;
	tm[2] /= 7;

	// H = from_c^T @ to_c (3x3), centered.
	double H[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
	for (int i = 0; i < 7; i++) {
		const double fc[3] = {from[i * 3 + 0] - fm[0], from[i * 3 + 1] - fm[1], from[i * 3 + 2] - fm[2]};
		const double tc[3] = {to[i * 3 + 0] - tm[0], to[i * 3 + 1] - tm[1], to[i * 3 + 2] - tm[2]};
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) {
				H[a][b] += fc[a] * tc[b];
			}
		}
	}

	// V from the eigendecomposition of H^T H (right singular vectors), sorted by sigma desc.
	double HtH[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
	for (int a = 0; a < 3; a++) {
		for (int b = 0; b < 3; b++) {
			for (int k = 0; k < 3; k++) {
				HtH[a][b] += H[k][a] * H[k][b];
			}
		}
	}
	double evals[3];
	double V[3][3]; // V[row][col]; column `col` is an eigenvector.
	jacobi3(HtH, evals, V);

	// Sort columns by eigenvalue descending (match numpy/LAPACK singular-value order).
	int order[3] = {0, 1, 2};
	for (int a = 0; a < 3; a++) {
		for (int b = a + 1; b < 3; b++) {
			if (evals[order[b]] > evals[order[a]]) {
				const int t = order[a];
				order[a] = order[b];
				order[b] = t;
			}
		}
	}
	double Vs[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}}; // sorted V
	double sig[3];
	for (int c = 0; c < 3; c++) {
		const int src = order[c];
		for (int r = 0; r < 3; r++) {
			Vs[r][c] = V[r][src];
		}
		sig[c] = sqrt(fmax(evals[src], 0.0));
	}

	// U = H @ Vs @ diag(1/sigma): column c of U = H @ (column c of Vs) / sigma_c.
	double U[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
	for (int c = 0; c < 3; c++) {
		if (sig[c] < 1e-12) {
			// Degenerate: leave the column zero; it contributes nothing to a well-posed fit.
			continue;
		}
		for (int r = 0; r < 3; r++) {
			double s = 0;
			for (int k = 0; k < 3; k++) {
				s += H[r][k] * Vs[k][c];
			}
			U[r][c] = s / sig[c];
		}
	}

	// R = V @ diag(1, 1, det(V U^T)) @ U^T.
	const double detVUt = det3(Vs) * det3(U) > 0 ? 1.0 : -1.0; // det(V)det(U^T) = det(V)det(U)
	// (det of an orthogonal matrix is +-1; the product's sign is the reflection correction.)
	double R[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
	// V @ W first: scale column 2 of V by detVUt.
	double VW[3][3];
	for (int r = 0; r < 3; r++) {
		VW[r][0] = Vs[r][0];
		VW[r][1] = Vs[r][1];
		VW[r][2] = Vs[r][2] * detVUt;
	}
	// (VW) @ U^T
	for (int r = 0; r < 3; r++) {
		for (int cc = 0; cc < 3; cc++) {
			double s = 0;
			for (int k = 0; k < 3; k++) {
				s += VW[r][k] * U[cc][k]; // U^T[k][cc] = U[cc][k]
			}
			R[r][cc] = s;
		}
	}

	// t = to_mean - R @ from_mean.
	Mat4 out = mat4_identity();
	for (int r = 0; r < 3; r++) {
		out.m[r * 4 + 0] = (float)R[r][0];
		out.m[r * 4 + 1] = (float)R[r][1];
		out.m[r * 4 + 2] = (float)R[r][2];
		double tx = tm[r];
		for (int k = 0; k < 3; k++) {
			tx -= R[r][k] * fm[k];
		}
		out.m[r * 4 + 3] = (float)tx;
	}
	return out;
}

// ------------------------------------------------------------------ 21 landmarks -> 26 XRT joints

const int k_ut_unobserved_joints[5] = {2, 6, 11, 16, 21}; // THUMB/INDEX/MIDDLE/RING/LITTLE metacarpals.

// UmeTrack landmark -> XRT hand-joint index, for the 21 observed joints. Verified against
// hg_joint_map.hpp joints_5x5_to_26 + the XR2MP correspondence (verify_mapping.py) and the
// hand model's landmark anatomy (hand.py LANDMARK); the thumb frames follow the measured
// distance-from-wrist ordering (intermediate 81.9 mm < distal 115.3 mm < tip 139.3 mm).
const int k_ut_lm_to_xr[21] = {
    5,  /* 0  thumb fingertip        -> THUMB_TIP        */
    10, /* 1  index fingertip        -> INDEX_TIP        */
    15, /* 2  middle fingertip       -> MIDDLE_TIP       */
    20, /* 3  ring fingertip         -> RING_TIP         */
    25, /* 4  pinky fingertip        -> LITTLE_TIP       */
    1,  /* 5  wrist                  -> WRIST            */
    3,  /* 6  thumb intermediate frm -> THUMB_PROXIMAL   */
    4,  /* 7  thumb distal frm       -> THUMB_DISTAL     */
    7,  /* 8  index proximal frm     -> INDEX_PROXIMAL   */
    8,  /* 9  index intermediate frm -> INDEX_INTERMEDIATE*/
    9,  /* 10 index distal frm       -> INDEX_DISTAL     */
    12, /* 11 middle proximal frm    -> MIDDLE_PROXIMAL  */
    13, /* 12 middle intermediate frm-> MIDDLE_INTERMEDIATE*/
    14, /* 13 middle distal frm      -> MIDDLE_DISTAL    */
    17, /* 14 ring proximal frm      -> RING_PROXIMAL    */
    18, /* 15 ring intermediate frm  -> RING_INTERMEDIATE*/
    19, /* 16 ring distal frm        -> RING_DISTAL      */
    22, /* 17 pinky proximal frm     -> LITTLE_PROXIMAL  */
    23, /* 18 pinky intermediate frm -> LITTLE_INTERMEDIATE*/
    24, /* 19 pinky distal frm       -> LITTLE_DISTAL    */
    0,  /* 20 palm center            -> PALM             */
};

void
crop_points(const float lm[21][3], const float open_hand[63], const float relaxed_hand[63], float scale, bool is_right,
            Vec3 out[63])
{
	// Rigid with the wrist. Not the palm centre (20): it goes with the fingers a little, which put the wrist up to 1 mm off.
	static const int palm[7] = {5, 8, 11, 14, 17, 5, 17};
	const float mx = is_right ? -scale : scale;           // the right hand is the left one's mirror image
	float from[21], to[21];
	for (int i = 0; i < 7; i++) {
		from[i * 3 + 0] = open_hand[palm[i] * 3 + 0] * mx;
		from[i * 3 + 1] = open_hand[palm[i] * 3 + 1] * scale;
		from[i * 3 + 2] = open_hand[palm[i] * 3 + 2] * scale;
		for (int a = 0; a < 3; a++) {
			to[i * 3 + a] = lm[palm[i]][a];
		}
	}
	const Mat4 wrist = procrustes_kabsch(from, to);
	for (int i = 0; i < 21; i++) {
		const float *o = &open_hand[i * 3], *r = &relaxed_hand[i * 3];
		out[i] = {lm[i][0], lm[i][1], lm[i][2]};
		out[21 + i] = mat4_xform_point(wrist, {o[0] * mx, o[1] * scale, o[2] * scale});
		out[42 + i] = mat4_xform_point(wrist, {r[0] * mx, r[1] * scale, r[2] * scale});
	}
}

void
landmarks_to_xrt26(const float lm[21][3], float out[26][3])
{
	// The four fingers' proximal XRT joints, for the metacarpal estimates (wrist -> proximal).
	// index prox = 7, middle prox = 12, ring prox = 17, little prox = 22; thumb prox = 3.
	static const int k_metacarpal_xr[5] = {2, 6, 11, 16, 21};
	static const int k_metacarpal_from_xr[5] = {3, 7, 12, 17, 22}; // the proximal joint each leans on.
	static const float k_metacarpal_frac = 0.4f;                  // lerp(wrist, proximal, frac).

	// Observed joints first.
	for (int i = 0; i < 21; i++) {
		const int xr = k_ut_lm_to_xr[i];
		out[xr][0] = lm[i][0];
		out[xr][1] = lm[i][1];
		out[xr][2] = lm[i][2];
	}
	// Geometric estimates for the five metacarpals UmeTrack does not observe:
	// lerp(wrist, that digit's proximal joint, frac).
	const float *wrist = out[1];
	for (int i = 0; i < 5; i++) {
		const float *prox = out[k_metacarpal_from_xr[i]];
		out[k_metacarpal_xr[i]][0] = wrist[0] + (prox[0] - wrist[0]) * k_metacarpal_frac;
		out[k_metacarpal_xr[i]][1] = wrist[1] + (prox[1] - wrist[1]) * k_metacarpal_frac;
		out[k_metacarpal_xr[i]][2] = wrist[2] + (prox[2] - wrist[2]) * k_metacarpal_frac;
	}
}

//! A point on the hand's skin and the part of the hand it's on.
struct SkinPoint
{
	Vec3 at;
	int part;
};
constexpr int k_skin_parts = 19, k_skin_max = 15 * 9 * 7 + 8 * 10;

static Vec3
operator+(Vec3 a, Vec3 b)
{
	return {a.x + b.x, a.y + b.y, a.z + b.z};
}

static Vec3
operator-(Vec3 a, Vec3 b)
{
	return {a.x - b.x, a.y - b.y, a.z - b.z};
}

static Vec3
operator*(Vec3 a, float k)
{
	return {a.x * k, a.y * k, a.z * k};
}

static float
dot(Vec3 a, Vec3 b)
{
	return a.x * b.x + a.y * b.y + a.z * b.z;
}

static Vec3
cross(Vec3 a, Vec3 b)
{
	return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

/*!
 * Points all over the side of the hand that's towards @p from: the fingers as round rods, the palm as a sheet, without what is
 * behind another part of the hand.
 */
static int
skin_points(const Vec3 lm[21], Vec3 middle, Vec3 from, SkinPoint out[k_skin_max])
{
	static const int bones[15][2] = {{5, 6},   {6, 7},   {7, 0},   {8, 9},   {9, 10},  {10, 1},  {11, 12}, {12, 13},
	                                 {13, 2},  {14, 15}, {15, 16}, {16, 3},  {17, 18}, {18, 19}, {19, 4}};
	static const int knuckles[4] = {8, 11, 14, 17};
	constexpr float finger = 8.0f, palm = 12.0f; // from the middle of a joint to the skin, mm
	int n = 0;
	for (int b = 0; b < 15; b++) {
		const Vec3 a = lm[bones[b][0]], along = lm[bones[b][1]] - a;
		const float length = sqrtf(dot(along, along));
		if (length < 4.0f) {
			continue;
		}
		const Vec3 axis = along * (1.0f / length);
		for (int i = 0; i < 9; i++) {
			const Vec3 mid = a + along * (0.05f + 0.1125f * i), ray = vec_normalize(from - mid);
			const Vec3 flat = ray - axis * dot(ray, axis);
			const float open = sqrtf(dot(flat, flat));
			if (open < 0.35f) { // seen nearly end on
				continue;
			}
			const Vec3 up = flat * (1.0f / open), side = cross(axis, up);
			for (int k = 0; k < 7; k++) {
				const float x = -0.75f + 0.25f * k; // not to the edge, where the skin turns away
				out[n++] = {mid + side * (finger * x) + up * (finger * sqrtf(1.0f - x * x)), b};
			}
		}
	}
	for (int i = 0; i < 8; i++) {
		for (int j = 0; j < 10; j++) {
			const float s = 0.25f + 0.1f * i, t = j / 3.0f;
			const int k = std::min((int)t, 2);
			const Vec3 knuckle = lm[knuckles[k]] * (1.0f - t + k) + lm[knuckles[k + 1]] * (t - k);
			const Vec3 p = lm[5] + (knuckle - lm[5]) * s;
			out[n++] = {p + vec_normalize(from - p) * palm, 15 + (i > 3 ? 2 : 0) + (j > 4 ? 1 : 0)};
		}
	}
	// What is behind something else: a coarse picture of how near the hand is in each direction.
	constexpr int side = 64;
	constexpr float cell = 0.012f, behind_mm = 9.0f;
	const Vec3 ahead = vec_normalize(middle - from), right = vec_normalize(cross(ahead, {0.0f, 1.0f, 0.1f})), down = cross(ahead, right);
	float nearest[side * side], far[k_skin_max];
	int in[k_skin_max];
	std::fill_n(nearest, side * side, 1e9f);
	for (int i = 0; i < n; i++) {
		const Vec3 to = out[i].at - from;
		far[i] = sqrtf(dot(to, to));
		const int x = (int)floorf(dot(to, right) / far[i] / cell + 0.5f) + side / 2, y = (int)floorf(dot(to, down) / far[i] / cell + 0.5f) + side / 2;
		in[i] = x >= 0 && y >= 0 && x < side && y < side ? y * side + x : -1;
		if (in[i] >= 0) {
			nearest[in[i]] = std::min(nearest[in[i]], far[i]);
		}
	}
	int kept = 0;
	for (int i = 0; i < n; i++) {
		if (in[i] < 0 || far[i] < nearest[in[i]] + behind_mm) {
			out[kept++] = out[i];
		}
	}
	return kept;
}

Vec3
distance_from(const Camera &a, const Camera &b)
{
	return {(a.c2w.m[3] + b.c2w.m[3]) / 2, (a.c2w.m[7] + b.c2w.m[7]) / 2, (a.c2w.m[11] + b.c2w.m[11]) / 2};
}

float
picture_distance(const Camera &ca, const uint8_t *img_a, int stride_a, const Camera &cb, const uint8_t *img_b, int stride_b, const float lm[21][3])
{
	constexpr int steps = 33, least = 150; // 0.84 .. 1.16 of the distance; so many points on the skin at least
	const Camera *cams[2] = {&ca, &cb};
	const uint8_t *imgs[2] = {img_a, img_b};
	const int strides[2] = {stride_a, stride_b};
	Vec3 hand[21], middle = {0, 0, 0};
	for (int i = 0; i < 21; i++) {
		hand[i] = {lm[i][0], lm[i][1], lm[i][2]};
		middle = middle + hand[i] * (1.0f / 21);
	}
	const Vec3 from = distance_from(ca, cb), away = middle - from;
	SkinPoint skin[k_skin_max];
	const int all = skin_points(hand, middle, from, skin);

	auto pixel = [](const Camera &c, const uint8_t *img, int stride, Vec3 eye, float &out) {
		float u, w;
		if (eye.z < 50.0f || !cam_eye_to_window(c, eye, u, w) || !(u >= 0.0f && w >= 0.0f && u < c.width - 1 && w < c.height - 1)) {
			return false;
		}
		const int x = (int)u, y = (int)w;
		const uint8_t *p = img + (size_t)y * stride + x;
		const float fx = u - x, fy = w - y;
		out = (p[0] * (1 - fx) + p[1] * fx) * (1 - fy) + (p[stride] * (1 - fx) + p[stride + 1] * fx) * fy;
		return true;
	};
	// The same points of the skin in both pictures, with the hand at each distance.
	static thread_local float tone[2][steps][k_skin_max];
	const Vec3 zero[2] = {cam_world_to_eye(ca, {0, 0, 0}), cam_world_to_eye(cb, {0, 0, 0})};
	const Vec3 step[2] = {(cam_world_to_eye(ca, away) - zero[0]) * 0.01f, (cam_world_to_eye(cb, away) - zero[1]) * 0.01f};
	int part[k_skin_max], count[k_skin_parts] = {0}, n = 0;
	for (int i = 0; i < all; i++) {
		bool in = true;
		for (int c = 0; c < 2 && in; c++) {
			const Vec3 eye = cam_world_to_eye(*cams[c], skin[i].at);
			for (int s = 0; s < steps && in; s++) {
				in = pixel(*cams[c], imgs[c], strides[c], eye + step[c] * (float)(s - 16), tone[c][s][n]);
			}
		}
		if (in) {
			count[skin[i].part]++;
			part[n++] = skin[i].part;
		}
	}
	if (n < least) {
		return 0.0f;
	}
	// How alike they are, each part of the hand against its own mean: the light isn't the same all over it.
	float like[steps];
	for (int s = 0; s < steps; s++) {
		float mean[2][k_skin_parts] = {{0}}, aa = 0, bb = 0, ab = 0;
		for (int i = 0; i < n; i++) {
			mean[0][part[i]] += tone[0][s][i];
			mean[1][part[i]] += tone[1][s][i];
		}
		for (int i = 0; i < n; i++) {
			const float a = tone[0][s][i] - mean[0][part[i]] / count[part[i]], b = tone[1][s][i] - mean[1][part[i]] / count[part[i]];
			aa += a * a;
			bb += b * b;
			ab += a * b;
		}
		like[s] = aa > n && bb > n ? ab / sqrtf(aa * bb) : 0.0f; // plain skin or none of it: noise
	}
	const int best = (int)(std::max_element(like, like + steps) - like);
	const int near_best = (int)std::count_if(like, like + steps, [&](float l) { return l > like[best] - 0.05f; });
	if (best == 0 || best == steps - 1 || like[best] < 0.4f || near_best > 14) {
		return 0.0f;
	}
	const float l = like[best - 1], r = like[best + 1];
	return 0.84f + 0.01f * (best + 0.5f * (l - r) / (l - 2 * like[best] + r));
}

float
DistanceFix::next(int64_t now, Vec3 middle, float reading)
{
	if (now - m_ns > 500 * 1000 * 1000) { // gone for long: another hand, or another pose
		*this = DistanceFix();
	}
	const float dt = m_ns != 0 ? std::min((float)(now - m_ns) / 1e9f, 0.05f) : 0.0f;
	m_ns = now;
	// How fast the hand moves against the cameras, over the last few results.
	m_at[m_n % k_places] = middle;
	m_at_ns[m_n % k_places] = now;
	m_n++;
	int first = std::max(0, m_n - k_places);
	while (first < m_n - 1 && now - m_at_ns[first % k_places] > 120 * 1000 * 1000) {
		first++;
	}
	const Vec3 moved = middle - m_at[first % k_places];
	const float s = (float)(now - m_at_ns[first % k_places]) / 1e9f, speed = s > 0.0f ? sqrtf(dot(moved, moved)) / s : 0.0f;
	const float moving = std::max(0.0f, std::min(1.0f, (speed - 52.0f) / (260.0f - 52.0f)));
	if (reading > 0.0f) {
		m_read++;
		if (m_read <= 8) { // the mean of the first few
			m_by += (reading - m_by) / m_read;
		} else {
			const float off = std::max(-0.03f, std::min(0.03f, reading - m_by)); // one wrong reading doesn't throw the hand
			m_by += (1.0f - expf(-dt * ((1.0f - moving) / 0.5f + moving / 0.05f))) * off;
		}
	}
	return std::max(0.88f, std::min(1.12f, m_by));
}

} // namespace psvr2_ut

bool
psvr2_ht_ut_gestures(const float landmarks[21][3], struct t_hand_gestures *out)
{
	namespace g = xrt::tracking::hand::mercury::gesture;
	static const int k_mp_to_xr[21] = {1, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13, 14, 15, 17, 18, 19, 20, 22, 23, 24, 25}; // MediaPipe's points
	float xr[26][3];
	psvr2_ut::landmarks_to_xrt26(landmarks, xr);
	g::Landmarks lm;
	for (int i = 0; i < 21; i++) {
		const float *p = xr[k_mp_to_xr[i]];
		lm.p[i] = {p[0] * 0.001f, p[1] * 0.001f, p[2] * 0.001f};
	}
	lm.valid = true;
	out->tips_fit_valid = out->tips_fit_led = g::tipDistances(lm, out->tip_fit);
	out->fit_features_valid = out->tips_fit_valid && g::jointFeatures(lm, out->fit_features);
	out->fit_palm_m = g::palmWidth(lm).value;
	return out->fit_features_valid;
}
