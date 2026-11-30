// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The hand: one closed skin, made once at the start, bent by the tracked joints.
 *
 * The skin is the surface of a solid built from our own rest hand (tapered capsules along the bones, melted together),
 * found on a grid by surface nets. Each vertex follows up to four bones. A bone's turn comes from joint positions alone:
 * the palm's frame, then the smallest turn from bone to bone, the same way at rest and tracked, so the joints' own
 * orientations (and what a tracker means by them) don't matter. Lengths follow the tracked hand.
 */
#pragma once

#include "hv_math.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace hv {

constexpr int kJoints = 26;
constexpr int kBones = 20;

struct Pose
{
	V p[kJoints];
};

struct Vertex
{
	float pos[3];
	float normal[3];
	uint8_t bone[4];
	uint8_t weight[4];
	float fade; //!< 1 the hand, 0 the end of the wrist
	float tip;  //!< 1 at a fingertip
};

struct Mesh
{
	std::vector<Vertex> vertices;
	std::vector<uint32_t> indices;
};

//! Row-major 3x4.
struct Bone
{
	float m[12];
};

// Bone 0: the wrist; 1-3: the thumb; 4-19: four a finger (metacarpal first). From this joint to the next.
inline int boneJoint(int b) { return b == 0 ? 1 : b <= 3 ? b + 1 : 6 + ((b - 4) / 4) * 5 + (b - 4) % 4; }
inline int boneParent(int b) { return b <= 1 ? 0 : b <= 3 ? b - 1 : (b - 4) % 4 == 0 ? 0 : b - 1; }
inline bool isTipBone(int b) { return b == 3 || (b >= 4 && (b - 4) % 4 == 3); }
inline bool isPalmBone(int b) { return b == 0 || (b >= 4 && (b - 4) % 4 == 0); }
//! 0 the thumb to 4 the little finger; -1 the wrist.
inline int boneFinger(int b) { return b == 0 ? -1 : b <= 3 ? 0 : 1 + (b - 4) / 4; }

//! Our rest hand: fingers along -Z, the back along +Y. A right hand's thumb is at -X, a left one's mirrored.
inline Pose restPose(bool left)
{
	static const float mm[kJoints][3] = {
	    {0, 0, -50},    {0, 0, 0},                                                          // palm, wrist
	    {-20, -9, -24}, {-45, -17, -54}, {-65, -21, -82}, {-80, -23, -107},                  // thumb
	    {-13, 0, -22},  {-27, 3, -93},   {-31, 2, -133},  {-33, 0, -157},   {-35, -2, -181}, // index
	    {-3, 1, -20},   {-4, 5, -96},    {-4, 4, -141},   {-4, 2, -168},    {-4, 0, -193},   // middle
	    {7, 0, -20},    {17, 3, -90},    {20, 2, -131},   {22, 0, -157},    {23, -2, -181},  // ring
	    {15, -3, -21},  {36, -2, -80},   {42, -3, -112},  {45, -4, -132},   {48, -5, -152},  // little
	};
	Pose p;
	for (int i = 0; i < kJoints; i++) {
		p.p[i] = V{mm[i][0] * (left ? -1 : 1), mm[i][1], mm[i][2]} * 0.001f;
	}
	return p;
}

namespace detail {

//! The radius at a bone's start and end, metres.
inline void boneRadius(int b, float &r0, float &r1)
{
	static const float mm[kBones][2] = {
	    {22, 21},
	    {17, 13.5f}, {12.5f, 10.5f}, {10.5f, 8},
	    {14, 12}, {10.8f, 9.6f}, {9.4f, 8.4f}, {8.4f, 7.5f},
	    {14, 12.5f}, {11, 9.8f}, {9.6f, 8.6f}, {8.6f, 7.7f},
	    {14, 12}, {10.4f, 9.2f}, {9, 8.1f}, {8.1f, 7.2f},
	    {13, 11}, {9.2f, 8}, {7.9f, 7.1f}, {7.1f, 6.3f},
	};
	r0 = mm[b][0] * 0.001f;
	r1 = mm[b][1] * 0.001f;
}

inline void boneEnds(const Pose &p, int b, V &a, V &e)
{
	a = p.p[boneJoint(b)];
	if (b == 0) {
		e = a + V{0, 0, 0.085f}; // the forearm's stub
		return;
	}
	e = p.p[boneJoint(b) + 1];
	if (isTipBone(b)) { // the tip joint is the end of the finger, not the middle of its last ball
		float r0, r1;
		boneRadius(b, r0, r1);
		e = e - unit(e - a) * r1;
	}
}

inline float capsule(V p, V a, V e, float r0, float r1)
{
	const V d = e - a;
	const float t = std::clamp(dot(p - a, d) / std::max(dot(d, d), 1e-9f), 0.0f, 1.0f);
	return len(p - (a + d * t)) - (r0 + (r1 - r0) * t);
}

inline float melt(float a, float b, float k)
{
	const float h = std::max(k - std::fabs(a - b), 0.0f) / k;
	return std::min(a, b) - h * h * h * k / 6;
}

inline float boneDistance(const Pose &p, int b, V v)
{
	V a, e;
	float r0, r1;
	boneEnds(p, b, a, e);
	boneRadius(b, r0, r1);
	return capsule(v, a, e, r0, r1);
}

inline float solid(const Pose &rest, V v)
{
	// The wrist and forearm are wider than thick.
	V a, e;
	float r0, r1;
	boneEnds(rest, 0, a, e);
	boneRadius(0, r0, r1);
	V w = v;
	w.y *= 1.35f;
	float palm = capsule(w, a, e, r0, r1);
	for (int f = 0; f < 4; f++) {
		palm = melt(palm, boneDistance(rest, 4 + f * 4, v), 0.016f);
	}
	// The ball of the thumb is part of the palm.
	palm = melt(palm, boneDistance(rest, 1, v), 0.018f);
	float all = palm;
	for (int f = 0; f < 5; f++) {
		const int first = f == 0 ? 2 : 5 + (f - 1) * 4, last = f == 0 ? 3 : first + 2;
		float finger = 1e9f;
		for (int b = first; b <= last; b++) {
			finger = melt(finger, boneDistance(rest, b, v), 0.004f);
		}
		// Each finger melts into the palm, not into the next finger.
		all = std::min(all, melt(palm, finger, 0.010f));
	}
	return all;
}

inline V slope(const Pose &rest, V v)
{
	const float h = 0.0007f;
	return unit({solid(rest, v + V{h, 0, 0}) - solid(rest, v - V{h, 0, 0}),
	             solid(rest, v + V{0, h, 0}) - solid(rest, v - V{0, h, 0}),
	             solid(rest, v + V{0, 0, h}) - solid(rest, v - V{0, 0, h})},
	            {0, 1, 0});
}

inline Vertex skin(const Pose &rest, V v)
{
	Vertex out = {};
	float d[kBones];
	int best = 0;
	for (int b = 0; b < kBones; b++) {
		d[b] = boneDistance(rest, b, v);
		if (d[b] < d[best]) {
			best = b;
		}
	}
	float w[kBones] = {};
	for (int b = 0; b < kBones; b++) {
		// Never another finger: side by side fingers would drag each other's skin.
		const bool near = isPalmBone(best) || best == 1
		                      ? (isPalmBone(b) || b == 1 || boneFinger(b) == boneFinger(best))
		                      : (boneFinger(b) == boneFinger(best) || (best == 2 && b == 0));
		if (near) {
			w[b] = std::exp(-std::max(d[b] - d[best], 0.0f) / 0.0035f);
		}
	}
	int order[kBones];
	for (int b = 0; b < kBones; b++) {
		order[b] = b;
	}
	std::partial_sort(order, order + 4, order + kBones, [&](int a, int b) { return w[a] > w[b]; });
	float sum = 0;
	for (int i = 0; i < 4; i++) {
		sum += w[order[i]];
	}
	int left = 255;
	for (int i = 3; i >= 0; i--) {
		out.bone[i] = (uint8_t)order[i];
		const int q = i == 0 ? left : std::min(left, (int)std::lround(255 * w[order[i]] / sum));
		out.weight[i] = (uint8_t)q;
		left -= q;
	}
	const V n = slope(rest, v);
	out.pos[0] = v.x, out.pos[1] = v.y, out.pos[2] = v.z;
	out.normal[0] = n.x, out.normal[1] = n.y, out.normal[2] = n.z;
	out.fade = std::clamp((0.080f - v.z) / 0.075f, 0.0f, 1.0f);
	for (int f = 0; f < 5; f++) {
		out.tip = std::max(out.tip, std::clamp(1 - len(v - rest.p[5 + f * 5]) / 0.016f, 0.0f, 1.0f));
	}
	return out;
}

} // namespace detail

/*!
 * The skin, @p cell metres a grid step (2.8 mm: some 17,000 triangles). Counter-clockwise from outside.
 */
inline Mesh buildMesh(bool left, float cell = 0.0028f)
{
	const Pose rest = restPose(left);
	V lo{1, 1, 1}, hi{-1, -1, -1};
	for (int b = 0; b < kBones; b++) {
		V a, e;
		float r0, r1;
		detail::boneEnds(rest, b, a, e);
		detail::boneRadius(b, r0, r1);
		const float r = std::max(r0, r1) + 0.006f;
		for (V p : {a, e}) {
			lo = {std::min(lo.x, p.x - r), std::min(lo.y, p.y - r), std::min(lo.z, p.z - r)};
			hi = {std::max(hi.x, p.x + r), std::max(hi.y, p.y + r), std::max(hi.z, p.z + r)};
		}
	}
	const int nx = (int)((hi.x - lo.x) / cell) + 2, ny = (int)((hi.y - lo.y) / cell) + 2,
	          nz = (int)((hi.z - lo.z) / cell) + 2;
	auto at = [&](int x, int y, int z) { return (size_t)((z * ny + y) * nx + x); };
	std::vector<float> f((size_t)nx * ny * nz);
	for (int z = 0; z < nz; z++) {
		for (int y = 0; y < ny; y++) {
			for (int x = 0; x < nx; x++) {
				f[at(x, y, z)] = detail::solid(rest, lo + V{x * cell, y * cell, z * cell});
			}
		}
	}
	// Surface nets: a vertex in each cell the surface goes through, at the mean of its edges' crossings.
	Mesh mesh;
	std::vector<int32_t> id(f.size(), -1);
	for (int z = 0; z + 1 < nz; z++) {
		for (int y = 0; y + 1 < ny; y++) {
			for (int x = 0; x + 1 < nx; x++) {
				float c[8];
				int inside = 0;
				for (int i = 0; i < 8; i++) {
					c[i] = f[at(x + (i & 1), y + ((i >> 1) & 1), z + (i >> 2))];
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
						const float t = c[i] / (c[i] - c[k]);
						const V pi{(float)(i & 1), (float)((i >> 1) & 1), (float)(i >> 2)};
						const V pk{(float)(k & 1), (float)((k >> 1) & 1), (float)(k >> 2)};
						sum = sum + mix(pi, pk, t);
						n++;
					}
				}
				V v = lo + (V{(float)x, (float)y, (float)z} + sum * (1.0f / n)) * cell;
				// Onto the surface itself, so the grid doesn't show.
				for (int i = 0; i < 2; i++) {
					v = v - detail::slope(rest, v) * detail::solid(rest, v);
				}
				id[at(x, y, z)] = (int32_t)mesh.vertices.size();
				mesh.vertices.push_back(detail::skin(rest, v));
			}
		}
	}
	const int step[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
	for (int z = 1; z + 1 < nz; z++) {
		for (int y = 1; y + 1 < ny; y++) {
			for (int x = 1; x + 1 < nx; x++) {
				for (int a = 0; a < 3; a++) {
					const bool in0 = f[at(x, y, z)] < 0;
					const bool in1 = f[at(x + step[a][0], y + step[a][1], z + step[a][2])] < 0;
					if (in0 == in1) {
						continue;
					}
					const int *u = step[(a + 1) % 3], *w = step[(a + 2) % 3];
					const int32_t q[4] = {id[at(x - u[0] - w[0], y - u[1] - w[1], z - u[2] - w[2])],
					                      id[at(x - w[0], y - w[1], z - w[2])], id[at(x, y, z)],
					                      id[at(x - u[0], y - u[1], z - u[2])]};
					if (q[0] < 0 || q[1] < 0 || q[2] < 0 || q[3] < 0) {
						continue;
					}
					const int order[2][6] = {{0, 2, 1, 0, 3, 2}, {0, 1, 2, 0, 2, 3}};
					for (int i : order[in0 ? 1 : 0]) {
						mesh.indices.push_back((uint32_t)q[i]);
					}
				}
			}
		}
	}
	return mesh;
}

//! The palm's frame: -Z along the hand, X across it from the index knuckle toward the little finger's.
inline M3 palmFrame(const Pose &p)
{
	const V z = unit(p.p[1] - p.p[12]);
	const V across = p.p[22] - p.p[7];
	const V x = unit(across - z * dot(across, z), {1, 0, 0});
	return {x, cross(z, x), z};
}

inline float palmSize(const Pose &p)
{
	return 0.25f * (len(p.p[7] - p.p[1]) + len(p.p[12] - p.p[1]) + len(p.p[17] - p.p[1]) + len(p.p[22] - p.p[1]));
}

//! Every bone's transform, rest to @p pose. False: the joints don't make a hand.
inline bool bones(const Pose &rest, const Pose &pose, Bone out[kBones])
{
	const float size = palmSize(pose) / palmSize(rest);
	if (!(size > 0.3f && size < 3.0f) || len(cross(pose.p[12] - pose.p[1], pose.p[22] - pose.p[7])) < 1e-5f) {
		return false;
	}
	M3 turned[kBones];
	const M3 palm = palmFrame(pose) * transpose(palmFrame(rest));
	for (int b = 0; b < kBones; b++) {
		const int j = boneJoint(b);
		V d{0, 0, 1};
		float stretch = size;
		if (b == 0) {
			turned[0] = palm;
		} else {
			d = unit(rest.p[j + 1] - rest.p[j]);
			const V to = pose.p[j + 1] - pose.p[j];
			const M3 &parent = boneParent(b) == 0 ? palm : turned[boneParent(b)];
			turned[b] = between(parent * d, unit(to, parent * d)) * parent;
			stretch = std::clamp(len(to) / len(rest.p[j + 1] - rest.p[j]), 0.3f * size, 2.0f * size);
		}
		// Along the bone as long as the tracked one, across it as wide as the hand is big: S = size (1 - dd') + stretch dd'.
		auto scaled = [&](V v) { return turned[b] * (v * size + d * (dot(d, v) * (stretch - size))); };
		const V x = scaled({1, 0, 0}), y = scaled({0, 1, 0}), z = scaled({0, 0, 1});
		const V t = pose.p[j] - scaled(rest.p[j]);
		const float m[12] = {x.x, y.x, z.x, t.x, x.y, y.y, z.y, t.y, x.z, y.z, z.z, t.z};
		std::copy(m, m + 12, out[b].m);
	}
	return true;
}

inline V apply(const Bone &b, V v)
{
	const float *m = b.m;
	return {m[0] * v.x + m[1] * v.y + m[2] * v.z + m[3], m[4] * v.x + m[5] * v.y + m[6] * v.z + m[7],
	        m[8] * v.x + m[9] * v.y + m[10] * v.z + m[11]};
}

//! A vertex where the GPU puts it.
inline V skinned(const Vertex &v, const Bone b[kBones])
{
	V out;
	for (int i = 0; i < 4; i++) {
		out = out + apply(b[v.bone[i]], {v.pos[0], v.pos[1], v.pos[2]}) * (v.weight[i] / 255.0f);
	}
	return out;
}

//! Demo poses: the rest hand with its fingers bent (0 straight, 1 a fist), thumb first, placed by @p at and @p r.
inline Pose demoPose(bool left, const float bend[5], V at, const M3 &r)
{
	const Pose rest = restPose(left);
	Pose p = rest;
	const M3 f = palmFrame(rest);
	const float side = left ? -1.0f : 1.0f;
	for (int finger = 0; finger < 5; finger++) {
		const int first = finger == 0 ? 2 : 2 + finger * 5, last = finger == 0 ? 5 : first + 3;
		const float angles[3] = {finger == 0 ? 0.5f : 1.45f, finger == 0 ? 0.7f : 1.75f, finger == 0 ? 0.9f : 1.1f};
		M3 t;
		const V axis = finger == 0 ? unit(V{-0.35f * side, -0.75f * side, 0.45f * side} * 1.0f) : f.x * side;
		for (int j = first; j < last; j++) {
			t = turn(axis, -angles[j - first] * bend[finger] * (finger == 0 ? 1.0f : 1.0f)) * t;
			p.p[j + 1] = p.p[j] + t * (rest.p[j + 1] - rest.p[j]);
		}
	}
	for (V &v : p.p) {
		v = at + r * v;
	}
	return p;
}

} // namespace hv
