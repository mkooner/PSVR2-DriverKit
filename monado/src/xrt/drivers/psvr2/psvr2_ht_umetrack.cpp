// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  UmeTrack backend implementation: the staged ONNX chain + core geometry.
 *
 * See psvr2_ht_umetrack.h for the contract. The chain per hand is exactly the one
 * verify_numerics.py proved equal to PyTorch (end to end, 0.0007 mm on 300 hands + 24 temporal
 * frames): view selection -> crop generation + warp -> backbone -> fusion -> temporal_step with
 * the FTL memory -> regressor_k -> SVD Procrustes -> the pinned right-hand double-flip wrist
 * recovery -> skinning_reference. The geometry pieces (crop camera, warp, Procrustes, 21->26 map)
 * live in psvr2_ht_ut_core and are unit-tested against the Python references; this file only
 * drives them and the eight graphs.
 *
 * Conventions pinned by the investigation (do not change without re-verifying):
 *   - World = head frame, millimetres. View eyes = OpenCV camera axes (x right, y down, z forward).
 *   - The view's c2w is already [R_offered * F | t_offered] (F = diag(1,-1,-1)) from the offered
 *     OpenXR pose; the fusion/extrinsic inputs are world_to_eye = inv(c2w) with translation in
 *     METRES (x0.001), and the FIRST selected view's world_to_eye is the wrist-recovery reference.
 *   - fusion_multiv is exported STATIC batch=1 (one hand, two views); every other stage is
 *     dynamic-batch but is run here at batch 1 (one hand per call).
 *   - Temporal memory: the exported temporal_step is the pure conv; the FTL memory transform
 *     (cur_ext @ inv(prev_ext), zeroing when the hand was absent, state update) is the exact 4x4
 *     math in apply_ftl below, keyed per hand. FTL ratio is 1.0 (all 18 memory channels are the
 *     3 x 6x6 point coordinates), the pretrained ModelOpts default.
 *   - Right-hand recovery is the verified double-flip sequence (recover, x1000, flip again -- the
 *     two col-0 flips cancel; that is the measured behaviour, do not "fix" it).
 * @ingroup drv_psvr2
 */

#include "psvr2_ht_umetrack.h"

#include "psvr2_ht_ut_core.hpp"
#include "psvr2_ht_ut_constants.h"

#include "xrt/xrt_config_build.h"
#include "util/u_logging.h"

// Via the aux-includes root (src/xrt/auxiliary), the same convention Mercury's hg_sync.hpp uses.
#include "onnx/onnx_wrapper.hpp"

#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <string>

using namespace psvr2_ut;
using xrt::auxiliary::onnx::OnnxWrapper;

namespace {

//! The eight staged models, in chain order.
enum Stage {
	STAGE_BACKBONE = 0,
	STAGE_FUSION_MULTIV,
	STAGE_FUSION_SINGLEV,
	STAGE_TEMPORAL,
	STAGE_SKELETON,
	STAGE_REGRESSOR_K,
	STAGE_REGRESSOR_U,
	STAGE_SKINNING,
	STAGE_COUNT
};

//! Minimum visible seed landmarks for a view to be eligible (UmeTrack's min_required_vis_landmarks).
constexpr int k_min_vis = 19;
//! Hard cap on views per hand (UmeTrack's MAX_VIEW_NUM; multi-view fusion asserts exactly 2).
constexpr int k_max_view = 2;
//! Crop edge in pixels (the network's input).
constexpr int k_crop = 96;
//! Focal multiplier for the crop camera (the tracker's default).
constexpr float k_focal_mult = 0.95f;

//! One model input: a name, a persistent float buffer, and its shape.
struct TensorIn
{
	const char *name;
	float *data;
	int64_t dims[5]; //!< the graph's input shape, exactly (5 slots: fusion_multiv is 5-D)
	int ndim;
	size_t count; //!< float count (bytes = count * 4)
};

//! One model output: a name and the persistent buffer to copy it into.
struct TensorOut
{
	const char *name;
	float *dest;
	size_t count;
};

//! Run one stage: wrap its inputs (already in @p ins) and copy its outputs into @p outs.
//! Input tensors wrap the caller's buffers (no copy); output tensors are allocated by onnxruntime,
//! read, copied into the caller's buffers, and released, so nothing dangles between stages.
void
run_stage(OnnxWrapper &wrap, const TensorIn *ins, int n_in, const TensorOut *outs, int n_out)
{
	const OrtValue *in_vals[4] = {nullptr, nullptr, nullptr, nullptr};
	const char *in_names[4] = {nullptr, nullptr, nullptr, nullptr};
	OrtValue *in_tensors[4] = {nullptr, nullptr, nullptr, nullptr};
	for (int i = 0; i < n_in; i++) {
		ORT_SAFE(wrap, CreateTensorWithDataAsOrtValue( //
		          wrap.meminfo,                        //
		          ins[i].data,                         //
		          ins[i].count * sizeof(float),        //
		          ins[i].dims,                         //
		          ins[i].ndim,                         //
		          ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, //
		          &in_tensors[i]));
		in_vals[i] = in_tensors[i];
		in_names[i] = ins[i].name;
	}

	OrtValue *out_vals[4] = {nullptr, nullptr, nullptr, nullptr};
	const char *out_names[4] = {nullptr, nullptr, nullptr, nullptr};
	for (int i = 0; i < n_out; i++) {
		out_names[i] = outs[i].name;
	}

	ORT_SAFE(wrap, Run(wrap.session, nullptr, in_names, in_vals, n_in, out_names, n_out, out_vals));

	for (int i = 0; i < n_out; i++) {
		float *src = nullptr;
		ORT_SAFE(wrap, GetTensorMutableData(out_vals[i], (void **)&src));
		memcpy(outs[i].dest, src, outs[i].count * sizeof(float));
		wrap.api->ReleaseValue(out_vals[i]);
	}
	for (int i = 0; i < n_in; i++) {
		wrap.api->ReleaseValue(in_tensors[i]);
	}
}

//! The temporal feature-memory transform (model_utils.apply_ftl_to_feature_maps, ratio 1.0).
//! @p rel = cur_ext @ inv(prev_ext), a 4x4 world_to_eye-to-world_to_eye motion (translation in
//! metres). The first 18 channels are reshaped as 3 x (6*6) point coordinates: for each spatial
//! cell @p s and channel group @p kl, the channels {kl, 6+kl, 12+kl} at @p s are one 3-vector, and
//! rel's rotation + translation move it. In place.
void
apply_ftl(float *mem, const Mat4 &rel)
{
	for (int kl = 0; kl < 6; kl++) {
		for (int s = 0; s < 36; s++) {
			const float x = mem[kl * 36 + s];
			const float y = mem[(6 + kl) * 36 + s];
			const float z = mem[(12 + kl) * 36 + s];
			mem[kl * 36 + s] = rel.m[0] * x + rel.m[1] * y + rel.m[2] * z + rel.m[3];
			mem[(6 + kl) * 36 + s] = rel.m[4] * x + rel.m[5] * y + rel.m[6] * z + rel.m[7];
			mem[(12 + kl) * 36 + s] = rel.m[8] * x + rel.m[9] * y + rel.m[10] * z + rel.m[11];
		}
	}
}

//! Build a core Camera from a view spec.
Camera
view_camera(const psvr2_ht_ut_view &v)
{
	Camera c;
	c.width = v.n;
	c.height = v.n;
	c.fx = v.fx;
	c.fy = v.fy;
	c.cx = v.cx;
	c.cy = v.cy;
	memcpy(c.c2w.m, v.c2w, sizeof(c.c2w.m));
	return c;
}

//! world_to_eye = inv(c2w) with the translation scaled to metres (the fusion/extrinsic input).
Mat4
world_to_eye_m(const Mat4 &c2w)
{
	Mat4 w2e = mat4_inv_affine(c2w);
	for (int r = 0; r < 3; r++) {
		w2e.m[r * 4 + 3] *= 0.001f;
	}
	return w2e;
}

//! A row-major float[16] as a Mat4.
Mat4
load_mat4_from(const float *m)
{
	Mat4 r;
	memcpy(r.m, m, sizeof(r.m));
	return r;
}

} // namespace

//! Per-hand temporal state (index 0 = left, 1 = right).
struct HandState
{
	float mem[18 * 6 * 6]; //!< the FTL memory (648 floats), zero until first tracked
	float prev_ext[16];    //!< previous frame's cam0 world_to_eye (metres), row-major
	bool had_result;       //!< tracked last frame -> use_memory next frame
};

struct psvr2_ht_ut {
	enum u_logging_level log_level;

	std::unique_ptr<OnnxWrapper> stage[STAGE_COUNT];

	//! The static skeleton prior's encoder output, [1,4,6,6] = 144 floats (same for both hands).
	float skel_features[4 * 6 * 6];

	HandState hand[2];

	// Scratch (one hand at a time; process runs the two hands sequentially, reusing these).
	float crop_img[k_max_view][k_crop * k_crop];   //!< warped views, [0,1]
	float backbone_out[k_max_view][72 * 6 * 6];    //!< per-view img features
	float crop_K[k_max_view][3 * 3];               //!< crop intrinsics
	float crop_ws[k_max_view][4 * 4];              //!< crop world_to_eye (metres)
	float fused[72 * 6 * 6];                       //!< fusion output
	float mem_out[18 * 6 * 6];                     //!< temporal_step memory output
	float fused2[72 * 6 * 6];                      //!< temporal_step fused output
	float img_skel[76 * 6 * 6];                    //!< fused2 ++ skel
	float ja[22];
	float wrist_raw[21];
	float unc[21];
	float wx_world[16];
	float landmarks[21 * 3];
	float skel_in_axes[22 * 3];
	float skel_in_rest[22 * 3];
};

struct psvr2_ht_ut *
psvr2_ht_ut_create(const char *models_dir, int intra_op, int log_level)
{
	if (models_dir == NULL) {
		return NULL;
	}
	struct psvr2_ht_ut *ut = new (std::nothrow) psvr2_ht_ut();
	if (ut == NULL) {
		return NULL;
	}
	ut->log_level = (enum u_logging_level)log_level;

	static const char *k_names[STAGE_COUNT] = {"backbone.onnx",      "fusion_multiv.onnx",
	                                           "fusion_singlev.onnx", "temporal_step.onnx",
	                                           "skeleton_encoder.onnx", "regressor_k.onnx",
	                                           "regressor_u.onnx",   "skinning_reference.onnx"};

	std::string dir(models_dir);
	try {
		for (int i = 0; i < STAGE_COUNT; i++) {
			std::string path = dir + "/" + k_names[i];
			ut->stage[i] = std::make_unique<OnnxWrapper>(ut->log_level, path, "monado_ht_ut", intra_op);
		}
	} catch (const std::exception &e) {
		U_LOG_E("UmeTrack: could not load the models from %s: %s", models_dir, e.what());
		delete ut;
		return NULL;
	}

	// The skeleton prior is static (generic hand model, both hands): run its encoder once.
	memcpy(ut->skel_in_axes, k_ut_skel_axes, sizeof(ut->skel_in_axes));
	memcpy(ut->skel_in_rest, k_ut_skel_rest, sizeof(ut->skel_in_rest));
	{
		OnnxWrapper &wrap = *ut->stage[STAGE_SKELETON];
		TensorIn ins[2] = {
		    {"joint_rotation_axes", ut->skel_in_axes, {1, 22, 3}, 3, 22 * 3},
		    {"joint_rest_positions", ut->skel_in_rest, {1, 22, 3}, 3, 22 * 3},
		};
		TensorOut outs[1] = {{"skel_features", ut->skel_features, 4 * 6 * 6}};
		run_stage(wrap, ins, 2, outs, 1);
	}

	memset(ut->hand, 0, sizeof(ut->hand));
	for (int i = 0; i < 2; i++) {
		ut->hand[i].had_result = false;
	}

	U_LOG_I("UmeTrack: loaded %d models from %s (intra_op %d)", STAGE_COUNT, models_dir, intra_op);
	return ut;
}

void
psvr2_ht_ut_destroy(struct psvr2_ht_ut *ut)
{
	delete ut;
}

void
psvr2_ht_ut_reset_hand(struct psvr2_ht_ut *ut, int hand_idx)
{
	if (ut == NULL || hand_idx < 0 || hand_idx > 1) {
		return;
	}
	memset(ut->hand[hand_idx].mem, 0, sizeof(ut->hand[hand_idx].mem));
	memset(ut->hand[hand_idx].prev_ext, 0, sizeof(ut->hand[hand_idx].prev_ext));
	ut->hand[hand_idx].had_result = false;
}

/*!
 * The neural chain for one hand from ALREADY-GENERATED crops (ut->crop_img / crop_K / crop_ws,
 * n_eligible of them) through to the reported landmarks, including the per-hand temporal-memory
 * update. Shared by psvr2_ht_ut_process (after its view selection + crop generation) and the
 * diagnostic psvr2_ht_ut_process_crops entry point, so the chain logic is exercised identically.
 */
static void
run_hand_chain(struct psvr2_ht_ut *ut, int h, bool is_right, int n_eligible,
               struct psvr2_ht_ut_hand_out *o)
{
	HandState &st = ut->hand[h];
	// The first selected view's world_to_eye (metres) is the reference for FTL + wrist recovery.
	const Mat4 cur_ext = load_mat4_from(ut->crop_ws[0]);

	// -- 3. Backbone: batch = n_eligible views.
	{
		OnnxWrapper &wrap = *ut->stage[STAGE_BACKBONE];
		TensorIn ins[1] = {{"images", &ut->crop_img[0][0], {(int64_t)n_eligible, 1, k_crop, k_crop}, 4,
		                     (size_t)n_eligible * k_crop * k_crop}};
		TensorOut outs[1] = {{"img_features", &ut->backbone_out[0][0], (size_t)n_eligible * 72 * 6 * 6}};
		run_stage(wrap, ins, 1, outs, 1);
	}

	// -- 4. Fusion: multiv (static batch 1, two views) or singlev (one view).
	{
		OnnxWrapper &wrap = *ut->stage[n_eligible == 2 ? STAGE_FUSION_MULTIV : STAGE_FUSION_SINGLEV];
		if (n_eligible == 2) {
			TensorIn ins[3] = {
			    {"img_features", &ut->backbone_out[0][0], {1, 2, 72, 6, 6}, 5, 2 * 72 * 6 * 6},
			    {"intrinsics", &ut->crop_K[0][0], {1, 2, 3, 3}, 4, 2 * 3 * 3},
			    {"extrinsics_xf", &ut->crop_ws[0][0], {1, 2, 4, 4}, 4, 2 * 4 * 4},
			};
			TensorOut outs[1] = {{"fused_features", ut->fused, 72 * 6 * 6}};
			run_stage(wrap, ins, 3, outs, 1);
		} else {
			TensorIn ins[2] = {
			    {"img_features", &ut->backbone_out[0][0], {1, 72, 6, 6}, 4, 72 * 6 * 6},
			    {"intrinsics", &ut->crop_K[0][0], {1, 3, 3}, 3, 3 * 3},
			};
			TensorOut outs[1] = {{"fused_features", ut->fused, 72 * 6 * 6}};
			run_stage(wrap, ins, 2, outs, 1);
		}
	}

	// -- 5. Temporal: FTL-transform the memory (or zero it), then the conv step.
	{
		if (st.had_result) {
			Mat4 prev = load_mat4_from(st.prev_ext);
			Mat4 rel = mat4_mul(cur_ext, mat4_inv_affine(prev));
			apply_ftl(st.mem, rel);
		} else {
			memset(st.mem, 0, sizeof(st.mem));
		}
		OnnxWrapper &wrap = *ut->stage[STAGE_TEMPORAL];
		TensorIn ins[2] = {
		    {"mem_features", st.mem, {1, 18, 6, 6}, 4, 18 * 6 * 6},
		    {"img_features", ut->fused, {1, 72, 6, 6}, 4, 72 * 6 * 6},
		};
		TensorOut outs[2] = {
		    {"mem_out", ut->mem_out, 18 * 6 * 6},
		    {"fused_features", ut->fused2, 72 * 6 * 6},
		};
		run_stage(wrap, ins, 2, outs, 2);
		// State update: memory <- mem_out, prev_ext <- cur_ext.
		memcpy(st.mem, ut->mem_out, sizeof(st.mem));
		memcpy(st.prev_ext, cur_ext.m, sizeof(st.prev_ext));
	}

	// -- 6. regressor_k on fused2 ++ the cached skeleton prior.
	{
		for (int c = 0; c < 72; c++) {
			memcpy(&ut->img_skel[c * 36], &ut->fused2[c * 36], 36 * sizeof(float));
		}
		memcpy(&ut->img_skel[72 * 36], ut->skel_features, 4 * 36 * sizeof(float));

		OnnxWrapper &wrap = *ut->stage[STAGE_REGRESSOR_K];
		TensorIn ins[1] = {{"img_skel_features", ut->img_skel, {1, 76, 6, 6}, 4, 76 * 6 * 6}};
		TensorOut outs[3] = {
		    {"joint_angles", ut->ja, 22},
		    {"wrist_pts_raw", ut->wrist_raw, 21},
		    {"unc_sigmas", ut->unc, 21},
		};
		run_stage(wrap, ins, 1, outs, 3);
	}

	// -- 7. SVD Procrustes: align the canonical rigid source onto the predicted wrist points.
	Mat4 wxs = procrustes_kabsch(k_ut_rigid_src, ut->wrist_raw);

	// -- 8. Wrist recovery (the verified sequence): inv(cam0_ext) @ wxs, then for the right
	// hand flip col 0, scale translation m->mm, flip col 0 again (the two flips cancel).
	{
		Mat4 inv_ext = mat4_inv_affine(cur_ext);
		Mat4 wx = mat4_mul(inv_ext, wxs);
		if (is_right) {
			for (int r = 0; r < 4; r++) {
				wx.m[r * 4 + 0] *= -1.0f;
			}
		}
		for (int r = 0; r < 3; r++) {
			wx.m[r * 4 + 3] *= 1000.0f;
		}
		if (is_right) {
			for (int r = 0; r < 4; r++) {
				wx.m[r * 4 + 0] *= -1.0f;
			}
		}
		memcpy(ut->wx_world, wx.m, sizeof(ut->wx_world));
	}

	// -- 9. Skinning: joint angles + wrist transform -> 21 landmarks (head-frame mm).
	{
		OnnxWrapper &wrap = *ut->stage[STAGE_SKINNING];
		TensorIn ins[2] = {
		    {"joint_angles", ut->ja, {1, 22}, 2, 22},
		    {"wrist_xfs", ut->wx_world, {1, 4, 4}, 3, 16},
		};
		TensorOut outs[1] = {{"landmarks", ut->landmarks, 21 * 3}};
		run_stage(wrap, ins, 2, outs, 1);
	}

	// Diagnostic: UT_DBG_STAGE dumps each hand's intermediates (ja / wrist_raw / landmarks).
	if (getenv("UT_DBG_STAGE") != nullptr) {
		auto sum = [](const float *a, int n) {
			double s = 0;
			for (int q = 0; q < n; q++) {
				s += a[q];
			}
			return s;
		};
		const char *side = is_right ? "right" : "left";
		printf("[dbg stage h%d %s] ja sum=%.6f first=%.5f,%.5f,%.5f\n", h, side, sum(ut->ja, 22),
		       ut->ja[0], ut->ja[1], ut->ja[2]);
		printf("[dbg stage h%d %s] wrist_raw sum=%.6f first=%.5f,%.5f,%.5f\n", h, side,
		       sum(ut->wrist_raw, 21), ut->wrist_raw[0], ut->wrist_raw[1], ut->wrist_raw[2]);
		printf("[dbg stage h%d %s] landmarks sum=%.6f first=%.5f,%.5f,%.5f\n", h, side,
		       sum(ut->landmarks, 63), ut->landmarks[0], ut->landmarks[1], ut->landmarks[2]);
	}

	// -- 10. Report.
	o->tracked = true;
	for (int p = 0; p < 21; p++) {
		o->landmarks[p][0] = ut->landmarks[p * 3 + 0];
		o->landmarks[p][1] = ut->landmarks[p * 3 + 1];
		o->landmarks[p][2] = ut->landmarks[p * 3 + 2];
		o->unc[p] = ut->unc[p];
	}
	st.had_result = true;
}

void
psvr2_ht_ut_process(struct psvr2_ht_ut *ut,
                    const struct psvr2_ht_ut_view *views,
                    int n_views,
                    const struct psvr2_ht_ut_hand_in *hands,
                    int n_hands,
                    struct psvr2_ht_ut_hand_out *out)
{
	if (ut == NULL || views == NULL || hands == NULL || out == NULL) {
		return;
	}
	if (n_views < 1 || n_views > 4 || n_hands < 0 || n_hands > 2) {
		return;
	}

	// The views must share a size; the chain's crops are fixed at 96 regardless.
	const int view_n = views[0].n;

	for (int h = 0; h < n_hands; h++) {
		struct psvr2_ht_ut_hand_out *o = &out[h];
		memset(o, 0, sizeof(*o));
		HandState &st = ut->hand[h];

		// No seed: skip, and reset the memory (the reference resets on any absent frame).
		if (!hands[h].has_seed) {
			memset(st.mem, 0, sizeof(st.mem));
			st.had_result = false;
			continue;
		}

		// -- 1. View selection: count visible seed landmarks, keep >= 19, ascending index, best 2.
		const bool is_right = hands[h].is_right;
		int eligible[k_max_view * 2];
		int n_eligible = 0;
		for (int v = 0; v < n_views && n_eligible < k_max_view; v++) {
			Camera vc = view_camera(views[v]);
			int vis = 0;
			for (int p = 0; p < 21; p++) {
				Vec3 eye = cam_world_to_eye(vc, {hands[h].seed[p][0], hands[h].seed[p][1], hands[h].seed[p][2]});
				float u, w;
				if (cam_eye_to_window(vc, eye, u, w) && u >= 0.0f && u <= (float)(view_n - 1) && w >= 0.0f &&
				    w <= (float)(view_n - 1)) {
					vis++;
				}
			}
			if (vis >= k_min_vis) {
				eligible[n_eligible++] = v;
			}
		}
		// (Views are scanned in ascending index order, so `eligible` is already index-sorted --
		// the production tracker's sort_camera_index=True. The first is the wrist-recovery cam0.)
		if (n_eligible < 1) {
			memset(st.mem, 0, sizeof(st.mem));
			st.had_result = false;
			continue;
		}

		// -- 2. Crop generation + warp for the selected views.
		Vec3 seed_pts[21];
		for (int p = 0; p < 21; p++) {
			seed_pts[p] = {hands[h].seed[p][0], hands[h].seed[p][1], hands[h].seed[p][2]};
		}
		bool crop_ok = true;
		for (int i = 0; i < n_eligible; i++) {
			const psvr2_ht_ut_view &v = views[eligible[i]];
			Camera vc = view_camera(v);
			CropCam cc = gen_crop_parameters(vc, seed_pts, 21, k_crop, k_crop, is_right, 0.0f, k_focal_mult);
			if (!cc.ok) {
				crop_ok = false;
				break;
			}
			warp_view_to_crop(vc, v.img, view_n, view_n, view_n, cc.cam, ut->crop_img[i], k_crop, k_crop);
			Mat3 K = cam_intrinsics_k(cc.cam);
			memcpy(ut->crop_K[i], K.m, sizeof(K.m));
			Mat4 w2e = world_to_eye_m(cc.cam.c2w);
			memcpy(ut->crop_ws[i], w2e.m, sizeof(w2e.m));
		}
		if (!crop_ok) {
			memset(st.mem, 0, sizeof(st.mem));
			st.had_result = false;
			continue;
		}

		// Diagnostic: UT_DBG_CROP + UT_DBG_CROP_DIR dump each selected view's crop image, intrinsics
		// and world_to_eye (overwritten per call, so the file holds the last frame's). Temporary.
		if (getenv("UT_DBG_CROP") != nullptr) {
			const char *dir = getenv("UT_DBG_CROP_DIR");
			if (dir != nullptr) {
				char path[512];
				for (int i = 0; i < n_eligible; i++) {
					snprintf(path, sizeof(path), "%s/utcrop_h%d_v%d.bin", dir, h, i);
					FILE *cf = fopen(path, "wb");
					if (cf != nullptr) {
						fwrite(ut->crop_img[i], sizeof(float), (size_t)k_crop * k_crop, cf);
						fwrite(ut->crop_K[i], sizeof(float), 9, cf);
						fwrite(ut->crop_ws[i], sizeof(float), 16, cf);
						fclose(cf);
					}
				}
			}
		}

		run_hand_chain(ut, h, is_right, n_eligible, o);

	}
}

void
psvr2_ht_ut_process_crops(struct psvr2_ht_ut *ut, int hand_idx, bool is_right, const float *crops,
                          const float *Ks, const float *ws, int n_views,
                          struct psvr2_ht_ut_hand_out *out)
{
	if (ut == NULL || crops == NULL || Ks == NULL || ws == NULL || out == NULL) {
		return;
	}
	if (n_views < 1 || n_views > k_max_view || hand_idx < 0 || hand_idx > 1) {
		return;
	}
	struct psvr2_ht_ut_hand_out *o = out;
	memset(o, 0, sizeof(*o));
	for (int i = 0; i < n_views; i++) {
		memcpy(ut->crop_img[i], crops + (size_t)i * k_crop * k_crop,
		       (size_t)k_crop * k_crop * sizeof(float));
		memcpy(ut->crop_K[i], Ks + (size_t)i * 9, 9 * sizeof(float));
		memcpy(ut->crop_ws[i], ws + (size_t)i * 16, 16 * sizeof(float));
	}
	run_hand_chain(ut, hand_idx, is_right, n_views, o);
}

void
psvr2_ht_ut_landmarks_to_xrt26(const float *lm, float *out)
{
	// Row-major 21x3 / 26x3 blocks; the 2-D view is contiguous over the same storage.
	psvr2_ut::landmarks_to_xrt26(reinterpret_cast<const float(*)[3]>(lm), reinterpret_cast<float(*)[3]>(out));
}

int
psvr2_ht_ut_lm_to_xr(int lm_index)
{
	return (lm_index >= 0 && lm_index < 21) ? psvr2_ut::k_ut_lm_to_xr[lm_index] : -1;
}
