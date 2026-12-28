// Copyright (c) Meta Platforms, Inc. and affiliates.
// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: CC-BY-NC-4.0
// Partly ported from UmeTrack (https://github.com/facebookresearch/UmeTrack), changed: for non-commercial use, see models/umetrack/NOTICE.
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
#include "psvr2_ht_ut_net.hpp"
#include "psvr2_ht_ut_constants.h"

#include "xrt/xrt_config_build.h"
#include "os/os_time.h"
#include "util/u_logging.h"

// Via the aux-includes root (src/xrt/auxiliary), the same convention Mercury's hg_sync.hpp uses.
#include "onnx/onnx_wrapper.hpp"

#include <cmath>
#include <condition_variable>
#include <cstring>
#include <algorithm>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <numeric>
#include <thread>
#include <utility>
#include <vector>
#include <new>
#include <string>
#include <unistd.h>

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
//! And when no view has that many: between two cameras' pictures each has a part of the hand.
constexpr int k_part_vis = 10;
//! Pictures of a hand in two cameras that its size is learned from (the median).
constexpr int k_scale_samples = 90;
//! Distances from the pictures for one correction of the size. One is 2-3 % off, the middle of so many about half a percent.
constexpr int k_distance_samples = 24;
//! How much a correction of the size counts at least, however many there were: other hands are learned within a minute.
constexpr float k_scale_least = 0.1f;
//! After so many corrections the size is worth keeping; one from last time counts as if it had had so many.
constexpr int k_scale_settled = 12, k_scale_kept = 6;
//! For the size a hand's distance counts this often at most, and not before the network has settled on a new size.
constexpr int64_t k_distance_every_ns = 100 * 1000 * 1000, k_scale_settles_ns = 500 * 1000 * 1000;
//! Cameras a hand is read from: the fusion takes exactly two. Which two of all four, see psvr2_ht_ut_process.
constexpr int k_max_view = 2;
//! Crop edge in pixels (the network's input).
constexpr int k_crop = 96;
/*!
 * Focal multiplier for the crop camera. The tracker's default is 0.95, with cut-outs from where the hand is; ours are from where it was
 * one picture ago. 8 % more room keeps the fingers of a hand that comes nearer in it.
 */
constexpr float k_focal_mult = 0.88f;
/*!
 * From this uncertainty on the cut-out gets more room, as much as the last picture's result was less certain. A hand taken for further
 * away than it is gets a smaller cut-out, which cuts its fingers off, and what's left of it looks further away still.
 */
constexpr float k_roomy_from = 0.012f, k_focal_least = 0.6f;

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
	c.project = v.project;
	c.lens = v.lens;
	if (v.w > 0) {
		c.width = v.w;
		c.height = v.h;
	}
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
	float unc;             //!< how uncertain its last result was, the mean of its points; 0: none
};

/*!
 * Does a few jobs at once, the caller one of them. The threads stay: starting three for every picture was 180 a second. What
 * goes wrong in a job is thrown in the caller once all are done, not in a thread of its own, which would end the program.
 */
class Crew
{
public:
	~Crew()
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_stop = true;
		}
		m_wake.notify_all();
		for (std::thread &t : m_threads) {
			t.join();
		}
	}

	void
	run(int n, const std::function<void(int)> &job)
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		while ((int)m_threads.size() < n - 1) {
			m_threads.emplace_back([this] { work(); });
		}
		m_job = &job;
		m_next = 0;
		m_count = m_left = n;
		m_error = nullptr;
		m_wake.notify_all();
		take(lock);
		m_done.wait(lock, [this] { return m_left == 0; });
		m_job = nullptr;
		if (m_error) {
			std::rethrow_exception(m_error);
		}
	}

private:
	//! Jobs until there's none left to start.
	void
	take(std::unique_lock<std::mutex> &lock)
	{
		while (m_job != nullptr && m_next < m_count) {
			const std::function<void(int)> &job = *m_job;
			const int i = m_next++;
			lock.unlock();
			std::exception_ptr error;
			try {
				job(i);
			} catch (...) {
				error = std::current_exception();
			}
			lock.lock();
			m_error = m_error ? m_error : error;
			if (--m_left == 0) {
				m_done.notify_one();
			}
		}
	}

	void
	work()
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		while (!m_stop) {
			take(lock);
			m_wake.wait(lock, [this] { return m_stop || (m_job != nullptr && m_next < m_count); });
		}
	}

	std::mutex m_mutex;
	std::condition_variable m_wake, m_done;
	std::vector<std::thread> m_threads;
	const std::function<void(int)> *m_job = nullptr;
	int m_next = 0, m_count = 0, m_left = 0;
	std::exception_ptr m_error;
	bool m_stop = false;
};

//! What a hand's calculation after the picture network writes on the way.
struct Work
{
	float fused[72 * 6 * 6];    //!< fusion output
	float mem_out[18 * 6 * 6];  //!< temporal_step memory output
	float fused2[72 * 6 * 6];   //!< temporal_step fused output
	float img_skel[76 * 6 * 6]; //!< fused2 ++ skel
	float ja[22];
	float wrist_raw[21];
	float unc[21];
	float wx_world[16];
	float landmarks[21 * 3];
	// Two views for the fusion, which wants them one after the other.
	float pair_feat[2][72 * 6 * 6];
	float pair_K[2][3 * 3];
	float pair_ws[2][4 * 4];
};

struct psvr2_ht_ut {
	enum u_logging_level log_level;

	Crew crew;
	bool failed = false; //!< a model's error is in the log

	std::unique_ptr<OnnxWrapper> stage[STAGE_COUNT];
	//! The picture network, calculated here (then stage[STAGE_BACKBONE] isn't loaded); NULL: onnxruntime does it.
	std::unique_ptr<PictureNet> net;
	std::unique_ptr<PictureNet::Round> net_round; //!< for all crops of a moment

	//! The static skeleton prior's encoder output, [1,4,6,6] = 144 floats (same for both hands).
	float skel_features[4 * 6 * 6];

	HandState hand[2];

	// Scratch.
	float crop_img[2 * k_max_view][k_crop * k_crop];   //!< warped views, [0,1]
	float backbone_out[2 * k_max_view][72 * 6 * 6];    //!< per-view img features
	float crop_K[2 * k_max_view][3 * 3];               //!< crop intrinsics
	float crop_ws[2 * k_max_view][4 * 4];              //!< crop world_to_eye (metres)
	struct
	{
		const uint8_t *img; //!< NULL: crop_img is there already
		int stride;
		Camera from, to;
	} cut[2 * k_max_view]; //!< what each crop_img is cut out of
	Work work[2]; //!< one a hand
	float skel_in_axes[22 * 3];
	float skel_in_rest[22 * 3];
	float temporal_unused[21];
	float scale = K_UT_SCALE; //!< of the skeleton in use, over the generic hand
	bool scale_learned = false;
	std::vector<float> scale_samples;
	std::vector<float> distances; //!< true over tracked, from the pictures (fit_scale)
	int64_t distance_ns[2] = {0, 0}, scale_ns = 0;
	int scale_turns = 0; //!< corrections of the size so far
	DistanceFix distance[2]; //!< of the hand being followed
};

//! The skeleton at ut->scale: its encoding for the regressor.
static void
encode_skeleton(struct psvr2_ht_ut *ut)
{
	memcpy(ut->skel_in_axes, k_ut_skel_axes, sizeof(ut->skel_in_axes));
	for (int i = 0; i < 22 * 3; i++) {
		ut->skel_in_rest[i] = k_ut_skel_rest[i] * (ut->scale / K_UT_SCALE);
	}
	TensorIn ins[2] = {
	    {"joint_rotation_axes", ut->skel_in_axes, {1, 22, 3}, 3, 22 * 3},
	    {"joint_rest_positions", ut->skel_in_rest, {1, 22, 3}, 3, 22 * 3},
	};
	TensorOut outs[1] = {{"skel_features", ut->skel_features, 4 * 6 * 6}};
	run_stage(*ut->stage[STAGE_SKELETON], ins, 2, outs, 1);
}

/*!
 * The hand's size from one picture pair (regressor_u, which needs both), as the reference learns it before tracking with
 * a skeleton: here while tracking, until there are enough, then once for both hands.
 */
static void
learn_scale(struct psvr2_ht_ut *ut, Work &w)
{
	float angles[22], wrist[21], scale = 0.0f;
	TensorIn ins[1] = {{"img_features", w.fused2, {1, 72, 6, 6}, 4, 72 * 6 * 6}};
	TensorOut outs[4] = {
	    {"joint_angles", angles, 22}, {"wrist_pts_raw", wrist, 21}, {"skel_scale", &scale, 1}, {"unc_sigmas", ut->temporal_unused, 21}};
	run_stage(*ut->stage[STAGE_REGRESSOR_U], ins, 1, outs, 4);
	if (!(scale > 0.7f && scale < 1.4f)) {
		return;
	}
	ut->scale_samples.push_back(scale);
	if ((int)ut->scale_samples.size() < k_scale_samples) {
		return;
	}
	std::nth_element(ut->scale_samples.begin(), ut->scale_samples.begin() + k_scale_samples / 2, ut->scale_samples.end());
	ut->scale = ut->scale_samples[k_scale_samples / 2];
	ut->scale_learned = true;
	encode_skeleton(ut);
	U_LOG_I("UmeTrack: the hands are %.3f of the generic hand's size (from %d picture pairs)", ut->scale, k_scale_samples);
}

static const char *k_names[STAGE_COUNT] = {"backbone.onnx",      "fusion_multiv.onnx",
	                                           "fusion_singlev.onnx", "temporal_step.onnx",
	                                           "skeleton_encoder.onnx", "regressor_k.onnx",
	                                           "regressor_u.onnx",   "skinning_reference.onnx"};

bool
psvr2_ht_ut_models_present(const char *models_dir)
{
	for (const char *name : k_names) {
		if (access((std::string(models_dir) + "/" + name).c_str(), R_OK) != 0) {
			return false;
		}
	}
	return true;
}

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

	std::string dir(models_dir);
	try {
		for (int i = 0; i < STAGE_COUNT; i++) {
			std::string path = dir + "/" + k_names[i];
			if (i == STAGE_BACKBONE) {
				std::string why;
				ut->net = PictureNet::load(path, k_crop, 72 * 6 * 6, why);
				if (ut->net) {
					ut->net_round = ut->net->round(2 * k_max_view);
					int channels, of;
					ut->net->left_out(channels, of);
					U_LOG_I("UmeTrack: the picture network is calculated by the driver, %d of %d channels do nothing and are left out",
					        channels, of);
					continue;
				}
				U_LOG_I("UmeTrack: the picture network is calculated by onnxruntime: %s", why.c_str());
			}
			ut->stage[i] = std::make_unique<OnnxWrapper>(ut->log_level, path, "monado_ht_ut", intra_op);
		}
	} catch (const std::exception &e) {
		U_LOG_E("UmeTrack: could not load the models from %s: %s", models_dir, e.what());
		delete ut;
		return NULL;
	}

	// The skeleton (one for both hands), at the built-in size until the hands' own is learned.
	encode_skeleton(ut);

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
psvr2_ht_ut_which(struct psvr2_ht_ut *ut,
                  const struct psvr2_ht_ut_view *views,
                  int n_views,
                  const float seed[21][3],
                  struct psvr2_ht_ut_hand_out out[2])
{
	const HandState left = ut->hand[0], right = ut->hand[1];
	const DistanceFix left_by = ut->distance[0], right_by = ut->distance[1];
	struct psvr2_ht_ut_hand_in in[2] = {};
	for (int h = 0; h < 2; h++) {
		psvr2_ht_ut_reset_hand(ut, h);
		in[h].is_right = h == 1;
		in[h].has_seed = true;
		memcpy(in[h].seed, seed, sizeof(in[h].seed));
	}
	psvr2_ht_ut_process(ut, views, n_views, in, 2, out);
	ut->hand[0] = left;
	ut->hand[1] = right;
	ut->distance[0] = left_by;
	ut->distance[1] = right_by;
}

void
psvr2_ht_ut_hand_at(bool is_right, const float mid[3], const float ahead[3], const float up[3], float out[21][3])
{
	const float side[3] = {ahead[1] * up[2] - ahead[2] * up[1], ahead[2] * up[0] - ahead[0] * up[2],
	                       ahead[0] * up[1] - ahead[1] * up[0]};
	const float *o = k_ut_open_hand, *c = &o[20 * 3];
	for (int i = 0; i < 21; i++) {
		const float x = o[i * 3] - c[0], y = o[i * 3 + 1] - c[1], z = (o[i * 3 + 2] - c[2]) * (is_right ? -1.0f : 1.0f);
		for (int a = 0; a < 3; a++) {
			out[i][a] = mid[a] + x * ahead[a] + y * up[a] + z * side[a];
		}
	}
}

float
psvr2_ht_ut_scale(const struct psvr2_ht_ut *ut)
{
	return ut != NULL && ut->scale_learned ? ut->scale : 0.0f;
}

bool
psvr2_ht_ut_scale_settled(const struct psvr2_ht_ut *ut)
{
	return ut != NULL && ut->scale_learned && ut->scale_turns >= k_scale_settled;
}

void
psvr2_ht_ut_start_scale(struct psvr2_ht_ut *ut, float scale)
{
	if (ut == NULL) {
		return;
	}
	ut->scale = std::max(0.7f, std::min(1.4f, scale));
	ut->scale_learned = true;
	ut->scale_turns = k_scale_kept;
	encode_skeleton(ut);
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
	ut->hand[hand_idx].unc = 0.0f;
}

/*!
 * The first @p n crops of both hands, cut out and through the picture network: nearly all of the time is here. As many threads as crops.
 */
static void
run_backbone(struct psvr2_ht_ut *ut, int n)
{
	const auto cut_out = [ut](int i) {
		if (ut->cut[i].img != nullptr) {
			cut_out_hand(ut->cut[i].from, ut->cut[i].img, ut->cut[i].stride, ut->cut[i].to, ut->crop_img[i]);
		}
	};
	if (ut->net) {
		const float *in[2 * k_max_view];
		float *out[2 * k_max_view];
		for (int i = 0; i < n; i++) {
			in[i] = ut->crop_img[i];
			out[i] = ut->backbone_out[i];
		}
		ut->net->begin(*ut->net_round, n, in, out);
		ut->crew.run(n, [&](int) { ut->net->work(*ut->net_round, cut_out); });
		return;
	}
	ut->crew.run(n, [&](int i) {
		cut_out(i);
		TensorIn ins[1] = {{"images", &ut->crop_img[i][0], {1, 1, k_crop, k_crop}, 4, (size_t)k_crop * k_crop}};
		TensorOut outs[1] = {{"img_features", &ut->backbone_out[i][0], 72 * 6 * 6}};
		run_stage(*ut->stage[STAGE_BACKBONE], ins, 1, outs, 1);
	});
}

//! The features of views @p a and @p b (@p b < 0: only a) in a's axes, into @p w's fused: the reference's own fusion.
static void
fuse_views(struct psvr2_ht_ut *ut, Work &w, int a, int b)
{
	TensorOut outs[1] = {{"fused_features", w.fused, 72 * 6 * 6}};
	if (b < 0) {
		TensorIn ins[2] = {
		    {"img_features", &ut->backbone_out[a][0], {1, 72, 6, 6}, 4, 72 * 6 * 6},
		    {"intrinsics", &ut->crop_K[a][0], {1, 3, 3}, 3, 3 * 3},
		};
		run_stage(*ut->stage[STAGE_FUSION_SINGLEV], ins, 2, outs, 1);
		return;
	}
	for (int i = 0; i < 2; i++) {
		const int v = i == 0 ? a : b;
		memcpy(w.pair_feat[i], ut->backbone_out[v], sizeof(w.pair_feat[i]));
		memcpy(w.pair_K[i], ut->crop_K[v], sizeof(w.pair_K[i]));
		memcpy(w.pair_ws[i], ut->crop_ws[v], sizeof(w.pair_ws[i]));
	}
	TensorIn ins[3] = {
	    {"img_features", &w.pair_feat[0][0], {1, 2, 72, 6, 6}, 5, 2 * 72 * 6 * 6},
	    {"intrinsics", &w.pair_K[0][0], {1, 2, 3, 3}, 4, 2 * 3 * 3},
	    {"extrinsics_xf", &w.pair_ws[0][0], {1, 2, 4, 4}, 4, 2 * 4 * 4},
	};
	run_stage(*ut->stage[STAGE_FUSION_MULTIV], ins, 3, outs, 1);
}

/*!
 * The neural chain for one hand from ALREADY-GENERATED crops (ut->crop_img / crop_K / crop_ws,
 * n_eligible of them) through to the reported landmarks, including the per-hand temporal-memory
 * update. Shared by psvr2_ht_ut_process (after its view selection + crop generation) and the
 * diagnostic psvr2_ht_ut_process_crops entry point, so the chain logic is exercised identically.
 *
 * One or two views, as in the reference: its fusion was trained on two and takes no more.
 */
static void
run_hand_chain(struct psvr2_ht_ut *ut, int h, bool is_right, int first, int n_eligible,
               struct psvr2_ht_ut_hand_out *o)
{
	HandState &st = ut->hand[h];
	Work &w = ut->work[h];
	// The first selected view's world_to_eye (metres) is the reference for FTL + wrist recovery.
	const Mat4 cur_ext = load_mat4_from(ut->crop_ws[first]);

	// -- 4. The memory: FTL-transformed into the first view's axes, or zero.
	if (st.had_result) {
		Mat4 prev = load_mat4_from(st.prev_ext);
		Mat4 rel = mat4_mul(cur_ext, mat4_inv_affine(prev));
		apply_ftl(st.mem, rel);
	} else {
		memset(st.mem, 0, sizeof(st.mem));
	}

	// -- 5. Fusion of the views, and the temporal step.
	fuse_views(ut, w, first, n_eligible > 1 ? first + 1 : -1);
	{
		TensorIn ins[2] = {
		    {"mem_features", st.mem, {1, 18, 6, 6}, 4, 18 * 6 * 6},
		    {"img_features", w.fused, {1, 72, 6, 6}, 4, 72 * 6 * 6},
		};
		TensorOut outs[2] = {
		    {"mem_out", w.mem_out, 18 * 6 * 6},
		    {"fused_features", w.fused2, 72 * 6 * 6},
		};
		run_stage(*ut->stage[STAGE_TEMPORAL], ins, 2, outs, 2);
	}

	// -- 6. regressor_k on fused2 ++ the cached skeleton prior.
	{
		memcpy(w.img_skel, w.fused2, sizeof(w.fused2));
		memcpy(&w.img_skel[72 * 36], ut->skel_features, 4 * 36 * sizeof(float));
		TensorIn ins[1] = {{"img_skel_features", w.img_skel, {1, 76, 6, 6}, 4, 76 * 6 * 6}};
		TensorOut outs[3] = {
		    {"joint_angles", w.ja, 22},
		    {"wrist_pts_raw", w.wrist_raw, 21},
		    {"unc_sigmas", w.unc, 21},
		};
		run_stage(*ut->stage[STAGE_REGRESSOR_K], ins, 1, outs, 3);
	}
	// State update: memory <- what came out, prev_ext <- cur_ext.
	memcpy(st.mem, w.mem_out, sizeof(st.mem));
	memcpy(st.prev_ext, cur_ext.m, sizeof(st.prev_ext));

	// -- 7. SVD Procrustes: align the canonical rigid source onto the predicted wrist points.
	Mat4 wxs = procrustes_kabsch(k_ut_rigid_src, w.wrist_raw);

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
		memcpy(w.wx_world, wx.m, sizeof(w.wx_world));
	}

	// -- 9. Skinning: joint angles + wrist transform -> 21 landmarks (head-frame mm).
	{
		OnnxWrapper &wrap = *ut->stage[STAGE_SKINNING];
		TensorIn ins[2] = {
		    {"joint_angles", w.ja, {1, 22}, 2, 22},
		    {"wrist_xfs", w.wx_world, {1, 4, 4}, 3, 16},
		};
		TensorOut outs[1] = {{"landmarks", w.landmarks, 21 * 3}};
		run_stage(wrap, ins, 2, outs, 1);
	}

	// The skinning graph has the built-in size baked in; bones grow about the wrist.
	const float grow = ut->scale / K_UT_SCALE;
	for (int p = 0; p < 21; p++) {
		for (int a = 0; a < 3; a++) {
			const float wrist = w.wx_world[a * 4 + 3];
			w.landmarks[p * 3 + a] = wrist + (w.landmarks[p * 3 + a] - wrist) * grow;
		}
	}

	// -- 10. Report.
	o->tracked = true;
	for (int p = 0; p < 21; p++) {
		o->landmarks[p][0] = w.landmarks[p * 3 + 0];
		o->landmarks[p][1] = w.landmarks[p * 3 + 1];
		o->landmarks[p][2] = w.landmarks[p * 3 + 2];
		o->unc[p] = w.unc[p];
	}
	st.had_result = true;
}

/*!
 * The hands' size, made to fit how far away the pictures say they are, for as long as hands are followed: whoever wears the
 * headset next has other hands. The network's distance goes with the size it's given, by about half as much, so it takes a few turns.
 * After those each counts less: what the network is off by goes with the pose too, and the size went after every pose of the hand
 * (0.90 to 1.03 within a minute, 2026-12-23). The distance itself is put right at once, by fix_distance().
 */
static void
fit_scale(struct psvr2_ht_ut *ut, int hand, float d, int64_t now)
{
	if (!ut->scale_learned || d == 0.0f || now - ut->distance_ns[hand] < k_distance_every_ns || now - ut->scale_ns < k_scale_settles_ns) {
		return;
	}
	ut->distance_ns[hand] = now;
	ut->distances.push_back(d);
	if ((int)ut->distances.size() < k_distance_samples) {
		return;
	}
	std::nth_element(ut->distances.begin(), ut->distances.begin() + k_distance_samples / 2, ut->distances.end());
	const float by = ut->distances[k_distance_samples / 2];
	ut->distances.clear();
	const float part = std::max(k_scale_least, std::min(1.0f, 3.0f / (float)++ut->scale_turns));
	ut->scale = std::max(0.7f, std::min(1.4f, ut->scale * (1.0f + part * (by - 1.0f))));
	ut->scale_ns = now;
	encode_skeleton(ut);
	U_LOG_I("UmeTrack: the hands are at %.3f of the tracked distance in the pictures, their size is now %.3f", by, ut->scale);
}

//! Puts the hand where the pictures have it: along the line of sight, its shape as it is.
static void
fix_distance(struct psvr2_ht_ut *ut,
             int hand,
             float reading,
             int64_t now,
             Vec3 from,
             struct psvr2_ht_ut_hand_out &o)
{
	Vec3 middle = {0, 0, 0};
	for (const float *p : o.landmarks) {
		middle = {middle.x + p[0] / 21, middle.y + p[1] / 21, middle.z + p[2] / 21};
	}
	o.by = ut->distance[hand].next(now, middle, reading);
	o.read = reading > 0.0f;
	for (float *p : o.landmarks) {
		p[0] += (middle.x - from.x) * (o.by - 1.0f);
		p[1] += (middle.y - from.y) * (o.by - 1.0f);
		p[2] += (middle.z - from.z) * (o.by - 1.0f);
	}
}

static void
process(struct psvr2_ht_ut *ut,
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

	int first[2] = {0, 0}, count[2] = {0, 0}, n_crops = 0;
	for (int h = 0; h < n_hands; h++) {
		if (hands[h].other_time) {
			continue;
		}
		struct psvr2_ht_ut_hand_out *o = &out[h];
		memset(o, 0, sizeof(*o));
		o->by = 1.0f;
		std::fill_n(o->views, 4, -1);
		HandState &st = ut->hand[h];

		// No seed: skip, and reset the memory (the reference resets on any absent frame).
		if (!hands[h].has_seed) {
			memset(st.mem, 0, sizeof(st.mem));
			st.had_result = false;
			st.unc = 0.0f;
			continue;
		}

		/*
		 * -- 1. The cameras for this hand, as the reference picks them: of all four, the first two in index order with at least 19
		 * of its 21 points in the picture. The first is the reference of the memory.
		 */
		const bool is_right = hands[h].is_right;
		int sees[2] = {-1, -1}, n_sees = 0, points[4] = {0};
		for (int v = 0; v < n_views; v++) {
			Camera vc = view_camera(views[v]);
			int vis = 0;
			for (int p = 0; p < 21; p++) {
				Vec3 eye = cam_world_to_eye(vc, {hands[h].seed[p][0], hands[h].seed[p][1], hands[h].seed[p][2]});
				float u, w;
				if (cam_eye_to_window(vc, eye, u, w) && u >= 0.0f && u <= (float)(vc.width - 1) && w >= 0.0f &&
				    w <= (float)(vc.height - 1)) {
					vis++;
				}
			}
			points[v] = vis;
			if (vis >= k_min_vis && n_sees < 2) {
				sees[n_sees++] = v;
			}
		}
		if (n_sees == 0) {
			// The two with the most of it, in index order.
			int best = -1, next = -1;
			for (int v = 0; v < n_views; v++) {
				if (points[v] >= k_part_vis && (best < 0 || points[v] > points[best])) {
					next = best;
					best = v;
				} else if (points[v] >= k_part_vis && (next < 0 || points[v] > points[next])) {
					next = v;
				}
			}
			if (best >= 0) {
				sees[n_sees++] = next >= 0 && next < best ? next : best;
			}
			if (next >= 0) {
				sees[n_sees++] = next < best ? best : next;
			}
		}
		const int *eligible = sees, n_eligible = n_sees;
		memcpy(o->points, points, sizeof(o->points));
		if (n_eligible < 1) {
			memset(st.mem, 0, sizeof(st.mem));
			st.had_result = false;
			st.unc = 0.0f;
			continue;
		}

		// -- 2. Crop generation + warp for the selected views.
		Vec3 seed_pts[63];
		crop_points(hands[h].seed, k_ut_open_hand, k_ut_relaxed_hand, ut->scale / K_UT_SCALE, is_right, seed_pts);
		const float focal = st.unc > k_roomy_from ? std::max(k_focal_mult * k_roomy_from / st.unc, k_focal_least) : k_focal_mult;
		bool crop_ok = true;
		for (int i = 0; i < n_eligible; i++) {
			const psvr2_ht_ut_view &v = views[eligible[i]];
			Camera vc = view_camera(v);
			CropCam cc = gen_crop_parameters(vc, seed_pts, 63, k_crop, k_crop, is_right, v.angle, focal);
			if (!cc.ok) {
				crop_ok = false;
				break;
			}
			ut->cut[n_crops + i] = {v.img, v.stride > 0 ? v.stride : vc.width, vc, cc.cam};
			Mat3 K = cam_intrinsics_k(cc.cam);
			memcpy(ut->crop_K[n_crops + i], K.m, sizeof(K.m));
			Mat4 w2e = world_to_eye_m(cc.cam.c2w);
			memcpy(ut->crop_ws[n_crops + i], w2e.m, sizeof(w2e.m));
			// Where that is in the camera's picture: the cut-out's middle, and its side's.
			float at[2][2] = {{-1, -1}, {-1, -1}};
			for (int k = 0; k < 2; k++) {
				const Vec3 ray = cam_window_to_eye(cc.cam, k == 0 ? cc.cam.cx : 0.0f, cc.cam.cy);
				(void)cam_eye_to_window(vc, cam_world_to_eye(vc, cam_eye_to_world(cc.cam, ray)), at[k][0], at[k][1]);
			}
			o->crop[i][0] = at[0][0];
			o->crop[i][1] = at[0][1];
			o->crop[i][2] = at[1][0] < 0.0f ? -1.0f : hypotf(at[1][0] - at[0][0], at[1][1] - at[0][1]);
		}
		if (!crop_ok) {
			memset(st.mem, 0, sizeof(st.mem));
			st.had_result = false;
			st.unc = 0.0f;
			continue;
		}

		std::copy_n(eligible, n_eligible, o->views);
		first[h] = n_crops;
		count[h] = n_eligible;
		n_crops += n_eligible;
	}
	if (n_crops > 0) {
		run_backbone(ut, n_crops);
	}
	/*
	 * The rest for both hands at once: each has its own memory and working space. With it how far the hands are in the pictures, 1 ms
	 * each. Always from the first two cameras, the bottom ones, whichever two the network has the hand from: between a bottom and a top
	 * camera a reading is wrong three times as often, and going from one pair to another moved the hand (2026-12-23).
	 */
	const bool read = n_views >= 2;
	const psvr2_ht_ut_view &a = views[0], &b = views[read ? 1 : 0];
	const Camera ca = view_camera(a), cb = view_camera(b);
	float reading[2] = {0, 0};
	const bool followed[2] = {count[0] > 0 && ut->hand[0].had_result, count[1] > 0 && ut->hand[1].had_result};
	const int busy[2] = {count[0] > 0 ? 0 : 1, 1}, n_busy = (count[0] > 0) + (count[1] > 0);
	ut->crew.run(n_busy, [&](int i) {
		const int h = busy[i];
		run_hand_chain(ut, h, hands[h].is_right, first[h], count[h], &out[h]);
		if (out[h].tracked) {
			ut->hand[h].unc = std::accumulate(out[h].unc, out[h].unc + 21, 0.0f) / 21.0f;
		}
		if (read && out[h].tracked) {
			reading[h] = picture_distance(ca, a.img, a.stride > 0 ? a.stride : ca.width, cb, b.img, b.stride > 0 ? b.stride : cb.width,
			                              out[h].landmarks);
		}
	});
	for (int h = 0; h < n_hands; h++) {
		if (count[h] == 2 && !ut->scale_learned && followed[h]) { // a hand being followed, not a try
			learn_scale(ut, ut->work[h]);
		}
	}
	if (!read) {
		return;
	}
	const int64_t now = os_monotonic_get_ns();
	for (int h = 0; h < n_hands; h++) {
		if (!hands[h].other_time && out[h].tracked) {
			fit_scale(ut, h, followed[h] ? reading[h] : 0.0f, now); // not from a first look, that may be no hand; before the hand is moved: it's the network's distance that goes with the size
			fix_distance(ut, h, reading[h], now, distance_from(ca, cb), out[h]);
		}
	}
}

void
psvr2_ht_ut_process(struct psvr2_ht_ut *ut,
                    const struct psvr2_ht_ut_view *views,
                    int n_views,
                    const struct psvr2_ht_ut_hand_in *hands,
                    int n_hands,
                    struct psvr2_ht_ut_hand_out *out)
{
	try {
		process(ut, views, n_views, hands, n_hands, out);
	} catch (const std::exception &e) {
		// No hands in this picture. The callers are C, on threads of their own: thrown further it would end the program.
		if (!ut->failed) {
			U_LOG_E("UmeTrack: a model failed: %s", e.what());
		}
		ut->failed = true;
		for (int h = 0; h < n_hands && h < 2; h++) {
			if (hands[h].other_time) {
				continue;
			}
			memset(&out[h], 0, sizeof(out[h]));
			psvr2_ht_ut_reset_hand(ut, h);
		}
	}
}

void
psvr2_ht_ut_move_room(struct psvr2_ht_ut *ut, int hand_idx, const float move[16])
{
	if (ut == NULL || hand_idx < 0 || hand_idx > 1 || !ut->hand[hand_idx].had_result) {
		return;
	}
	Mat4 m = load_mat4_from(move);
	for (int r = 0; r < 3; r++) {
		m.m[r * 4 + 3] *= 0.001f; // the memory's camera is in metres
	}
	HandState &st = ut->hand[hand_idx];
	const Mat4 ext = mat4_mul(load_mat4_from(st.prev_ext), mat4_inv_affine(m)); // old room -> eye, from the new room now
	memcpy(st.prev_ext, ext.m, sizeof(st.prev_ext));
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
	std::fill_n(o->views, 4, -1);
	for (int i = 0; i < n_views; i++) {
		o->views[i] = i;
		ut->cut[i].img = nullptr;
		memcpy(ut->crop_img[i], crops + (size_t)i * k_crop * k_crop,
		       (size_t)k_crop * k_crop * sizeof(float));
		memcpy(ut->crop_K[i], Ks + (size_t)i * 9, 9 * sizeof(float));
		memcpy(ut->crop_ws[i], ws + (size_t)i * 16, 16 * sizeof(float));
	}
	run_backbone(ut, n_views);
	run_hand_chain(ut, hand_idx, is_right, 0, n_views, o);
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
