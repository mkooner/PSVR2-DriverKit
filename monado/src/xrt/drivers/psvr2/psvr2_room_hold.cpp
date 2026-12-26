// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: takes the slide of the headset's own tracking out of the head position, from its pictures of the room.
 * @ingroup drv_psvr2
 */

#include "psvr2_room_hold.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace {

constexpr int kSide = PSVR2_ROOM_HOLD_SIDE;
constexpr int N = kSide / 2;          //!< compared at half size: the dark parts are mostly noise at full size
constexpr int kFlatten = 9;           //!< half the window the contrast is taken over
//! Lit by itself (a screen, a lamp): brighter than this many times the picture's middle brightness, and this much. Its
//! content isn't the room's, however well it's seen.
constexpr float kLit = 3.0f, kLitMore = 12.0f;
constexpr float kNoise = 0.10f, kNoiseMin = 0.7f, kNoiseMax = 2.0f; //!< of the middle brightness; grey levels: contrast below is noise
constexpr int kCell = 16;             //!< one patch at most in each cell
constexpr int kHalf = 6;              //!< half a patch
constexpr int kPatch = 2 * kHalf + 1;
constexpr int kReach = 10;            //!< how far around its predicted place a patch is looked for
constexpr float kAlike = 0.70f;       //!< correlation to count as found
constexpr float kClear = 0.06f;       //!< and this much better than anywhere else in reach
constexpr float kInlierPx = 0.8f;
constexpr float kPixelSigma = 0.25f;
constexpr int kMinAgree = 14;
constexpr float kMinShare = 0.5f;     //!< of the patches found again
constexpr int kMinParts = 5;          //!< of the picture's 16 parts
constexpr float kMaxSigmaM = 0.012f;
constexpr float kMaxTurn = 0.7f;      //!< rad/s: faster blurs
constexpr float kViewM = 0.12f, kViewRad = 0.30f; //!< a view is used within these
constexpr float kNearM = 0.05f, kNearRad = 0.16f; //!< farther from every view than these: a new one
constexpr int kFewAgree = 24;         //!< fewer: a new view, once a second at most
constexpr int64_t kViewEveryNs = 1000000000;
constexpr size_t kMaxViews = 60;
constexpr float kElsewhereM = 0.04f;  //!< the head may be this far from its position: compared from there too
constexpr float kJumpM = 0.08f;       //!< a step this large from one picture to the next may be a jump: no new view yet
constexpr int kJumpLooks = 10;        //!< pictures compared since without an answer (1 s): it was real movement
constexpr float kTurnSigma = 0.015f;  //!< rad: the head pose's own turn between two pictures
constexpr float kMountSigma = 0.05f;  //!< rad: how a camera is turned in the head, to begin with
constexpr float kMountMax = 0.10f;
constexpr float kPairApart = 0.079f;  //!< m: the two bottom cameras, from the factory's data
constexpr float kPairS = 0.30f;       //!< 1/m: a distance known better than this is

struct V3
{
	float x, y, z;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float len(V3 a) { return std::sqrt(dot(a, a)); }
V3 from(const xrt_vec3 &v) { return {v.x, v.y, v.z}; }
xrt_vec3 to(V3 v) { return xrt_vec3{v.x, v.y, v.z}; }

struct M3
{
	float m[9];
};
V3 operator*(const M3 &a, V3 v)
{
	return {a.m[0] * v.x + a.m[1] * v.y + a.m[2] * v.z, a.m[3] * v.x + a.m[4] * v.y + a.m[5] * v.z,
	        a.m[6] * v.x + a.m[7] * v.y + a.m[8] * v.z};
}
M3 operator*(const M3 &a, const M3 &b)
{
	M3 r;
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			r.m[i * 3 + j] = a.m[i * 3] * b.m[j] + a.m[i * 3 + 1] * b.m[3 + j] + a.m[i * 3 + 2] * b.m[6 + j];
		}
	}
	return r;
}
M3 transposed(const M3 &a)
{
	return {{a.m[0], a.m[3], a.m[6], a.m[1], a.m[4], a.m[7], a.m[2], a.m[5], a.m[8]}};
}
//! Turned by @p w (small).
M3 turned(V3 w)
{
	const float a = len(w);
	if (a < 1e-7f) {
		return {{1, 0, 0, 0, 1, 0, 0, 0, 1}};
	}
	const V3 k = w * (1.0f / a);
	const float s = std::sin(a), c = std::cos(a), t = 1 - c;
	return {{c + k.x * k.x * t, k.x * k.y * t - k.z * s, k.x * k.z * t + k.y * s, k.y * k.x * t + k.z * s, c + k.y * k.y * t,
	         k.y * k.z * t - k.x * s, k.z * k.x * t - k.y * s, k.z * k.y * t + k.x * s, c + k.z * k.z * t}};
}
M3 from(const xrt_quat &q)
{
	const float n = 1.0f / std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
	const float x = q.x * n, y = q.y * n, z = q.z * n, w = q.w * n;
	return {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 2 * (x * y + z * w),
	         1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 2 * (x * z - y * w), 2 * (y * z + x * w),
	         1 - 2 * (x * x + y * y)}};
}

//! Where a camera was: @ref R camera -> world.
struct Eye
{
	M3 R;
	V3 p;
	float fx, fy, cx, cy; //!< at half size
};

struct Picture
{
	std::vector<float> v;    //!< N x N, contrast
	std::vector<float> soft; //!< its brightness, only until its patches are found
	float lit;
	float at(int x, int y) const { return v[(size_t)y * N + x]; }
	float at(float x, float y) const
	{
		const int ix = (int)x, iy = (int)y;
		const float ax = x - ix, ay = y - iy;
		const float *p = &v[(size_t)iy * N + ix];
		return (p[0] * (1 - ax) + p[1] * ax) * (1 - ay) + (p[N] * (1 - ax) + p[N + 1] * ax) * ay;
	}
};

struct Patch
{
	float x, y;
	float near_;  //!< 1 / distance along the camera's axis (1/m)
	float near_s; //!< its uncertainty
	int seen, agreed;
	bool gone;
};

struct View
{
	int camera;
	M3 H; //!< the head then, in the corrected world
	V3 h;
	float fx, fy, cx, cy;
	Eye eye; //!< the camera, from these and its mount as it's known now
	int64_t ts;
	Picture picture;
	std::vector<Patch> patches;
	int paired;     //!< pictures of the other bottom camera tried for the distances
	float paired_with; //!< the mounts' difference the distances are for
	uint32_t used;
};

struct Found
{
	Patch *patch;
	float u, v;       //!< where it is
	float pu, pv;     //!< where it was predicted
	float J[2][6];    //!< d(u, v) / d(position, turn)
	float sx, sy;     //!< uncertainty from the distance's
	bool in;
};

/*!
 * The picture's contrast: at half size, each pixel against its surroundings (mean and spread, with a floor for the noise). A
 * wall at 18 of 255 beside a bright screen then has its marks as clear as the screen has.
 */
void
flatten(const uint8_t *px, Picture &out)
{
	std::vector<float> half((size_t)N * N);
	for (int y = 0; y < N; y++) {
		const uint8_t *a = px + (size_t)(2 * y) * kSide, *b = a + kSide;
		for (int x = 0; x < N; x++) {
			half[(size_t)y * N + x] = 0.25f * (float)(a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1]);
		}
	}
	// A small blur against the noise (1 2 1, both ways).
	std::vector<float> &soft = out.soft;
	float noise;
	soft = half;
	{
		std::vector<float> m = half;
		std::nth_element(m.begin(), m.begin() + (long)m.size() / 2, m.end());
		out.lit = kLit * m[m.size() / 2] + kLitMore;
		noise = std::clamp(kNoise * m[m.size() / 2], kNoiseMin, kNoiseMax);
	}
	for (int y = 1; y < N - 1; y++) {
		for (int x = 1; x < N - 1; x++) {
			const float *p = &half[(size_t)y * N + x];
			soft[(size_t)y * N + x] = (4 * p[0] + 2 * (p[-1] + p[1] + p[-N] + p[N]) + p[-N - 1] + p[-N + 1] + p[N - 1] + p[N + 1]) / 16.0f;
		}
	}
	const int W = N + 1;
	std::vector<double> s((size_t)W * W), ss((size_t)W * W);
	for (int y = 0; y < N; y++) {
		double r = 0, rr = 0;
		for (int x = 0; x < N; x++) {
			const double v = soft[(size_t)y * N + x];
			r += v;
			rr += v * v;
			s[(size_t)(y + 1) * W + x + 1] = s[(size_t)y * W + x + 1] + r;
			ss[(size_t)(y + 1) * W + x + 1] = ss[(size_t)y * W + x + 1] + rr;
		}
	}
	out.v.resize((size_t)N * N);
	for (int y = 0; y < N; y++) {
		const int y0 = std::max(0, y - kFlatten), y1 = std::min(N, y + kFlatten + 1);
		for (int x = 0; x < N; x++) {
			const int x0 = std::max(0, x - kFlatten), x1 = std::min(N, x + kFlatten + 1);
			const double n = (double)(x1 - x0) * (y1 - y0);
			auto box = [&](const std::vector<double> &t) {
				return t[(size_t)y1 * W + x1] - t[(size_t)y0 * W + x1] - t[(size_t)y1 * W + x0] + t[(size_t)y0 * W + x0];
			};
			const double mean = box(s) / n, var = std::max(0.0, box(ss) / n - mean * mean);
			out.v[(size_t)y * N + x] = (float)((soft[(size_t)y * N + x] - mean) / (std::sqrt(var) + noise));
		}
	}
}

bool
lit(const Picture &p, int x, int y)
{
	for (int j = -kHalf; j <= kHalf; j += 1) {
		for (int i = -kHalf; i <= kHalf; i += 1) {
			if (p.soft[(size_t)(y + j) * N + x + i] > p.lit) {
				return true;
			}
		}
	}
	return false;
}

//! The clearest corner of each cell, if there is one.
void
find_patches(const Picture &p, std::vector<Patch> &out)
{
	std::vector<float> xx((size_t)N * N), xy((size_t)N * N), yy((size_t)N * N);
	for (int y = 1; y < N - 1; y++) {
		for (int x = 1; x < N - 1; x++) {
			const float gx = 0.5f * (p.at(x + 1, y) - p.at(x - 1, y)), gy = 0.5f * (p.at(x, y + 1) - p.at(x, y - 1));
			const size_t i = (size_t)y * N + x;
			xx[i] = gx * gx;
			xy[i] = gx * gy;
			yy[i] = gy * gy;
		}
	}
	const int edge = kHalf + 4, r = 4;
	out.clear();
	for (int cy = 0; cy + kCell <= N; cy += kCell) {
		for (int cx = 0; cx + kCell <= N; cx += kCell) {
			float best = 0.010f;
			int bx = -1, by = -1;
			for (int y = std::max(cy, edge); y < std::min(cy + kCell, N - edge); y += 1) {
				for (int x = std::max(cx, edge); x < std::min(cx + kCell, N - edge); x += 1) {
					float a = 0, b = 0, c = 0;
					for (int j = -r; j <= r; j += 2) {
						for (int i = -r; i <= r; i += 2) {
							const size_t k = (size_t)(y + j) * N + x + i;
							a += xx[k];
							b += xy[k];
							c += yy[k];
						}
					}
					const float e = 0.5f * (a + c - std::sqrt((a - c) * (a - c) + 4 * b * b)) / 25.0f;
					if (e > best && !lit(p, x, y)) {
						best = e;
						bx = x;
						by = y;
					}
				}
			}
			if (bx >= 0) {
				out.push_back(Patch{(float)bx, (float)by, 1.0f, 0.7f, 0, 0, false});
			}
		}
	}
}

V3
ray(const Eye &e, float x, float y)
{
	return {(x - e.cx) / e.fx, (y - e.cy) / e.fy, 1.0f};
}

//! Where (@p x, @p y) of @p a, @p near_ away, is in @p b; false behind it. @p out_c: in @p b's axes, scaled by the distance in @p a.
bool
place(const Eye &a, const Eye &b, float x, float y, float near_, float *u, float *v, V3 *out_c = nullptr)
{
	const V3 w = a.R * ray(a, x, y) + (a.p - b.p) * near_;
	const V3 c = transposed(b.R) * w;
	if (c.z < 0.2f) {
		return false;
	}
	*u = b.fx * c.x / c.z + b.cx;
	*v = b.fy * c.y / c.z + b.cy;
	if (out_c != nullptr) {
		*out_c = c;
	}
	return true;
}

//! @p view's patch as @p b would see it (turned and tilted), zero mean and unit length. False if it leaves the picture.
bool
patch_for(const View &view, const Eye &b, const Patch &t, float out[kPatch * kPatch])
{
	float u, v, ux, vx, uy, vy;
	const float d = (float)kHalf;
	if (!place(view.eye, b, t.x, t.y, t.near_, &u, &v) || !place(view.eye, b, t.x + d, t.y, t.near_, &ux, &vx) ||
	    !place(view.eye, b, t.x, t.y + d, t.near_, &uy, &vy)) {
		return false;
	}
	const float a = (ux - u) / d, c = (vx - v) / d, bb = (uy - u) / d, e = (vy - v) / d;
	const float det = a * e - bb * c;
	if (det < 0.4f || det > 2.5f) {
		return false;
	}
	float sum = 0;
	for (int j = -kHalf; j <= kHalf; j++) {
		for (int i = -kHalf; i <= kHalf; i++) {
			const float x = t.x + (e * i - bb * j) / det, y = t.y + (-c * i + a * j) / det;
			if (x < 1 || y < 1 || x > N - 3 || y > N - 3) {
				return false;
			}
			sum += out[(j + kHalf) * kPatch + i + kHalf] = view.picture.at(x, y);
		}
	}
	const float mean = sum / (kPatch * kPatch);
	float n = 0;
	for (int i = 0; i < kPatch * kPatch; i++) {
		out[i] -= mean;
		n += out[i] * out[i];
	}
	if (n < 1.0f) {
		return false;
	}
	n = 1.0f / std::sqrt(n);
	for (int i = 0; i < kPatch * kPatch; i++) {
		out[i] *= n;
	}
	return true;
}

float
alike(const Picture &p, const float t[kPatch * kPatch], int x, int y)
{
	float s = 0, ss = 0, st = 0;
	for (int j = 0; j < kPatch; j++) {
		const float *q = &p.v[(size_t)(y - kHalf + j) * N + x - kHalf], *r = t + j * kPatch;
		for (int i = 0; i < kPatch; i++) {
			s += q[i];
			ss += q[i] * q[i];
			st += q[i] * r[i];
		}
	}
	const float var = ss - s * s / (kPatch * kPatch);
	return var > 1.0f ? st / std::sqrt(var) : 0.0f;
}

float
peak(float a, float b, float c)
{
	const float d = a - 2 * b + c;
	return d < -1e-6f ? std::clamp(0.5f * (a - c) / d, -0.5f, 0.5f) : 0.0f;
}

//! Looks for @p t around (@p u, @p v), @p rx, @p ry each way. The place in @p u, @p v.
bool
find_patch(const Picture &p, const float t[kPatch * kPatch], int rx, int ry, float *u, float *v)
{
	constexpr int kMax = 2 * 30 + 1;
	static thread_local float score[(2 * kReach + 1) * kMax];
	const int cx = (int)std::lround(*u), cy = (int)std::lround(*v), w = 2 * rx + 1, h = 2 * ry + 1;
	const int e = kHalf + 1;
	float best = -1;
	int bi = 0, bj = 0;
	for (int j = 0; j < h; j++) {
		for (int i = 0; i < w; i++) {
			const int x = cx - rx + i, y = cy - ry + j;
			const float s = x >= e && y >= e && x < N - e && y < N - e ? alike(p, t, x, y) : -1.0f;
			score[j * w + i] = s;
			if (s > best) {
				best = s;
				bi = i;
				bj = j;
			}
		}
	}
	if (best < kAlike || bi == 0 || bi == w - 1 || (ry > 1 && (bj == 0 || bj == h - 1))) {
		return false;
	}
	for (int j = 0; j < h; j++) {
		for (int i = 0; i < w; i++) {
			if (std::max(std::abs(i - bi), std::abs(j - bj)) > 3 && score[j * w + i] > best - kClear) {
				return false;
			}
		}
	}
	const float *s = &score[bj * w + bi];
	*u = (float)(cx - rx + bi) + peak(s[-1], s[0], s[1]);
	*v = (float)(cy - ry + bj) + (bj > 0 && bj < h - 1 ? peak(s[-w], s[0], s[w]) : 0.0f);
	return true;
}

//! Solves A x = b (n x n, symmetric positive). @p inverse too if not NULL.
bool
solve(int n, double A[6][6], const double b[6], double x[6], double inverse[6][6])
{
	double m[6][13];
	for (int i = 0; i < n; i++) {
		for (int j = 0; j < n; j++) {
			m[i][j] = A[i][j];
			m[i][n + 1 + j] = i == j ? 1.0 : 0.0;
		}
		m[i][n] = b[i];
	}
	for (int c = 0; c < n; c++) {
		int p = c;
		for (int r = c + 1; r < n; r++) {
			p = std::fabs(m[r][c]) > std::fabs(m[p][c]) ? r : p;
		}
		if (std::fabs(m[p][c]) < 1e-9) {
			return false;
		}
		std::swap(m[p], m[c]);
		for (int r = 0; r < n; r++) {
			if (r != c) {
				const double f = m[r][c] / m[c][c];
				for (int k = c; k < 2 * n + 1; k++) {
					m[r][k] -= f * m[c][k];
				}
			}
		}
	}
	for (int i = 0; i < n; i++) {
		x[i] = m[i][n] / m[i][i];
		for (int j = 0; inverse != nullptr && j < n; j++) {
			inverse[i][j] = m[i][n + 1 + j] / m[i][i];
		}
	}
	return true;
}

} // namespace

struct psvr2_room_hold
{
	M3 to_head[PSVR2_ROOM_HOLD_CAMERAS];
	V3 at[PSVR2_ROOM_HOLD_CAMERAS];
	bool known[PSVR2_ROOM_HOLD_CAMERAS] = {};
	//! What the mount's turn is off by, learned from what's left of the head's turns (normal equations).
	struct Learn
	{
		double A[3][3] = {}, b[3] = {};
		V3 off = {0, 0, 0};
	} learn[PSVR2_ROOM_HOLD_CAMERAS];
	std::vector<std::unique_ptr<View>> views;
	int64_t view_ts[PSVR2_ROOM_HOLD_CAMERAS] = {};
	uint32_t looks = 0;
	uint32_t dice = 1;
	//! The headset's own position (without the correction), from picture to picture.
	struct
	{
		bool have = false;
		V3 last = {0, 0, 0};
		V3 slide = {0, 0, 0}; //!< to add to it, as last measured
		V3 step = {0, 0, 0};  //!< its largest step since then
		int tried = 0;        //!< pictures compared since that step
	} own;

	int
	roll(int n)
	{
		dice = dice * 1664525u + 1013904223u; // no randomness between runs
		return (int)((dice >> 8) % (uint32_t)n);
	}

	Eye
	eye(int camera, const M3 &H, V3 h, float fx, float fy, float cx, float cy) const
	{
		return Eye{H * to_head[camera] * turned(learn[camera].off), h + H * at[camera], fx, fy, cx, cy};
	}
	Eye
	eye(const psvr2_room_picture &p) const
	{
		return eye(p.camera, from(p.head.orientation), from(p.head.position), p.fx * 0.5f, p.fy * 0.5f,
		           (p.cx - 0.5f) * 0.5f, (p.cy - 0.5f) * 0.5f);
	}

	/*!
	 * A camera mounted @c off from what's known sees every turn D of the head as off - D^T off more than it should: @p left
	 * is that, for one picture and view.
	 */
	void
	learn_mount(int camera, const M3 &D, V3 left)
	{
		Learn &l = learn[camera];
		const M3 Dt = transposed(D);
		// left + (I - D^T) off = (I - D^T) all
		const V3 z = left + l.off - Dt * l.off;
		const double w = 1.0 / (0.006 * 0.006);
		double G[3][3];
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				G[i][j] = (i == j ? 1.0 : 0.0) - Dt.m[i * 3 + j];
			}
		}
		const double zz[3] = {z.x, z.y, z.z};
		double A[6][6] = {}, B[6] = {}, x[6] = {};
		for (int i = 0; i < 3; i++) {
			for (int k = 0; k < 3; k++) {
				l.b[i] += w * G[k][i] * zz[k];
				for (int j = 0; j < 3; j++) {
					l.A[i][j] += w * G[k][i] * G[k][j];
				}
			}
		}
		for (int i = 0; i < 3; i++) {
			B[i] = l.b[i];
			for (int j = 0; j < 3; j++) {
				A[i][j] = l.A[i][j] + (i == j ? 1.0 / (kMountSigma * kMountSigma) : 0.0);
			}
		}
		if (solve(3, A, B, x, nullptr)) {
			const V3 o = {(float)x[0], (float)x[1], (float)x[2]};
			const float n = len(o);
			l.off = n > kMountMax ? o * (kMountMax / n) : o;
		}
	}

	void
	add_view(const psvr2_room_picture &p, const Eye &e, V3 off, Picture &&picture)
	{
		if (views.size() >= kMaxViews) {
			auto old = std::min_element(views.begin(), views.end(), [](const auto &a, const auto &b) { return a->used < b->used; });
			views.erase(old);
		}
		auto v = std::make_unique<View>();
		v->camera = p.camera;
		v->H = from(p.head.orientation);
		v->h = from(p.head.position) + off;
		v->fx = e.fx;
		v->fy = e.fy;
		v->cx = e.cx;
		v->cy = e.cy;
		v->eye = e;
		v->ts = p.ts;
		v->picture = std::move(picture);
		v->paired = 0;
		v->paired_with = learn[0].off.y - learn[1].off.y;
		v->used = looks;
		find_patches(v->picture, v->patches);
		v->picture.soft = {};
		view_ts[p.camera] = p.ts;
		views.push_back(std::move(v));
	}

	/*!
	 * Distances of @p view's patches from a picture of the other bottom camera, taken at nearly the same moment or with the
	 * position measured: the headset's position isn't what they rest on.
	 */
	void
	pair(View &view, const Eye &e, const Picture &picture)
	{
		view.paired++;
		for (Patch &t : view.patches) {
			if (t.gone || t.near_s < kPairS) {
				continue;
			}
			// Along the line it can be on, from 25 cm to far away.
			float u0, v0, u1, v1, tmpl[kPatch * kPatch];
			Patch mid = t;
			mid.near_ = 1.0f;
			if (!place(view.eye, e, t.x, t.y, 0.0f, &u0, &v0) || !place(view.eye, e, t.x, t.y, 4.0f, &u1, &v1) ||
			    !patch_for(view, e, mid, tmpl)) {
				continue;
			}
			const float du = u1 - u0, dv = v1 - v0, l = std::hypot(du, dv);
			if (l < 12.0f) {
				continue;
			}
			float best = -1, second = -1, at_best = 0;
			const int steps = (int)std::ceil(l);
			std::vector<float> s((size_t)steps + 1, -1.0f);
			for (int k = 0; k <= steps; k++) {
				const float f = (float)k / steps;
				const int x = (int)std::lround(u0 + du * f), y = (int)std::lround(v0 + dv * f);
				for (int off = -1; off <= 1; off++) { // the line itself is a pixel or so off
					const int xx = std::fabs(du) > std::fabs(dv) ? x : x + off, yy = std::fabs(du) > std::fabs(dv) ? y + off : y;
					if (xx > kHalf && yy > kHalf && xx < N - kHalf - 1 && yy < N - kHalf - 1) {
						s[k] = std::max(s[k], alike(picture, tmpl, xx, yy));
					}
				}
				if (s[k] > best) {
					best = s[k];
					at_best = (float)k;
				}
			}
			for (int k = 0; k <= steps; k++) {
				if (std::fabs((float)k - at_best) > 3) {
					second = std::max(second, s[k]);
				}
			}
			const int k = (int)at_best;
			if (best < kAlike || second > best - kClear || k == 0 || k == steps) {
				continue;
			}
			// The place along the line isn't quite linear in 1/distance (the cameras' axes differ): find it.
			const float want = (at_best + peak(s[k - 1], s[k], s[k + 1])) / steps;
			const float wu = u0 + du * want, wv = v0 + dv * want;
			float near_ = 4.0f * want;
			for (int i = 0; i < 4; i++) {
				float u, v, u2, v2;
				if (!place(view.eye, e, t.x, t.y, near_, &u, &v) || !place(view.eye, e, t.x, t.y, near_ + 0.01f, &u2, &v2)) {
					break;
				}
				const float g = ((u2 - u) * du + (v2 - v) * dv) / l / 0.01f;
				if (g < 1.0f) {
					break;
				}
				near_ += ((wu - u) * du + (wv - v) * dv) / l / g;
			}
			if (near_ < 0.02f || near_ > 4.0f) {
				continue;
			}
			t.near_ = near_;
			t.near_s = 0.04f + 0.05f * near_;
		}
	}

	//! Where the head was, from @p view. False if the patches don't say.
	bool
	compare(View &view, const Eye &e, const Picture &picture, V3 *off, psvr2_room_hold_info *info)
	{
		std::vector<Found> f;
		std::vector<Patch *> missing;
		int patches = 0;
		for (Patch &t : view.patches) {
			if (t.gone) {
				continue;
			}
			float tmpl[kPatch * kPatch];
			Found n = {};
			V3 c;
			if (!place(view.eye, e, t.x, t.y, t.near_, &n.pu, &n.pv, &c) || n.pu < kHalf + 3 || n.pv < kHalf + 3 ||
			    n.pu > N - kHalf - 4 || n.pv > N - kHalf - 4 || !patch_for(view, e, t, tmpl)) {
				continue;
			}
			patches++;
			n.u = n.pu;
			n.v = n.pv;
			if (!find_patch(picture, tmpl, kReach, kReach, &n.u, &n.v)) {
				missing.push_back(&t);
				continue;
			}
			n.patch = &t;
			const M3 Rt = transposed(e.R);
			const float iz = 1.0f / c.z, x = c.x * iz, y = c.y * iz;
			const V3 du = {e.fx * iz, 0, -e.fx * x * iz}, dv = {0, e.fy * iz, -e.fy * y * iz};
			for (int k = 0; k < 3; k++) {
				// The camera moves by d: the point by -d (scaled as c is), in the camera's axes.
				const V3 m = V3{Rt.m[k], Rt.m[3 + k], Rt.m[6 + k]} * -t.near_;
				n.J[0][k] = dot(du, m);
				n.J[1][k] = dot(dv, m);
			}
			// The camera turns by w (its own axes): the point by -w x c.
			const V3 turn[3] = {{0, c.z, -c.y}, {-c.z, 0, c.x}, {c.y, -c.x, 0}};
			for (int k = 0; k < 3; k++) {
				n.J[0][3 + k] = dot(du, turn[k]);
				n.J[1][3 + k] = dot(dv, turn[k]);
			}
			// What the distance's uncertainty does to the place: nothing while the head is where the view was taken.
			const V3 dn = Rt * (view.eye.p - e.p);
			n.sx = dot(du, dn) * t.near_s;
			n.sy = dot(dv, dn) * t.near_s;
			f.push_back(n);
		}
		info->patches = patches;
		info->found = (int)f.size();
		info->agree = 0;
		if ((int)f.size() < kMinAgree) {
			return false;
		}

		auto left = [](const Found &n, const double x[6], float *ru, float *rv) {
			*ru = n.u - n.pu;
			*rv = n.v - n.pv;
			for (int k = 0; k < 6; k++) {
				*ru -= n.J[0][k] * (float)x[k];
				*rv -= n.J[1][k] * (float)x[k];
			}
		};
		auto fits = [&](const Found &n, const double x[6]) {
			float ru, rv;
			left(n, x, &ru, &rv);
			const float lim = kInlierPx + 2.0f * std::hypot(n.sx, n.sy);
			return ru * ru + rv * rv < std::min(lim * lim, 6.25f);
		};
		// The position most of them agree on, from two at a time (the turn is the head pose's).
		double best[6] = {};
		int most = 0;
		for (const Found &n : f) {
			most += fits(n, best) ? 1 : 0;
		}
		for (int tries = 0; tries < 200; tries++) {
			const Found &a = f[(size_t)roll((int)f.size())], &b = f[(size_t)roll((int)f.size())];
			if (&a == &b) {
				continue;
			}
			double A[6][6] = {}, B[6] = {}, x[6] = {};
			for (int k = 0; k < 3; k++) {
				A[k][k] = 1e-2;
			}
			for (const Found *n : {&a, &b}) {
				const float r[2] = {n->u - n->pu, n->v - n->pv};
				for (int q = 0; q < 2; q++) {
					for (int i = 0; i < 3; i++) {
						B[i] += n->J[q][i] * r[q];
						for (int j = 0; j < 3; j++) {
							A[i][j] += n->J[q][i] * n->J[q][j];
						}
					}
				}
			}
			if (!solve(3, A, B, x, nullptr)) {
				continue;
			}
			int agree = 0;
			for (const Found &n : f) {
				agree += fits(n, x) ? 1 : 0;
			}
			if (agree > most) {
				most = agree;
				memcpy(best, x, sizeof(best));
			}
		}
		// All that agree together, with the head pose's turn let go a little.
		double inverse[6][6];
		for (int it = 0; it < 4; it++) {
			double A[6][6] = {}, B[6] = {}, x[6];
			for (int k = 0; k < 3; k++) {
				A[k][k] = 1.0; // 1 m
				A[3 + k][3 + k] = 1.0 / (kTurnSigma * kTurnSigma);
			}
			for (Found &n : f) {
				n.in = fits(n, best);
				if (!n.in) {
					continue;
				}
				float r[2];
				left(n, best, &r[0], &r[1]);
				const float d2 = (r[0] * r[0] + r[1] * r[1]) / (kInlierPx * kInlierPx);
				const float s[2] = {n.sx, n.sy}, o[2] = {n.u - n.pu, n.v - n.pv};
				for (int q = 0; q < 2; q++) {
					const double w = 1.0 / ((kPixelSigma * kPixelSigma + s[q] * s[q]) * (1.0 + d2));
					for (int i = 0; i < 6; i++) {
						B[i] += w * n.J[q][i] * o[q];
						for (int j = 0; j < 6; j++) {
							A[i][j] += w * n.J[q][i] * n.J[q][j];
						}
					}
				}
			}
			if (!solve(6, A, B, x, inverse)) {
				return false;
			}
			memcpy(best, x, sizeof(best));
		}
		int agree = 0;
		bool part[16] = {};
		for (Found &n : f) {
			n.in = fits(n, best);
			agree += n.in ? 1 : 0;
			if (n.in) {
				part[std::min(3, (int)n.v * 4 / N) * 4 + std::min(3, (int)n.u * 4 / N)] = true;
			}
		}
		info->agree = agree;
		const int parts = (int)std::count(part, part + 16, true);
		info->sigma_m = (float)std::sqrt(std::max({inverse[0][0], inverse[1][1], inverse[2][2]}));
		if (agree < kMinAgree || (float)agree < kMinShare * (float)f.size() || parts < kMinParts || info->sigma_m > kMaxSigmaM) {
			return false;
		}
		// Those that don't stay with the room go: hands, chairs.
		for (Found &n : f) {
			n.patch->seen++;
			n.patch->agreed += n.in ? 1 : 0;
		}
		for (Patch *t : missing) { // not without an answer: then the position it was looked for from may be what's wrong
			t->seen++;
		}
		for (Patch &t : view.patches) {
			t.gone = t.gone || (t.seen >= 6 && t.agreed * 3 < t.seen);
		}
		*off = {(float)best[0], (float)best[1], (float)best[2]};
		learn_mount(view.camera, transposed(view.eye.R) * e.R, V3{(float)best[3], (float)best[4], (float)best[5]});
		return true;
	}

	struct Near
	{
		View *view;
		float far_;
		bool close;
	};

	//! The views @p camera has from about @p e, the oldest first among those as near.
	std::vector<Near>
	views_near(int camera, const Eye &e)
	{
		std::vector<Near> near_;
		for (auto &v : views) {
			if (v->camera != camera) {
				continue;
			}
			const float d = len(v->eye.p - e.p);
			const M3 T = transposed(v->eye.R) * e.R;
			const float a = std::acos(std::clamp((T.m[0] + T.m[4] + T.m[8] - 1.0f) * 0.5f, -1.0f, 1.0f));
			if (d < kViewM && a < kViewRad) {
				near_.push_back({v.get(), std::max(d / kNearM, a / kNearRad), d < kNearM && a < kNearRad});
			}
		}
		std::stable_sort(near_.begin(), near_.end(), [](const Near &a, const Near &b) {
			return a.close != b.close ? a.close : (a.close ? a.view->ts < b.view->ts : a.far_ < b.far_);
		});
		return near_;
	}

	void
	look(const psvr2_room_picture &p, psvr2_room_hold_info *info)
	{
		*info = {};
		info->views = (int)views.size();
		// Also for a picture that isn't compared: a jump can come while the head turns fast.
		const V3 added = from(p.added), raw = from(p.head.position) - added;
		const V3 step = own.have ? raw - own.last : V3{0, 0, 0};
		if (len(step) > len(own.step)) {
			own.step = step;
			own.tried = 0;
		}
		own.last = raw;
		own.have = true;
		if (p.camera < 0 || p.camera >= PSVR2_ROOM_HOLD_CAMERAS || !known[p.camera] || !(p.fx > 50.0f) || !(p.fy > 50.0f) ||
		    p.turn_rad_s > kMaxTurn) {
			return;
		}
		looks++;
		Picture picture;
		flatten(p.pixels, picture);
		Eye e = eye(p);

		for (auto &v : views) {
			v->eye = eye(v->camera, v->H, v->h, v->fx, v->fy, v->cx, v->cy);
			// Distances were measured with the mounts as known then: the pair turned by this much more sees them so much nearer.
			const float now = learn[0].off.y - learn[1].off.y, d = (now - v->paired_with) / kPairApart;
			v->paired_with = now;
			for (Patch &t : v->patches) {
				t.near_ = t.near_s < kPairS ? std::max(t.near_ + d, 0.02f) : t.near_;
			}
		}
		const std::vector<Near> near_ = views_near(p.camera, e);

		V3 off = {0, 0, 0};
		bool measured = false, close = false;
		for (size_t i = 0; i < near_.size() && i < 3 && !measured; i++) {
			measured = compare(*near_[i].view, e, picture, &off, info);
			if (measured) {
				near_[i].view->used = looks;
				close = near_[i].close;
			}
		}
		// Where the head is if that largest step wasn't its own: the pictures say which it was.
		const V3 elsewhere = own.slide - own.step - added;
		if (!measured && len(elsewhere) > kElsewhereM) {
			Eye e2 = e;
			e2.p = e.p + elsewhere;
			const std::vector<Near> there = views_near(p.camera, e2);
			psvr2_room_hold_info info2 = *info;
			for (size_t i = 0; i < there.size() && i < 3 && !measured; i++) {
				measured = compare(*there[i].view, e2, picture, &off, &info2);
				if (measured) {
					off = elsewhere + off;
					there[i].view->used = looks;
					close = there[i].far_ < 1.0f && len(there[i].view->eye.p - (e.p + off)) < kNearM;
					*info = info2;
				}
			}
		}
		if (measured) {
			own.slide = added + off;
			own.step = {0, 0, 0};
			own.tried = 0;
			info->result = PSVR2_ROOM_HOLD_MEASURED;
			info->off = to(off);
			e.p = e.p + off;
		} else {
			own.tried++;
			info->result = near_.empty() ? PSVR2_ROOM_HOLD_NEW_VIEW : PSVR2_ROOM_HOLD_UNSURE;
		}

		// Distances for the other bottom camera's latest view.
		if (p.camera < 2) {
			for (auto &v : views) {
				if (v->camera == 1 - p.camera && v->paired < 6 && (std::llabs(p.ts - v->ts) < 400000000 || measured)) {
					const M3 T = transposed(v->eye.R) * e.R;
					if (T.m[8] > 0.95f && len(v->eye.p - e.p) < 0.2f) {
						pair(*v, e, picture);
					}
				}
			}
		}

		const bool due = view_ts[p.camera] == 0 || p.ts - view_ts[p.camera] > kViewEveryNs;
		// A view kept at a wrong place would hold the head there.
		const bool jumped = !measured && len(own.step) > kJumpM && own.tried < kJumpLooks;
		if (!jumped && ((near_.empty() && !measured) || (due && (!measured || !close || info->agree < kFewAgree)))) {
			add_view(p, e, off, std::move(picture));
		}
		info->views = (int)views.size();
	}
};

extern "C" struct psvr2_room_hold *
psvr2_room_hold_create(void)
{
	return new psvr2_room_hold();
}

extern "C" void
psvr2_room_hold_destroy(struct psvr2_room_hold **h)
{
	delete *h;
	*h = nullptr;
}

extern "C" void
psvr2_room_hold_set_camera(struct psvr2_room_hold *h, int camera, const float to_head[9], const struct xrt_vec3 *position)
{
	memcpy(h->to_head[camera].m, to_head, sizeof(h->to_head[camera].m));
	h->at[camera] = from(*position);
	h->known[camera] = true;
}

extern "C" void
psvr2_room_hold_reset(struct psvr2_room_hold *h)
{
	h->views.clear();
	memset(h->view_ts, 0, sizeof(h->view_ts));
	h->own = {};
}

extern "C" void
psvr2_room_hold_look(struct psvr2_room_hold *h, const struct psvr2_room_picture *picture, struct psvr2_room_hold_info *out)
{
	h->look(*picture, out);
}

/*
 *
 * The correction.
 *
 */

namespace {
/*!
 * Of a measurement, on the slide and its speed. One is 1-2 cm off, and a tracked position slides slowly: at 0.5 and 0.10 the
 * noise alone moved the view 48 cm back and forth in 51 s, up to 4.6 cm/s (the 68 s recording); so 6 cm, at most 0.5 cm/s,
 * and a slide of 5 cm in 20 s still within 2 cm.
 */
constexpr float kGain = 0.05f, kRateGain = 0.0f;
constexpr float kFarM = 0.03f;                    //!< farther off than this isn't the slide going on: wait for more
constexpr int kFarCount = 3;
constexpr float kFollowS = 0.12f;
constexpr float kMaxRate = 0.15f;                 //!< m/s: the headset's slides are slower (faster ones are held already)
constexpr float kMaxStep = 0.01f;                 //!< m/s, beyond the slide's own speed
constexpr float kRateLastsS = 0.5f;               //!< without measurements
} // namespace

extern "C" struct xrt_vec3
psvr2_room_correction_added(const struct psvr2_room_correction *c, int64_t ts)
{
	struct xrt_vec3 added = {0, 0, 0};
	const uint32_t n = std::min<uint32_t>(c->past_count, 64);
	for (uint32_t i = 0; i < n; i++) {
		const auto &p = c->past[(c->past_count - 1 - i) % 64];
		added = p.added;
		if (p.ts <= ts) {
			break;
		}
	}
	return added;
}

extern "C" bool
psvr2_room_correction_measured(struct psvr2_room_correction *c, int64_t ts, const struct xrt_vec3 *off)
{
	// The position passed on had what was added then.
	const V3 want = from(psvr2_room_correction_added(c, ts)) + from(*off);
	const float dt = c->ts != 0 ? std::clamp((float)((double)(ts - c->ts) * 1e-9), 0.0f, 1.0f) : 0.0f;
	const V3 now = from(c->slide) + from(c->rate) * dt;
	const V3 miss = want - now;
	if (len(miss) > kFarM) {
		const bool same = c->far_count > 0 && len(want - from(c->far_off)) < kFarM;
		c->far_count = same ? c->far_count + 1 : 1;
		c->far_off = to(want);
		if (c->far_count < kFarCount) {
			c->refused++;
			return false;
		}
		c->slide = to(want);
		c->rate = to(V3{0, 0, 0});
	} else {
		c->slide = to(now + miss * kGain);
		V3 rate = from(c->rate) + miss * (dt > 0.02f ? kRateGain / dt : 0.0f);
		const float l = len(rate);
		c->rate = to(l > kMaxRate ? rate * (kMaxRate / l) : rate);
	}
	c->far_count = 0;
	c->ts = ts;
	c->used++;
	return true;
}

extern "C" void
psvr2_room_correction_forget(struct psvr2_room_correction *c)
{
	c->slide = c->now;
	c->rate = to(V3{0, 0, 0});
	c->ts = 0;
	c->far_count = 0;
}

extern "C" struct xrt_vec3
psvr2_room_correction_step(struct psvr2_room_correction *c, int64_t ts)
{
	const float dt = c->now_ts != 0 ? std::clamp((float)((double)(ts - c->now_ts) * 1e-9), 0.0f, 0.1f) : 0.0f;
	c->now_ts = ts;
	if (c->ts != 0) {
		// The slide goes on between measurements, and stops counting when they stop.
		const float since = std::max(0.0f, (float)((double)(ts - c->ts) * 1e-9));
		const V3 want = from(c->slide) + from(c->rate) * (kRateLastsS * (1.0f - std::exp(-since / kRateLastsS)));
		V3 step = (want - from(c->now)) * (1.0f - std::exp(-dt / kFollowS));
		const float l = len(step), most = (len(from(c->rate)) + kMaxStep) * dt;
		if (l > most) {
			step = step * (most / l);
		}
		c->now = to(from(c->now) + step);
	}
	c->past[c->past_count % 64].ts = ts;
	c->past[c->past_count % 64].added = c->now;
	c->past_count++;
	return c->now;
}
