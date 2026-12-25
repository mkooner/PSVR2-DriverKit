// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: the slide of the headset's tracking is taken out from its pictures of the room (psvr2_room_hold.h).
 *
 * A made-up room, as the user's: dark walls, a desk, a bright screen whose content scrolls, hands close to the head.
 */

#include "catch_amalgamated.hpp"

#include "psvr2_room_hold.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace {

constexpr int N = PSVR2_ROOM_HOLD_SIDE;
constexpr float kF = 280.0f, kC = 319.5f;

float
hash(int x, int y, int s)
{
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + (uint32_t)s * 2246822519u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return (float)((h ^ (h >> 16)) & 0xffff) / 65535.0f;
}
//! Marks of about @p size m, 0..1.
float
marks(float x, float y, float size, int s)
{
	x /= size;
	y /= size;
	const int ix = (int)std::floor(x), iy = (int)std::floor(y);
	return hash(ix, iy, s);
}

struct Scene
{
	float room = 1.0f;     //!< how clear the room's own marks are (0: nothing to see)
	float scroll = 0.0f;   //!< m the screen's content has moved up
	bool hands = false;
	float hand_t = 0.0f;
};

//! What a ray from @p o along @p d sees: grey levels.
float
see(const Scene &s, const float o[3], const float d[3])
{
	float best = 1e9f, v = 0;
	if (s.hands) {
		// Two hands (balls) 22 cm in front, waving over a good part of the picture.
		for (int i = 0; i < 2; i++) {
			const float c[3] = {(i ? 0.12f : -0.09f) + 0.04f * std::sin(3 * s.hand_t + i), -0.10f + 0.03f * std::sin(5 * s.hand_t + 2 * i),
			                    -0.33f};
			const float r = 0.085f;
			const float m[3] = {o[0] - c[0], o[1] - c[1], o[2] - c[2]};
			const float b = m[0] * d[0] + m[1] * d[1] + m[2] * d[2], n = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
			const float q = m[0] * m[0] + m[1] * m[1] + m[2] * m[2] - r * r, det = b * b - n * q;
			if (det > 0) {
				const float t = (-b - std::sqrt(det)) / n;
				if (t > 0 && t < best) {
					best = t;
					const float hx = o[0] + t * d[0] - c[0], hy = o[1] + t * d[1] - c[1];
					v = 30.0f + 14.0f * marks(hx, hy, 0.012f, 77 + i);
				}
			}
		}
	}
	auto plane = [&](int axis, float at, const std::function<bool(float, float, float *)> &look) {
		if (std::fabs(d[axis]) < 1e-6f) {
			return;
		}
		const float t = (at - o[axis]) / d[axis];
		if (t <= 0 || t >= best) {
			return;
		}
		const float p[3] = {o[0] + t * d[0], o[1] + t * d[1], o[2] + t * d[2]};
		float g;
		if (look(axis == 0 ? p[2] : p[0], axis == 1 ? p[2] : p[1], &g)) {
			best = t;
			v = g;
		}
	};
	// The screen: 70 x 40 cm, 80 cm away, white text on grey.
	plane(2, -0.8f, [&](float x, float y, float *g) {
		if (std::fabs(x) > 0.35f || y < -0.25f || y > 0.15f) {
			return false;
		}
		*g = marks(x, y - s.scroll, 0.012f, 5) > 0.6f ? 230.0f : 60.0f;
		return true;
	});
	const float k = s.room;
	plane(1, -0.42f, [&](float x, float z, float *g) { // the desk
		if (z < -1.0f || z > -0.25f || std::fabs(x) > 0.8f) {
			return false;
		}
		*g = 20 + 10 * k * (marks(x, z, 0.07f, 1) - 0.5f);
		return true;
	});
	plane(2, -1.9f, [&](float x, float y, float *g) { *g = 18 + 10 * k * (marks(x, y, 0.16f, 2) - 0.5f); return true; });
	plane(0, -1.5f, [&](float z, float y, float *g) { *g = 17 + 10 * k * (marks(z, y, 0.13f, 3) - 0.5f); return true; });
	plane(0, 1.4f, [&](float z, float y, float *g) { *g = 17 + 10 * k * (marks(z, y, 0.13f, 4) - 0.5f); return true; });
	plane(1, -1.1f, [&](float x, float z, float *g) { *g = 15 + 8 * k * (marks(x, z, 0.12f, 6) - 0.5f); return true; });
	plane(1, 1.3f, [&](float x, float z, float *g) { *g = 15 + 8 * k * (marks(x, z, 0.15f, 7) - 0.5f); return true; });
	return v;
}

struct Rig
{
	float to_head[2][9];
	xrt_vec3 at[2];
	Rig()
	{
		const float c = std::cos(0.2618f), s = std::sin(0.2618f);
		const float R[9] = {1, 0, 0, 0, -c, -s, 0, s, -c}; // 15 degrees down
		for (int i = 0; i < 2; i++) {
			std::copy(R, R + 9, to_head[i]);
			at[i] = {i ? 0.050f : -0.029f, -0.016f, -0.113f};
		}
	}
};

struct Run
{
	Rig rig;
	psvr2_room_hold *hold = psvr2_room_hold_create();
	psvr2_room_correction c = {};
	std::vector<uint8_t> px = std::vector<uint8_t>((size_t)N * N);
	uint32_t noise = 1;
	int measured = 0, looked = 0;
	float worst = 0, last = 0, fastest = 0; //!< m: passed on against the truth, after the first 3 s
	float late = 0;     //!< s: a picture was taken this long after the time it's said to be from
	float exposure = 0; //!< s: what moves meanwhile is blurred

	Run()
	{
		for (int i = 0; i < 2; i++) {
			psvr2_room_hold_set_camera(hold, i, rig.to_head[i], &rig.at[i]);
		}
	}
	~Run() { psvr2_room_hold_destroy(&hold); }

	void
	render(const Scene &s, int cam, const xrt_pose &head)
	{
		const float yaw = 2 * std::atan2(head.orientation.y, head.orientation.w), cy = std::cos(yaw), sy = std::sin(yaw);
		auto turn = [&](const float v[3], float o[3]) {
			o[0] = cy * v[0] + sy * v[2];
			o[1] = v[1];
			o[2] = -sy * v[0] + cy * v[2];
		};
		const float a[3] = {rig.at[cam].x, rig.at[cam].y, rig.at[cam].z};
		float o[3];
		turn(a, o);
		o[0] += head.position.x;
		o[1] += head.position.y;
		o[2] += head.position.z;
		for (int y = 0; y < N; y += 1) {
			for (int x = 0; x < N; x += 1) {
				const float r[3] = {(x - kC) / kF, (y - kC) / kF, 1};
				float h[3], d[3];
				for (int i = 0; i < 3; i++) {
					h[i] = rig.to_head[cam][i * 3] * r[0] + rig.to_head[cam][i * 3 + 1] * r[1] + rig.to_head[cam][i * 3 + 2] * r[2];
				}
				turn(h, d);
				noise = noise * 1664525u + 1013904223u;
				const float n = ((float)((noise >> 10) & 1023) / 1023.0f + (float)((noise >> 20) & 1023) / 1023.0f - 1.0f) * 5.0f;
				px[(size_t)y * N + x] = (uint8_t)std::fmin(255.0f, std::fmax(0.0f, see(s, o, d) + n + 0.5f));
			}
		}
	}

	/*!
	 * @p seconds of the room stream: the bottom pair one after the other, then 200 ms of the other two cameras. The headset
	 * says @p head plus @p slide.
	 */
	void
	go(float seconds,
	   const std::function<Scene(float)> &scene,
	   const std::function<xrt_pose(float)> &head,
	   const std::function<xrt_vec3(float)> &slide)
	{
		const int64_t step = 16666667;
		xrt_vec3 before = {0, 0, 0};
		for (int i = 0; i * 0.016666667f < seconds; i++) {
			const float t = (float)i * 0.016666667f;
			const int64_t ts = 1000000000 + i * step;
			const xrt_vec3 add = psvr2_room_correction_step(&c, ts), s = slide(t);
			const xrt_vec3 left = {s.x + add.x, s.y + add.y, s.z + add.z};
			last = std::sqrt(left.x * left.x + left.y * left.y + left.z * left.z);
			if (t > 3) {
				worst = std::fmax(worst, last);
			}
			if (i > 0) {
				const float d[3] = {add.x - before.x, add.y - before.y, add.z - before.z};
				fastest = std::fmax(fastest, std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) * 60);
			}
			before = add;
			if (i % 24 != 0 && i % 24 != 6) {
				continue;
			}
			xrt_pose p = head(t);
			const int cam = i % 24 == 6 ? 1 : 0;
			if (exposure > 0) {
				std::vector<float> sum(px.size());
				for (int k = 0; k < 5; k++) {
					render(scene(t), cam, head(t + late + exposure * ((float)k / 4 - 0.5f)));
					for (size_t j = 0; j < px.size(); j++) {
						sum[j] += (float)px[j] / 5;
					}
				}
				for (size_t j = 0; j < px.size(); j++) {
					px[j] = (uint8_t)(sum[j] + 0.5f);
				}
			} else {
				render(scene(t), cam, head(t + late));
			}
			// As the driver has it: the turn over the last 33 ms.
			const xrt_pose q = head(t - 0.033f);
			const float same = std::fabs(p.orientation.x * q.orientation.x + p.orientation.y * q.orientation.y +
			                             p.orientation.z * q.orientation.z + p.orientation.w * q.orientation.w);
			const float turning = 2 * std::acos(std::fmin(1.0f, same)) / 0.033f;
			p.position.x += left.x;
			p.position.y += left.y;
			p.position.z += left.z;
			psvr2_room_picture pic = {px.data(), cam, kF, kF, kC, kC, ts, p, turning};
			psvr2_room_hold_info info;
			psvr2_room_hold_look(hold, &pic, &info);
			looked++;
			if (info.result == PSVR2_ROOM_HOLD_MEASURED) {
				measured++;
				psvr2_room_correction_measured(&c, ts, &info.off);
			}
		}
	}
};

xrt_pose
still(float)
{
	return {{0, 0, 0, 1}, {0, 0, 0}};
}
xrt_vec3
none(float)
{
	return {0, 0, 0};
}
//! The user's: 2 cm/s, mostly forward.
xrt_vec3
creep(float t)
{
	const float s = t > 2 ? 0.02f * (t - 2) : 0;
	return {0.33f * s, 0.14f * s, -0.93f * s};
}

} // namespace

TEST_CASE("psvr2_room_hold: a slow slide with the head still is taken out, beside a screen that scrolls")
{
	Run r;
	r.go(12, [](float t) { Scene s; s.scroll = 0.05f * t; return s; }, still, creep);
	INFO("measured " << r.measured << " of " << r.looked << ", worst " << r.worst * 100 << " cm, at the end " << r.last * 100);
	CHECK(r.measured > r.looked * 3 / 4);
	CHECK(r.worst < 0.02f); // of 20 cm
	CHECK(r.last < 0.01f);
}

TEST_CASE("psvr2_room_hold: a scrolling screen doesn't move the head")
{
	Run r;
	r.go(8, [](float t) { Scene s; s.scroll = 0.05f * t; return s; }, still, none);
	INFO("worst " << r.worst * 100 << " cm");
	CHECK(r.worst < 0.005f);
}

TEST_CASE("psvr2_room_hold: with nothing to see but a scrolling screen, the position is left alone")
{
	Run r;
	r.go(8, [](float t) { Scene s; s.room = 0; s.scroll = 0.05f * t; return s; }, still, none);
	INFO("measured " << r.measured << ", worst " << r.worst * 100 << " cm");
	CHECK(r.worst < 0.01f);
}

TEST_CASE("psvr2_room_hold: the slide is taken out with hands close to the head")
{
	Run r;
	r.go(12, [](float t) { Scene s; s.hands = true; s.hand_t = t; s.scroll = 0.05f * t; return s; }, still, creep);
	INFO("measured " << r.measured << " of " << r.looked << ", worst " << r.worst * 100 << " cm, at the end " << r.last * 100);
	CHECK(r.measured > r.looked / 2);
	CHECK(r.worst < 0.02f);
	CHECK(r.last < 0.01f);
}

TEST_CASE("psvr2_room_hold: real movement isn't held back")
{
	Run r;
	auto moves = [](float t) {
		const float a = 0.25f * std::sin(0.8f * t);
		return xrt_pose{{0, std::sin(a / 2), 0, std::cos(a / 2)}, {0.08f * std::sin(1.1f * t), 0.03f * std::sin(0.7f * t), 0.10f * std::sin(0.5f * t)}};
	};
	r.go(12, [](float t) { Scene s; s.scroll = 0.05f * t; return s; }, moves, none);
	INFO("measured " << r.measured << " of " << r.looked << ", worst " << r.worst * 100 << " cm");
	CHECK(r.measured > r.looked / 2);
	CHECK(r.worst < 0.015f);
}

TEST_CASE("psvr2_room_hold: fast movement doesn't shift the view")
{
	Run r;
	r.exposure = 0.005f;
	r.late = GENERATE(-0.010f, 0.0f, 0.010f);
	const int kind = GENERATE(0, 1, 2);
	const char *name[] = {"lunges forward and back", "quick steps to the side", "quick turns while leaning"};
	auto moves = [kind](float t) {
		xrt_pose p = still(t);
		// Every 2 s there (0.4 s), and back a second later; up to about 1.6 m/s.
		const float k = std::fmod(t, 2.0f), up = std::fmin(1.0f, k / 0.4f), down = std::fmin(1.0f, std::fmax(0.0f, k - 1.0f) / 0.4f);
		auto ease = [](float x) { return 0.5f - 0.5f * std::cos(3.14159265f * x); };
		const float at = t < 4 ? 0.0f : ease(up) - ease(down);
		if (kind == 0) {
			p.position.z = -0.40f * at;
		} else if (kind == 1) {
			p.position.x = 0.40f * at;
		} else {
			p.position.x = 0.15f * at;
			p.orientation = {0, std::sin(0.4f * at), 0, std::cos(0.4f * at)}; // 46 degrees
		}
		return p;
	};
	r.go(14, [](float t) { Scene s; s.scroll = 0.05f * t; return s; }, moves, none);
	WARN(name[kind] << ", picture time off by " << r.late * 1000 << " ms: measured " << r.measured << " of " << r.looked << ", worst "
	                << r.worst * 100 << " cm, at the end " << r.last * 100 << " cm");
	CHECK(r.worst < 0.015f);
	CHECK(r.last < 0.010f);
}

TEST_CASE("psvr2_room_correction: goes on with the slide, never jumps")
{
	psvr2_room_correction c = {};
	xrt_vec3 before = {0, 0, 0};
	float fastest = 0;
	for (int i = 0; i < 600; i++) {
		const int64_t ts = 1000000000 + (int64_t)i * 16666667;
		const xrt_vec3 now = psvr2_room_correction_step(&c, ts);
		fastest = std::fmax(fastest, std::fabs(now.x - before.x) * 60);
		before = now;
		if (i % 12 == 0) {
			// 30 cm off from one moment to the next.
			const xrt_vec3 off = {0.30f - now.x, 0, 0};
			psvr2_room_correction_measured(&c, ts, &off);
		}
	}
	CHECK(fastest < 0.09f);
	CHECK(before.x == Catch::Approx(0.30f).margin(0.005f));
	const xrt_vec3 off = {0.5f, 0, 0};
	CHECK_FALSE(psvr2_room_correction_measured(&c, 1000000000 + 599ll * 16666667, &off)); // once isn't enough
}
