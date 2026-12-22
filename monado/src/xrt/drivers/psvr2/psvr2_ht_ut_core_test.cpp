// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Standalone test for the UmeTrack core geometry port (psvr2_ht_ut_core).
 *
 * Checks the C++ geometry against reference vectors generated from the real UmeTrack library
 * (gen_geometry_testdata.py): the SVD Procrustes wrist decode, the crop-camera construction, and
 * the view->crop warp. Plus a structural check of the 21->26 joint mapping.
 *
 * Build & run (no Monado/ONNX needed):
 *   cd <this dir>
 *   g++ -std=gnu++17 -O2 -I. psvr2_ht_ut_core.cpp psvr2_ht_ut_core_test.cpp -o /tmp/ut_core_test
 *   /tmp/ut_core_test
 * Exit 0 = all within tolerance, 1 = a failure (prints the worst error per family).
 * @ingroup drv_psvr2
 */

#include "psvr2_ht_ut_core.hpp"
#include "psvr2_ht_ut_core_testdata.h"

#include <cmath>
#include <cstdio>
#include <cstring>

using namespace psvr2_ut;

static int g_fail = 0;

static void
check(bool cond, const char *what)
{
	if (!cond) {
		printf("  FAIL: %s\n", what);
		g_fail++;
	}
}

static Mat4
load_mat4(const float *m)
{
	Mat4 a;
	memcpy(a.m, m, sizeof(a.m));
	return a;
}

static Camera
load_camera(int w, int h, float fx, float fy, float cx, float cy, const float *c2w)
{
	Camera c;
	c.width = w;
	c.height = h;
	c.fx = fx;
	c.fy = fy;
	c.cx = cx;
	c.cy = cy;
	c.c2w = load_mat4(c2w);
	return c;
}

static void
test_procrustes()
{
	printf("Procrustes (%d cases): ", k_test_proc_n);
	double worst = 0;
	for (int i = 0; i < k_test_proc_n; i++) {
		Mat4 got = procrustes_kabsch(&k_test_proc_from[i * 21], &k_test_proc_to[i * 21]);
		const float *exp = &k_test_proc_xf[i * 16];
		for (int k = 0; k < 16; k++) {
			worst = fmax(worst, (double)fabsf(got.m[k] - exp[k]));
		}
		// The rotation must be proper (det +1, orthogonal) -- a reflection here would mirror hands.
		// Checked implicitly by the reference match; an explicit orthogonality guard:
		double R[3][3];
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++) {
				R[r][c] = got.m[r * 4 + c];
			}
		}
		double det = R[0][0] * (R[1][1] * R[2][2] - R[1][2] * R[2][1]) -
		             R[0][1] * (R[1][0] * R[2][2] - R[1][2] * R[2][0]) +
		             R[0][2] * (R[1][0] * R[2][1] - R[1][1] * R[2][0]);
		check(fabs(det - 1.0) < 1e-3, "Procrustes rotation is not a proper rotation (det != 1)");
	}
	printf("max abs err %.3e\n", worst);
	check(worst < 1e-4, "Procrustes max error over tolerance");
}

static void
test_crop()
{
	printf("Crop generation (%d cases): ", k_test_crop_n);
	double worst_f = 0, worst_c2w = 0;
	for (int i = 0; i < k_test_crop_n; i++) {
		Camera orig = load_camera(k_test_crop_src_w, k_test_crop_src_h, k_test_crop_src_fx[i],
		                          k_test_crop_src_fy[i], k_test_crop_src_cx[i], k_test_crop_src_cy[i],
		                          &k_test_crop_src_c2w[i * 16]);
		Vec3 pts[21];
		for (int p = 0; p < 21; p++) {
			pts[p] = {k_test_crop_pts[(i * 21 + p) * 3 + 0], k_test_crop_pts[(i * 21 + p) * 3 + 1],
			          k_test_crop_pts[(i * 21 + p) * 3 + 2]};
		}
		CropCam got = gen_crop_parameters(orig, pts, 21, 96, 96, k_test_crop_mirror[i] != 0, 0.0f,
		                                  0.95f);
		check((got.ok != 0) == (k_test_crop_exp_ok[i] != 0), "crop ok-flag mismatch");
		if (!got.ok || k_test_crop_exp_ok[i] == 0) {
			continue;
		}
		worst_f = fmax(worst_f, (double)fabsf(got.cam.fx - k_test_crop_exp_fx[i]));
		worst_f = fmax(worst_f, (double)fabsf(got.cam.fy - k_test_crop_exp_fy[i]));
		worst_f = fmax(worst_f, (double)fabsf(got.cam.cx - k_test_crop_exp_cx[i]));
		worst_f = fmax(worst_f, (double)fabsf(got.cam.cy - k_test_crop_exp_cy[i]));
		for (int k = 0; k < 16; k++) {
			worst_c2w = fmax(worst_c2w, (double)fabsf(got.cam.c2w.m[k] - k_test_crop_exp_c2w[i * 16 + k]));
		}
	}
	printf("max focal/pp err %.3e, max c2w err %.3e\n", worst_f, worst_c2w);
	// Focal lengths are O(100-500) px; allow a small absolute tolerance for fp32 vs the fp64 ref.
	check(worst_f < 0.05, "crop focal/principal-point error over tolerance");
	check(worst_c2w < 1e-3, "crop camera_to_world error over tolerance");
}

static void
test_warp()
{
	printf("Warp (%d cases): ", k_test_warp_n);
	double worst_all = 0, worst_inner = 0;
	long inner_count = 0, border_diff_count = 0;
	for (int i = 0; i < k_test_warp_n; i++) {
		Camera src = load_camera(k_test_warp_sw, k_test_warp_sh, k_test_warp_src_fx[i],
		                         k_test_warp_src_fy[i], k_test_warp_src_cx[i], k_test_warp_src_cy[i],
		                         &k_test_warp_src_c2w[i * 16]);
		Camera dst = load_camera(k_test_warp_dw, k_test_warp_dh, k_test_warp_dst_fx[i],
		                         k_test_warp_dst_fy[i], k_test_warp_dst_cx[i], k_test_warp_dst_cy[i],
		                         &k_test_warp_dst_c2w[i * 16]);
		static float out[64 * 64];
		memset(out, 0, sizeof(out));
		warp_view_to_crop(src, &k_test_warp_src_img[i * k_test_warp_sw * k_test_warp_sh],
		                  k_test_warp_sw, k_test_warp_sh, k_test_warp_sw, dst, out,
		                  k_test_warp_dw, k_test_warp_dh);
		const float *exp = &k_test_warp_exp[i * k_test_warp_dw * k_test_warp_dh];
		for (int y = 0; y < k_test_warp_dh; y++) {
			for (int x = 0; x < k_test_warp_dw; x++) {
				const int idx = y * k_test_warp_dw + x;
				const double d = fabs((double)out[idx] - exp[idx]);
				worst_all = fmax(worst_all, d);
				// "Interior" = away from the destination border, where cv2.remap's constant-0
				// border behaviour cannot explain a difference.
				const bool inner = x >= 2 && x < k_test_warp_dw - 2 && y >= 2 && y < k_test_warp_dh - 2;
				if (inner) {
					worst_inner = fmax(worst_inner, d);
					inner_count++;
				}
				else if (d > 1.0f / 255.0f) {
					border_diff_count++;
				}
			}
		}
	}
	printf("max err all %.3e, interior %.3e (%ld inner px, %ld border px > 1/255)\n", worst_all,
	       worst_inner, inner_count, border_diff_count);
	// Interior must match to ~1 LSB of the uint8 source (the transform chain + bilinear core).
	check(worst_inner < 2.0 / 255.0, "warp interior error over tolerance (transform/bilinear bug)");
}

static void
test_mapping()
{
	printf("21->26 mapping: ");
	// A known landmark set; the 21 observed XRT joints must equal the mapped landmarks, and the
	// five metacarpals must be lerp(wrist, proximal, 0.4).
	float lm[21][3];
	for (int i = 0; i < 21; i++) {
		lm[i][0] = 0.001f * (i + 1);
		lm[i][1] = 0.002f * (i + 1);
		lm[i][2] = 0.003f * (i + 1);
	}
	float out[26][3];
	landmarks_to_xrt26(lm, out);

	// Observed: XRT joint k_lm_to_xr[i] == lm[i]. Re-derive the table here (must match the core).
	static const int expect[21] = {5, 10, 15, 20, 25, 1, 3, 4, 7, 8, 9, 12, 13, 14, 17, 18, 19, 22, 23,
	                               24, 0};
	for (int i = 0; i < 21; i++) {
		const int xr = expect[i];
		check(out[xr][0] == lm[i][0] && out[xr][1] == lm[i][1] && out[xr][2] == lm[i][2],
		      "observed joint != its landmark");
	}
	// Metacarpal estimates: lerp(wrist=joint1, proximal, 0.4).
	struct { int mc; int prox; } met[5] = {{2, 3}, {6, 7}, {11, 12}, {16, 17}, {21, 22}};
	for (int i = 0; i < 5; i++) {
		for (int c = 0; c < 3; c++) {
			const float want = out[1][c] + (out[met[i].prox][c] - out[1][c]) * 0.4f;
			check(fabsf(out[met[i].mc][c] - want) < 1e-6f, "metacarpal estimate != lerp(wrist,prox,0.4)");
		}
	}
	// PALM(0) must come from landmark 20 (palm center).
	check(out[0][0] == lm[20][0], "PALM != palm-center landmark");
	printf("ok\n");
}

int
main()
{
	test_procrustes();
	test_crop();
	test_warp();
	test_mapping();
	if (g_fail == 0) {
		printf("\nALL GEOMETRY TESTS PASSED\n");
		return 0;
	}
	printf("\n%d CHECK(S) FAILED\n", g_fail);
	return 1;
}
