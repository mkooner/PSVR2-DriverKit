// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Which way the cameras' 640x640 pictures look, measured from the pictures themselves.
 * @ingroup drv_psvr2
 */
#include "psvr2_top_turn.h"
#include "psvr2_small_pair.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define N PSVR2_SMALL_SIDE
#define HALF 8                    // patches are 17x17
#define AREA ((2 * HALF + 1) * (2 * HALF + 1))
#define SEARCH 48                 // pixels either way around the guess: about 6 degrees
#define EDGE (SEARCH + HALF + 2)  // the top picture is drawn this far past the bottom one's edges
#define VIEW (N + 2 * EDGE)
#define CELL 20                   // at most one place per cell
#define INLIER 0.0087f            // 0.5 degrees

const float psvr2_top_turn_guess[2][9] = {
    {0.444095f, -0.285179f, -0.849383f, 0.185146f, 0.956742f, -0.224422f, 0.876642f, -0.057595f, 0.477684f},
    {0.446043f, 0.234651f, 0.863704f, -0.105138f, 0.972076f, -0.209797f, -0.888815f, 0.002771f, 0.458259f},
};

static void
mul(const float m[9], const float v[3], float o[3])
{
	for (int i = 0; i < 3; i++) {
		o[i] = m[i * 3] * v[0] + m[i * 3 + 1] * v[1] + m[i * 3 + 2] * v[2];
	}
}

static void
mul_t(const float m[9], const float v[3], float o[3])
{
	for (int i = 0; i < 3; i++) {
		o[i] = m[i] * v[0] + m[3 + i] * v[1] + m[6 + i] * v[2];
	}
}

static void
unit(float v[3])
{
	const float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	for (int i = 0; i < 3; i++) {
		v[i] /= n;
	}
}

static void
cross(const float a[3], const float b[3], float o[3])
{
	o[0] = a[1] * b[2] - a[2] * b[1];
	o[1] = a[2] * b[0] - a[0] * b[2];
	o[2] = a[0] * b[1] - a[1] * b[0];
}

static float
dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

//! Angle between two rotations (degrees).
static float
apart(const float a[9], const float b[9])
{
	float tr = 0;
	for (int i = 0; i < 9; i++) {
		tr += a[i] * b[i];
	}
	return acosf(fminf(1.0f, fmaxf(-1.0f, (tr - 1.0f) / 2.0f))) * 57.29578f;
}

static float
sample(const uint8_t *p, int stride, float x, float y)
{
	const int x0 = (int)x, y0 = (int)y;
	const float fx = x - x0, fy = y - y0;
	const uint8_t *q = p + (size_t)y0 * stride + x0;
	const float a = q[0] + (q[1] - q[0]) * fx, b = q[stride] + (q[stride + 1] - q[stride]) * fx;
	return a + (b - a) * fy;
}

//! The patch less its mean, at length 1; false when it's flat.
static bool
patch_unit(float p[AREA])
{
	float mean = 0, sq = 0;
	for (int i = 0; i < AREA; i++) {
		mean += p[i];
	}
	mean /= AREA;
	for (int i = 0; i < AREA; i++) {
		p[i] -= mean;
		sq += p[i] * p[i];
	}
	if (sq < AREA * 4.0f) {
		return false;
	}
	const float k = 1.0f / sqrtf(sq);
	for (int i = 0; i < AREA; i++) {
		p[i] *= k;
	}
	return true;
}

//! How alike a unit patch and the picture around x, y are (-1..1); -1 outside.
static float
alike(const float p[AREA], const uint8_t *img, int stride, int w, int h, float x, float y)
{
	if (!(x >= HALF && y >= HALF && x < w - HALF - 1 && y < h - HALF - 1)) {
		return -1.0f;
	}
	float q[AREA];
	int i = 0;
	for (int dy = -HALF; dy <= HALF; dy++) {
		for (int dx = -HALF; dx <= HALF; dx++) {
			q[i++] = sample(img, stride, x + dx, y + dy);
		}
	}
	if (!patch_unit(q)) {
		return -1.0f;
	}
	float s = 0;
	for (i = 0; i < AREA; i++) {
		s += p[i] * q[i];
	}
	return s;
}

//! As alike() at whole pixels of the drawn top picture (0: nothing there).
static float
alike_view(const float p[AREA], const uint8_t *view, int x, int y)
{
	if (x < HALF || y < HALF || x >= VIEW - HALF || y >= VIEW - HALF) {
		return -1.0f;
	}
	const uint8_t *c = view + (size_t)(y - HALF) * VIEW + x - HALF;
	const int last = 2 * HALF;
	if (c[0] == 0 || c[last] == 0 || c[(size_t)last * VIEW] == 0 || c[(size_t)last * VIEW + last] == 0) {
		return -1.0f;
	}
	float s = 0;
	int sum = 0, sq = 0, i = 0;
	for (int dy = 0; dy <= last; dy++, c += VIEW) {
		for (int dx = 0; dx <= last; dx++, i++) {
			s += p[i] * c[dx];
			sum += c[dx];
			sq += c[dx] * c[dx];
		}
	}
	const float var = (float)sq - (float)sum * (float)sum / AREA;
	return var < AREA * 4.0f ? -1.0f : s / sqrtf(var);
}

//! Where between three neighbours the best one is.
static float
between(float a, float b, float c)
{
	const float d = a - 2 * b + c;
	return d < -1e-6f ? fminf(0.5f, fmaxf(-0.5f, 0.5f * (a - c) / d)) : 0.0f;
}

/*!
 * The rotation that takes @p seen to @p want best, from matches @p from, @p from + 2, ... (or all, @p step 1). Pairs of
 * matches at random, the one most others agree with, then least squares over those. Returns how many agree.
 */
static int
fit(const struct psvr2_top_turn *t, int from, int step, float out[9], float *spread)
{
	uint32_t rnd = 12345;
	int best = 0;
	float r[9];
	for (int k = 0; k < 400; k++) {
		int pick[2];
		for (int i = 0; i < 2; i++) {
			rnd = rnd * 1664525u + 1013904223u;
			pick[i] = from + (int)((rnd >> 8) % (uint32_t)((t->n - from + step - 1) / step)) * step;
		}
		const float *a = t->want[pick[0]], *b = t->want[pick[1]], *p = t->seen[pick[0]], *q = t->seen[pick[1]];
		if (dot(a, b) > 0.996f || fabsf(dot(a, b) - dot(p, q)) > 0.01f) { // under 5 degrees apart, or not the same angle
			continue;
		}
		float A[3][3], B[3][3];
		memcpy(A[0], a, sizeof(A[0]));
		memcpy(B[0], p, sizeof(B[0]));
		cross(a, b, A[1]);
		cross(p, q, B[1]);
		unit(A[1]);
		unit(B[1]);
		cross(A[0], A[1], A[2]);
		cross(B[0], B[1], B[2]);
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				r[i * 3 + j] = A[0][i] * B[0][j] + A[1][i] * B[1][j] + A[2][i] * B[2][j];
			}
		}
		int agree = 0;
		for (int i = from; i < t->n; i += step) {
			float d[3];
			mul(r, t->seen[i], d);
			agree += dot(d, t->want[i]) > 1.0f - INLIER * INLIER / 2;
		}
		if (agree > best) {
			best = agree;
			memcpy(out, r, sizeof(r));
		}
	}
	for (int k = 0; best >= 3 && k < 6; k++) {
		// want = (1 + [w]x) out seen
		double H[3][4] = {{0}};
		float mean[3] = {0}, cov = 0;
		best = 0;
		for (int i = from; i < t->n; i += step) {
			float d[3], c[3];
			mul(out, t->seen[i], d);
			if (dot(d, t->want[i]) <= 1.0f - INLIER * INLIER / 2) {
				continue;
			}
			best++;
			cross(d, t->want[i], c);
			for (int a = 0; a < 3; a++) {
				for (int b = 0; b < 3; b++) {
					H[a][b] += (a == b) - d[a] * d[b];
				}
				H[a][3] += c[a];
				mean[a] += d[a];
			}
		}
		if (best < 3) {
			return 0;
		}
		for (int a = 0; a < 3; a++) {
			mean[a] /= best;
		}
		for (int a = 0; a < 3; a++) {
			for (int b = a + 1; b < 3; b++) {
				const double f = H[b][a] / H[a][a];
				for (int c = a; c < 4; c++) {
					H[b][c] -= f * H[a][c];
				}
			}
		}
		float w[3];
		for (int a = 2; a >= 0; a--) {
			double s = H[a][3];
			for (int b = a + 1; b < 3; b++) {
				s -= H[a][b] * w[b];
			}
			w[a] = (float)(s / H[a][a]);
		}
		float col[3][3];
		for (int c = 0; c < 3; c++) {
			const float v[3] = {out[c], out[3 + c], out[6 + c]};
			float x[3];
			cross(w, v, x);
			for (int a = 0; a < 3; a++) {
				col[c][a] = v[a] + x[a];
			}
		}
		unit(col[0]);
		const float f = dot(col[0], col[1]);
		for (int a = 0; a < 3; a++) {
			col[1][a] -= f * col[0][a];
		}
		unit(col[1]);
		cross(col[0], col[1], col[2]);
		for (int c = 0; c < 3; c++) {
			for (int a = 0; a < 3; a++) {
				out[a * 3 + c] = col[c][a];
			}
		}
		for (int i = from; i < t->n; i += step) {
			float d[3];
			mul(out, t->seen[i], d);
			if (dot(d, t->want[i]) > 1.0f - INLIER * INLIER / 2) {
				for (int a = 0; a < 3; a++) {
					cov += (d[a] - mean[a]) * (d[a] - mean[a]);
				}
			}
		}
		*spread = sqrtf(cov / best) * 57.29578f;
	}
	return best;
}

//! The top picture as the bottom one's camera would show it if the guess were right. 0: outside it.
static void
draw_view(const uint8_t *top, const float turn[9], uint8_t *view)
{
	for (int y = 0; y < VIEW; y++) {
		for (int x = 0; x < VIEW; x++) {
			const float d[3] = {(x - EDGE - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL,
			                    (y - EDGE - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, 1.0f};
			float k[3], u, v;
			mul_t(turn, d, k);
			const bool in = psvr2_small_project(k, &u, &v) && u >= 0 && v >= 0 && u < N - 1 && v < N - 1;
			view[(size_t)y * VIEW + x] = in ? (uint8_t)fmaxf(1.0f, sample(top, 2 * N, u, v) + 0.5f) : 0;
		}
	}
}

bool
psvr2_top_turn_add(struct psvr2_top_turn *t, int side, const uint8_t *bottom, const uint8_t *top, const float pos[4][3], const float look[2][9])
{
	uint8_t *view = malloc((size_t)VIEW * VIEW);
	if (t->done || view == NULL) {
		free(view);
		return t->done;
	}
	const float *guess = t->guess;
	const uint8_t *mine = bottom + side * N, *other = bottom + (1 - side) * N;
	draw_view(top, guess, view);
	t->moments++;
	float to_other[3], to_top[3]; // a point's place from those cameras is its ray plus this over its distance
	for (int i = 0; i < 3; i++) {
		to_other[i] = pos[side][i] - pos[1 - side][i];
		to_top[i] = pos[side][i] - pos[2 + side][i];
	}
	for (int cy = 0; cy < N / CELL; cy++) {
		for (int cx = 0; cx < N / CELL; cx++) {
			// The cell's best corner: a place that looks different whichever way it's moved.
			float strongest = 40.0f;
			int px = -1, py = -1;
			for (int y = cy * CELL + 2; y < (cy + 1) * CELL; y += 4) {
				for (int x = cx * CELL + 2; x < (cx + 1) * CELL; x += 4) {
					if (x < HALF + 1 || y < HALF + 1 || x >= N - HALF - 1 || y >= N - HALF - 1 ||
					    view[(size_t)(y + EDGE) * VIEW + x + EDGE] == 0) {
						continue;
					}
					float a = 0, b = 0, c = 0;
					for (int dy = -HALF; dy <= HALF; dy += 2) {
						for (int dx = -HALF; dx <= HALF; dx += 2) {
							const uint8_t *p = mine + (size_t)(y + dy) * 2 * N + x + dx;
							const float gx = (float)p[1] - p[-1], gy = (float)p[2 * N] - p[-2 * N];
							a += gx * gx;
							b += gx * gy;
							c += gy * gy;
						}
					}
					const float e = ((a + c) - sqrtf((a - c) * (a - c) + 4 * b * b)) / 2 / 81;
					if (e > strongest) {
						strongest = e;
						px = x;
						py = y;
					}
				}
			}
			float p[AREA];
			int n = 0;
			for (int dy = -HALF; px >= 0 && dy <= HALF; dy++) {
				for (int dx = -HALF; dx <= HALF; dx++) {
					p[n++] = mine[(size_t)(py + dy) * 2 * N + px + dx];
				}
			}
			if (px < 0 || !patch_unit(p)) {
				continue;
			}
			t->tried++;
			const float in[3] = {(px - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, (py - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, 1.0f};
			float ray[3] = {in[0], in[1], 1.0f};
			if (look != NULL) {
				mul(look[side], in, ray);
				ray[0] /= ray[2];
				ray[1] /= ray[2];
				ray[2] = 1.0f;
			}

			// Its distance, from the two bottom cameras: 1/z in steps of half a pixel, out from infinity to 0.35 m.
			const float across = sqrtf(dot(to_other, to_other)) * PSVR2_SMALL_FOCAL, step = 0.5f / across;
			const int steps = (int)(1.0f / 0.35f / step);
			float score[512], top_score = -1.0f, second = -1.0f;
			int at = -1;
			for (int k = 0; k < steps && k < 512; k++) {
				const float d[3] = {ray[0] + k * step * to_other[0], ray[1] + k * step * to_other[1], 1 + k * step * to_other[2]};
				float u, v, e[3] = {d[0], d[1], d[2]};
				if (look != NULL) {
					mul_t(look[1 - side], d, e);
				}
				score[k] = psvr2_small_project(e, &u, &v) ? alike(p, other, 2 * N, N, N, u, v) : -1.0f;
				if (score[k] > top_score) {
					top_score = score[k];
					at = k;
				}
			}
			for (int k = 0; k < steps && k < 512; k++) {
				second = abs(k - at) > 6 && score[k] > second ? score[k] : second;
			}
			if (top_score < 0.9f || second > top_score - 0.04f || at < 1 || at + 1 >= steps) {
				continue;
			}
			t->deep++;
			const float w = (at + between(score[at - 1], top_score, score[at + 1])) * step;

			// Where the top camera sees it: anywhere around where the guess says.
			float d[3] = {ray[0] + w * to_top[0], ray[1] + w * to_top[1], 1 + w * to_top[2]}, u, v;
			if (!psvr2_small_project(d, &u, &v)) {
				continue;
			}
			const int ox = (int)lroundf(u) + EDGE, oy = (int)lroundf(v) + EDGE;
			static _Thread_local float map[2 * SEARCH + 1][2 * SEARCH + 1];
			int bx = 0, by = 0;
			top_score = second = -1.0f;
			for (int y = 0; y <= 2 * SEARCH; y++) {
				for (int x = 0; x <= 2 * SEARCH; x++) {
					map[y][x] = alike_view(p, view, ox + x - SEARCH, oy + y - SEARCH);
					if (map[y][x] > top_score) {
						top_score = map[y][x];
						bx = x;
						by = y;
					}
				}
			}
			for (int y = 0; y <= 2 * SEARCH; y++) {
				for (int x = 0; x <= 2 * SEARCH; x++) {
					second = (abs(x - bx) > 4 || abs(y - by) > 4) && map[y][x] > second ? map[y][x] : second;
				}
			}
			if (top_score < 0.85f || second > top_score - 0.04f || bx < 1 || by < 1 || bx >= 2 * SEARCH || by >= 2 * SEARCH) {
				continue;
			}
			const float x = ox - EDGE + bx - SEARCH + between(map[by][bx - 1], top_score, map[by][bx + 1]);
			const float y = oy - EDGE + by - SEARCH + between(map[by - 1][bx], top_score, map[by + 1][bx]);
			const float there[3] = {(x - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, (y - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, 1.0f};
			const int slot = (int)(t->total++ % PSVR2_TOP_TURN_MAX);
			t->n = t->n < PSVR2_TOP_TURN_MAX ? t->n + 1 : t->n;
			memcpy(t->want[slot], d, sizeof(d));
			unit(t->want[slot]);
			mul_t(guess, there, t->seen[slot]);
			unit(t->seen[slot]);
		}
	}
	free(view);
	if (t->n < 30 || t->moments < 3) {
		return false;
	}
	float a[9], b[9], all[9], spread = 0, s;
	const int na = fit(t, 0, 2, a, &s), nb = fit(t, 1, 2, b, &s);
	t->inliers = fit(t, 0, 1, all, &spread);
	t->halves_deg = na >= 10 && nb >= 10 ? apart(a, b) : 180.0f;
	// Half of them agree to 0.5 degrees, over more than a corner of the picture, and either half says the same.
	if (t->inliers >= 24 && t->inliers * 2 >= t->n && spread > 4.0f && t->halves_deg < 0.5f) {
		memcpy(t->turn, all, sizeof(all));
		t->done = true;
	}
	return t->done;
}

#define NEAR 16 // pixels either way around where a straight picture would have it: about 2.6 degrees
#define MOST 150 // places looked for, the clearest ones
#define GRID 8  // the lens is worked out this often, and in between by its neighbours

struct place
{
	float strength;
	int x, y;
};

static int
clearer(const void *a, const void *b)
{
	const float x = ((const struct place *)a)->strength, y = ((const struct place *)b)->strength;
	return (x < y) - (x > y);
}

//! As alike() at whole pixels, the patch inside the picture.
static float
alike_at(const float p[AREA], const uint8_t *img, int stride, int x, int y)
{
	const uint8_t *c = img + (size_t)(y - HALF) * stride + x - HALF;
	float s = 0;
	int sum = 0, sq = 0;
	for (int dy = 0; dy <= 2 * HALF; dy++, c += stride, p += 2 * HALF + 1) {
		for (int dx = 0; dx <= 2 * HALF; dx++) {
			s += p[dx] * c[dx];
			sum += c[dx];
			sq += c[dx] * c[dx];
		}
	}
	const float var = (float)sq - (float)sum * (float)sum / AREA;
	return var < AREA * 4.0f ? -1.0f : s / sqrtf(var);
}

bool
psvr2_bottom_turn_add(struct psvr2_top_turn *t,
                      const uint8_t *small,
                      int small_stride,
                      const uint8_t *full,
                      int full_stride,
                      int full_side,
                      psvr2_turn_where where,
                      const void *ctx)
{
	enum { G = N / GRID + 1 };
	uint8_t *view = calloc(N, N);
	float(*at)[2] = malloc(sizeof(float[2]) * G * G);
	if (t->done || view == NULL || at == NULL) {
		free(view);
		free(at);
		return t->done;
	}
	t->moments++;
	// The full-size picture as a straight one. 0: outside it.
	for (int i = 0; i < G * G; i++) {
		const float d[3] = {((i % G) * GRID - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL,
		                    ((i / G) * GRID - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, 1.0f};
		if (!where(ctx, d, &at[i][0], &at[i][1])) {
			at[i][0] = -1e6f;
		}
	}
	for (int y = 0; y < N; y++) {
		for (int x = 0; x < N; x++) {
			const float(*g)[2] = (const float(*)[2]) & at[(y / GRID) * G + x / GRID];
			const float fx = (float)(x % GRID) / GRID, fy = (float)(y % GRID) / GRID;
			float p[2];
			for (int i = 0; i < 2; i++) {
				p[i] = (g[0][i] * (1 - fx) + g[1][i] * fx) * (1 - fy) + (g[G][i] * (1 - fx) + g[G + 1][i] * fx) * fy;
			}
			if (p[0] >= 0 && p[1] >= 0 && p[0] < full_side - 1 && p[1] < full_side - 1) {
				view[(size_t)y * N + x] = (uint8_t)fmaxf(1.0f, sample(full, full_stride, p[0], p[1]) + 0.5f);
			}
		}
	}
	free(at);
	const int rim = NEAR + HALF + 2;
	struct place places[(N / CELL) * (N / CELL)];
	int n_places = 0;
	for (int cy = 0; cy < N / CELL; cy++) {
		for (int cx = 0; cx < N / CELL; cx++) {
			float strongest = 6.0f; // the same camera twice: faint things match too
			int px = -1, py = -1;
			for (int y = cy * CELL + 2; y < (cy + 1) * CELL; y += 4) {
				for (int x = cx * CELL + 2; x < (cx + 1) * CELL; x += 4) {
					if (x < rim || y < rim || x >= N - rim || y >= N - rim) {
						continue;
					}
					float a = 0, b = 0, c = 0;
					bool in = true;
					for (int dy = -HALF; dy <= HALF && in; dy += 2) {
						for (int dx = -HALF; dx <= HALF; dx += 2) {
							const uint8_t *p = view + (size_t)(y + dy) * N + x + dx;
							in = in && p[-1] != 0 && p[1] != 0 && p[-N] != 0 && p[N] != 0;
							const float gx = (float)p[1] - p[-1], gy = (float)p[N] - p[-N];
							a += gx * gx;
							b += gx * gy;
							c += gy * gy;
						}
					}
					const float e = ((a + c) - sqrtf((a - c) * (a - c) + 4 * b * b)) / 2 / 81;
					if (in && e > strongest) {
						strongest = e;
						px = x;
						py = y;
					}
				}
			}
			if (px >= 0) {
				places[n_places++] = (struct place){strongest, px, py};
			}
		}
	}
	qsort(places, (size_t)n_places, sizeof(places[0]), clearer);
	for (int i = 0; i < n_places && i < MOST; i++) {
		const int px = places[i].x, py = places[i].y;
		float p[AREA];
		int n = 0;
		for (int dy = -HALF; dy <= HALF; dy++) {
			for (int dx = -HALF; dx <= HALF; dx++) {
				p[n++] = view[(size_t)(py + dy) * N + px + dx];
			}
		}
		if (!patch_unit(p)) {
			continue;
		}
		t->tried++;
		float map[2 * NEAR + 1][2 * NEAR + 1], top_score = -1.0f, second = -1.0f;
		int bx = 0, by = 0;
		for (int y = 0; y <= 2 * NEAR; y++) {
			for (int x = 0; x <= 2 * NEAR; x++) {
				map[y][x] = alike_at(p, small, small_stride, px + x - NEAR, py + y - NEAR);
				if (map[y][x] > top_score) {
					top_score = map[y][x];
					bx = x;
					by = y;
				}
			}
		}
		for (int y = 0; y <= 2 * NEAR; y++) {
			for (int x = 0; x <= 2 * NEAR; x++) {
				second = (abs(x - bx) > 4 || abs(y - by) > 4) && map[y][x] > second ? map[y][x] : second;
			}
		}
		if (top_score < 0.85f || second > top_score - 0.01f || bx < 1 || by < 1 || bx >= 2 * NEAR || by >= 2 * NEAR) {
			continue;
		}
		const float x = px + bx - NEAR + between(map[by][bx - 1], top_score, map[by][bx + 1]);
		const float y = py + by - NEAR + between(map[by - 1][bx], top_score, map[by + 1][bx]);
		const int slot = (int)(t->total++ % PSVR2_TOP_TURN_MAX);
		t->n = t->n < PSVR2_TOP_TURN_MAX ? t->n + 1 : t->n;
		const float want[3] = {(px - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, (py - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, 1.0f};
		const float seen[3] = {(x - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, (y - PSVR2_SMALL_CENTRE) / PSVR2_SMALL_FOCAL, 1.0f};
		memcpy(t->want[slot], want, sizeof(want));
		memcpy(t->seen[slot], seen, sizeof(seen));
		unit(t->want[slot]);
		unit(t->seen[slot]);
	}
	free(view);
	if (t->n < 24) {
		return false;
	}
	float a[9], b[9], all[9], spread = 0, s;
	const int na = fit(t, 0, 2, a, &s), nb = fit(t, 1, 2, b, &s);
	t->inliers = fit(t, 0, 1, all, &spread);
	t->halves_deg = na >= 8 && nb >= 8 ? apart(a, b) : 180.0f;
	if (t->inliers >= 20 && t->inliers * 3 >= t->n * 2 && spread > 4.0f && t->halves_deg < 0.3f) {
		memcpy(t->turn, all, sizeof(all));
		t->done = true;
	}
	return t->done;
}
