// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Makes the hand's skin (hv_hand_mesh.inc): some seconds, so it is made once, by psvr2-hand-make, and kept.
 *
 * Continuous surfaces, not a sum of balls: the palm and wrist are one loft, each finger one sweep along a curve through
 * its joints, melted together where they meet. The solid is blurred on a grid (not between the fingers), its surface
 * found by surface nets and faired, and the bones' weights are spread along the skin, never across a gap. It is made in
 * @ref bindPose: fingers apart and half bent, so webs come out clean and no pose stretches it far.
 */
#pragma once

#include "hv_model.hpp"

namespace hv {
namespace make {

inline float mm(float x) { return x * 0.001f; }

inline float capsule(V p, V a, V e, float r0, float r1)
{
	const V d = e - a;
	const float t = std::clamp(dot(p - a, d) / dot(d, d), 0.0f, 1.0f);
	return len(p - a - d * t) - (r0 + (r1 - r0) * t);
}

//! The smaller of two distances, rounded over @p k.
inline float melt(float a, float b, float k)
{
	const float h = std::max(k - std::fabs(a - b), 0.0f) / k;
	return std::min(a, b) - h * h * h * k / 6;
}

//! A cubic through a table.
template <int N> float curve(const float (&x)[N], const float (&y)[N], float t)
{
	if (t <= x[0]) {
		return y[0];
	}
	if (t >= x[N - 1]) {
		return y[N - 1];
	}
	int i = 0;
	while (t > x[i + 1]) {
		i++;
	}
	auto slope = [&](int k) {
		const int a = std::max(0, k - 1), b = std::min(N - 1, k + 1);
		return (y[b] - y[a]) / (x[b] - x[a]);
	};
	const float h = x[i + 1] - x[i], u = (t - x[i]) / h, u2 = u * u, u3 = u2 * u;
	return (2 * u3 - 3 * u2 + 1) * y[i] + (u3 - 2 * u2 + u) * h * slope(i) + (3 * u2 - 2 * u3) * y[i + 1] +
	       (u3 - u2) * h * slope(i + 1);
}

inline float bell(float x) { return std::exp(-x * x); }
inline float ease(float x)
{
	x = std::clamp(x, 0.0f, 1.0f);
	return x * x * (3 - 2 * x);
}

//! A right hand.
struct Solid
{
	struct Sample
	{
		V c;
		float r;
	};
	const Pose rest = bindPose(false);
	float radius[5][4]; //!< at a finger's joints, knuckle (the thumb: its root) to tip
	V up[5];            //!< the nail's side of each fingertip
	std::vector<Sample> path[5];

	V joint(int f, int i) const { return rest.p[(f == 0 ? 2 : 2 + f * 5) + i]; }

	Solid()
	{
		static const float own[5][4] = {{16.5f, 14.6f, 12.8f, 9.0f},
		                                {12.6f, 11.3f, 9.9f, 7.4f},
		                                {12.8f, 11.6f, 10.1f, 7.5f},
		                                {12.2f, 10.9f, 9.5f, 7.1f},
		                                {10.8f, 9.4f, 8.3f, 6.3f}};
		for (int f = 0; f < 5; f++) {
			for (int i = 0; i < 4; i++) {
				radius[f][i] = mm(own[f][i]) * (f == 0 ? 0.92f * 0.92f : 0.90f) * (1 - 0.06f * i / 3.0f);
			}
			const V d = unit(joint(f, 3) - joint(f, 2));
			const V u = f == 0 ? unit(V{-0.55f, 0.80f, 0.15f}) : V{0, 1, 0};
			up[f] = unit(u - d * dot(u, d));
			sweep(f);
		}
	}

	void sweep(int f)
	{
		const V d = unit(joint(f, 3) - joint(f, 2));
		const V end = joint(f, 3) - d * (radius[f][3] * 0.86f);
		V k[5];
		float r[5];
		if (f == 0) {
			k[0] = {mm(-7), mm(-3), mm(14)}, k[1] = joint(0, 0) + V{mm(4), mm(1), mm(2)};
			r[0] = mm(12), r[1] = mm(15) * 0.90f;
		} else {
			const V root = rest.p[1 + f * 5];
			k[0] = root + (joint(f, 0) - root) * 0.6f - V{0, mm(1), 0}, k[1] = joint(f, 0);
			// Thin at the knuckle, so the gaps between the fingers start well back; the index less, for the thumb's web.
			r[0] = mm(5) * 0.86f, r[1] = radius[f][0] * 0.95f * (f == 1 ? 0.93f : 0.86f);
		}
		k[2] = joint(f, 1), k[3] = joint(f, 2), k[4] = end;
		r[2] = radius[f][1], r[3] = radius[f][2], r[4] = radius[f][3];
		for (int i = 0; i < 4; i++) {
			const int a = std::max(0, i - 1), z = std::min(4, i + 2);
			for (int s = 0; s < 16; s++) {
				const float u = s / 16.0f, u2 = u * u, u3 = u2 * u;
				const float h0 = 2 * u3 - 3 * u2 + 1, h1 = u3 - 2 * u2 + u, h2 = 3 * u2 - 2 * u3, h3 = u3 - u2;
				path[f].push_back({k[i] * h0 + (k[i + 1] - k[a]) * (0.5f * h1) + k[i + 1] * h2 +
				                       (k[z] - k[i]) * (0.5f * h3),
				                   r[i] * h0 + (r[i + 1] - r[a]) * 0.5f * h1 + r[i + 1] * h2 +
				                       (r[z] - r[i]) * 0.5f * h3});
			}
		}
		path[f].push_back({end, r[4] * 0.97f});
		path[f].push_back({end + d * (radius[f][3] * 0.22f), r[4] * 0.80f});
	}

	float finger(V p, int f) const
	{
		float best = 1e9f;
		for (size_t i = 0; i + 1 < path[f].size(); i++) {
			const V a = path[f][i].c, d = path[f][i + 1].c - a;
			const float t = std::clamp(dot(p - a, d) / dot(d, d), 0.0f, 1.0f);
			const V along = unit(d, {0, 0, -1});
			const V u = f == 0 ? up[0] : unit(V{0, 1, 0} - along * along.y);
			V q = p - a - d * t;
			// The back of a finger is flatter than its pad, the nail's end most.
			const float h = dot(q, u), n = i / 16.0f;
			const float flat = f == 0 ? 0.05f : 0.03f + 0.07f * std::clamp(n - 2.5f, 0.0f, 1.0f);
			q = q + u * (h > 0 ? h * flat : 0);
			best = std::min(best, len(q) - (path[f][i].r + (path[f][i + 1].r - path[f][i].r) * t));
		}
		return best;
	}

	//! The palm and wrist, in mm and not a true distance yet.
	float loft(V p) const
	{
		const float x = p.x * 1000, y = p.y * 1000;
		float z = p.z * 1000;
		static const float ax[] = {-60, -27, -4, 17, 36, 60}, az[] = {10, 3, 0, 5, 14, 30};
		const float k = ease(-z / 80.0f);
		z -= curve(ax, az, x) * k; // the knuckles' arc
		static const float zs[] = {-126, -112, -97, -78, -52, -26, -6, 14, 45, 95};
		static const float xl[] = {-34, -35.5f, -37, -37.5f, -34.5f, -29.5f, -27, -26.5f, -28, -31};
		static const float xr[] = {41, 43, 43.8f, 43.4f, 39.5f, 33, 28.5f, 27, 28.5f, 31};
		static const float yt[] = {1, 6, 12.6f, 14.6f, 15.6f, 16, 16.2f, 16.6f, 18, 21};
		static const float yb[] = {-6, -8.5f, -11.5f, -14.5f, -17, -18.5f, -17.5f, -17, -18, -21};
		const float left = curve(zs, xl, z), right = curve(zs, xr, z);
		const float wide = 0.89f + (0.80f - 0.89f) * ease((z + 30) / 45.0f);
		const float s = (x - 1) / 38, arch = k * (1.5f - 5 * s * s);
		const float hollow = 5 * bell((x - 2) / 15) * bell((z + 58) / 24);
		const float top = curve(zs, yt, z) + arch, bottom = curve(zs, yb, z) + arch + hollow;
		const float half = (top - bottom) / 2 * 0.88f;
		const float u = std::fabs((x - (left + right) / 2) / ((right - left) / 2 * wide));
		const float v = std::fabs((y - (top + bottom) / 2) / half);
		const float e = (std::pow(std::pow(u, 2.4f) + std::pow(v, 2.4f) + 1e-9f, 1 / 2.4f) - 1) * half;
		return e <= 0 && z > -93 ? e : -melt(-e, z + 105, 22); // it ends under the webs
	}

	float palm(V p) const
	{
		const float h = 0.0005f;
		const V g{loft(p + V{h, 0, 0}) - loft(p - V{h, 0, 0}), loft(p + V{0, h, 0}) - loft(p - V{0, h, 0}),
		          loft(p + V{0, 0, h}) - loft(p - V{0, 0, h})};
		return mm(loft(p)) / std::clamp(len(g) * mm(1) / (2 * h), 0.35f, 3.0f);
	}

	float at(V p) const
	{
		float body = melt(palm(p), finger(p, 0), mm(26));
		body = melt(body, capsule(p, {mm(-38), mm(-13), mm(-56)}, {mm(-31), mm(-5), mm(-82)}, mm(7), mm(6)), mm(26));
		float all = finger(p, 1);
		for (int f = 2; f < 5; f++) {
			const float t = ease(1 - (-p.z * 1000 - (f == 4 ? 88 : 98)) / 18);
			all = melt(all, finger(p, f), mm(0.4f + 2 * t));
		}
		return std::max(melt(body, all, mm(10)), p.z - mm(112)); // the forearm's end, faded out long before
	}
};

//! The solid on a grid, blurred.
struct Field
{
	float cell;
	V lo{-0.115f, -0.085f, -0.212f};
	int nx, ny, nz;
	std::vector<float> f;

	size_t id(int x, int y, int z) const { return (size_t)((z * ny + y) * nx + x); }

	Field(const Solid &solid, float cell_m, float sigma) : cell(cell_m)
	{
		const V hi{0.100f, 0.042f, 0.125f};
		nx = (int)((hi.x - lo.x) / cell) + 2, ny = (int)((hi.y - lo.y) / cell) + 2, nz = (int)((hi.z - lo.z) / cell) + 2;
		f.resize((size_t)nx * ny * nz);
		for (int z = 0; z < nz; z++) {
			for (int y = 0; y < ny; y++) {
				for (int x = 0; x < nx; x++) {
					f[id(x, y, z)] =
					    std::clamp(solid.at(lo + V{x * cell, y * cell, z * cell}), -0.03f, 0.03f);
				}
			}
		}
		const std::vector<float> sharp = f;
		const int r = (int)std::ceil(2.5f * sigma / cell);
		std::vector<float> g(2 * r + 1);
		float sum = 0;
		for (int i = -r; i <= r; i++) {
			sum += g[i + r] = std::exp(-0.5f * (i * cell / sigma) * (i * cell / sigma));
		}
		for (int axis = 0; axis < 3; axis++) {
			std::vector<float> t(f.size());
			for (int z = 0; z < nz; z++) {
				for (int y = 0; y < ny; y++) {
					for (int x = 0; x < nx; x++) {
						float v = 0;
						for (int i = -r; i <= r; i++) {
							v += g[i + r] / sum *
							     f[id(std::clamp(x + (axis == 0 ? i : 0), 0, nx - 1),
							          std::clamp(y + (axis == 1 ? i : 0), 0, ny - 1),
							          std::clamp(z + (axis == 2 ? i : 0), 0, nz - 1))];
						}
						t[id(x, y, z)] = v;
					}
				}
			}
			f.swap(t);
		}
		// Not among the fingers: they'd grow together.
		for (int z = 0; z < nz; z++) {
			const float own = ease((-(lo.z + z * cell) - 0.116f) / 0.040f);
			for (size_t i = id(0, 0, z); i < id(0, 0, z) + (size_t)nx * ny; i++) {
				f[i] += (sharp[i] - f[i]) * own;
			}
		}
	}

	float at(V p) const
	{
		const V q = (p - lo) * (1 / cell);
		const float fx = std::clamp(q.x, 0.0f, nx - 1.01f), fy = std::clamp(q.y, 0.0f, ny - 1.01f),
		            fz = std::clamp(q.z, 0.0f, nz - 1.01f);
		const int x = (int)fx, y = (int)fy, z = (int)fz;
		float v = 0;
		for (int i = 0; i < 8; i++) {
			v += f[id(x + (i & 1), y + ((i >> 1) & 1), z + (i >> 2))] * (i & 1 ? fx - x : 1 - fx + x) *
			     (i & 2 ? fy - y : 1 - fy + y) * (i & 4 ? fz - z : 1 - fz + z);
		}
		return v;
	}

	V slope(V p) const
	{
		const float e = 0.0008f;
		return unit({at(p + V{e, 0, 0}) - at(p - V{e, 0, 0}), at(p + V{0, e, 0}) - at(p - V{0, e, 0}),
		             at(p + V{0, 0, e}) - at(p - V{0, 0, e})},
		            {0, 1, 0});
	}

	//! How open the skin is there: 1 all round, less in the palm's hollow and between fingers.
	float open(V p, V n) const
	{
		float o = 0, k = 1;
		for (int i = 1; i <= 5; i++) {
			const float l = mm(2.6f) * i * (0.6f + 0.25f * i);
			o += k * std::max(0.0f, l - at(p + n * l)) / l;
			k *= 0.72f;
		}
		return std::clamp(1 - 0.38f * o, 0.0f, 1.0f);
	}
};

/*!
 * The right hand's skin, @p cell metres a grid step. Counter-clockwise from outside.
 */
inline Mesh hand(float cell = 0.0024f)
{
	const Solid solid;
	const Field field(solid, cell, 0.0022f);
	Mesh m;
	std::vector<V> p;
	std::vector<int32_t> id(field.f.size(), -1);
	// Surface nets: a vertex in each cell the surface goes through, at the mean of its edges' crossings.
	for (int z = 0; z + 1 < field.nz; z++) {
		for (int y = 0; y + 1 < field.ny; y++) {
			for (int x = 0; x + 1 < field.nx; x++) {
				float c[8];
				int inside = 0;
				for (int i = 0; i < 8; i++) {
					c[i] = field.f[field.id(x + (i & 1), y + ((i >> 1) & 1), z + (i >> 2))];
					inside += c[i] < 0;
				}
				if (inside == 0 || inside == 8) {
					continue;
				}
				V sum;
				int n = 0;
				for (int i = 0; i < 8; i++) {
					for (int bit = 1; bit < 8; bit <<= 1) {
						const int k = i | bit;
						if (k == i || (c[i] < 0) == (c[k] < 0)) {
							continue;
						}
						const V a{(float)(i & 1), (float)((i >> 1) & 1), (float)(i >> 2)};
						const V b{(float)(k & 1), (float)((k >> 1) & 1), (float)(k >> 2)};
						sum = sum + mix(a, b, c[i] / (c[i] - c[k]));
						n++;
					}
				}
				id[field.id(x, y, z)] = (int32_t)p.size();
				p.push_back(field.lo + (V{(float)x, (float)y, (float)z} + sum * (1.0f / n)) * cell);
			}
		}
	}
	const int step[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	for (int z = 1; z + 1 < field.nz; z++) {
		for (int y = 1; y + 1 < field.ny; y++) {
			for (int x = 1; x + 1 < field.nx; x++) {
				for (int a = 0; a < 3; a++) {
					const bool in0 = field.f[field.id(x, y, z)] < 0;
					const bool in1 = field.f[field.id(x + step[a][0], y + step[a][1], z + step[a][2])] < 0;
					if (in0 == in1) {
						continue;
					}
					const int *u = step[(a + 1) % 3], *w = step[(a + 2) % 3];
					const int32_t q[4] = {id[field.id(x - u[0] - w[0], y - u[1] - w[1], z - u[2] - w[2])],
					                      id[field.id(x - w[0], y - w[1], z - w[2])], id[field.id(x, y, z)],
					                      id[field.id(x - u[0], y - u[1], z - u[2])]};
					if (q[0] < 0 || q[1] < 0 || q[2] < 0 || q[3] < 0) {
						continue;
					}
					const int order[2][6] = {{0, 2, 1, 0, 3, 2}, {0, 1, 2, 0, 2, 3}};
					for (int i : order[in0 ? 1 : 0]) {
						m.indices.push_back((uint32_t)q[i]);
					}
				}
			}
		}
	}
	const size_t n = p.size();
	std::vector<std::vector<uint32_t>> next(n);
	for (size_t t = 0; t < m.indices.size(); t++) {
		const uint32_t a = m.indices[t], b = m.indices[t % 3 == 2 ? t - 2 : t + 1];
		next[a].push_back(b);
		next[b].push_back(a);
	}
	for (auto &v : next) {
		std::sort(v.begin(), v.end());
		v.erase(std::unique(v.begin(), v.end()), v.end());
	}
	auto fair = [&](float k) {
		std::vector<V> q = p;
		for (size_t i = 0; i < n; i++) {
			V sum;
			for (uint32_t j : next[i]) {
				sum = sum + p[j];
			}
			q[i] = p[i] + (sum * (1.0f / next[i].size()) - p[i]) * k;
		}
		p.swap(q);
	};
	for (int i = 0; i < 8; i++) {
		fair(0.50f);
		fair(-0.53f);
	}
	// Back onto the surface, or the fingertips end blunt.
	for (int i = 0; i < 4; i++) {
		for (V &v : p) {
			v = v - field.slope(v) * std::clamp(field.at(v) * 0.7f, -0.0006f, 0.0006f);
		}
		fair(0.4f);
	}
	std::vector<V> normal(n);
	for (size_t t = 0; t < m.indices.size(); t += 3) {
		const uint32_t *i = &m.indices[t];
		const V face = cross(p[i[1]] - p[i[0]], p[i[2]] - p[i[0]]);
		for (int k = 0; k < 3; k++) {
			normal[i[k]] = normal[i[k]] + face;
		}
	}
	for (int r = 0; r < 2; r++) {
		std::vector<V> q(n);
		for (size_t i = 0; i < n; i++) {
			q[i] = unit(normal[i], {0, 1, 0}) * 2;
			for (uint32_t j : next[i]) {
				q[i] = q[i] + unit(normal[j], {0, 1, 0});
			}
		}
		normal.swap(q);
	}
	// The weights: all the nearest bone's, then spread along the skin.
	std::vector<float> w(n * kBones), open(n);
	for (size_t i = 0; i < n; i++) {
		int best = 0;
		float nearest = 1e9f;
		for (int b = 0; b < kBones; b++) {
			const V a = solid.rest.p[boneJoint(b)];
			const V e = b == 0 ? a + V{0, 0, 0.085f} : solid.rest.p[boneJoint(b) + 1];
			const float d = capsule(p[i], a, e, 0, 0) - (b == 0 ? 0.008f : 0);
			if (d < nearest) {
				nearest = d, best = b;
			}
		}
		w[i * kBones + best] = 1;
		normal[i] = unit(normal[i], {0, 1, 0});
		open[i] = field.open(p[i], normal[i]);
	}
	auto spread = [&](std::vector<float> &v, size_t width, float keep) {
		std::vector<float> q(v.size());
		for (size_t i = 0; i < n; i++) {
			for (size_t b = 0; b < width; b++) {
				float sum = 0;
				for (uint32_t j : next[i]) {
					sum += v[j * width + b];
				}
				q[i * width + b] = keep * v[i * width + b] + (1 - keep) * sum / next[i].size();
			}
		}
		v.swap(q);
	};
	for (int i = 0; i < 27; i++) {
		spread(w, kBones, 0.4f);
	}
	for (int i = 0; i < 3; i++) {
		spread(open, 1, 0.25f);
	}
	for (size_t i = 0; i < n; i++) {
		Vertex v = {};
		v.pos[0] = p[i].x, v.pos[1] = p[i].y, v.pos[2] = p[i].z;
		v.normal[0] = normal[i].x, v.normal[1] = normal[i].y, v.normal[2] = normal[i].z;
		v.open = open[i];
		const float *own = &w[i * kBones];
		int order[kBones];
		for (int b = 0; b < kBones; b++) {
			order[b] = b;
		}
		std::partial_sort(order, order + 4, order + kBones, [&](int a, int b) { return own[a] > own[b]; });
		float sum = 0;
		for (int k = 0; k < 4; k++) {
			sum += own[order[k]];
		}
		int left = 255;
		for (int k = 3; k >= 0; k--) {
			const int q = k == 0 ? left : std::min(left, (int)std::lround(255 * own[order[k]] / sum));
			v.bone[k] = (uint8_t)order[k];
			v.weight[k] = (uint8_t)q;
			left -= q;
		}
		m.vertices.push_back(v);
	}
	return m;
}

} // namespace make
} // namespace hv
