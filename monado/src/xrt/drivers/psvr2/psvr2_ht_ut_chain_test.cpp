// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Full-chain test: the C++ UmeTrack backend vs the Python reference vectors.
 *
 * verify_chain.py builds synthetic rectified views + posed hands, runs the reference chain (the
 * same sequence verify_numerics proved equal to PyTorch, on the driver's rectified-view path, with
 * the per-hand FTL temporal memory), and dumps the input + expected 21 landmarks to
 * out/chain_test.bin. This test feeds that input to the backend frame by frame and checks the
 * landmarks against the reference at the pre-registered 0.05 mm bar (never loosened).
 *
 * Two run modes (env vars):
 *   (default)          full integrated path -- psvr2_ht_ut_process does view selection -> crop gen
 *                      -> rectified->crop warp -> models -> FTL temporal -> recovery -> skinning.
 *   UT_CROPS=1         the DECISIVE identical-crop test -- psvr2_ht_ut_process_crops is fed the
 *                      exact crops the Python reference used, skipping view selection / crop gen /
 *                      warp. If the chain logic is correct this matches to < tolerance; any
 *                      divergence is a real C++ chain bug, not the crop-rounding sensitivity of the
 *                      full path on synthetic (out-of-distribution) views.
 *   UT_STATELESS=1     resets the temporal memory before every frame (zero memory each frame).
 *
 * It closes the last gap before driver wiring: the integrated C++ pipeline against an independent
 * implementation.
 *
 * Build & run (needs onnxruntime + the eight staged models):
 *   g++ -std=gnu++20 ... psvr2_ht_ut_chain_test.cpp psvr2_ht_umetrack.cpp psvr2_ht_ut_core.cpp \
 *       -lonnxruntime ... -o /tmp/ut_chain_test
 *   /tmp/ut_chain_test <chain_test.bin> <models_dir>
 * Exit 0 = every frame within tolerance, 1 = a failure (prints the worst error per frame/hand).
 * @ingroup drv_psvr2
 */

#include "psvr2_ht_umetrack.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Reader
{
	const uint8_t *p;
	size_t n, i = 0;
	Reader(const uint8_t *p_, size_t n_) : p(p_), n(n_) {}

	uint32_t u32()
	{
		uint32_t v;
		memcpy(&v, p + i, 4);
		i += 4;
		return v;
	}
	int32_t i32()
	{
		int32_t v;
		memcpy(&v, p + i, 4);
		i += 4;
		return v;
	}
	void f32(float *out, size_t count)
	{
		memcpy(out, p + i, count * sizeof(float));
		i += count * sizeof(float);
	}
	const uint8_t *bytes(size_t count)
	{
		const uint8_t *r = p + i;
		i += count;
		return r;
	}
};

constexpr float k_tol_mm = 0.05f; //!< the pre-registered landmark tolerance
constexpr int k_crop = 96;        //!< the chain's crop edge (matches psvr2_ht_umetrack)

//! One hand's input + expected output for one frame, read from the vector.
struct FrameHand
{
	int32_t is_right = 0;
	int32_t has_seed = 0;
	std::vector<float> seed;  //!< 63 world mm (UmeTrack landmark order)
	uint32_t n_crops = 0;     //!< views the reference selected for this hand this frame
	std::vector<float> crops; //!< n_crops * 96 * 96, in [0,1]
	std::vector<float> Ks;    //!< n_crops * 9 (crop intrinsics, row-major)
	std::vector<float> ws;    //!< n_crops * 16 (world_to_eye, metres, row-major)
	int32_t exp_tracked = 0;
	std::vector<float> exp_lm;  //!< 63 expected landmarks (head mm)
	std::vector<float> exp_unc; //!< 21 expected uncertainty
};

} // namespace

int
main(int argc, char **argv)
{
	const char *bin_path = argc > 1 ? argv[1] : nullptr;
	const char *models_dir = argc > 2 ? argv[2] : nullptr;
	if (bin_path == nullptr || models_dir == nullptr) {
		fprintf(stderr, "usage: %s <chain_test.bin> <models_dir>\n", argv[0]);
		return 2;
	}

	FILE *f = fopen(bin_path, "rb");
	if (f == nullptr) {
		fprintf(stderr, "cannot open %s\n", bin_path);
		return 2;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	std::vector<uint8_t> buf((size_t)size);
	if (fread(buf.data(), 1, (size_t)size, f) != (size_t)size) {
		fprintf(stderr, "short read on %s\n", bin_path);
		fclose(f);
		return 2;
	}
	fclose(f);

	Reader r(buf.data(), buf.size());
	char magic[10] = {0};
	memcpy(magic, r.bytes(9), 9); // "UTCHAIN01" is nine bytes
	if (strcmp(magic, "UTCHAIN01") != 0) {
		fprintf(stderr, "bad magic: got [");
		for (int q = 0; q < 9; q++) {
			fprintf(stderr, "%02x ", (unsigned char)buf[q]);
		}
		fprintf(stderr, "] size=%zu\n", buf.size());
		return 2;
	}
	uint32_t n_views = r.u32();
	uint32_t view_n = r.u32();
	uint32_t n_hands = r.u32();
	uint32_t n_frames = r.u32();
	printf("chain test: %u views (%ux%u), %u hands, %u frames\n", n_views, view_n, view_n, n_hands,
	       n_frames);

	// Views (fixed across frames).
	std::vector<psvr2_ht_ut_view> views(n_views);
	std::vector<std::vector<uint8_t>> view_img(n_views);
	for (uint32_t v = 0; v < n_views; v++) {
		uint32_t n = r.u32();
		if (n != view_n) {
			fprintf(stderr, "view %u size %u != %u\n", v, n, view_n);
			return 2;
		}
		float k[4];
		r.f32(k, 4);
		views[v].n = (int)n;
		views[v].fx = k[0];
		views[v].fy = k[1];
		views[v].cx = k[2];
		views[v].cy = k[3];
		r.f32(views[v].c2w, 16);
		view_img[v].resize((size_t)n * n);
		memcpy(view_img[v].data(), r.bytes((size_t)n * n), (size_t)n * n);
		views[v].img = view_img[v].data();
	}

	struct psvr2_ht_ut *ut = psvr2_ht_ut_create(models_dir, 4, 3 /*U_LOGGING_INFO*/);
	if (ut == nullptr) {
		fprintf(stderr, "psvr2_ht_ut_create failed (models in %s?)\n", models_dir);
		return 2;
	}

	std::vector<psvr2_ht_ut_hand_in> hands_in(n_hands);
	std::vector<psvr2_ht_ut_hand_out> hands_out(n_hands);
	float worst = 0.0f;
	int fails = 0;
	int tracked_count = 0;

	// Diagnostic: UT_STATELESS=1 resets the temporal memory before every frame, so each frame runs
	// with zero memory (had_result=false). Comparing a stateless run against the temporal run tells
	// whether a growing error comes from the FTL memory or from model sensitivity to the input.
	const bool stateless = getenv("UT_STATELESS") != nullptr;
	// Diagnostic: UT_CROPS=1 runs the DECISIVE identical-crop test (see the file comment).
	const bool use_crops = getenv("UT_CROPS") != nullptr;
	printf("mode: %s%s\n", use_crops ? "identical-crops (decisive chain)" : "full integrated path",
	       stateless ? ", stateless" : ", temporal");

	for (uint32_t t = 0; t < n_frames; t++) {
		r.u32(); // frame marker

		// Read EVERY hand's input (+ crops) and expected output for this frame FIRST, so the chain
		// runs exactly once per frame for all hands. (An earlier version called psvr2_ht_ut_process
		// inside the per-hand loop, so it ran twice per frame -- and on the first call the second
		// hand still held the previous frame's seed -- which corrupted the temporal memory and
		// invalidated the comparison.)
		std::vector<FrameHand> fh(n_hands);
		for (uint32_t h = 0; h < n_hands; h++) {
			FrameHand &d = fh[h];
			d.is_right = r.i32();
			d.has_seed = r.i32();
			d.seed.resize(63);
			r.f32(d.seed.data(), 63);
			d.n_crops = r.u32();
			d.crops.resize((size_t)d.n_crops * k_crop * k_crop);
			d.Ks.resize((size_t)d.n_crops * 9);
			d.ws.resize((size_t)d.n_crops * 16);
			for (uint32_t ci = 0; ci < d.n_crops; ci++) {
				r.f32(d.crops.data() + (size_t)ci * k_crop * k_crop, (size_t)k_crop * k_crop);
				r.f32(d.Ks.data() + (size_t)ci * 9, 9);
				r.f32(d.ws.data() + (size_t)ci * 16, 16);
			}
			d.exp_tracked = r.i32();
			d.exp_lm.resize(63);
			r.f32(d.exp_lm.data(), 63);
			d.exp_unc.resize(21);
			r.f32(d.exp_unc.data(), 21);
		}

		if (stateless) {
			for (uint32_t h = 0; h < n_hands; h++) {
				psvr2_ht_ut_reset_hand(ut, (int)h);
			}
		}

		// Run the chain ONCE for this frame, for all hands.
		if (use_crops) {
			// Decisive identical-crop test: feed each hand the reference's exact crops.
			for (uint32_t h = 0; h < n_hands; h++) {
				if (fh[h].n_crops == 0) {
					// The reference did not track this hand (no crops): mark untracked and drop the
					// memory so a later tracked frame starts fresh, matching the reference.
					hands_out[h].tracked = false;
					psvr2_ht_ut_reset_hand(ut, (int)h);
					continue;
				}
				psvr2_ht_ut_process_crops(ut, (int)h, fh[h].is_right != 0, fh[h].crops.data(),
				                          fh[h].Ks.data(), fh[h].ws.data(), (int)fh[h].n_crops,
				                          &hands_out[h]);
			}
		} else {
			// Full integrated path: view selection + crop generation + warp + chain.
			for (uint32_t h = 0; h < n_hands; h++) {
				hands_in[h].is_right = fh[h].is_right != 0;
				hands_in[h].has_seed = fh[h].has_seed != 0;
				memcpy(&hands_in[h].seed[0][0], fh[h].seed.data(), 63 * sizeof(float));
			}
			psvr2_ht_ut_process(ut, views.data(), (int)n_views, hands_in.data(), (int)n_hands,
			                    hands_out.data());
		}

		// Compare every hand against the reference.
		for (uint32_t h = 0; h < n_hands; h++) {
			const FrameHand &d = fh[h];
			const psvr2_ht_ut_hand_out &o = hands_out[h];
			if ((o.tracked ? 1 : 0) != d.exp_tracked) {
				printf("  frame %u hand %u: tracked mismatch (got %d, expected %d)\n", t, h,
				       (int)o.tracked, (int)d.exp_tracked);
				fails++;
				continue;
			}
			if (!o.tracked) {
				continue; // both agree it is not tracked
			}
			tracked_count++;
			float frame_worst = 0.0f;
			for (int p = 0; p < 21; p++) {
				for (int c = 0; c < 3; c++) {
					float dd = fabsf(o.landmarks[p][c] - d.exp_lm[p * 3 + c]);
					frame_worst = fmax(frame_worst, dd);
				}
			}
			worst = fmax(worst, frame_worst);
			if (frame_worst > k_tol_mm) {
				printf("  frame %u hand %u (%s): max landmark err %.4f mm > %.2f\n", t, h,
				       d.is_right ? "right" : "left", frame_worst, k_tol_mm);
				fails++;
			}
		}
	}

	psvr2_ht_ut_destroy(ut);

	printf("tracked %d hand-frames; worst landmark error %.4f mm (tolerance %.2f mm)\n",
	       tracked_count, worst, k_tol_mm);
	if (fails == 0) {
		printf("\nFULL-CHAIN TEST PASSED\n");
		return 0;
	}
	printf("\n%d CHECK(S) FAILED\n", fails);
	return 1;
}