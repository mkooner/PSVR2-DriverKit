// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  UmeTrack hand-pose backend: the staged ONNX chain + core geometry behind one C call.
 *
 * This is the neural half of the UmeTrack backend (the geometry half is psvr2_ht_ut_core). It
 * loads the eight staged models (umetrack-prototype/onnx/out, each proved equal to PyTorch to
 * 0.0007 mm by verify_numerics.py), and per frame turns rectified views + per-hand seed points
 * into 21 UmeTrack landmarks per hand, in the head frame, millimetres.
 *
 * Per hand it does exactly what the verified reference chain does:
 *   1. pick the best 2 of the @p n_views views (>= 19 of the 21 seed landmarks visible, sorted by
 *      view index ascending -- the production tracker's sort_camera_index=True, tracker.py:125);
 *   2. build a 96x96 pinhole crop camera per view from the seed (mirrored for the right hand) and
 *      warp the view into it (psvr2_ht_ut_core);
 *   3. backbone -> fusion (multiv/static-batch-1 or singlev) -> temporal_step with the per-hand
 *      FTL memory (cur_ext @ inv(prev_ext), zeroed when the hand was not tracked last frame) ->
 *      regressor_k -> SVD Procrustes wrist decode -> the pinned right-hand double-flip recovery
 *      sequence -> skinning_reference;
 *   4. report 21 landmarks (head-frame mm) + the regressor's per-landmark uncertainty.
 *
 * The skeleton prior is static (the generic hand model, same for both hands), so its encoder runs
 * once at create and the [1,4,6,6] features are cached.
 *
 * Threading: psvr2_ht_ut_process is not reentrant and keeps per-hand temporal state; call it from
 * one thread, in frame order. The ORT sessions themselves use @p intra_op threads internally.
 *
 * @ingroup drv_psvr2
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

//! Opaque UmeTrack backend handle.
struct psvr2_ht_ut;

/*!
 * One rectified view: the driver's unwarped pinhole picture (Mercury's unwarp), with its
 * intrinsics and its camera_to_world pose. World = the head frame, millimetres; the pose's
 * rotation is in OpenCV camera axes (x right, y down, z forward) -- i.e. already the
 * [R_offered * F | t_offered] the driver builds from the offered OpenXR pose, F = diag(1,-1,-1).
 */
struct psvr2_ht_ut_view {
	const uint8_t *img; //!< @p n * @p n grayscale pixels, row-major, 0..255
	int n;              //!< square view edge in pixels
	float fx, fy;       //!< focal lengths (pixels) -- the unwarped view's K
	float cx, cy;       //!< principal point (pixels)
	float c2w[16];      //!< camera_to_world, row-major 4x4, head frame, MILLIMETRES
	/*!
	 * The camera's own picture instead of an unwarped one: where a direction (x right, y down, z ahead) is in it, false when
	 * it's not on it (NULL: a pinhole's, f and c). The crops are then taken straight from it, over all the lens sees (f and c are unused). It may be
	 * @p w * @p h with @p stride bytes a row (0: @p n square). As the reference does with its fisheye cameras.
	 */
	bool (*project)(const void *lens, float x, float y, float z, float *u, float *v);
	const void *lens;
	int w, h, stride;
	//! The reference's camera_angle, degrees: how far the cut-outs are turned for a hand to be upright in them (0: the picture is).
	float angle;
};

//! One hand's seed for this frame: 21 points (UmeTrack landmark order) in world/head mm.
struct psvr2_ht_ut_hand_in {
	bool is_right;      //!< right hand: its crops are mirrored (the model predicts left only)
	bool has_seed;      //!< false -> the hand is skipped (tracked = false), no temporal update
	bool other_time;    //!< not in this call: what's remembered of the hand stays as it is, and its result isn't written
	float seed[21][3];  //!< world mm; drives view visibility, crop generation, and seeding
};

//! One hand's result.
struct psvr2_ht_ut_hand_out {
	bool tracked;          //!< the chain ran and produced landmarks
	float landmarks[21][3]; //!< UmeTrack landmark order, world/head mm (valid when tracked)
	float unc[21];          //!< regressor_k per-landmark uncertainty sigma (valid when tracked)
	float by;               //!< what the network's distance was corrected by, from the first two views' pictures (1: not)
	bool read;              //!< and whether this picture told the distance
	int views[4];           //!< the views its cut-outs came from, two at most (-1: no more)
	int points[4];          //!< how many of the seed's 21 points each view has in its picture
	float crop[4][3];       //!< the cut-out from each of @p views: its middle and half its width in that picture, pixels
};

/*!
 * Create the backend from @p models_dir, which must hold the eight staged models
 * (backbone.onnx, fusion_multiv.onnx, fusion_singlev.onnx, temporal_step.onnx,
 * skeleton_encoder.onnx, regressor_k.onnx, regressor_u.onnx, skinning_reference.onnx).
 * @p intra_op is onnxruntime's intra-op thread count per session (the backbone wants ~8 for a
 * 60 Hz budget; Mercury leaves its sessions at 1). @p log_level is a u_logging_level.
 * Returns NULL if a model is missing or onnxruntime fails to load.
 */
struct psvr2_ht_ut *
psvr2_ht_ut_create(const char *models_dir, int intra_op, int log_level);

//! True when @p models_dir holds all eight models (nothing is loaded).
bool
psvr2_ht_ut_models_present(const char *models_dir);

void
psvr2_ht_ut_destroy(struct psvr2_ht_ut *ut);

/*!
 * Process one frame. @p n_views rectified views (all of the same size @p n) and up to two hands
 * with their seeds; fills @p out (one entry per input hand, in the same order). Hands without a
 * seed, or without >= 1 view seeing >= 19 seed landmarks, come back tracked = false and their
 * temporal memory is reset (the reference resets memory on any frame a hand is absent).
 */
void
psvr2_ht_ut_process(struct psvr2_ht_ut *ut,
                    const struct psvr2_ht_ut_view *views,
                    int n_views,
                    const struct psvr2_ht_ut_hand_in *hands,
                    int n_hands,
                    struct psvr2_ht_ut_hand_out *out);

/*!
 * Look at one place once as a left (@p out[0]) and once as a right hand (@p out[1]), without touching what's remembered of
 * the hands being followed. The one with the smaller uncertainty is the hand that's there: so in every picture of five
 * people's in Meta's test footage, crossed arms included.
 */
void
psvr2_ht_ut_which(struct psvr2_ht_ut *ut,
                  const struct psvr2_ht_ut_view *views,
                  int n_views,
                  const float seed[21][3],
                  struct psvr2_ht_ut_hand_out out[2]);

/*!
 * An open hand with its palm's middle at @p mid (mm), fingers along @p ahead, @p up out of its back (both of length 1): a seed for
 * a place of which only the direction is known.
 */
void
psvr2_ht_ut_hand_at(bool is_right, const float mid[3], const float ahead[3], const float up[3], float out[21][3]);

//! The hands' size over the generic hand's, learned from the pictures (0: not yet, the built-in one is used).
float
psvr2_ht_ut_scale(const struct psvr2_ht_ut *ut);

//! Corrected often enough by the pictures' distances to be kept for the next start.
bool
psvr2_ht_ut_scale_settled(const struct psvr2_ht_ut *ut);

//! The size from last time, before the first pictures. It's corrected from there on, so another person's hands are learned too.
void
psvr2_ht_ut_start_scale(struct psvr2_ht_ut *ut, float scale);

struct t_hand_gestures;

//! The gestures' measurements on a hand's 21 landmarks (tip_fit, fit_palm_m, fit_features and their flags). False: not measurable.
bool
psvr2_ht_ut_gestures(const float landmarks[21][3], struct t_hand_gestures *out);

//! Drop one hand's temporal memory (0 = left, 1 = right), e.g. after a re-acquisition.
void
psvr2_ht_ut_reset_hand(struct psvr2_ht_ut *ut, int hand_idx);

/*!
 * The room moved under a followed hand (the headset corrected where it is): what's remembered of it moves along.
 * @p move is old room -> new room, row-major, mm.
 */
void
psvr2_ht_ut_move_room(struct psvr2_ht_ut *ut, int hand_idx, const float move[16]);

/*!
 * Diagnostic / test entry point: run the chain for ONE hand from PRE-COMPUTED crops, skipping view
 * selection, crop generation and the warp (which psvr2_ht_ut_process does internally). Lets a test
 * feed the C++ byte-identical crops to an independent reference and check the chain logic (models +
 * temporal memory + recovery) in isolation. @p crops is @p n_views x 96x96 floats in [0,1]; @p Ks
 * is @p n_views x 9 (the crop intrinsics, row-major); @p ws is @p n_views x 16 (world_to_eye,
 * metres, row-major). Updates @p hand_idx's temporal memory like psvr2_ht_ut_process does.
 */
void
psvr2_ht_ut_process_crops(struct psvr2_ht_ut *ut, int hand_idx, bool is_right, const float *crops,
                          const float *Ks, const float *ws, int n_views,
                          struct psvr2_ht_ut_hand_out *out);

/*!
 * Map 21 UmeTrack landmarks (any consistent frame, millimetres) to the 26 XRT hand-joint POSITIONS
 * (same frame). C wrapper around the verified psvr2_ut::landmarks_to_xrt26; the five metacarpals
 * UmeTrack does not observe are geometric estimates. @p lm is 21x3 floats (row-major, mm), @p out is
 * 26x3 floats (row-major, mm). Flat pointers so the C side passes plain pointers (a const-qualified
 * pointer-to-array argument trips -Wpedantic before C23).
 */
void
psvr2_ht_ut_landmarks_to_xrt26(const float *lm, float *out);

//! The XRT hand-joint index (0..25) that UmeTrack landmark @p lm_index (0..20) corresponds to, for
//! seeding UmeTrack from another tracker's joints; -1 if @p lm_index is out of range.
int
psvr2_ht_ut_lm_to_xr(int lm_index);

#ifdef __cplusplus
}
#endif
