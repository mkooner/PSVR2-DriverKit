// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The hand renderer's model, placing, pose filter, settings and shared memory (no GPU, no SteamVR).
 */

#include "hv_config.hpp"
#include "hv_even.hpp"
#include "hv_hand_make.hpp"
#include "hv_laser.hpp"
#include "hv_place.hpp"
#include "hv_ready.hpp"
#include "hv_rest.hpp"
#include "hv_shake.hpp"
#include "hv_track.hpp"
#include "ovrn_hand_share.hpp"

#include "catch_amalgamated.hpp"

#include <map>
#include <set>
#include <thread>

using namespace hv;
namespace share = ovrn::share;

namespace {
constexpr int64_t ms = 1000000;
constexpr uint32_t kAll = (1u << kJoints) - 1;

Pose
moved(Pose p, V by)
{
	for (V &v : p.p) {
		v = v + by;
	}
	return p;
}

float
furthest(const Pose &a, const Pose &b)
{
	float d = 0;
	for (int i = 1; i < kJoints; i++) {
		d = std::max(d, len(a.p[i] - b.p[i]));
	}
	return d;
}

const Mesh &
mesh(bool left)
{
	static const Mesh m[2] = {handMesh(false), handMesh(true)};
	return m[left];
}

V
clipTo(const float m[16], V p, float &w)
{
	const float x = m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12], y = m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
	            z = m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14];
	w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
	return {x / w, y / w, z / w};
}
} // namespace

TEST_CASE("the mesh is one closed skin facing out, both hands")
{
	for (bool left : {false, true}) {
		const Mesh &m = mesh(left);
		REQUIRE(m.vertices.size() > 1000);
		std::map<std::pair<uint32_t, uint32_t>, int> edges;
		std::vector<uint32_t> group(m.vertices.size());
		for (uint32_t i = 0; i < group.size(); i++) {
			group[i] = i;
		}
		auto root = [&](uint32_t i) {
			while (group[i] != i) {
				i = group[i] = group[group[i]];
			}
			return i;
		};
		double volume = 0;
		for (size_t i = 0; i < m.indices.size(); i += 3) {
			V p[3];
			for (int k = 0; k < 3; k++) {
				const uint32_t a = m.indices[i + k], b = m.indices[i + (k + 1) % 3];
				edges[{a, b}]++;
				group[root(a)] = root(b);
				const float *q = m.vertices[a].pos;
				p[k] = {q[0], q[1], q[2]};
			}
			volume += dot(p[0], cross(p[1], p[2])) / 6;
		}
		int open = 0;
		for (const auto &e : edges) {
			const auto back = edges.find({e.first.second, e.first.first});
			open += back == edges.end() || back->second != e.second;
		}
		CHECK(open == 0);
		std::set<uint32_t> parts;
		for (uint32_t i = 0; i < group.size(); i++) {
			parts.insert(root(i));
		}
		CHECK(parts.size() == 1);
		// Counter-clockwise from outside: positive. A hand with a little forearm: some 0.3 litres.
		CHECK(volume > 0.00015);
		CHECK(volume < 0.0007);
	}
}

TEST_CASE("skin weights add up; only the webs follow two fingers, and those half at the most")
{
	const Pose bind = bindPose(false);
	for (const Vertex &v : mesh(false).vertices) {
		CHECK(v.weight[0] + v.weight[1] + v.weight[2] + v.weight[3] == 255);
		int by[5] = {};
		for (int i = 0; i < 4; i++) {
			if (!isPalmBone(v.bone[i]) && v.bone[i] != 1) {
				by[boneFinger(v.bone[i])] += v.weight[i];
			}
		}
		std::sort(by, by + 5);
		CHECK(by[3] <= 128);
		CHECK(by[2] <= 64);
		// Past the middle of the fingers' first bones each finger's skin is its own.
		for (int f = 1; f < 5; f++) {
			const V k = bind.p[2 + f * 5], d = bind.p[3 + f * 5] - k;
			const V p{v.pos[0], v.pos[1], v.pos[2]};
			const float along = dot(p - k, d) / dot(d, d);
			if (along > 0.75f && len(p - k - d * along) < 0.009f) {
				CHECK(by[3] <= 8);
			}
		}
	}
}

TEST_CASE("the skin in the sources is the one its maker makes")
{
	const Mesh made = make::hand();
	const Mesh &kept = mesh(false);
	// Another compiler's rounding may add or drop a triangle: by place, not by number.
	CHECK(std::abs((int)made.vertices.size() - (int)kept.vertices.size()) < 20);
	float worst = 0;
	for (size_t i = 0; i < made.vertices.size(); i += 37) {
		float d = 1;
		for (const Vertex &v : kept.vertices) {
			d = std::min(d, len(V{v.pos[0], v.pos[1], v.pos[2]} - V{made.vertices[i].pos[0], made.vertices[i].pos[1],
			                                                         made.vertices[i].pos[2]}));
		}
		worst = std::max(worst, d);
	}
	CHECK(worst < 0.0001f);
	const make::Solid s;
	for (int f = 0; f < 5; f++) {
		for (int i = 0; i < 4; i++) {
			const float *j = kHandJoints[f * 4 + i];
			CHECK(len(V{j[0], j[1], j[2]} - s.joint(f, i)) < 0.00001f);
			CHECK(std::fabs(j[3] - s.radius[f][i]) < 0.00001f);
		}
	}
}

TEST_CASE("the left skin is the right one mirrored, to the last vertex")
{
	const Mesh &r = mesh(false), &l = mesh(true);
	REQUIRE(r.vertices.size() == l.vertices.size());
	for (size_t i = 0; i < r.vertices.size(); i++) {
		const Vertex &a = r.vertices[i], &b = l.vertices[i];
		CHECK((a.pos[0] == -b.pos[0] && a.pos[1] == b.pos[1] && a.pos[2] == b.pos[2]));
		CHECK((a.normal[0] == -b.normal[0] && a.normal[1] == b.normal[1] && a.normal[2] == b.normal[2]));
		CHECK((a.fade == b.fade && a.tip == b.tip && a.open == b.open));
	}
	// And so is every pose: the same tracked hand mirrored bends it the same.
	const float bend[5] = {0.4f, 0.7f, 0.2f, 0.9f, 0.5f};
	Pose pr = demoPose(false, bend, {}, {}), pl = pr;
	for (V &v : pl.p) {
		v.x = -v.x;
	}
	Bone br[kBones], bl[kBones];
	REQUIRE(bones(bindPose(false), pr, br));
	REQUIRE(bones(bindPose(true), pl, bl));
	float worst = 0;
	for (size_t i = 0; i < r.vertices.size(); i++) {
		V a = skinned(r.vertices[i], br);
		a.x = -a.x;
		worst = std::max(worst, len(a - skinned(l.vertices[i], bl)));
	}
	CHECK(worst < 0.00001f);
}

TEST_CASE("the rest pose leaves the skin as it is, a moved and turned hand moves it whole")
{
	for (bool left : {false, true}) {
		const Pose rest = bindPose(left);
		const M3 r = turn(unit({0.3f, -0.8f, 0.5f}), 2.1f);
		const V at{0.4f, 1.2f, -0.7f};
		Pose p;
		for (int i = 0; i < kJoints; i++) {
			p.p[i] = at + r * rest.p[i];
		}
		Bone b[kBones], c[kBones];
		REQUIRE(bones(rest, rest, b));
		REQUIRE(bones(rest, p, c));
		float worst = 0;
		for (const Vertex &v : mesh(left).vertices) {
			const V q{v.pos[0], v.pos[1], v.pos[2]};
			worst = std::max({worst, len(skinned(v, b) - q), len(skinned(v, c) - (at + r * q))});
		}
		CHECK(worst < 0.0001f);
	}
}

TEST_CASE("every bone reaches its next joint, whatever the hand's size and bend")
{
	for (bool left : {false, true}) {
		for (float bend : {0.0f, 0.4f, 1.0f}) {
			for (float size : {0.8f, 1.0f, 1.2f}) {
				const float all[5] = {bend, bend, bend, bend, bend};
				Pose p = demoPose(left, all, {}, turn({0, 1, 0}, 0.7f));
				for (V &v : p.p) {
					v = v * size;
				}
				const Pose rest = bindPose(left);
				Bone b[kBones];
				REQUIRE(bones(rest, p, b));
				for (int i = 1; i < kBones; i++) {
					const int j = boneJoint(i);
					CHECK(len(apply(b[i], rest.p[j]) - p.p[j]) < 0.0002f);
					CHECK(len(apply(b[i], rest.p[j + 1]) - p.p[j + 1]) < 0.0002f);
				}
			}
		}
	}
}

TEST_CASE("a finger longer or shorter than ours gets its own length")
{
	const Pose rest = restPose(false);
	Pose p = rest;
	for (int j = 8; j <= 10; j++) {
		p.p[j] = p.p[j] + (rest.p[j] - rest.p[7]) * 0.25f;
	}
	for (int j = 23; j <= 25; j++) {
		p.p[j] = p.p[j] - (rest.p[j] - rest.p[22]) * 0.2f;
	}
	Bone b[kBones];
	REQUIRE(bones(rest, p, b));
	for (int i = 1; i < kBones; i++) {
		CHECK(len(apply(b[i], rest.p[boneJoint(i) + 1]) - p.p[boneJoint(i) + 1]) < 0.0002f);
	}
}

TEST_CASE("a finger pointing at the eyes fits in the picture, skin and all")
{
	const V eye[2] = {{-0.0325f, 0, 0}, {0.0325f, 0, 0}};
	const float flat[5] = {};
	// Fingers toward the head, the hand below and to the side.
	const Pose p = demoPose(false, flat, {0.12f, -0.16f, -0.40f}, turn({0, 1, 0}, 3.14159265f));
	Square s;
	REQUIRE(place(p.p, kJoints, eye, {0, 1, 0}, 0.005f, s));
	for (int e = 0; e < 2; e++) {
		float m[16], w;
		throughSquare(s, eye[e], 0.03f, 3, m);
		for (const V &j : p.p) {
			const V c = clipTo(m, j, w);
			CHECK(std::fabs(c.x) < 1);
			CHECK(std::fabs(c.y) < 1);
		}
	}
}

TEST_CASE("a left hand is a right one mirrored, not a right one")
{
	const Pose l = restPose(true), r = restPose(false);
	for (int i = 0; i < kJoints; i++) {
		CHECK(std::fabs(l.p[i].x + r.p[i].x) < 1e-6f);
	}
	// Palm down, fingers away: a right hand's thumb is to the left.
	CHECK(r.p[5].x < r.p[25].x);
	CHECK(l.p[5].x > l.p[25].x);
	// A right hand's skin on a left hand's joints would be inside out: the fist's fingers must go to the palm's side.
	for (bool left : {false, true}) {
		const float fist[5] = {0, 1, 1, 1, 1};
		const Pose p = demoPose(left, fist, {}, {});
		CHECK(p.p[10].y < -0.01f);
		CHECK(p.p[15].y < -0.01f);
	}
}

TEST_CASE("a hand that isn't one isn't drawn")
{
	Bone b[kBones];
	Pose p;
	CHECK_FALSE(bones(restPose(false), p, b));
	p = restPose(false);
	for (int i : {7, 12, 17, 22}) {
		p.p[i] = {0, 0, -0.09f};
	}
	CHECK_FALSE(bones(restPose(false), p, b));
	p = restPose(false);
	p.p[10].x = NAN;
	p.p[12].x = NAN;
	CHECK_FALSE(bones(restPose(false), p, b));
}

TEST_CASE("each eye's half shows a point where that eye sees it through the square")
{
	const V head{0.2f, 1.5f, 0.3f};
	const M3 turned = turn(unit({0.2f, 1, 0.1f}), 0.8f);
	const V eye[2] = {head - turned.x * 0.0325f, head + turned.x * 0.0325f};
	const float flat[5] = {};
	for (V at : {V{0.1f, 1.2f, -0.1f}, V{-0.3f, 1.6f, 0.1f}, V{0.2f, 0.9f, 0.2f}, V{0.2f, 2.0f, 0.3f}}) {
		const Pose p = demoPose(false, flat, at, turn({1, 0, 0}, 0.5f));
		Square s;
		REQUIRE(place(p.p, kJoints, eye, turned.y, 0.03f, s));
		// Right-handed, facing the head.
		CHECK(len(cross(s.frame.x, s.frame.y) - s.frame.z) < 1e-4f);
		CHECK(dot(s.frame.z, head - s.centre) > 0);
		for (int e = 0; e < 2; e++) {
			float m[16];
			throughSquare(s, eye[e], 0.03f, 3, m);
			// The square's own corners are the picture's: what's shown there is what the compositor shows there.
			for (int i = 0; i < 4; i++) {
				const float sx = i & 1 ? 1.0f : -1.0f, sy = i & 2 ? 1.0f : -1.0f;
				float w;
				const V c = clipTo(m, s.centre + (s.frame.x * sx + s.frame.y * sy) * (s.size / 2), w);
				CHECK(std::fabs(c.x - sx) < 1e-3f);
				CHECK(std::fabs(c.y + sy) < 1e-3f); // y down: the top row first
			}
			for (const V &j : p.p) {
				float w;
				const V c = clipTo(m, j, w);
				CHECK(w > 0);
				CHECK(std::fabs(c.x) < 1);
				CHECK(std::fabs(c.y) < 1);
				CHECK((c.z > 0 && c.z < 1));
				// From the eye through the joint the square is met at just that place.
				const V on = s.centre + s.frame.x * (c.x * s.size / 2) - s.frame.y * (c.y * s.size / 2);
				CHECK(len(cross(unit(on - eye[e]), unit(j - eye[e]))) < 1e-3f);
			}
		}
		// Not swapped: a point nearer than the square is further right for the left eye.
		float m[2][16], w;
		throughSquare(s, eye[0], 0.03f, 3, m[0]);
		throughSquare(s, eye[1], 0.03f, 3, m[1]);
		const V near = mix(s.centre, head, 0.3f);
		CHECK((clipTo(m[0], near, w).x > clipTo(m[1], near, w).x) == (dot(eye[1] - eye[0], s.frame.x) > 0));
		const V a = clipTo(m[0], mix(s.centre, head, 0.1f), w), b = clipTo(m[0], s.centre, w);
		CHECK(a.z < b.z);
	}
}

TEST_CASE("a hand around the eyes isn't placed")
{
	const V eye[2] = {{-0.03f, 0, 0}, {0.03f, 0, 0}};
	const float flat[5] = {};
	Square s;
	CHECK_FALSE(place(demoPose(false, flat, {0, 0, -0.03f}, {}).p, kJoints, eye, {0, 1, 0}, 0.03f, s));
	CHECK_FALSE(place(demoPose(false, flat, {0, 0, 0.1f}, {}).p, kJoints, eye, {0, 1, 0}, 0.03f, s));
}

TEST_CASE("a tracked hand is shown where it is, at any rate, with no lag")
{
	for (int step : {2, 11, 33}) {
		Track t(false);
		TrackConfig c;
		const Pose p = restPose(false);
		for (int i = 0; i < 40; i++) {
			const Pose q = moved(p, {0.01f * i, 0, 0});
			REQUIRE(t.update((1000 + i * step) * ms, true, false, kAll, q.p, c));
			CHECK(furthest(t.shown, q) < 1e-5f);
		}
		CHECK(t.opacity == (40 * step > 150 ? 1.0f : t.opacity));
	}
}

TEST_CASE("a lost hand stays still, fades, goes; one found again comes back without a jump")
{
	const Pose p = restPose(false);
	TrackConfig c;
	Track t(false);
	int64_t now = 1000 * ms;
	for (int i = 0; i < 50; i++, now += 10 * ms) {
		t.update(now, true, false, kAll, p.p, c);
	}
	REQUIRE(t.opacity == 1);
	// 100 ms lost, then back 5 cm away.
	for (int i = 0; i < 10; i++, now += 10 * ms) {
		REQUIRE(t.update(now, false, false, 0, p.p, c));
		CHECK(furthest(t.shown, p) < 1e-6f);
		CHECK(t.opacity == 1);
	}
	const Pose q = moved(p, {0.05f, 0, 0});
	Pose before = t.shown;
	for (int i = 0; i < 20; i++, now += 10 * ms) {
		t.update(now, true, false, kAll, q.p, c);
		CHECK(furthest(t.shown, before) < 0.012f);
		before = t.shown;
	}
	CHECK(furthest(t.shown, q) < 1e-5f);
	// Lost for good.
	bool shown = true;
	for (int i = 0; i < 50; i++, now += 10 * ms) {
		shown = t.update(now, false, false, 0, p.p, c);
	}
	CHECK_FALSE(shown);
	// Somewhere else entirely: there at once, fading in.
	const Pose far = moved(p, {0.6f, 0, 0});
	t.update(now, true, false, kAll, far.p, c);
	CHECK(furthest(t.shown, far) < 1e-5f);
	CHECK(t.opacity < 0.2f);
}

TEST_CASE("back far away while still shown: not dragged across the room")
{
	const Pose p = restPose(true), far = moved(p, {0, 0.5f, 0});
	TrackConfig c;
	Track t(true);
	int64_t now = 1000 * ms;
	for (int i = 0; i < 30; i++, now += 10 * ms) {
		t.update(now, true, false, kAll, p.p, c);
	}
	t.update(now, false, false, 0, p.p, c);
	now += 10 * ms;
	t.update(now, true, false, kAll, far.p, c);
	CHECK(furthest(t.shown, far) < 1e-5f);
	CHECK(t.opacity < 0.2f);
}

TEST_CASE("a joint that's missing stays with the hand; without the knuckles there's no hand")
{
	for (bool left : {false, true}) {
		const float some[5] = {0.3f, 0.6f, 0.2f, 0.5f, 0.4f};
		const Pose p = demoPose(left, some, {}, {});
		TrackConfig c;
		Track t(left);
		t.update(1000 * ms, true, false, kAll, p.p, c);
		const M3 r = turn({0, 1, 0}, 0.9f);
		Pose q;
		for (int i = 0; i < kJoints; i++) {
			q.p[i] = V{0.1f, 0.2f, 0.3f} + r * p.p[i];
		}
		Pose given = q;
		given.p[10] = {9, 9, 9};
		given.p[14] = {NAN, 0, 0};
		REQUIRE(t.update(1010 * ms, true, false, kAll & ~(1u << 10), given.p, c));
		CHECK(furthest(t.shown, q) < 1e-4f);

		// From the first frame on: the rest hand's, on the palm's own side.
		Track fresh(left);
		const Pose rest = restPose(left);
		given = rest;
		given.p[10] = {9, 9, 9};
		REQUIRE(fresh.update(1000 * ms, true, false, kAll & ~(1u << 10), given.p, c));
		CHECK(furthest(fresh.shown, rest) < 1e-4f);

		Track none(left);
		CHECK_FALSE(none.update(1000 * ms, true, false, kAll & ~(1u << 12), p.p, c));
		CHECK_FALSE(none.update(1010 * ms, true, false, 0, p.p, c));
	}
}

TEST_CASE("smoothing goes by time, scale is about the wrist")
{
	const Pose p = restPose(false), q = moved(p, {0.1f, 0, 0});
	TrackConfig c;
	c.smooth_ms = 40;
	float at[2];
	int n = 0;
	for (int step : {5, 20}) {
		Track t(false);
		int64_t now = 1000 * ms;
		for (int i = 0; i < 100; i++, now += 10 * ms) {
			t.update(now, true, false, kAll, p.p, c);
		}
		for (int e = 0; e < 40; e += step, now += step * ms) {
			t.update(now - 10 * ms + step * ms, true, false, kAll, q.p, c);
		}
		at[n++] = t.shown.p[1].x;
	}
	CHECK(std::fabs(at[0] - at[1]) < 0.002f);
	CHECK(std::fabs(at[0] - 0.0632f) < 0.003f);
	c = {};
	c.scale = 1.5f;
	Track t(false);
	t.update(1000 * ms, true, false, kAll, q.p, c);
	CHECK(len(t.shown.p[1] - q.p[1]) < 1e-6f);
	CHECK(std::fabs(len(t.shown.p[10] - q.p[1]) - 1.5f * len(q.p[10] - q.p[1])) < 1e-5f);
}

TEST_CASE("settings: read, kept in range, the rest reported")
{
	const Config c = Config::parse("# hands\nLEFT=0\n COLOR = blue # cold\nOPACITY=0.5\r\nQUALITY=high\nSCALE=1.1\n"
	                               "OPACITY=7\nSMOOTH_MS=abc\nFOO=1\njunk\nTIPS=1\nGAMES=0\nCOLOR=plaid\n");
	CHECK_FALSE(c.show[0]);
	CHECK(c.show[1]);
	CHECK(c.color == "blue");
	CHECK(c.opacity == 0.5f);
	CHECK(c.px == 768);
	CHECK(c.track.scale == 1.1f);
	CHECK(c.track.smooth_ms == 0);
	CHECK(c.tips);
	CHECK_FALSE(c.games);
	CHECK(c.bad == "OPACITY=7; SMOOTH_MS=abc; FOO=1; junk; COLOR=plaid");
	CHECK(Config::parse("").bad.empty());
	// As they come: the veil, with no light at the fingertips of its own.
	CHECK(Config::parse("").profile == "veil");
	CHECK(Config::parse("").style == 3);
	CHECK(Config::parse("").opacity == 0.62f);
	CHECK_FALSE(Config::parse("").tips);
	CHECK(Config::parse("STYLE=skin").bad == "STYLE=skin");
}

TEST_CASE("profiles: each its own look and settings")
{
	const struct
	{
		const char *name, *color;
		int style;
		float opacity;
		bool tips;
	} own[] = {{"skin", "natural", 0, 0.85f, false},
	           {"glass", "blue", 1, 0.22f, true},
	           {"shadow", "charcoal", 2, 0.78f, false}, {"veil", "charcoal", 3, 0.62f, false},
	           {"natural", "natural", 4, 1, false},     {"clay", "natural", 5, 1, false},
	           {"shell", "natural", 6, 1, false},       {"ink", "natural", 7, 1, false}};
	for (const auto &o : own) {
		// Picked in the file, or without one by the command line.
		for (const Config &c : {Config::parse(std::string("PROFILE=") + o.name), Config::parse("", o.name)}) {
			CHECK(c.profile == o.name);
			CHECK(c.style == o.style);
			CHECK(c.color == o.color);
			CHECK(c.opacity == o.opacity);
			CHECK(c.tips == o.tips);
			CHECK(c.bad.empty());
		}
	}
	const std::string file = "SCALE=1.1\n[shadow]\nOPACITY=0.5\nCOLOR=dark\n[glass]\nOPACITY=0.1\n";
	Config c = Config::parse("PROFILE=shadow\n" + file);
	CHECK(c.opacity == 0.5f);
	CHECK(c.color == "dark");
	CHECK(c.track.scale == 1.1f);
	c = Config::parse("PROFILE=glass\n" + file);
	CHECK(c.opacity == 0.1f);
	CHECK(c.color == "blue");
	CHECK(c.track.scale == 1.1f);
	c = Config::parse("PROFILE=skin\n" + file);
	CHECK(c.opacity == 0.85f);
	CHECK(c.bad.empty());
	// The file before the command line; picked after other lines just the same.
	CHECK(Config::parse("OPACITY=0.4\nPROFILE=shadow", "skin").style == 2);
	CHECK(Config::parse("OPACITY=0.4\nPROFILE=shadow").opacity == 0.4f);
	// Mistakes are reported, once, in the other profiles' sections too.
	CHECK(Config::parse("PROFILE=wood").bad == "PROFILE=wood");
	CHECK(Config::parse("PROFILE=wood").profile == "veil");
	CHECK(Config::parse("[wood]\nOPACITY=0.4").bad == "[wood]");
	CHECK(Config::parse("[wood]\nOPACITY=0.4").opacity == 0.62f);
	CHECK(Config::parse("[shadow]\nOPACITY=9").bad == "OPACITY=9");
	CHECK(Config::parse("[shadow]\nPROFILE=shadow").profile == "veil");
}

TEST_CASE("shake: none on a straight path however uneven the times, the noise's size else")
{
	Shake even;
	for (int i = 0; i < 500; i++) {
		const int64_t t = 1000 * ms + i * 10 * ms + (i % 3) * 2 * ms;
		even.add(t, V{0.3f * (float)((t - 1000 * ms) * 1e-9), 1, 0});
		even.add(t, V{5, 5, 5}); // the same time again: not a sample
	}
	CHECK(even.moving.n > 450);
	CHECK(even.moving.mm() < 0.05f);
	CHECK(even.still.n == 0);
	// Shown at even times instead of its own, the same path is uneven.
	Shake drawn;
	for (int i = 0; i < 500; i++) {
		drawn.add(1000 * ms + i * 10 * ms, V{0.3f * (float)(i * 0.010 + (i % 3) * 0.002), 1, 0});
	}
	CHECK(drawn.moving.mm() > 0.3f);
	// A still hand that jitters 0.1 mm to and fro: 0.2 mm off the line between its neighbours.
	Shake still;
	for (int i = 0; i < 300; i++) {
		still.add(1000 * ms + i * 10 * ms, V{0.0001f * (i % 2 ? 1 : -1), 1, 0});
	}
	CHECK(std::fabs(still.still.mm() - 0.2f) < 0.01f);
	// Lost for a while in between, somewhere else after: not a jump.
	Shake gap;
	gap.add(1000 * ms, {0, 0, 0});
	gap.add(1010 * ms, {0, 0, 0});
	gap.add(2000 * ms, {1, 0, 0});
	gap.add(2010 * ms, {1, 0, 0});
	CHECK(gap.still.n + gap.moving.n == 0);
	gap.add(2020 * ms, {1, 0, 0});
	CHECK(gap.still.n == 1);
	gap.clear();
	CHECK(gap.still.mm() == -1);
}

TEST_CASE("the hands are shown with the dashboard only, unless asked for everywhere")
{
	for (const Profile &p : kProfiles) {
		const Config c = Config::parse("", p.name);
		CHECK(c.shownWith(true));
		CHECK_FALSE(c.shownWith(false));
	}
	CHECK(Config::parse("GAMES=1").shownWith(false));
	CHECK(Config::parse("GAMES=1").shownWith(true));
	CHECK_FALSE(Config::parse("GAMES=0").shownWith(false));
	CHECK(Config::parse("GAMES=0").shownWith(true));
}

TEST_CASE("even: a moving hand stored at 111 Hz is drawn at 90 Hz on its path, at even steps")
{
	Even e;
	Shake with, without;
	const Pose rest = restPose(false);
	const int64_t step = 1000000000 / 111, draw = 1000000000 / 90;
	int64_t stored = 0;
	float worst = 0;
	for (int i = 1; i < 900; i++) {
		const int64_t now = 1000 * ms + i * draw;
		const int64_t t = now / step * step; // the newest there is
		auto place = [&](int64_t at) { return moved(rest, {0.4f * (float)((at - 1000 * ms) * 1e-9), 0, 0}); };
		const Pose p = place(t);
		e.add(t, kAll, p.p);
		V out[kJoints];
		uint32_t valid = 0;
		e.get(now, valid, out);
		CHECK(valid == kAll);
		if (i > 5) {
			with.add(now, out[1]);
			without.add(now, p.p[1]);
			// Where it was then, not somewhere made up.
			worst = std::max(worst, len(out[10] - place(now - Even::kBackNs).p[10]));
		}
		stored = t;
	}
	(void)stored;
	CHECK(worst < 0.0005f);
	CHECK(with.moving.mm() < 0.1f);
	CHECK(without.moving.mm() > 5 * with.moving.mm());
}

TEST_CASE("even: the first one at once, nothing joined over a gap, a missing joint is missing")
{
	const Pose a = restPose(false), b = moved(a, {0.5f, 0, 0});
	Even e;
	V out[kJoints];
	uint32_t valid = 1;
	CHECK(e.get(1000 * ms, valid, out) == 0);
	CHECK(valid == 0);
	e.add(1000 * ms, kAll, a.p);
	e.get(1001 * ms, valid, out);
	CHECK(len(out[1] - a.p[1]) < 1e-6f);
	e.add(1200 * ms, kAll, b.p); // lost meanwhile
	for (int64_t t = 1200; t < 1230; t += 3) {
		e.get(t * ms, valid, out);
		CHECK(len(out[1] - b.p[1]) < 1e-6f);
	}
	e.add(1209 * ms, kAll & ~(1u << 10), b.p);
	e.get(1216 * ms, valid, out);
	CHECK(valid == (kAll & ~(1u << 10)));
	e.add(1209 * ms, kAll, a.p); // the same again
	e.get(1300 * ms, valid, out);
	CHECK(len(out[1] - b.p[1]) < 1e-6f);
	e.lost();
	e.get(1300 * ms, valid, out);
	CHECK(valid == 0);
}

TEST_CASE("side menu: opens after half a second on it, not while it's pinched again and again")
{
	Rest r;
	int64_t t = 1000 * ms;
	auto run = [&](int for_ms, bool on, bool down) {
		for (int64_t e = t + for_ms * ms; t < e; t += 11 * ms) {
			r.update(t, on, 0.5f, 0.5f, down);
		}
	};
	run(200, false, false);
	CHECK_FALSE(r.open(t));
	run(450, true, false);
	CHECK_FALSE(r.open(t));
	run(200, true, false);
	CHECK_FALSE(r.open(t)); // opening
	run(300, true, false);
	CHECK(r.open(t));
	CHECK(r.restedNs(t) > 900 * ms);
	// Stays through a press, and a short slip.
	run(150, true, true);
	run(100, true, false);
	CHECK(r.open(t));
	run(400, false, false);
	CHECK(r.open(t));
	CHECK(r.slips() == 1);
	run(50, true, false);
	run(1000, true, false);
	CHECK(r.open(t));
	// Off for longer: collapsed.
	run(900, false, false);
	CHECK_FALSE(r.open(t));
	CHECK(r.restedNs(t) == 0);
	// The 20:33 try: three quick pinches, each before it opened, 0.3 s apart.
	run(3000, false, false);
	run(300, true, false);
	for (int i = 0; i < 3; i++) {
		run(100, true, true);
		run(220, true, false);
		CHECK_FALSE(r.open(t));
	}
	run(1200, true, false);
	CHECK_FALSE(r.open(t));
	run(600, true, false);
	CHECK(r.open(t));
}

TEST_CASE("side menu: how steady the laser was")
{
	Rest r;
	int64_t t = 1000 * ms;
	for (int i = 0; i < 60; i++, t += 11 * ms) {
		r.update(t, true, 0.5f + 0.05f * (float)(i % 2), 0.5f, false);
	}
	CHECK(std::fabs(r.wander() - 0.05f) < 1e-4f);
	for (int i = 0; i < 3; i++) {
		r.update(t += 11 * ms, false, 0, 0, false);
		r.update(t += 11 * ms, true, 0.5f, 0.5f, false);
	}
	CHECK(r.slips() == 3);
	CHECK(r.wander() == 0); // what was before a slip doesn't count
	for (int i = 0; i < 300; i++) {
		r.update(t += 11 * ms, true, 0.5f, 0.5f, false);
	}
	CHECK(r.slips() == 0);
}

TEST_CASE("the fingertips' signal")
{
	CHECK(glow(false, false, false) == Glow::None);
	CHECK(glow(false, false, true) == Glow::None); // still open, the laser elsewhere
	CHECK(glow(false, true, false) == Glow::Waiting);
	CHECK(glow(false, true, true) == Glow::Ready);
	CHECK(glow(true, true, false) == Glow::Pinch);
	CHECK(glow(true, false, false) == Glow::Pinch);
	float a[4], b[4];
	glowColor(Glow::None, a);
	CHECK(a[3] == 0);
	glowColor(Glow::Waiting, a);
	glowColor(Glow::Ready, b);
	CHECK(a[3] > 0.5f);
	CHECK(std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) > 0.5f);
	CHECK_FALSE(Config::parse("FEEDBACK=0").feedback);
	CHECK(Config::parse("").feedback);
}

TEST_CASE("back: the driver hears which device has the laser, and nothing once nobody says")
{
	const std::string name = "/psvr2_hands_back_test_" + std::to_string(getpid());
	share::BackReader r(name);
	int64_t t = 1000 * ms;
	CHECK(r.laser(t) == share::kNoDevice);
	{
		share::BackWriter w(name);
		t += 600 * ms;
		CHECK(r.laser(t) == share::kNoDevice); // nothing said yet
		w.put(t, 3);
		t += 600 * ms;
		w.put(t, 3);
		CHECK(r.laser(t) == 3);
		w.put(t += 10 * ms, 4);
		CHECK(r.laser(t) == 4);
		w.put(t += 10 * ms, share::kNoDevice);
		CHECK(r.laser(t) == share::kNoDevice);
		w.put(t += 10 * ms, 4);
		CHECK(r.laser(t + 100 * ms) == 4);
		CHECK(r.laser(t + 200 * ms) == share::kNoDevice); // hung
		w.put(t += 300 * ms, 5);
		CHECK(r.laser(t) == 5);
	}
	CHECK(r.laser(t) == share::kNoDevice);
	share::BackWriter again(name);
	t += 1000 * ms;
	again.put(t, 7);
	CHECK(r.laser(t) == 7);
}

TEST_CASE("back: whether the laser is on the dashboard's panels, and not once nobody says")
{
	const std::string name = "/psvr2_hands_menus_test_" + std::to_string(getpid());
	share::BackReader r(name);
	int64_t t = 1000 * ms;
	CHECK_FALSE(r.menus(t));
	share::BackWriter w(name);
	t += 600 * ms;
	w.put(t, 3, true);
	CHECK(r.menus(t));
	CHECK(r.laser(t) == 3);
	w.put(t += 10 * ms, 3, false);
	CHECK_FALSE(r.menus(t));
	w.put(t += 10 * ms, 3, true);
	CHECK(r.menus(t + 100 * ms));
	CHECK_FALSE(r.menus(t + 200 * ms)); // hung: the game has its buttons
}

TEST_CASE("the laser: which panels are the dashboard's, and where a controller points")
{
	CHECK(isMenu("valve.steam.gamepadui.bar"));
	CHECK(isMenu("valve.steam.gamepadui.frame.menu.17910006"));
	CHECK(isMenu("valve.steam.gamepadui.main"));
	CHECK(isMenu("system.keyboard"));
	CHECK_FALSE(isMenu("valve.steam.desktopgame.1145360")); // the game's screen
	CHECK_FALSE(isMenu("valve.steam.desktopgame.pointer"));
	CHECK_FALSE(isMenu("psvr2.handview.left"));
	CHECK_FALSE(isMenu("")); // not known
	// A controller 1 m up, turned 90 degrees to the left, its tip 0.1 m ahead and 37.4 degrees down.
	const vr::HmdMatrix34_t device = {{{0, 0, 1, 0}, {0, 1, 0, 1}, {-1, 0, 0, 0}}};
	const vr::HmdMatrix34_t tip = {{{1, 0, 0, 0}, {0, 0.7944f, 0.6074f, 0}, {0, -0.6074f, 0.7944f, -0.1f}}};
	const vr::VROverlayIntersectionParams_t ray = rayOfPart(device, tip);
	CHECK(std::fabs(ray.vSource.v[0] + 0.1f) < 1e-5f);
	CHECK(std::fabs(ray.vSource.v[1] - 1.0f) < 1e-5f);
	CHECK(std::fabs(ray.vDirection.v[0] + 0.7944f) < 1e-4f);
	CHECK(std::fabs(ray.vDirection.v[1] + 0.6074f) < 1e-4f);
	CHECK(std::fabs(ray.vDirection.v[2]) < 1e-5f);
}

TEST_CASE("the laser stays on the dashboard's panels until it has clearly left")
{
	OnMenus m;
	int64_t t = 1000 * ms;
	auto run = [&](int for_ms, bool panel, bool game) {
		bool on = false;
		for (int64_t e = t + for_ms * ms; t < e; t += 10 * ms) {
			on = m.update(t, true, panel, game);
		}
		return on;
	};
	CHECK_FALSE(run(100, true, false)); // SteamVR hasn't said anything
	m.cameOn(t, true);
	CHECK(run(10, false, false)); // at once, seen or not
	CHECK(run(1000, true, false));
	CHECK(run(400, false, false)); // looks that miss
	CHECK(run(100, true, false));
	CHECK_FALSE(run(600, false, false)); // it left, for nothing
	m.back(t);
	CHECK(run(500, true, false));
	CHECK(run(100, false, true)); // past the game's screen
	CHECK_FALSE(run(100, false, true));
	m.cameOn(t, true);
	CHECK(run(2500, false, false)); // a panel we never see it on
	CHECK_FALSE(run(700, false, false));
	m.cameOn(t, true);
	CHECK(run(100, true, true)); // the panel in front of the screen
	m.cameOn(t, false); // SteamVR: on the game's
	CHECK_FALSE(run(10, true, false));
	m.cameOn(t, true);
	CHECK_FALSE(m.update(t, false, true, false)); // the dashboard closed
}

TEST_CASE("connects only to a SteamVR that has been up for a while")
{
	Ready r;
	int64_t t = 1000 * ms;
	auto run = [&](int for_ms, bool d, bool c, bool w) {
		bool any = false;
		for (int64_t e = t + for_ms * ms; t < e; t += 250 * ms) {
			any = r.update(t, d, c, w) || any;
		}
		return any;
	};
	CHECK_FALSE(run(60000, true, true, false)); // the 19:20 start: no window yet
	CHECK_FALSE(run(60000, true, false, true));
	CHECK_FALSE(run(60000, false, true, true));
	CHECK_FALSE(run(4500, true, true, true));
	CHECK_FALSE(run(250, true, true, false)); // the window went: from the beginning
	CHECK_FALSE(run(4750, true, true, true));
	CHECK(run(750, true, true, true));
}

TEST_CASE("connects at once when SteamVR's own programs are connected, else after a while")
{
	Ready r;
	const int64_t t = 1000 * ms;
	// Connected counts only while all of them run.
	CHECK_FALSE(r.update(t, true, true, false, true));
	CHECK_FALSE(r.update(t + 1 * ms, true, false, true, true));
	CHECK_FALSE(r.update(t + 2 * ms, false, true, true, true));
	// Running, but not connected yet: as before, for the whole wait.
	CHECK_FALSE(r.update(t + 3 * ms, true, true, true, false));
	CHECK_FALSE(r.update(t + 4900 * ms, true, true, true, false));
	CHECK(r.update(t + 4901 * ms, true, true, true, true));
	// Never said to be connected: the wait as before.
	Ready never;
	CHECK_FALSE(never.update(t, true, true, true, false));
	CHECK_FALSE(never.update(t + 4999 * ms, true, true, true, false));
	CHECK(never.update(t + 5000 * ms, true, true, true, false));
}

TEST_CASE("SteamVR is up once its compositor, web pages and window are connected")
{
	auto up = [](uint32_t compositor, uint32_t web, uint32_t window) {
		return steamvrUp([&](const char *key) -> uint32_t {
			const std::string k = key;
			return k == "openvr.component.vrcompositor" ? compositor
			       : k == "openvr.component.vrwebhelper" ? web
			       : k == "openvr.component.vrmonitor"   ? window
			                                             : 0;
		});
	};
	CHECK(up(10900, 16844, 4960)); // 2026-12-25 15:02:10.740, by SteamVR's own log
	CHECK_FALSE(up(10900, 16844, 0)); // 10.7 s: the window isn't yet
	CHECK_FALSE(up(10900, 0, 4960));
	CHECK_FALSE(up(0, 16844, 4960));
}

TEST_CASE("processes are found by their whole name")
{
#ifdef _WIN32
	CHECK(processRuns("tests_hand_view"));
	CHECK(processRuns("Tests_Hand_View"));
	CHECK_FALSE(processRuns("tests_hand"));
	CHECK_FALSE(processRuns("tests_hand_view2"));
	CHECK_FALSE(processRuns("tests_hand_view.exe"));
#else
	char dir[] = "/tmp/hv_proc_XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string base = dir;
	for (const char *n : {"/77", "/78", "/self"}) {
		REQUIRE(mkdir((base + n).c_str(), 0700) == 0);
	}
	auto write = [&](const char *n, const char *what) {
		FILE *f = fopen((base + n + "/comm").c_str(), "w");
		REQUIRE(f != nullptr);
		fputs(what, f);
		fclose(f);
	};
	write("/77", "vrmonitor\n");
	write("/self", "vrcompositor\n");
	CHECK(processRuns("vrmonitor", dir));
	CHECK_FALSE(processRuns("vrmon", dir));
	CHECK_FALSE(processRuns("vrmonitor2", dir));
	CHECK_FALSE(processRuns("vrcompositor", dir));
	CHECK_FALSE(processRuns("vrmonitor", "/nonexistent"));
	for (const char *n : {"/77", "/self"}) {
		unlink((base + n + "/comm").c_str());
	}
	for (const char *n : {"/77", "/78", "/self", ""}) {
		rmdir((base + n).c_str());
	}
#endif
}

TEST_CASE("the room transform turns, then shifts")
{
	struct Q
	{
		double x, y, z, w;
	};
	struct P
	{
		double x, y, z;
	};
	const double r = std::sqrt(0.5);
	const struct
	{
		Q q;
		float want[3];
	} cases[] = {{{0, 0, 0, 1}, {0.1f, 1.45f, -0.4f}},     // not turned
	             {{0, r, 0, r}, {-0.4f, 1.45f, -0.1f}},    // a quarter turn left about up: ahead becomes left
	             {{r, 0, 0, r}, {0.1f, 0.65f, 1.2f}},      // about right: up becomes back
	             {{0, 0, r, r}, {-1.2f, 0.35f, -0.4f}},    // about back: right becomes up
	             {{0, 1, 0, 0}, {-0.1f, 1.45f, 0.4f}}};
	for (const auto &c : cases) {
		float out[3];
		share::toWorld(c.q, P{0, 0.25, 0}, P{0.1, 1.2, -0.4}, out);
		for (int i = 0; i < 3; i++) {
			CHECK(std::fabs(out[i] - c.want[i]) < 1e-5f);
		}
	}
}

TEST_CASE("shared memory: what's written is read, whole, across threads")
{
	const std::string name = "/psvr2_hands_test_" + std::to_string(getpid());
	share::Reader r(name);
	CHECK_FALSE(r.alive(share::nowNs()));
	{
		share::Writer w(name);
		REQUIRE(w.ok());
		std::atomic<bool> stop{false};
		std::thread writer([&] {
			for (uint32_t n = 1; !stop; n++) {
				share::Hand h;
				h.active = n;
				h.stored_ns = share::nowNs();
				h.ray_dir[2] = (float)(n & 0xfffff);
				h.click_down = n;
				for (auto &p : h.pos) {
					p[0] = p[1] = p[2] = (float)(n & 0xfffff);
				}
				w.put(0, h);
				if (n % 4 == 0) {
					std::this_thread::sleep_for(std::chrono::microseconds(50));
				}
			}
		});
		int read = 0, torn = 0;
		const int64_t end = share::nowNs() + 400 * ms;
		for (int64_t now = share::nowNs(); now < end; now = share::nowNs()) {
			share::Hand h;
			if (r.alive(now) && r.get(0, h) && h.active != 0) {
				read++;
				torn += h.click_down != h.active || h.ray_dir[2] != (float)(h.active & 0xfffff);
				for (auto &p : h.pos) {
					torn += p[0] != (float)(h.active & 0xfffff) || p[2] != p[0];
				}
			}
		}
		stop = true;
		writer.join();
		CHECK(read > 100); // how many depends on the machine
		CHECK(torn == 0);
	}
	CHECK_FALSE(r.alive(share::nowNs()));
	// A new driver: found again.
	share::Writer again(name);
	share::Hand h;
	h.stored_ns = share::nowNs() + 300 * ms;
	h.active = 7;
	again.put(1, h);
	CHECK(r.alive(share::nowNs() + 300 * ms));
	share::Hand got;
	REQUIRE(r.get(1, got));
	CHECK(got.active == 7);
	// And one that stopped writing.
	CHECK_FALSE(r.alive(h.stored_ns + 1500 * ms));
}
