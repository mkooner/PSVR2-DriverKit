// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The hand: one closed skin of our own (hv_hand_make.hpp), bent by the tracked joints.
 *
 * Each vertex follows up to four bones. A bone's turn comes from joint positions alone:
 * the palm's frame, then the smallest turn from bone to bone, the same way at rest and tracked, so the joints' own
 * orientations (and what a tracker means by them) don't matter. Lengths follow the tracked hand.
 */
#pragma once

#include "hv_math.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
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
	float open; //!< 1 open all round, less in hollows and between fingers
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

//! The pose the skin is made in: fingers apart and a little bent, half way to every pose it must take.
inline Pose bindPose(bool left)
{
	const float apart[5] = {0, 0.125f, 0.030f, -0.100f, -0.185f}, bent[3] = {0.16f, 0.30f, 0.20f};
	const Pose r = restPose(false);
	Pose p = r;
	for (int f = 1; f < 5; f++) {
		const int k = 2 + f * 5;
		M3 t = turn({0, 1, 0}, apart[f]);
		for (int i = 0; i < 3; i++) {
			t = t * turn({1, 0, 0}, -bent[i]);
			p.p[k + i + 1] = p.p[k + i] + t * (r.p[k + i + 1] - r.p[k + i]);
		}
	}
	for (V &v : p.p) {
		v.x *= left ? -1 : 1;
	}
	return p;
}

#include "hv_hand_mesh.inc"

//! The skin, in @ref bindPose: as psvr2-hand-make made it; the left hand is the right one mirrored.
inline Mesh handMesh(bool left)
{
	const Pose bind = bindPose(false);
	Mesh m;
	for (const auto &q : kHandVertices) {
		Vertex v = {};
		const V p{q[0] * 1e-5f, q[1] * 1e-5f, q[2] * 1e-5f};
		for (int f = 0; f < 5; f++) {
			v.tip = std::max(v.tip, std::clamp(1 - len(p - bind.p[5 + f * 5]) / 0.016f, 0.0f, 1.0f));
		}
		v.fade = std::clamp((0.080f - p.z) / 0.075f, 0.0f, 1.0f);
		v.pos[0] = left ? -p.x : p.x, v.pos[1] = p.y, v.pos[2] = p.z;
		for (int i = 0; i < 3; i++) {
			v.normal[i] = (i == 0 && left ? -q[3] : q[3 + i]) / 32767.0f;
		}
		for (int i = 0; i < 4; i++) {
			v.bone[i] = (uint8_t)q[6 + i];
			v.weight[i] = (uint8_t)q[10 + i];
		}
		v.open = q[14] / 255.0f;
		m.vertices.push_back(v);
	}
	m.indices.assign(std::begin(kHandIndices), std::end(kHandIndices));
	for (size_t i = 0; left && i + 2 < m.indices.size(); i += 3) {
		std::swap(m.indices[i + 1], m.indices[i + 2]);
	}
	return m;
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
