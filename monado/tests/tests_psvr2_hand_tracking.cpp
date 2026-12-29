// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The PS VR2 hand tracker with drawn pictures of all four cameras: which cameras it asks for, and where hands end up.
 *
 * psvr2_hand_tracking.c itself runs, threads and all, at 60 moments a second. Each hand is drawn as a square (the right one
 * has a hole in the middle) where the four cameras have it. The neural networks are replaced by code that finds those squares in the pictures it
 * is given and goes by the camera poses it is given: a wrong picture, camera, axis or head pose puts the hand elsewhere.
 * What this can't show is how well the real networks see real hands.
 */
#ifdef __APPLE__ // libc++'s math.h has templates: not for the first time in extern "C"
#include <math.h>
#include <cmath>
#endif
extern "C" {
#include "psvr2_hand_predict.h"
#include "psvr2_hand_tracking.h"
#include "psvr2_top_turn.h"
#include "tracking/t_hand_tracking.h"
#include "hand/mercury/hg_interface.h"
#include "hand/t_hand_diag.h"
}
#include "psvr2_camera_views.h"
#include "psvr2_ht_umetrack.h"
#include "psvr2_ht_ut_constants.h"
#include "psvr2_ht_ut_core.hpp"
#include "psvr2_interface.h"
#include "psvr2_protocol.h"
#include "math/m_api.h"
#include "math/m_vec3.h"
#include "os/os_time.h"
#include "util/u_device.h"
#include "util/u_misc.h"
#include "xrt/xrt_frame.h"

#include "catch_amalgamated.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <random>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
	#include <cerrno>
	#include <direct.h> // _mkdir: MinGW's sys/stat.h mkdir is 1-arg, no mode
	// The Windows CRT has no POSIX setenv/unsetenv, and its mkdir takes no mode.
	// The Session fixture below points XDG_CONFIG_HOME/XDG_DATA_HOME (and, on
	// Windows, LOCALAPPDATA — u_file.cpp's resolver reads that one there, not XDG)
	// at a fresh temp dir, damps PSVR2_HT_LOG, clears PSVR2_UMETRACK, and makes the
	// two model subdirs; provide file-local shims with the same signatures and
	// semantics — the pattern of psvr2_hand_tracking.c's driver shim. The writes MUST go through
	// _putenv_s: it updates BOTH the Win32 process environment block and the CRT's
	// own environment copy that getenv reads — SetEnvironmentVariableA updates only
	// the former and would be invisible to the CRT-based readers here (T4b
	// CRITICAL-1, probe-verified under Wine). overwrite=0 checks getenv first
	// (POSIX no-clobber); unsetenv is _putenv_s(name, ""), which deletes the variable
	// (probe-verified under Wine); failures set errno=ENOMEM and return -1.
	static int
	setenv(const char *name, const char *value, int overwrite)
	{
		if (overwrite == 0 && getenv(name) != NULL) {
			return 0;
		}
		if (_putenv_s(name, value) == 0) {
			return 0;
		}
		errno = ENOMEM;
		return -1;
	}

	static int
	unsetenv(const char *name)
	{
		if (_putenv_s(name, "") == 0) {
			return 0;
		}
		errno = ENOMEM;
		return -1;
	}

	#ifdef _MSC_VER
	#include <filesystem>
	// MinGW has it in <unistd.h>.
	static int
	truncate(const char *path, long size)
	{
		std::error_code e;
		std::filesystem::resize_file(path, size, e);
		return e ? -1 : 0;
	}
	#endif
#endif

namespace {

using V = xrt_vec3;
constexpr int64_t ms = 1000000;
constexpr float kRad = (float)M_PI / 180.0f;

xrt_quat
turned(float x_deg, float y_deg, float z_deg)
{
	const auto about = [](V axis, float deg) {
		xrt_quat q;
		math_quat_from_angle_vector(deg * kRad, &axis, &q);
		return q;
	};
	xrt_quat y = about({0, 1, 0}, y_deg), x = about({1, 0, 0}, x_deg), z = about({0, 0, 1}, z_deg), q;
	math_quat_rotate(&y, &x, &q);
	math_quat_rotate(&q, &z, &q);
	return q;
}

V
at(const xrt_pose &p, V v)
{
	V o;
	math_pose_transform_point(&p, &v, &o);
	return o;
}

/*
 *
 * The headset and the hands.
 *
 */

//! Cameras about where the headset has them. The lenses' axes are not those of the 640x640 pictures.
struct Rig
{
	xrt_quat straight = turned(-15, 0, 0), look[4];
	xrt_pose cam[4]; //!< the lenses in the head
	t_camera_calibration cal[4] = {};

	Rig()
	{
		const V pos[4] = {{-0.0395f, -0.030f, -0.050f}, {0.0395f, -0.030f, -0.050f}, {-0.0665f, 0.040f, -0.040f}, {0.0665f, 0.040f, -0.040f}};
		const xrt_quat axes[4] = {turned(-25, 12, 3), turned(-25, -12, -3), turned(8, 55, 20), turned(8, -55, -20)};
		for (int c = 0; c < 4; c++) {
			cam[c] = {axes[c], pos[c]};
			look[c] = XRT_QUAT_IDENTITY;
			if (c > 1) {
				xrt_matrix_3x3 m; // the driver's guess is in OpenCV axes
				for (int i = 0; i < 9; i++) {
					m.v[i] = ((i / 3 == 0) == (i % 3 == 0) ? 1.0f : -1.0f) * psvr2_top_turn_guess[c - 2][i];
				}
				math_quat_from_matrix_3x3(&m, &look[c]);
				math_quat_normalize(&look[c]);
			}
			cal[c].image_size_pixels = {1016, 1016};
			cal[c].intrinsics[0][0] = cal[c].intrinsics[1][1] = kFull;
			cal[c].intrinsics[0][2] = cal[c].intrinsics[1][2] = 508;
			cal[c].intrinsics[2][2] = 1;
			cal[c].distortion_model = T_DISTORTION_OPENCV_RADTAN_8;
		}
	}
	//! Picture @p c in the head: straightened by the headset, or the camera's own.
	xrt_pose
	picture(int c, bool full) const
	{
		xrt_pose p = cam[c];
		if (!full) {
			math_quat_rotate(&straight, &look[c], &p.orientation);
		}
		return p;
	}
	static constexpr float kFull = 430.0f;
};

const Rig &
rig()
{
	static const Rig r;
	return r;
}

struct Hand
{
	bool there = true;
	V pos = {0, 0, 0};     //!< the middle of its points, in the real room
	unsigned cameras = 15; //!< those that aren't covered
};

std::mutex g_lock;
Hand g_hand[2];                           // left, right
std::function<xrt_pose(int64_t)> g_head;  // where the head really is
xrt_pose g_room = XRT_POSE_IDENTITY;      // the headset's room over the real one: it changes when the headset corrects itself

//! UmeTrack's points about their middle (mm), the right hand's mirrored.
const float (&shape(int hand))[21][3]
{
	static float s[2][21][3];
	static const bool made = [] {
		for (int a = 0; a < 3; a++) {
			float mid = 0;
			for (int i = 0; i < 21; i++) {
				mid += k_ut_open_hand[i * 3 + a] / 21;
			}
			for (int i = 0; i < 21; i++) {
				s[0][i][a] = k_ut_open_hand[i * 3 + a] - mid;
				s[1][i][a] = (a == 0 ? -1 : 1) * s[0][i][a];
			}
		}
		return true;
	}();
	(void)made;
	return s[hand];
}

//! Half the side of a hand's square in a 640x640 picture and in the 1016x1016 one.
float
half_side(int hand, bool full)
{
	return (hand == 0 ? 8.0f : 13.0f) * (full ? 1.2f : 1.0f);
}

bool
project(const xrt_pose &picture, V room, bool full, float *u, float *v)
{
	xrt_pose inv;
	math_pose_invert(&picture, &inv);
	const V p = at(inv, room);
	if (p.z > -0.03f) {
		return false;
	}
	const float f = full ? Rig::kFull : 349.21872f, c = full ? 508.0f : 319.5f, side = full ? 1015 : 639;
	*u = c + f * p.x / -p.z;
	*v = c + f * -p.y / -p.z;
	return *u > 24 && *v > 24 && *u < side - 24 && *v < side - 24;
}

//! Both cameras' picture of a pair, side by side.
void
draw(int pair, bool full, int64_t t, std::vector<uint8_t> &out, int stride, int side, int second)
{
	std::fill(out.begin(), out.end(), (uint8_t)12);
	xrt_pose head = g_head(t);
	for (int c = 0; c < 2; c++) {
		xrt_pose in_head = rig().picture(pair * 2 + c, full), picture;
		math_pose_transform(&head, &in_head, &picture);
		for (int h = 0; h < 2; h++) {
			float u, v;
			if (!g_hand[h].there || (g_hand[h].cameras >> (pair * 2 + c) & 1) == 0 || !project(picture, g_hand[h].pos, full, &u, &v)) {
				continue;
			}
			const float r = half_side(h, full);
			for (int y = (int)(v - r) - 1; y <= (int)(v + r) + 1; y++) {
				for (int x = (int)(u - r) - 1; x <= (int)(u + r) + 1; x++) {
					const auto part = [r](float at, float mid) { return std::clamp(r + 0.5f - fabsf(at - mid), 0.0f, 1.0f); };
					uint8_t &p = out[(size_t)y * stride + c * second + x];
					const float hole = 0.45f * r, in_x = std::clamp(hole + 0.5f - fabsf(x - u), 0.0f, 1.0f),
					            in_y = std::clamp(hole + 0.5f - fabsf(y - v), 0.0f, 1.0f);
					const float light = part((float)x, u) * part((float)y, v) * (h == 1 ? 1 - in_x * in_y : 1.0f);
					p = (uint8_t)std::max<int>(p, 12 + (int)(218 * light));
				}
			}
		}
	}
	(void)side;
}

/*
 *
 * What stands in for the networks: squares in a picture.
 *
 */

struct Spot
{
	float u, v;
	int hand;
};

std::vector<Spot>
spots(const uint8_t *img, int stride, int side)
{
	int lo = 255, hi = 0;
	for (int y = 0; y < side; y += 3) {
		for (int x = 0; x < side; x += 3) {
			lo = std::min<int>(lo, img[(size_t)y * stride + x]);
			hi = std::max<int>(hi, img[(size_t)y * stride + x]);
		}
	}
	std::vector<Spot> out;
	if (hi - lo < 60) {
		return out;
	}
	const int cut = hi * 6 / 10;
	lo = hi * 4 / 10; // above the background, which is brighter than what's outside the picture
	std::vector<uint8_t> done((size_t)side * side, 0);
	for (int y = 1; y < side - 1; y += 3) {
		for (int x = 1; x < side - 1; x += 3) {
			if (img[(size_t)y * stride + x] <= cut || done[(size_t)y * side + x]) {
				continue;
			}
			double w = 0, su = 0, sv = 0;
			std::vector<std::pair<int, int>> todo{{x, y}};
			done[(size_t)y * side + x] = 1;
			while (!todo.empty()) {
				const auto [a, b] = todo.back();
				todo.pop_back();
				const int g = img[(size_t)b * stride + a];
				w += std::max(g - lo, 0);
				su += (double)std::max(g - lo, 0) * a;
				sv += (double)std::max(g - lo, 0) * b;
				for (int k = 0; k < 4 && g > lo; k++) {
					const int i = a + (k == 0) - (k == 1), j = b + (k == 2) - (k == 3);
					if (i >= 0 && j >= 0 && i < side && j < side && !done[(size_t)j * side + i]) {
						done[(size_t)j * side + i] = 1;
						todo.push_back({i, j});
					}
				}
			}
			const float u = (float)(su / w), v = (float)(sv / w);
			out.push_back({u, v, img[(size_t)lroundf(v) * stride + lroundf(u)] <= cut ? 1 : 0});
		}
	}
	return out;
}

//! The point nearest to the lines (from, along); one line: @p far along it.
V
meet(const std::vector<std::pair<V, V>> &lines, float far)
{
	if (lines.size() == 1) {
		return m_vec3_add(lines[0].first, m_vec3_mul_scalar(lines[0].second, far));
	}
	double m[3][4] = {};
	for (const auto &[o, d] : lines) {
		const double dd[3] = {d.x, d.y, d.z}, oo[3] = {o.x, o.y, o.z};
		for (int i = 0; i < 3; i++) {
			for (int j = 0; j < 3; j++) {
				const double k = (i == j) - dd[i] * dd[j];
				m[i][j] += k;
				m[i][3] += k * oo[j];
			}
		}
	}
	for (int i = 0; i < 3; i++) {
		for (int r = 0; r < 3; r++) {
			const double k = r == i ? 0 : m[r][i] / m[i][i];
			for (int j = 0; j < 4; j++) {
				m[r][j] -= k * m[i][j];
			}
		}
	}
	return {(float)(m[0][3] / m[0][0]), (float)(m[1][3] / m[1][1]), (float)(m[2][3] / m[2][2])};
}

//! Something UmeTrack takes for the left hand once it follows it; MediaPipe and the detector don't. In the real room.
struct Cup
{
	bool there = false;
	V pos = {0, 0, 0};
	unsigned cameras = 15; //!< those UmeTrack has it from
};
Cup g_cup;
std::atomic<int> g_ut_runs = 0; //!< pictures UmeTrack looked at
std::atomic<int> g_ut_stall_ms = 0; //!< UmeTrack takes so long for its next pictures
std::atomic<bool> g_lure{false}; //!< the detector takes the cup for the left hand, before the hand itself, unless it's painted over

std::atomic<bool> g_ut_there{true}, g_ut_starts{true};
std::atomic<int> g_ut_late_hand{0};     // looks for a missing hand while the right one was still to be worked out
std::atomic<int> g_ut_looks{0};         // looks for a missing hand
std::atomic<int> g_ut_in_row{0};        // looks since the followed hands' last picture
std::atomic<int> g_ut_most{0};          // the most of them
std::atomic<float> g_ut_no{0.05f};      // how unsure one is where there's no hand; at half that it looks once more from there
std::atomic<int> g_ut_look_ms{0};       // how long one takes
const uint8_t *g_ut_done[2];            // the pictures each hand was worked out from last (UmeTrack's thread)
std::atomic<int> g_ut_views{0};          // most pictures UmeTrack ever got at once
std::atomic<int> g_ut_points{0};         // most of the left hand's points in one picture, the last time
std::atomic<float> g_ut_angle[4];    // the turn of each view's cut-outs it was asked for
std::atomic<unsigned> g_ut_with{0};      // cameras a hand's square was found in, ever
std::atomic<int> g_mercury_frames[2]{};  // per pair

//! Where @p p (the room, mm) is in the picture. False: not in it.
bool
in_picture(const psvr2_ht_ut_view &w, V p, float *u, float *v)
{
	const float *m = w.c2w;
	const V r = m_vec3_sub(p, {m[3], m[7], m[11]});
	const V e = {m[0] * r.x + m[4] * r.y + m[8] * r.z, m[1] * r.x + m[5] * r.y + m[9] * r.z, m[2] * r.x + m[6] * r.y + m[10] * r.z};
	if (w.project != nullptr) {
		return w.project(w.lens, e.x, e.y, e.z, u, v);
	}
	*u = w.fx * e.x / e.z + w.cx;
	*v = w.fy * e.y / e.z + w.cy;
	return e.z > 0 && *u >= 0 && *v >= 0 && *u <= w.w - 1 && *v <= w.w - 1;
}

//! One hand from the pictures, @p seed: about where. False: in none. @p used: the views it's from, two at most, as UmeTrack's.
bool
from_pictures(const psvr2_ht_ut_view *views, int n, const float seed[21][3], int hand, float out[21][3], int used[4])
{
	int n_used = 0;
	std::fill_n(used, 4, -1);
	V mid = {0, 0, 0};
	for (int i = 0; i < 21; i++) {
		mid = m_vec3_add(mid, m_vec3_mul_scalar({seed[i][0], seed[i][1], seed[i][2]}, 1.0f / 21));
	}
	if (hand == 0) {
		std::lock_guard<std::mutex> l(g_lock);
		const V cup = m_vec3_mul_scalar(at(g_room, g_cup.pos), 1000);
		if (g_cup.there && m_vec3_len(m_vec3_sub(mid, cup)) < (g_lure ? 150 : 90)) {
			for (int i = 0; i < 21; i++) {
				out[i][0] = cup.x + shape(0)[i][0];
				out[i][1] = cup.y + shape(0)[i][1];
				out[i][2] = cup.z + shape(0)[i][2];
			}
			float u, v;
			for (int k = 0; k < n && n_used < 2; k++) {
				if ((g_cup.cameras >> k & 1) != 0 && in_picture(views[k], cup, &u, &v)) {
					used[n_used++] = k;
				}
			}
			return n_used > 0;
		}
	}
	std::vector<std::pair<V, V>> lines;
	V only = {0, 0, 0};
	for (int k = 0; k < n; k++) {
		const psvr2_ht_ut_view &w = views[k];
		const float *m = w.c2w;
		const V o = {m[3], m[7], m[11]};
		float u, v;
		const bool full = w.w == 1016;
		if (!in_picture(w, mid, &u, &v)) {
			continue;
		}
		for (const Spot &s : spots(w.img, w.stride, w.w)) {
			if (s.hand != hand || hypotf(s.u - u, s.v - v) > 150) {
				continue;
			}
			const float f = full ? Rig::kFull : 349.21872f, c = full ? 508.0f : 319.5f;
			const V d = m_vec3_normalize({(s.u - c) / f, (s.v - c) / f, 1});
			lines.push_back({o, {m[0] * d.x + m[1] * d.y + m[2] * d.z, m[4] * d.x + m[5] * d.y + m[6] * d.z,
			                     m[8] * d.x + m[9] * d.y + m[10] * d.z}});
			only = o;
			g_ut_with |= 1u << k;
			if (n_used < 2) {
				used[n_used++] = k;
			}
			break;
		}
	}
	if (lines.empty()) {
		return false;
	}
	// How far away: the network knows it from the hand's size.
	V real;
	{
		std::lock_guard<std::mutex> l(g_lock);
		real = m_vec3_mul_scalar(at(g_room, g_hand[hand].pos), 1000);
	}
	const V p = meet(lines, m_vec3_len(m_vec3_sub(real, only)));
	for (int i = 0; i < 21; i++) {
		out[i][0] = p.x + shape(hand)[i][0];
		out[i][1] = p.y + shape(hand)[i][1];
		out[i][2] = p.z + shape(hand)[i][2];
	}
	return true;
}

/*
 *
 * Mercury: finds squares in the views it gets, in the first one's axes.
 *
 */

struct Mercury
{
	t_hand_tracking_sync sync = {};
	t_hand_tracking_async async = {};
	int pair = 0;
	float f = 0, c = 0;
	xrt_pose second = XRT_POSE_IDENTITY; //!< the second camera in the first one's axes
	//! The other view, which frames with the smaller camera picture show (set_small_view).
	bool has_small = false;
	float small_f = 0, small_c = 0;
	xrt_quat from_small[2] = {XRT_QUAT_IDENTITY, XRT_QUAT_IDENTITY}; //!< its axes to the first view's, per camera
	std::mutex lock;
	std::vector<uint8_t> left;
	void (*make)(xrt_frame *) = nullptr; //!< frames come without their view
	bool follows = false;
	t_hand_follow follow[2] = {};
	xrt_hand_joint_set found[2] = {};
	int64_t ns = 0;
	t_hand_gestures got[2] = {};
};
Mercury *g_mercury[2];
int g_made;
std::atomic<unsigned> g_views_shown{0}; //!< bit 0: the first view, bit 1: the four-camera pictures' own
std::atomic<unsigned> g_blind{0}; //!< hands (bits) MediaPipe can't read
std::atomic<unsigned> g_too_far{0}; //!< hands (bits) the detector puts at 2.2 times their distance when one camera has them
std::atomic<unsigned> g_beside{0}; //!< MediaPipe sees a hand 5 cm beside the one followed, where it sees none on it

void
mercury_look(Mercury *m, xrt_frame *right)
{
	std::lock_guard<std::mutex> l(m->lock);
	m->make(right);
	const int side = (int)right->width;
	std::vector<Spot> s[2];
	s[0] = spots(m->left.data(), side, side);
	s[1] = spots(right->data, (int)right->stride, side);
	m->ns = right->timestamp;
	g_mercury_frames[m->pair]++;
	// As the real one: the camera's picture after the view's rows says which view this is.
	const bool small = m->has_small && right->size - right->stride * (size_t)right->height < (size_t)1016 * 1016;
	g_views_shown |= small ? 2u : 1u;
	const float f = small ? m->small_f : m->f, c0 = small ? m->small_c : m->c;
	for (int h = 0; h < 2; h++) {
		std::vector<std::pair<V, V>> lines;
		unsigned in = 0, read = 0;
		float off = -1.0f;
		for (int v = 0; v < 2; v++) {
			for (const Spot &p : s[v]) {
				if (p.hand != h) {
					continue;
				}
				V d = m_vec3_normalize({(p.u - c0) / f, -(p.v - c0) / f, -1}), o = {0, 0, 0};
				if (small) {
					math_quat_rotate_vec3(&m->from_small[v], &d, &d);
				}
				if (v == 1) {
					math_quat_rotate_vec3(&m->second.orientation, &d, &d);
					o = m->second.position;
				}
				lines.push_back({o, d});
				in |= 1u << v;
				// MediaPipe reads the cut-out around where it's told the hand is: a hand somewhere else isn't in it.
				V mid = {0, 0, 0};
				for (const xrt_vec3 &q : m->follow[h].points) {
					mid = m_vec3_add(mid, m_vec3_mul_scalar(q, 1.0f / 21));
				}
				const V to = m_vec3_sub(mid, o);
				const float c = m_vec3_dot(m_vec3_normalize(to), d);
				if (c > cosf(7 * kRad)) {
					read |= 1u << v;
					if ((m->follow[h].views >> v & 1) != 0) {
						off = 1000 * m_vec3_len(to) * acosf(std::min(1.0f, c));
					}
				}
				break;
			}
		}
		const bool search = !m->follows || m->follow[h].search;
		m->found[h] = {};
		m->got[h] = {};
		m->got[h].valid = m->follows && m->follow[h].placed ? (read & m->follow[h].views) != 0 : !lines.empty();
		if (g_blind.load() >> h & 1) {
			m->got[h].valid = false;
		}
		m->got[h].follow_off_mm = m->got[h].valid ? off : -1.0f;
		if ((g_beside.load() >> h & 1) && m->follows && m->follow[h].views != 0 && !m->got[h].valid) {
			m->got[h].valid = true; // a hand in the cut-out, and not the one followed
			m->got[h].follow_off_mm = 50.0f;
		}
		m->got[h].confidence = 0.97f;
		m->got[h].timestamp_ns = m->ns;
		bool lured = false;
		V bait = {};
		if (search && h == 0 && g_lure) {
			std::lock_guard<std::mutex> g(g_lock);
			const xrt_pose head = g_head(m->ns);
			const xrt_pose view = rig().cam[m->pair * 2]; // Mercury's pictures look the lens' way
			xrt_pose cam, inv;
			math_pose_transform(&head, &view, &cam);
			math_pose_invert(&cam, &inv);
			bait = at(inv, g_cup.pos);
			lured = true;
			for (int k = 0; m->follows && k < m->follow[h].not_here_count; k++) {
				lured = lured && m_vec3_len(m_vec3_sub(m->follow[h].not_here[k], bait)) > 0.09f;
			}
		}
		if (!search || (lines.empty() && !lured)) {
			continue;
		}
		float far = 0;
		if (!lured) { // the hand's size says it
			std::lock_guard<std::mutex> g(g_lock);
			const xrt_pose head = g_head(m->ns);
			far = m_vec3_len(m_vec3_sub(g_hand[h].pos, at(head, rig().cam[m->pair * 2 + (in == 2)].position)));
		}
		const V p = lured ? bait : meet(lines, lines.size() == 1 && (g_too_far.load() >> h & 1) ? 2.2f * far : far);
		m->found[h].is_active = true;
		m->found[h].hand_pose.pose = XRT_POSE_IDENTITY;
		for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
			xrt_space_relation &r = m->found[h].values.hand_joint_set_default[j].relation;
			r.pose = {XRT_QUAT_IDENTITY, p};
			r.pose.position.x += j == 0 ? 0.0f : 0.02f * cosf((float)j); // the palm is the middle
			r.pose.position.y += j == 0 ? 0.0f : 0.02f * sinf((float)j);
			r.relation_flags = (xrt_space_relation_flags)0xf;
		}
		m->found[h].hand_pose.relation_flags = (xrt_space_relation_flags)0xf;
	}
}

/*
 *
 * The headset as the hand tracker knows it.
 *
 */

std::vector<enum psvr2_camera_want> g_wants;
std::atomic<enum psvr2_camera_want> g_want{PSVR2_CAMERA_WANT_NONE}; //!< the last one

xrt_result_t
head_pose(xrt_device *, xrt_input_name, int64_t t, xrt_space_relation *out)
{
	std::lock_guard<std::mutex> l(g_lock);
	*out = XRT_SPACE_RELATION_ZERO;
	xrt_pose real = g_head(t);
	math_pose_transform(&g_room, &real, &out->pose);
	out->relation_flags = (xrt_space_relation_flags)0x3f;
	return XRT_SUCCESS;
}

} // namespace

extern "C" {

void
psvr2_camera_want(xrt_device *, psvr2_camera_user user, enum psvr2_camera_want want)
{
	REQUIRE(user == PSVR2_CAMERA_HANDS);
	std::lock_guard<std::mutex> l(g_lock);
	g_wants.push_back(want);
	g_want = want;
}

struct psvr2_ht_ut
{
	int unused;
};

bool
psvr2_ht_ut_models_present(const char *)
{
	return g_ut_there;
}

struct psvr2_ht_ut *
psvr2_ht_ut_create(const char *, int, int)
{
	return g_ut_starts ? new psvr2_ht_ut : nullptr;
}

void
psvr2_ht_ut_destroy(struct psvr2_ht_ut *ut)
{
	delete ut;
}

void
psvr2_ht_ut_process(struct psvr2_ht_ut *, const psvr2_ht_ut_view *views, int n, const psvr2_ht_ut_hand_in *in, int hands,
                    psvr2_ht_ut_hand_out *out)
{
	g_ut_in_row = 0;
	g_ut_views = std::max<int>(g_ut_views, n);
	g_ut_runs++;
	os_nanosleep(g_ut_stall_ms.exchange(0) * (int64_t)U_TIME_1MS_IN_NS);
	for (int i = 0; i < n; i++) {
		g_ut_angle[i] = views[i].angle;
	}
	for (int i = 0; i < hands; i++) {
		if (in[i].other_time) {
			continue;
		}
		out[i] = {};
		std::fill_n(out[i].views, 4, -1);
		g_ut_done[i] = in[i].has_seed ? views[0].img : nullptr;
		if (in[i].has_seed) {
			out[i].tracked = true;
			const bool ok = from_pictures(views, n, in[i].seed, in[i].is_right, out[i].landmarks, out[i].views);
			std::fill_n(out[i].unc, 21, ok ? 0.009f : 0.05f);
			for (int k = 0; k < n; k++) {
				for (const auto &p : in[i].seed) {
					float u, v;
					out[i].points[k] += in_picture(views[k], {p[0], p[1], p[2]}, &u, &v);
				}
			}
			if (!in[i].is_right) {
				g_ut_points = *std::max_element(out[i].points, out[i].points + 4);
			}
			if (!ok) {
				memcpy(out[i].landmarks, in[i].seed, sizeof(in[i].seed));
			}
		}
	}
}

void
psvr2_ht_ut_which(struct psvr2_ht_ut *, const psvr2_ht_ut_view *views, int n, const float seed[21][3], psvr2_ht_ut_hand_out out[2])
{
	g_ut_looks++;
	g_ut_most = std::max((int)g_ut_most, (int)++g_ut_in_row);
	g_ut_late_hand += g_ut_done[1] != nullptr && g_ut_done[1] != views[0].img;
	os_nanosleep(g_ut_look_ms * (int64_t)U_TIME_1MS_IN_NS);
	for (int h = 0; h < 2; h++) {
		out[h] = {};
		out[h].tracked = true;
		const bool ok = from_pictures(views, n, seed, h, out[h].landmarks, out[h].views);
		std::fill_n(out[h].unc, 21, ok ? 0.009f : (float)g_ut_no);
		if (!ok) {
			memcpy(out[h].landmarks, seed, sizeof(out[h].landmarks));
		}
	}
}

float
psvr2_ht_ut_scale(const struct psvr2_ht_ut *)
{
	return 1.0f;
}

bool
psvr2_ht_ut_scale_settled(const struct psvr2_ht_ut *)
{
	return false;
}

void
psvr2_ht_ut_start_scale(struct psvr2_ht_ut *, float)
{}

void
psvr2_ht_ut_reset_hand(struct psvr2_ht_ut *, int)
{}

void
psvr2_ht_ut_move_room(struct psvr2_ht_ut *, int, const float[16])
{}

void
psvr2_ht_ut_landmarks_to_xrt26(const float *lm, float *out)
{
	psvr2_ut::landmarks_to_xrt26(reinterpret_cast<const float(*)[3]>(lm), reinterpret_cast<float(*)[3]>(out));
}

int
psvr2_ht_ut_lm_to_xr(int i)
{
	return i >= 0 && i < 21 ? psvr2_ut::k_ut_lm_to_xr[i] : -1;
}

bool
t_hand_diag_on(void)
{
	return false;
}

void
t_hand_diag_put(const t_hand_diag_rec *)
{}

void
t_hand_diag_stop(void)
{}

t_hand_tracking_sync *
t_hand_tracking_sync_mercury_create(t_stereo_camera_calibration *cal, t_hand_tracking_create_info, const char *)
{
	Mercury *m = new Mercury();
	m->pair = g_made++;
	g_mercury[m->pair] = m;
	m->f = (float)cal->view[0].intrinsics[0][0];
	m->c = (float)cal->view[0].intrinsics[0][2];
	xrt_matrix_3x3 r; // x1 = R x0 + T in OpenCV axes; here the second camera in the first one's OpenXR axes
	const float F[3] = {1, -1, -1};
	for (int i = 0; i < 9; i++) {
		r.v[i] = F[i / 3] * (float)cal->camera_rotation[i / 3][i % 3] * F[i % 3];
	}
	xrt_pose first;
	math_quat_from_matrix_3x3(&r, &first.orientation);
	first.position = {(float)cal->camera_translation[0], -(float)cal->camera_translation[1], -(float)cal->camera_translation[2]};
	math_pose_invert(&first, &m->second);
	m->sync.destroy = [](t_hand_tracking_sync *) {};
	return &m->sync;
}

t_hand_tracking_async *
t_hand_tracking_async_default_create(xrt_frame_context *, t_hand_tracking_sync *sync)
{
	Mercury *m = container_of(sync, Mercury, sync);
	m->async.left.push_frame = [](xrt_frame_sink *s, xrt_frame *f) {
		Mercury *q = container_of(s, Mercury, async.left);
		std::lock_guard<std::mutex> l(q->lock);
		q->make(f);
		q->left.resize((size_t)f->width * f->width);
		for (uint32_t y = 0; y < f->width; y++) {
			memcpy(&q->left[(size_t)y * f->width], f->data + (size_t)y * f->stride, f->width);
		}
	};
	m->async.right.push_frame = [](xrt_frame_sink *s, xrt_frame *f) { mercury_look(container_of(s, Mercury, async.right), f); };
	m->async.sinks.cam_count = 2;
	m->async.sinks.cams[0] = &m->async.left;
	m->async.sinks.cams[1] = &m->async.right;
	m->async.get_hand = [](t_hand_tracking_async *a, xrt_input_name name, int64_t, xrt_hand_joint_set *out, int64_t *ns) {
		Mercury *q = container_of(a, Mercury, async);
		std::lock_guard<std::mutex> l(q->lock);
		*out = q->found[name == XRT_INPUT_HT_UNOBSTRUCTED_RIGHT];
		*ns = q->ns;
	};
	return &m->async;
}

bool
t_hand_tracking_sync_mercury_get_gestures(t_hand_tracking_sync *sync, int hand, t_hand_gestures *out)
{
	Mercury *m = container_of(sync, Mercury, sync);
	std::lock_guard<std::mutex> l(m->lock);
	*out = m->got[hand];
	return true;
}

bool
t_hand_tracking_sync_mercury_take_loss_stats(t_hand_tracking_sync *, int, t_hand_loss_stats *)
{
	return false;
}

void
t_hand_tracking_sync_mercury_set_view_maker(t_hand_tracking_sync *sync, void (*make)(xrt_frame *))
{
	Mercury *m = container_of(sync, Mercury, sync);
	m->make = make;
}

void
t_hand_tracking_sync_mercury_set_fine_images(t_hand_tracking_sync *, const t_camera_calibration[2], int, int)
{}

void
t_hand_tracking_sync_mercury_set_fine_images_small(t_hand_tracking_sync *, const t_camera_calibration[2], const xrt_quat[2], int, int)
{}

void
t_hand_tracking_sync_mercury_set_small_view(t_hand_tracking_sync *sync, const t_camera_calibration cams[2], const xrt_quat turn[2], int)
{
	Mercury *m = container_of(sync, Mercury, sync);
	std::lock_guard<std::mutex> l(m->lock);
	m->has_small = true;
	m->small_f = (float)cams[0].intrinsics[0][0];
	m->small_c = (float)cams[0].intrinsics[0][2];
	for (int v = 0; v < 2; v++) {
		math_quat_invert(&turn[v], &m->from_small[v]);
	}
}

int
t_hand_tracking_sync_mercury_get_places(t_hand_tracking_sync *, int, t_hand_place[2 * T_HAND_PLACES])
{
	return 0; // only the surest, as found above
}

void
psvr2_ht_ut_hand_at(bool, const float[3], const float[3], const float[3], float[21][3])
{}

void
t_hand_tracking_sync_mercury_turn_fine_images_small(t_hand_tracking_sync *, const xrt_quat[2])
{}

void
t_hand_tracking_sync_mercury_set_follow(t_hand_tracking_sync *sync, const t_hand_follow follow[2])
{
	Mercury *m = container_of(sync, Mercury, sync);
	std::lock_guard<std::mutex> l(m->lock);
	m->follows = follow != nullptr;
	if (follow != nullptr) {
		std::copy_n(follow, 2, m->follow);
	}
}

} // extern "C"

namespace {

std::string g_dir;
#ifdef _WIN32
std::string g_saved_localappdata; //!< LOCALAPPDATA before the fixture set it; empty = wasn't set
#endif

struct Session
{
	xrt_device *head = nullptr, *ht = nullptr;
	std::vector<uint8_t> small, full;
	bool room_shown = false; //!< the headset sends the bottom pair at full size
	/*!
	 * The headset sends what's asked for, and nothing for @p switch_s at each change. Else all four, or the bottom pair at full size
	 * while the room is shown, whatever is asked for.
	 */
	bool obeys = false;
	double switch_s = 0.35;
	bool sends_full = true;
	int64_t none_until = 0;
	int no_top = 0;

	explicit Session(bool umetrack, bool views_known = true)
	{
		static const bool made = [] {
			char dir[] = "/tmp/psvr2-ht-test-XXXXXX";
			g_dir = mkdtemp(dir);
			setenv("XDG_CONFIG_HOME", g_dir.c_str(), 1);
			setenv("XDG_DATA_HOME", g_dir.c_str(), 1);
#ifdef _WIN32
			// Windows' resolver is u_file.cpp's get_config_path() (:59-69), which
			// reads %LOCALAPPDATA% only and never XDG (T12 §3.1-A) — so the isolation
			// needs LOCALAPPDATA pointed at the fixture dir too; the real value is
			// saved and put back at exit below (an empty saved value means it wasn't
			// set; _putenv_s with "" removes it, T6 probe-verified).
			const char *prev_localappdata = getenv("LOCALAPPDATA");
			g_saved_localappdata = prev_localappdata != nullptr ? prev_localappdata : "";
			setenv("LOCALAPPDATA", g_dir.c_str(), 1);
			// 1 ms sleeps, as monado-service has them (ipc_server_process.c): at the default 15.6 ms
			// the pictures come at 21 a second instead of 60.
			timeBeginPeriod(1);
			PROCESS_POWER_THROTTLING_STATE throttling = {
			    .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
			    .ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
			    .StateMask = 0,
			};
			(void)SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
#endif
			setenv("PSVR2_HT_LOG", "warn", 0);
			unsetenv("PSVR2_UMETRACK");
			for (const char *d : {"/monado", "/monado/hand-tracking-models"}) {
#ifdef _WIN32
				// Windows directories carry no POSIX mode; 0700 is not expressible.
				_mkdir((g_dir + d).c_str());
#else
				mkdir((g_dir + d).c_str(), 0700);
#endif
			}
#ifdef _WIN32
			std::atexit([] {
				// Put the real LOCALAPPDATA back at exit (the empty "wasn't set"
				// value removes it), through the same shim as every other env write.
				(void)!setenv("LOCALAPPDATA", g_saved_localappdata.c_str(), 1);
				(void)!system(("rm -rf '" + g_dir + "'").c_str());
			});
#else
			std::atexit([] { (void)!system(("rm -rf '" + g_dir + "'").c_str()); });
#endif
			return true;
		}();
		(void)made;
		const uint64_t key = psvr2_camera_views_key(rig().cam, &rig().straight);
		if (views_known) {
			psvr2_camera_views v = {};
			for (int c = 0; c < 2; c++) {
				v.bottom_known[c] = true;
				v.bottom[c] = rig().look[c];
				v.top[c] = rig().look[2 + c];
			}
			v.top_known = true;
			REQUIRE(psvr2_camera_views_save(key, &v));
		} else {
			char name[64];
			psvr2_camera_views_name(key, name, sizeof(name));
			unlink((g_dir + "/monado/" + name).c_str());
		}
		g_ut_starts = umetrack;
		g_ut_views = 0;
		g_ut_with = 0;
		g_mercury_frames[0] = g_mercury_frames[1] = 0;
		g_made = 0;
		g_wants.clear();
		g_hand[0] = g_hand[1] = Hand{};
		g_cup = Cup{};
		g_blind = 0;
		g_lure = false;
		g_room = XRT_POSE_IDENTITY;
		g_head = [](int64_t) { return xrt_pose{XRT_QUAT_IDENTITY, {0, 1.6f, 0}}; };
		small.resize(256 + 1280 * 640);
		full.resize(256 + 1024 * 1016);
		head = U_DEVICE_ALLOCATE(xrt_device, U_DEVICE_ALLOC_TRACKING_NONE, 1, 0);
		head->get_tracked_pose = head_pose;
		ht = psvr2_hand_tracking_create(head);
		REQUIRE(ht != nullptr);
		psvr2_hand_tracking_set_cameras(ht, rig().cal, rig().cam);
		psvr2_hand_tracking_set_all_cameras(ht, rig().cal, rig().cam, &rig().straight);
		psvr2_hand_tracking_set_active(ht, true);
	}

	~Session()
	{
		psvr2_hand_tracking_stop(ht);
		psvr2_hand_tracking_stop(ht); // again: nothing happens
		g_wants.clear();
		xrt_device_destroy(&ht);
		u_device_free(head);
		for (Mercury *&m : g_mercury) {
			delete m;
			m = nullptr;
		}
	}

	struct Shown
	{
		bool there = false;
		V palm = {0, 0, 0}; //!< in the headset's room
		float off_mm = 0;   //!< from where the hand is now
	};

	Shown
	ask(int hand)
	{
		xrt_hand_joint_set s = {};
		int64_t ns = 0;
		xrt_device_get_hand_tracking(ht, hand ? XRT_INPUT_HT_UNOBSTRUCTED_RIGHT : XRT_INPUT_HT_UNOBSTRUCTED_LEFT,
		                             os_monotonic_get_ns(), &s, &ns);
		Shown o;
		o.there = s.is_active;
		if (!s.is_active) {
			return o;
		}
		o.palm = at(s.hand_pose.pose, s.values.hand_joint_set_default[XRT_HAND_JOINT_PALM].relation.pose.position);
		std::lock_guard<std::mutex> l(g_lock);
		const V mid = at(g_room, g_hand[hand].pos);
		o.off_mm = 1000 * m_vec3_len(m_vec3_sub(o.palm, m_vec3_add(mid, palm_from_middle(hand))));
		return o;
	}

	V
	palm_from_middle(int hand) const
	{
		if (!g_ut_starts) {
			return {0, 0, 0};
		}
		float j[XRT_HAND_JOINT_COUNT][3];
		psvr2_ht_ut_landmarks_to_xrt26(&shape(hand)[0][0], &j[0][0]);
		return {j[0][0] / 1000, j[0][1] / 1000, j[0][2] / 1000};
	}

	/*!
	 * @p seconds at 60 moments a second. @p move (seconds since the start): the hands are where it puts them. @p see: both
	 * hands as the headset's software gets them, after each moment.
	 */
	void
	run(double seconds, const std::function<void(double)> &move, const std::function<void(double, Shown, Shown)> &see = nullptr)
	{
		const int64_t start = os_monotonic_get_ns();
		for (int i = 0; i < (int)(seconds * 60); i++) {
			const int64_t due = start + i * (1000 * ms / 60);
			while (os_monotonic_get_ns() < due) {
				os_nanosleep(ms / 4);
			}
			const int64_t t = os_monotonic_get_ns();
			const double s = (t - start) / 1e9;
			{
				std::lock_guard<std::mutex> l(g_lock);
				move(s);
			}
			const bool asked_full = room_shown || g_want != PSVR2_CAMERA_WANT_ALL;
			if (obeys && asked_full != sends_full && none_until == 0) {
				none_until = t + (int64_t)(switch_s * 1e9);
			} else if (none_until != 0 && t >= none_until) {
				none_until = 0;
				sends_full = asked_full;
			}
			const bool as_full = obeys ? sends_full : room_shown;
			for (int pair = 0; pair < (none_until != 0 ? 0 : as_full ? 1 : 2); pair++) {
				if (as_full) {
					push_full(t);
					continue;
				}
				std::vector<uint8_t> px(1280 * 640);
				{
					std::lock_guard<std::mutex> l(g_lock);
					draw(pair, false, t, px, 1280, 640, 640);
				}
				std::fill_n(small.begin(), 256, (uint8_t)0);
				small[0x10] = (uint8_t)(2 | pair);
				std::copy(px.begin(), px.end(), small.begin() + 256);
				psvr2_hand_tracking_push_transfer(ht, small.data(), small.size(), t);
				os_nanosleep(3 * ms); // the top pair comes later, stamped the same
			}
			os_nanosleep(4 * ms);
			const Shown a = ask(0), b = ask(1);
			if (see) {
				see(s, a, b);
			}
		}
	}

	//! Mode 0x10: 4x4 blocks of two greys and what's between them (BC4).
	void
	push_full(int64_t t)
	{
		std::vector<uint8_t> px((size_t)2048 * 1016);
		{
			std::lock_guard<std::mutex> l(g_lock);
			draw(0, true, t, px, 2048, 1016, 1024);
		}
		for (int c = 0; c < 2; c++) {
			for (int by = 0; by < 254; by++) {
				for (int bx = 0; bx < 256; bx++) {
					const uint8_t *s = &px[(size_t)by * 4 * 2048 + c * 1024 + bx * 4];
					int lo = 255, hi = 0;
					for (int k = 0; k < 16; k++) {
						lo = std::min<int>(lo, s[k / 4 * 2048 + k % 4]);
						hi = std::max<int>(hi, s[k / 4 * 2048 + k % 4]);
					}
					uint64_t bits = 0;
					for (int k = 0; k < 16 && hi > lo; k++) {
						const int q = (int)lround((s[k / 4 * 2048 + k % 4] - lo) * 7.0 / (hi - lo));
						bits |= (uint64_t)(q == 7 ? 0 : q == 0 ? 1 : 8 - q) << (3 * k);
					}
					uint8_t *o = &full[256 + ((size_t)c * 254 * 256 + (size_t)by * 256 + bx) * 8];
					o[0] = (uint8_t)hi;
					o[1] = (uint8_t)lo;
					for (int k = 0; k < 6; k++) {
						o[2 + k] = (uint8_t)(bits >> (8 * k));
					}
				}
			}
		}
		psvr2_hand_tracking_push_transfer(ht, full.data(), full.size(), t);
	}

	//! Nothing but the bottom pair at full size was ever asked for; without UmeTrack, all four cameras since that's known.
	static bool
	steady(bool umetrack)
	{
		std::lock_guard<std::mutex> l(g_lock);
		const size_t first = umetrack || g_wants.size() < 2 ? 0 : 1;
		return !g_wants.empty() && std::all_of(g_wants.begin() + first, g_wants.end(), [&](enum psvr2_camera_want w) {
			return w == (umetrack ? PSVR2_CAMERA_WANT_BOTTOM : PSVR2_CAMERA_WANT_ALL);
		});
	}
};

//! Collected over a run.
struct Off
{
	std::vector<float> mm;
	int asked = 0;
	void
	operator()(const Session::Shown &s)
	{
		asked++;
		if (s.there) {
			mm.push_back(s.off_mm);
		}
	}
	float
	part(double p)
	{
		std::sort(mm.begin(), mm.end());
		return mm.empty() ? 1e9f : mm[std::min(mm.size() - 1, (size_t)(p * mm.size()))];
	}
	float
	shown() const
	{
		return asked ? (float)mm.size() / asked : 0;
	}
};

constexpr V kLeft = {-0.12f, 1.38f, -0.38f}, kRight = {0.12f, 1.38f, -0.38f};

void
both(V l, V r)
{
	g_hand[0].pos = l;
	g_hand[1].pos = r;
}

} // namespace

TEST_CASE("hand tracking: goes by all four cameras' pictures when they come, and asks for no others in front")
{
	const bool umetrack = GENERATE(true, false);
	const bool known = GENERATE(true, false);
	CAPTURE(umetrack, known);
	Session s(umetrack, known);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	const int before[2] = {g_mercury_frames[0], g_mercury_frames[1]};
	// Low, in one camera only, one gone, both gone, back.
	s.run(1.6, [](double t) {
		both({-0.12f, t < 0.3 ? 1.1f : 1.38f, -0.38f}, kRight);
		g_hand[0].cameras = t < 0.6 ? 15 : 1;
		g_hand[0].there = t < 0.8 || t > 1.4;
		g_hand[1].there = t < 1.1 || t > 1.4;
	});
	CHECK(Session::steady(umetrack));
	CHECK(g_wants.size() <= (umetrack ? 1 : 2));
	if (umetrack && known) {
		// The top pictures are tilted: how much their cut-outs are to be turned for an upright hand. It's Meta's camera_angle.
		CHECK(std::fabs(g_ut_angle[0]) < 1.0f);
		CHECK(std::fabs(g_ut_angle[1]) < 1.0f);
		CHECK(std::fabs(g_ut_angle[2] + 24.0f) < 1.5f);
		CHECK(std::fabs(g_ut_angle[3] - 19.4f) < 1.5f);
	}
	if (umetrack) {
		CHECK(g_ut_views == (known ? 4 : 2)); // the first time the top ones are of use once it's measured which way they look
	}
	// The detector gets every pair's pictures while a hand is missing.
	CHECK(g_mercury_frames[0] > before[0] + 30);
	if (known) {
		CHECK(g_mercury_frames[1] > before[1] + 30);
	}
	psvr2_hand_tracking_set_active(s.ht, false);
	CHECK(g_wants.back() == PSVR2_CAMERA_WANT_NONE);
}

TEST_CASE("hand tracking: still hands stay where they are while the head moves")
{
	const bool umetrack = GENERATE(true, false);
	CAPTURE(umetrack);
	Session s(umetrack);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	struct Way
	{
		const char *what;
		float pitch, yaw, roll, x, y, z;
	};
	static const Way ways[5] = {{"turning", 0, 25, 0, 0, 0, 0}, {"nodding", 14, 0, 0, 0, 0, 0}, {"tilting", 0, 0, 20, 0, 0, 0},
	                            {"walking", 0, 0, 0, 0.12f, 0.05f, 0.08f}, {"everything", 10, 20, 12, 0.08f, 0.04f, 0.05f}};
	// One after the other, 1.25 s each and up to 125 degrees/s, said once for all: a pose of the past that changes afterwards is
	// the headset correcting itself, and the hands would go with it.
	const int64_t t0 = os_monotonic_get_ns() + 20 * ms;
	{
		std::lock_guard<std::mutex> l(g_lock);
		g_head = [t0](int64_t t) {
			const int64_t k = t < t0 ? 0 : std::min<int64_t>((t - t0) / (1250 * ms), 4);
			const Way &w = ways[k];
			const float a = t < t0 || t > t0 + 5 * 1250 * ms ? 0.0f : sinf((float)((t - t0) / 1e9 * 2 * M_PI * 0.8));
			return xrt_pose{turned(a * w.pitch, a * w.yaw, a * w.roll), {a * w.x, 1.6f + a * w.y, a * w.z}};
		};
	}
	for (int k = 0; k < 5; k++) {
		const Way &w = ways[k];
		while (os_monotonic_get_ns() < t0 + k * 1250 * ms) {
			os_nanosleep(ms / 4);
		}
		Off off[2];
		s.run(1.24, [](double) { both(kLeft, kRight); }, [&](double, Session::Shown l, Session::Shown r) { off[0](l), off[1](r); });
		for (int h = 0; h < 2; h++) {
			INFO(w.what << ", " << (h ? "right" : "left") << " hand: shown " << off[h].shown() << ", off by " << off[h].part(0.5) << " mm, 95%: "
			            << off[h].part(0.95) << ", most: " << off[h].part(1));
			CHECK(off[h].shown() > 0.97f);
			CHECK(off[h].part(0.95) < 4.0f);
			CHECK(off[h].part(1) < 6.0f);
		}
		std::printf("%s, %s: left off by %.1f mm (95%% %.1f, most %.1f), right %.1f (%.1f, %.1f)\n", umetrack ? "UmeTrack" : "Mercury alone",
		            w.what, off[0].part(0.5), off[0].part(0.95), off[0].part(1), off[1].part(0.5), off[1].part(0.95), off[1].part(1));
	}
	CHECK(Session::steady(g_ut_starts));
}

TEST_CASE("hand tracking: moving hands are followed while the head is still")
{
	Session s(true);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	Off off[2];
	const auto way = [](double t) {
		const float a = 0.08f * sinf((float)(t * 2 * M_PI * 0.7)); // up to 0.35 m/s
		both(m_vec3_add(kLeft, {a, 0, a / 2}), m_vec3_add(kRight, {0, a, -a / 2}));
	};
	s.run(2.0, way, [&](double, Session::Shown l, Session::Shown r) { off[0](l), off[1](r); });
	for (int h = 0; h < 2; h++) {
		std::printf("moving %s hand: %.1f mm behind (95%% %.1f)\n", h ? "right" : "left", off[h].part(0.5), off[h].part(0.95));
		CHECK(off[h].shown() > 0.97f);
		CHECK(off[h].part(0.95) < 35.0f); // 100 ms at that speed
	}
}

TEST_CASE("hand tracking: fast hands, each its own way")
{
	const bool umetrack = GENERATE(true, false);
	CAPTURE(umetrack);
	Session s(umetrack);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	Off off[2];
	const auto way = [](double t) {
		const float a = (float)(t * 2 * M_PI);
		both(m_vec3_add(kLeft, {0.05f * sinf(a * 2.4f), 0.12f * sinf(a * 2.0f), 0}), // up to 1.5 m/s
		     m_vec3_add(kRight, {0.12f * sinf(a * 1.9f), 0, 0.05f * sinf(a * 2.3f)}));
	};
	s.run(3.0, way, [&](double, Session::Shown l, Session::Shown r) { off[0](l), off[1](r); });
	for (int h = 0; h < 2; h++) {
		std::printf("%s, fast %s hand: shown %.0f%%, %.1f mm behind (95%% %.1f, most %.1f)\n", umetrack ? "UmeTrack" : "Mercury alone",
		            h ? "right" : "left", 100 * off[h].shown(), off[h].part(0.5), off[h].part(0.95), off[h].part(1));
		CHECK(off[h].shown() > 0.97f);
		CHECK(off[h].part(0.95) < 100.0f); // 65 ms at that speed
	}
	CHECK(Session::steady(g_ut_starts));
}

TEST_CASE("hand tracking: close to the headset, and behind the head and back")
{
	const bool umetrack = GENERATE(true, false);
	CAPTURE(umetrack);
	Session s(umetrack);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	const V near = {-0.10f, 1.52f, -0.20f}, behind = {-0.25f, 1.5f, 0.35f};
	Off close, after, other;
	double gone = -1;
	float wild = 0;
	const auto part = [](V a, V b, double k) { return m_vec3_lerp(a, b, (float)std::clamp(k, 0.0, 1.0)); };
	s.run(4.0,
	      [&](double t) {
		      const V l = t < 1.5 ? part(kLeft, near, t / 0.5) : t < 2.5 ? part(near, behind, (t - 1.5) / 0.4) : part(behind, kLeft, (t - 2.5) / 0.5);
		      both(l, kRight);
	      },
	      [&](double t, Session::Shown l, Session::Shown r) {
		      if (t > 0.6 && t < 1.5) {
			      close(l);
		      }
		      if (t > 1.9 && t < 2.5) {
			      gone = gone < 0 && !l.there ? t - 1.9 : gone;
			      // What's shown of it is where it was last seen or on, never further than it went.
			      wild = l.there ? std::max(wild, l.off_mm) : wild;
		      }
		      if (t > 3.3) {
			      after(l);
		      }
		      other(r);
	      });
	std::printf("%s: close: shown %.0f%%, off by %.1f mm (95%% %.1f); behind: gone after %.0f ms, until then %.0f mm off at most; back: %.1f mm\n",
	            umetrack ? "UmeTrack" : "Mercury alone", 100 * close.shown(), close.part(0.5), close.part(0.95), 1000 * gone, wild, after.part(0.5));
	CHECK(close.shown() == 1.0f);
	CHECK(close.part(0.95) < 10.0f);
	CHECK(gone >= 0);
	CHECK(gone < 0.5);
	CHECK(wild < 600.0f);
	CHECK(after.shown() == 1.0f);
	CHECK(after.part(0.95) < 10.0f);
	CHECK(other.shown() == 1.0f);
	CHECK(other.part(0.95) < 8.0f);
	CHECK(Session::steady(g_ut_starts));
}

TEST_CASE("hand tracking: each camera by itself finds a hand and puts it in its place")
{
	const bool umetrack = GENERATE(true, false);
	CAPTURE(umetrack);
	const char *name[4] = {"bottom left", "bottom right", "top left", "top right"};
	for (int c = 0; c < 4; c++) {
		Session s(umetrack);
		// 0.4 m out in the middle of what the camera's picture and the detector's view of it both have.
		const xrt_pose p = rig().picture(c, false), lens = rig().cam[c];
		V a = {0, 0, -1}, b = {0, 0, -1};
		math_quat_rotate_vec3(&p.orientation, &a, &a);
		math_quat_rotate_vec3(&lens.orientation, &b, &b);
		const V dir = m_vec3_normalize(m_vec3_add(a, b));
		// The head looks somewhere else than along the room's axes, and isn't at its origin.
		const xrt_pose head = {turned(-8, 35, 6), {0.4f, 1.6f, -0.7f}};
		{
			std::lock_guard<std::mutex> l(g_lock);
			g_head = [head](int64_t) { return head; };
		}
		const V hand = at(head, m_vec3_add(p.position, m_vec3_mul_scalar(dir, 0.4f)));
		for (int h = 0; h < 2; h++) {
			Off off;
			s.run(0.9,
			      [&](double) {
				      g_hand[1 - h].there = false;
				      g_hand[h] = {true, hand, 1u << c};
			      },
			      [&](double t, Session::Shown l, Session::Shown r) {
				      if (t > 0.45) {
					      off(h ? r : l);
				      }
			      });
			INFO(name[c] << " camera, " << (h ? "right" : "left") << " hand: shown " << off.shown() << ", off by " << off.part(0.5));
			std::printf("%s, %s camera alone, %s hand: shown %.0f%%, off by %.1f mm\n", umetrack ? "UmeTrack" : "Mercury alone", name[c],
			            h ? "right" : "left", 100 * off.shown(), off.part(0.5));
			CHECK(off.shown() > 0.95f);
			CHECK(off.part(0.95) < 8.0f);
			s.run(0.7, [&](double) { g_hand[0].there = g_hand[1].there = false; });
		}
		CHECK(Session::steady(g_ut_starts));
	}
}

TEST_CASE("hand tracking: a hand stays while any camera still has it")
{
	const bool umetrack = GENERATE(true, false);
	CAPTURE(umetrack);
	Session s(umetrack);
	// Where a bottom and a top camera of each side have it.
	const V l = {-0.24f, 1.50f, -0.30f}, r = {0.24f, 1.50f, -0.30f};
	s.run(1.0, [&](double) { both(l, r); });
	Off off[2];
	s.run(2.4,
	      [&](double t) {
		      both(l, r);
		      const unsigned left[6] = {15, 1, 4, 5, 4, 1}, right[6] = {15, 2, 8, 10, 8, 2};
		      g_hand[0].cameras = left[(int)(t / 0.4) % 6];
		      g_hand[1].cameras = right[(int)(t / 0.4) % 6];
	      },
	      [&](double, Session::Shown a, Session::Shown b) { off[0](a), off[1](b); });
	for (int h = 0; h < 2; h++) {
		INFO((h ? "right: " : "left: ") << off[h].shown() << " shown, off by " << off[h].part(0.5) << ", most " << off[h].part(1));
		std::printf("%s, cameras covered in turn, %s hand: shown %.0f%%, off by %.1f mm (most %.1f)\n", umetrack ? "UmeTrack" : "Mercury alone",
		            h ? "right" : "left", 100 * off[h].shown(), off[h].part(0.5), off[h].part(1));
		CHECK(off[h].shown() > 0.97f);
		CHECK(off[h].part(1) < 10.0f); // no jump from one camera to the next
	}
	CHECK(Session::steady(g_ut_starts));
}

TEST_CASE("hand tracking: gone from every camera and back somewhere else")
{
	const bool umetrack = GENERATE(true, false);
	CAPTURE(umetrack);
	Session s(umetrack);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	double gone = -1, back = -1;
	Off after, other;
	const V there = {-0.20f, 1.45f, -0.30f};
	s.run(3.0,
	      [&](double t) {
		      both(t < 1.8 ? kLeft : there, kRight);
		      g_hand[0].there = t < 0.4 || t >= 1.8;
	      },
	      [&](double t, Session::Shown l, Session::Shown r) {
		      gone = t > 0.4 && gone < 0 && !l.there ? t - 0.4 : gone;
		      back = t > 1.8 && back < 0 && l.there ? t - 1.8 : back;
		      if (t > 2.4) {
			      after(l);
		      }
		      other(r);
	      });
	std::printf("%s: gone after %.0f ms, back after %.0f ms, then off by %.1f mm\n", umetrack ? "UmeTrack" : "Mercury alone", 1000 * gone,
	            1000 * back, after.part(0.5));
	CHECK(gone > 0);
	CHECK(gone < 1.2); // held for a while, not for ever
	CHECK(back > 0);
	CHECK(back < 0.3);
	CHECK(after.shown() == 1.0f);
	CHECK(after.part(0.95) < 8.0f);
	CHECK(other.shown() == 1.0f); // the other hand never minded
	CHECK(other.part(0.95) < 8.0f);
	CHECK(Session::steady(g_ut_starts));
}

TEST_CASE("hand tracking: left stays left and right stays right with crossing arms")
{
	Session s(true);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	Off off[2];
	int swapped = 0;
	s.run(3.0,
	      [](double t) {
		      const float a = cosf((float)(t * 2 * M_PI / 3)); // across and back, one in front of the other
		      both({-0.12f * a, 1.42f, -0.42f}, {0.12f * a, 1.34f, -0.30f});
	      },
	      [&](double, Session::Shown l, Session::Shown r) {
		      off[0](l), off[1](r);
		      const auto near = [&](const Session::Shown &x, int h) {
			      std::lock_guard<std::mutex> g(g_lock);
			      return m_vec3_len(m_vec3_sub(x.palm, g_hand[h].pos));
		      };
		      swapped += l.there && r.there && near(l, 1) < near(l, 0) && near(r, 0) < near(r, 1);
	      });
	std::printf("crossing: left shown %.0f%%, 95%% within %.1f mm; right %.0f%%, %.1f\n", 100 * off[0].shown(), off[0].part(0.95), 100 * off[1].shown(),
	            off[1].part(0.95));
	CHECK(swapped == 0);
	for (Off &o : off) {
		CHECK(o.shown() > 0.95f);
		CHECK(o.part(0.95) < 35.0f);
	}
}

TEST_CASE("hand tracking: when the headset corrects where the room is, the hands go with it")
{
	const bool umetrack = GENERATE(true, false);
	const bool seen = GENERATE(true, false); // else the hands have just gone from the cameras' pictures and are held
	CAPTURE(umetrack, seen);
	Session s(umetrack);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	Off off[2];
	const double jump = 0.3, until = seen ? 0.8 : 0.42;
	s.run(until,
	      [&](double t) {
		      both(kLeft, kRight);
		      g_hand[0].cameras = g_hand[1].cameras = seen || t < jump - 0.05 ? 15 : 0;
		      if (t > jump) {
			      g_room = {turned(0, 4, 0), {0.06f, 0.05f, -0.04f}};
		      }
	      },
	      [&](double t, Session::Shown l, Session::Shown r) {
		      if (t > jump) {
			      off[0](l), off[1](r);
		      }
	      });
	for (int h = 0; h < 2; h++) {
		std::printf("%s, room moved 9 cm, hand %s: most %.1f mm off after it\n", umetrack ? "UmeTrack" : "Mercury alone", seen ? "seen" : "held",
		            off[h].part(1));
		CHECK(off[h].shown() == 1.0f);
		CHECK(off[h].part(1) < 10.0f);
	}
}

TEST_CASE("hand tracking: goes on with the bottom pair while the room is shown, and with all four after it")
{
	const bool umetrack = GENERATE(true, false);
	CAPTURE(umetrack);
	Session s(umetrack);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	for (int i = 0; i < 2; i++) {
		s.room_shown = i == 0;
		g_views_shown = 0;
		if (i == 1) {
			g_ut_with = 0;
		}
		Off off[2];
		s.run(1.2, [](double) { both(kLeft, {0.24f, 1.50f, -0.30f}); },
		      [&](double t, Session::Shown l, Session::Shown r) {
			      if (t > 0.5) {
				      off[0](l), off[1](r);
			      }
		      });
		for (int h = 0; h < 2; h++) {
			INFO((i ? "after" : "while") << (h ? ", right" : ", left") << ": shown " << off[h].shown() << ", off by " << off[h].part(0.95));
			CHECK(off[h].shown() > 0.97f);
			CHECK(off[h].part(0.95) < 12.0f);
		}
		// The wide view for the cameras' full pictures, the matched one for the four cameras' (a picture of before may still come).
		CHECK((g_views_shown & (i == 0 ? 1u : 2u)) != 0);
	}
	if (umetrack) {
		CHECK((g_ut_with & 8) != 0); // the top right camera's picture again
	}
	CHECK(Session::steady(g_ut_starts)); // hand tracking's own wish doesn't change: the headset driver decides who comes first
}

TEST_CASE("hand tracking: with 2 cameras picked the bottom pair is asked for, and hands are followed in it")
{
	const bool umetrack = GENERATE(true, false);
	const char *picked = GENERATE("2", "4", "3");
	CAPTURE(umetrack, picked);
	const bool two = picked[0] == '2';
	g_wants.clear();
	setenv("PSVR2_HAND_CAMERAS", picked, 1);
	Session s(umetrack);
	unsetenv("PSVR2_HAND_CAMERAS");
	REQUIRE(!g_wants.empty());
	CHECK(std::all_of(g_wants.begin(), g_wants.end(),
	                  [&](enum psvr2_camera_want w) { return w == PSVR2_CAMERA_WANT_BOTTOM || !(two || umetrack); }));
	s.room_shown = two; // what the headset sends then
	Off off[2];
	s.run(
	    2.0, [](double) { both(kLeft, kRight); },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    if (t > 1.0) {
			    off[0](l), off[1](r);
		    }
	    });
	for (int h = 0; h < 2; h++) {
		CHECK(off[h].shown() > 0.97f);
		CHECK(off[h].part(0.95) < 12.0f);
	}
	if (umetrack) {
		CHECK(g_ut_views == (two ? 2 : 4)); // the cameras UmeTrack is given
	}
}

TEST_CASE("camera views: saved and read back, and nothing from a broken file")
{
	Session s(true); // makes the folder
	psvr2_camera_views v = {}, r;
	v.bottom_known[0] = true;
	v.bottom[0] = turned(0.4f, -0.3f, 0.2f);
	v.bottom[1] = XRT_QUAT_IDENTITY;
	v.top_known = v.top_swapped = true;
	v.top[0] = rig().look[2];
	v.top[1] = rig().look[3];
	REQUIRE(psvr2_camera_views_save(77, &v));
	REQUIRE(psvr2_camera_views_load(77, &r));
	CHECK(r.bottom_known[0]);
	CHECK_FALSE(r.bottom_known[1]);
	CHECK(r.top_known);
	CHECK(r.top_swapped);
	CHECK(psvr2_camera_views_apart(&r.bottom[0], &v.bottom[0]) < 0.001f);
	CHECK(psvr2_camera_views_apart(&r.top[1], &v.top[1]) < 0.001f);
	CHECK_FALSE(psvr2_camera_views_load(78, &r));
	CHECK_FALSE(r.top_known);
	char name[64];
	psvr2_camera_views_name(77, name, sizeof(name));
	const std::string path = g_dir + "/monado/" + name;
	REQUIRE(truncate(path.c_str(), 90) == 0);
	CHECK_FALSE(psvr2_camera_views_load(77, &r));
	CHECK_FALSE(r.bottom_known[0]);
	const xrt_quat a = turned(0, 0, 0), b = turned(0, 60, 0);
	CHECK(psvr2_camera_views_apart(&a, &b) == Catch::Approx(60).margin(0.01));
	xrt_pose other[4];
	std::copy_n(rig().cam, 4, other);
	other[2].position.x += 0.001f;
	CHECK(psvr2_camera_views_key(rig().cam, &rig().straight) != psvr2_camera_views_key(other, &rig().straight));
}

TEST_CASE("hand cut-outs: upright, and a point of the hand is in the same place from every camera")
{
	using namespace psvr2_ut;
	const auto mm = [](V v) { return Vec3{v.x * 1000, v.y * 1000, v.z * 1000}; };
	const float turn[4] = {0, 0, -24.0f, 19.4f};
	const xrt_pose head = {turned(-8, 35, 6), {0.4f, 1.6f, -0.7f}};
	for (int c = 0; c < 4; c++) {
		for (int right = 0; right < 2; right++) {
			CAPTURE(c, right);
			// The camera in the room, in OpenCV axes (x right, y down, z ahead).
			xrt_pose p = rig().picture(c, false);
			math_pose_transform(&head, &p, &p);
			Camera cam;
			cam.width = cam.height = 640;
			cam.fx = cam.fy = 349.21872f;
			cam.cx = cam.cy = 319.5f;
			cam.c2w = mat4_identity();
			const V axis[3] = {{1, 0, 0}, {0, -1, 0}, {0, 0, -1}};
			for (int k = 0; k < 3; k++) {
				V a;
				math_quat_rotate_vec3(&p.orientation, &axis[k], &a);
				cam.c2w.m[k] = a.x, cam.c2w.m[4 + k] = a.y, cam.c2w.m[8 + k] = a.z;
			}
			cam.c2w.m[3] = p.position.x * 1000, cam.c2w.m[7] = p.position.y * 1000, cam.c2w.m[11] = p.position.z * 1000;

			// A hand's box 40 cm out, off the middle, and one point of it as a spot in the picture.
			const V middle = at(p, {0.08f, -0.05f, -0.4f}), point = at(p, {0.11f, -0.02f, -0.38f});
			std::vector<Vec3> box;
			for (int i = 0; i < 8; i++) {
				box.push_back(mm(m_vec3_add(middle, {i & 1 ? 0.07f : -0.07f, i & 2 ? 0.07f : -0.07f, i & 4 ? 0.07f : -0.07f})));
			}
			float u, v;
			REQUIRE(cam_eye_to_window(cam, cam_world_to_eye(cam, mm(point)), u, v));
			std::vector<uint8_t> picture(640 * 640);
			for (int y = 0; y < 640; y++) {
				for (int x = 0; x < 640; x++) {
					picture[y * 640 + x] = (uint8_t)(250 * std::exp(-((x - u) * (x - u) + (y - v) * (y - v)) / 18.0f));
				}
			}
			const CropCam cut = gen_crop_parameters(cam, box.data(), 8, 96, 96, right, turn[c], 0.95f);
			REQUIRE(cut.ok);
			std::vector<float> small(96 * 96);
			warp_view_to_crop(cam, picture.data(), 640, 640, 640, cut.cam, small.data(), 96, 96);
			double n = 0, su = 0, sv = 0;
			for (int i = 0; i < 96 * 96; i++) {
				n += small[i], su += small[i] * (i % 96), sv += small[i] * (i / 96);
			}
			REQUIRE(n > 1);
			// From the spot in the cut-out back out into the room: through the point itself.
			const Vec3 from = cam_eye_to_world(cut.cam, {0, 0, 0}), to = cam_eye_to_world(cut.cam, cam_window_to_eye(cut.cam, su / n, sv / n));
			const V a = {from.x, from.y, from.z}, dir = m_vec3_normalize(m_vec3_sub({to.x, to.y, to.z}, a)),
			        w = m_vec3_sub({point.x * 1000, point.y * 1000, point.z * 1000}, a);
			const float past = m_vec3_len(m_vec3_sub(w, m_vec3_mul_scalar(dir, m_vec3_dot(w, dir))));
			CHECK(past < 0.8f); // mm

			// The head's down is down in the picture of a cut-out from the middle of the camera's.
			const Vec3 ahead[2] = {mm(at(p, {-0.05f, -0.05f, -0.4f})), mm(at(p, {0.05f, 0.05f, -0.4f}))};
			const CropCam mid = gen_crop_parameters(cam, ahead, 2, 96, 96, right, turn[c], 0.95f);
			const V down = at(head, {0, -1, 0}), o = head.position;
			const Vec3 d = mat4_xform_dir(mat4_inv_affine(mid.cam.c2w), {down.x - o.x, down.y - o.y, down.z - o.z});
			CHECK(std::fabs(std::atan2(d.x, d.y)) < 2 * kRad);
		}
	}
}

TEST_CASE("hand cut-outs: UmeTrack gets a dark hand with contrast, also in front of a bright screen")
{
	using namespace psvr2_ut;
	Camera cam;
	cam.width = cam.height = 640;
	cam.fx = cam.fy = 349.21872f;
	cam.cx = cam.cy = 319.5f;
	cam.c2w = mat4_identity();
	const Vec3 box[2] = {{-70, -70, 400}, {70, 70, 400}};
	const CropCam cut = gen_crop_parameters(cam, box, 2, 96, 96, false, 0, 0.95f);
	REQUIRE(cut.ok);
	// A hand (the disc, with light and dark skin) in front of a room or a screen.
	auto look = [&](int room, int hand, int skin, float out[3]) {
		std::vector<uint8_t> picture(640 * 640);
		for (int y = 0; y < 640; y++) {
			for (int x = 0; x < 640; x++) {
				const float r = std::hypot(x - 319.5f, y - 319.5f);
				picture[y * 640 + x] = (uint8_t)(r < 35 ? hand + (x + y) / 4 % 2 * skin : room + (room > 0 ? (x * 7 + y * 13) % 24 : 0));
			}
		}
		std::vector<float> small(96 * 96);
		cut_out_hand(cam, picture.data(), 640, cut.cam, small.data());
		const auto range = std::minmax_element(small.begin() + 96 * 48 + 42, small.begin() + 96 * 48 + 54);
		out[0] = (*range.second - *range.first) * 255; // the skin's contrast
		out[1] = small[96 * 48 + 4] * 255;
		out[2] = *std::max_element(small.begin(), small.end());
	};
	float room[3], screen[3], black[3];
	look(15, 20, 12, room);
	look(220, 20, 12, screen);
	look(0, 0, 0, black);
	std::printf("skin with a contrast of 12: %.0f before a dark room, %.0f before a bright screen\n", room[0], screen[0]);
	CHECK(room[0] > 18);
	CHECK(screen[0] > 18);
	CHECK(screen[1] > 150); // the screen is still the brighter one
	CHECK(screen[2] <= 1.0f);
	CHECK(black[2] == 0.0f);
}

TEST_CASE("hand distance: found from two cameras' pictures, and not made up on plain skin")
{
	using namespace psvr2_ut;
	// A board with a pattern 320 mm ahead of two cameras 79 mm apart, and a hand's joints tracked in front of or behind it.
	constexpr int n = 640;
	const float board = 320.0f;
	auto camera = [](float x) {
		Camera c;
		c.width = c.height = n;
		c.fx = c.fy = 349.2187f;
		c.cx = c.cy = 319.5f;
		c.c2w = {};
		c.c2w.m[0] = c.c2w.m[5] = c.c2w.m[10] = c.c2w.m[15] = 1.0f;
		c.c2w.m[3] = x;
		return c;
	};
	const Camera a = camera(0.0f), b = camera(79.0f);
	auto picture = [&](const Camera &c, float contrast) {
		std::vector<uint8_t> img(n * n);
		for (int i = 0; i < n * n; i++) {
			const float x = (i % n - c.cx) / c.fx * board + c.c2w.m[3], y = (i / n - c.cy) / c.fy * board;
			img[i] = (uint8_t)(128.0f + contrast * (sinf(x * 0.31f + 1.3f * sinf(y * 0.17f)) + sinf(y * 0.37f + 2.1f * sinf(x * 0.11f))));
		}
		return img;
	};
	for (float off : {0.94f, 1.0f, 1.06f}) {
		// A flat hand, its joints 8 mm behind the skin, that the tracker has @p off times as far as it is.
		float lm[21][3];
		auto joint = [&](int j, float x, float y) {
			lm[j][0] = 39.5f + x * off, lm[j][1] = y * off, lm[j][2] = (board + 8.0f) * off; // from the middle between the cameras
		};
		joint(5, 0, 80);
		joint(20, 0, 40);
		joint(6, -30, 50), joint(7, -45, 25), joint(0, -55, 5);
		for (int f = 0; f < 4; f++) {
			const float x = -30.0f + 20.0f * f;
			joint(8 + 3 * f, x, 0), joint(9 + 3 * f, x, -35), joint(10 + 3 * f, x, -60), joint(1 + f, x, -80);
		}
		const std::vector<uint8_t> pa = picture(a, 40.0f), pb = picture(b, 40.0f), qa = picture(a, 0.5f), qb = picture(b, 0.5f);
		CHECK(std::fabs(picture_distance(a, pa.data(), n, b, pb.data(), n, lm) * off - 1.0f) < 0.012f);
		CHECK(picture_distance(a, qa.data(), n, b, qb.data(), n, lm) == 0.0f);
	}
}

TEST_CASE("hand distance: a still hand isn't shaken by the readings, a moving one is put right quickly")
{
	using namespace psvr2_ut;
	constexpr int64_t frame = 16666667;
	std::mt19937 random(7);
	std::normal_distribution<float> noise(0.0f, 0.02f);
	DistanceFix fix;
	int64_t t = 1000000000;
	CHECK(fix.next(t, {0, 0, 300}, 0.0f) == 1.0f); // nothing read: as the network has it
	float by = 0, step = 0;
	for (int i = 0; i < 120; i++) {
		const float was = by;
		by = fix.next(t += frame, {0, 0, 300}, 1.05f + noise(random));
		step = i > 60 ? std::max(step, std::fabs(by - was)) : 0.0f;
	}
	CHECK(std::fabs(by - 1.05f) < 0.008f);
	CHECK(step < 0.0015f); // half a millimetre at 300
	const float before = by;
	by = fix.next(t += frame, {0, 0, 300}, 0.86f); // one wrong reading
	CHECK(std::fabs(by - before) < 0.0015f);
	// The hand moves, half a metre a second, into a pose the network has 4 % nearer.
	for (int i = 0; i < 15; i++) {
		by = fix.next(t += frame, {8.3f * i, 0, 300}, 1.01f);
	}
	CHECK(std::fabs(by - 1.01f) < 0.005f);
	const float kept = by;
	by = fix.next(t += 200000000, {120, 0, 300}, 0.90f); // lost for a moment: no jump
	CHECK(std::fabs(by - kept) < 0.02f);
	by = fix.next(t += 700000000, {0, 0, 300}, 0.97f); // another hand: straight there
	CHECK(std::fabs(by - 0.97f) < 1e-5f);
}

TEST_CASE("hand cut-outs: bent fingers don't move the wrist they are laid out from")
{
	float lm[21][3];
	for (int i = 0; i < 21; i++) {
		std::copy_n(&k_ut_open_hand[i * 3], 3, lm[i]);
	}
	for (const int finger : {0, 1, 2, 3, 4, 6, 7, 9, 10, 12, 13, 15, 16, 18, 19, 20}) {
		lm[finger][1] -= finger == 20 ? 4.0f : 25.0f; // the palm's middle goes with them
	}
	psvr2_ut::Vec3 out[63];
	psvr2_ut::crop_points(lm, k_ut_open_hand, k_ut_relaxed_hand, 1.0f, false, out);
	for (int i = 0; i < 21; i++) { // the open hand's points are among them, where the wrist puts them
		float best = 1e9f;
		for (const auto &o : out) {
			best = std::min(best, hypotf(hypotf(o.x - k_ut_open_hand[i * 3], o.y - k_ut_open_hand[i * 3 + 1]), o.z - k_ut_open_hand[i * 3 + 2]));
		}
		CAPTURE(i);
		CHECK(best < 0.01f);
	}
}

TEST_CASE("hand tracking: UmeTrack on something else goes back to the hand, or lets go of it")
{
	// 2026-12-22: the left hand's went to a cup on the desk and stayed there for 14 s, with the hand in full view.
	const bool hand_there = GENERATE(true, false);
	// Later that day a right one floated for 13 s: MediaPipe saw a hand in the cut-out now and then, only not that one.
	const bool beside = GENERATE(false, true);
	CAPTURE(hand_there, beside);
	Session s(true);
	s.run(1.0, [](double) { both(kLeft, kRight); });
	const V cup = {kLeft.x + 0.02f, kLeft.y - 0.04f, kLeft.z}, desk = {-0.05f, 1.32f, -0.55f};
	double right_place = -1, gone = -1;
	bool taken = false;
	Off after, other;
	s.run(5.0,
	      [&](double t) {
		      const float k = std::clamp((float)(t / 0.3), 0.0f, 1.0f); // it goes from the hand to the desk with the head's turn
		      both(kLeft, kRight);
		      g_hand[0].there = hand_there;
		      g_beside = beside ? 1u : 0u;
		      g_cup.there = true;
		      g_cup.pos = m_vec3_add(m_vec3_mul_scalar(cup, 1 - k), m_vec3_mul_scalar(desk, k));
	      },
	      [&](double t, Session::Shown l, Session::Shown r) {
		      taken = taken || (l.there && l.off_mm > 100);
		      right_place = t > 0.4 && right_place < 0 && l.there && l.off_mm < 20 ? t : right_place;
		      gone = t > 0.4 && gone < 0 && !l.there ? t : gone;
		      if (t > 3.5) {
			      after(l);
		      }
		      other(r);
	      });
	g_beside = 0;
	std::printf("UmeTrack on a cup, the hand %s%s: %s after %.1f s\n", hand_there ? "in view" : "gone",
	            beside ? ", MediaPipe seeing one beside it" : "", hand_there ? "back on it" : "let go",
	            hand_there ? right_place : gone);
	CHECK(taken); // else this shows nothing
	if (hand_there) {
		CHECK(right_place > 0);
		CHECK(right_place < 2.5);
		CHECK(after.shown() == 1.0f);
		CHECK(after.part(0.95) < 8.0f);
	} else {
		// UmeTrack is certain of the thing all along: without the detector that's no reason to keep it.
		CHECK(gone > 0);
		CHECK(gone < 2.0);
		CHECK(after.shown() < 0.05f);
	}
	CHECK(other.shown() == 1.0f);
	CHECK(other.part(0.95) < 8.0f);
}

TEST_CASE("hand tracking: a thing the detector prefers to the hand doesn't keep the hand from being found")
{
	const bool hand_there = GENERATE(true, false);
	// Out of every camera's view MediaPipe can't be asked: nothing is shown on UmeTrack's word alone.
	const bool in_view = GENERATE(true, false);
	CAPTURE(hand_there, in_view);
	Session s(true);
	const V cup = in_view ? V{-0.02f, 1.30f, -0.60f} : V{-0.55f, 1.15f, 0.10f};
	s.run(0.5, [](double) {
		both(kLeft, kRight);
		g_hand[0].there = false;
	});
	double first = -1;
	float wrong = 0;
	int shown = 0;
	Off after, there, other;
	const auto look = [&](Session::Shown l) {
		shown += l.there;
		wrong = l.there ? std::max(wrong, l.off_mm) : wrong;
	};
	g_lure = true;
	s.run(
	    4.0,
	    [&](double) {
		    both(kLeft, kRight);
		    g_hand[0].there = hand_there;
		    g_cup.there = true;
		    g_cup.pos = cup;
	    },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    look(l);
		    first = first < 0 && l.there ? t : first;
		    if (t > 2.0) {
			    after(l);
		    }
		    other(r);
	    });
	std::printf("a thing the detector prefers, %s, the hand %s: shown after %.2f s, %.0f mm off at most, then %.0f%% shown\n",
	            in_view ? "in view" : "out of view", hand_there ? "there" : "gone", first, wrong, 100 * after.shown());
	if (hand_there) {
		CHECK(first >= 0);
		CHECK(first < 1.6);
		CHECK(wrong < 30.0f);
		CHECK(after.shown() == 1.0f);
	} else {
		CHECK(shown == 0);
	}
	CHECK(other.shown() == 1.0f);
	if (!hand_there && in_view) {
		// The hand comes to that very place: found there.
		g_lure = false;
		s.run(
		    2.5,
		    [&](double) {
			    both(cup, kRight);
			    g_hand[0].there = true;
			    g_cup.there = false;
		    },
		    [&](double t, Session::Shown l, Session::Shown) {
			    if (t > 1.2) {
				    there(l);
			    }
		    });
		CHECK(there.shown() == 1.0f);
		CHECK(there.part(0.95) < 10.0f);
	}
	g_lure = false;
}

TEST_CASE("hand tracking: a thing UmeTrack refuses each time doesn't keep the hand from being found")
{
	// 2026-12-23: with the right hand missing the detector gave the same thing 26 degrees to the left for 4 s.
	Session s(true);
	s.run(0.5, [](double) {
		both(kLeft, kRight);
		g_hand[0].there = false;
	});
	double first = -1;
	float wrong = 0;
	Off after, other;
	g_lure = true;
	s.run(
	    3.0,
	    [&](double) {
		    both(kLeft, kRight);
		    g_hand[0].there = true;
		    g_cup.there = false; // UmeTrack sees no hand in it
		    g_cup.pos = {0.45f, 1.75f, -0.60f};
	    },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    first = first < 0 && l.there ? t : first;
		    wrong = l.there ? std::max(wrong, l.off_mm) : wrong;
		    if (t > 1.5) {
			    after(l);
		    }
		    other(r);
	    });
	g_lure = false;
	std::printf("a thing the detector prefers and UmeTrack refuses: the hand shown after %.2f s, %.0f mm off at most, then %.0f%% shown\n", first,
	            wrong, 100 * after.shown());
	CHECK(first >= 0);
	CHECK(first < 1.0);
	CHECK(wrong < 30.0f);
	CHECK(after.shown() == 1.0f);
	CHECK(other.shown() == 1.0f);
}

TEST_CASE("hand tracking: a hand one camera has, found further than an arm reaches")
{
	// 2026-12-22: the left hand at the edge of the bottom left picture was put 76 cm away and followed there.
	Session s(true);
	s.run(0.5, [](double) {
		both(kLeft, kRight);
		g_hand[0].there = false;
	});
	Off left, right;
	double first = -1;
	float most = 0;
	g_too_far = 1u;
	s.run(
	    3.0,
	    [](double) {
		    both(kLeft, kRight);
		    g_hand[0].there = true;
		    g_hand[0].cameras = 1;
	    },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    first = first < 0 && l.there ? t : first;
		    most = l.there ? std::max(most, l.off_mm) : most;
		    if (t > 1.0) {
			    left(l);
		    }
		    right(r);
	    });
	g_too_far = 0;
	std::printf("one camera, found too far: shown after %.2f s, %.1f mm off at most, then %.0f%% shown\n", first, most, 100 * left.shown());
	CHECK(first >= 0);
	CHECK(first < 0.5);
	CHECK(most < 30.0f);
	CHECK(left.shown() == 1.0f);
	CHECK(right.shown() == 1.0f);
}

TEST_CASE("hand tracking: UmeTrack's 3D hand bridges MediaPipe's short gaps, and only short ones")
{
	Session s(true);
	int64_t last_ns = 0;
	int read = 0, bridged_at_once = 0, bridged_late = 0, back = 0, backwards = 0;
	s.run(1.0, [](double) { both(kLeft, kRight); });
	s.run(2.0,
	      [&](double t) {
		      both(kLeft, kRight);
		      g_blind = t > 0.5 && t < 1.5 ? 1u : 0u;
	      },
	      [&](double t, Session::Shown, Session::Shown) {
		      t_hand_gestures g = {};
		      REQUIRE(psvr2_hand_tracking_get_gestures(s.ht, 0, &g));
		      if (!g.valid) {
			      return;
		      }
		      backwards += g.timestamp_ns < last_ns;
		      last_ns = g.timestamp_ns;
		      read += t < 0.5 && !g.bridged;
		      bridged_at_once += t > 0.6 && t < 0.9 && g.bridged;
		      bridged_late += t > 1.15 && t < 1.5;
		      back += t > 1.6 && !g.bridged;
		      if (g.bridged) {
			      CHECK(g.tips_fit_valid);
			      CHECK(g.tips_fit_led);
			      CHECK(g.fit_features_valid);
			      CHECK_FALSE(g.tips_valid);
			      CHECK_FALSE(g.joint_features_valid);
			      // The open hand's own shape: thumb and index well apart.
			      CHECK(g.tip_fit[0] > 0.6f);
		      }
	      });
	std::printf("MediaPipe blind for 1 s: read %d before, bridged %d of 18, then %d, read %d after\n", read, bridged_at_once, bridged_late, back);
	CHECK(read > 25);
	CHECK(bridged_at_once >= 16);
	CHECK(bridged_late == 0);
	CHECK(back > 20);
	CHECK(backwards == 0);
}

TEST_CASE("a hand is carried on as one: it keeps up, and a shaky fingertip isn't made shakier")
{
	// A flat hand, wrist to fingertips 180 mm, moving 400 mm/s and turning 3 rad/s about its wrist.
	float hand[21][3];
	for (int i = 0; i < 21; i++) {
		hand[i][0] = (float)((i * 7) % 5) * 20.0f - 40.0f;
		hand[i][1] = (float)((i * 3) % 7) * 5.0f;
		hand[i][2] = i < 5 ? -180.0f : -90.0f * (float)(i % 3) / 2.0f;
	}
	const auto at = [&](double t, float out[21][3]) {
		const float c = cosf(3.0f * (float)t), s = sinf(3.0f * (float)t);
		for (int i = 0; i < 21; i++) {
			out[i][0] = c * hand[i][0] + s * hand[i][2] + 400.0f * (float)t;
			out[i][1] = hand[i][1];
			out[i][2] = -s * hand[i][0] + c * hand[i][2];
		}
	};
	const auto apart = [](const float a[3], const float b[3]) {
		return sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
	};
	const int64_t ms = 1000000;
	for (const bool shaky : {false, true}) {
		struct psvr2_ht_predict p = {};
		float worst = 0, tip = 0;
		for (int n = 0; n < 60; n++) {
			const int64_t ts = 1000 * ms + n * 16667 * 1000LL, now = ts + 36 * ms;
			float lm[21][3], out[21][3], is[21][3];
			at((double)n * 0.016667, lm);
			lm[1][1] += shaky ? (n % 2 ? 2.0f : -2.0f) : 0.0f; // the index fingertip, 2 mm to and fro
			psvr2_ht_predict_push(&p, lm, 3, ts, now);
			REQUIRE(psvr2_ht_predict_get(&p, now, out));
			// The filter also looks a little past the moment asked for (PSVR2_HT_PREDICT_EXTRA_S).
			at((double)n * 0.016667 + 0.036 + PSVR2_HT_PREDICT_EXTRA_S, is);
			for (int i = 0; n > 30 && i < 21; i++) {
				worst = fmaxf(worst, i == 1 ? 0.0f : apart(out[i], is[i]));
			}
			tip = n > 30 ? fmaxf(tip, fabsf(out[1][1] - hand[1][1])) : 0.0f;
		}
		INFO("shaky " << shaky << ", worst " << worst << " mm, tip " << tip << " mm");
		// Each point carried on by its own speed alone: 20 mm, and 4.5 mm of shaking.
		CHECK(worst < 15.0f);
		CHECK(tip < 2.5f);
	}
}

TEST_CASE("hand tracking: at the pictures' edge, where MediaPipe reads nothing, UmeTrack's own word shows a hand")
{
	// 2026-12-23: a right hand with only its thumb and index finger in the pictures was missing for 9 s, followed all along.
	const bool edge = GENERATE(true, false); // else in the middle of the pictures: there MediaPipe's no counts
	CAPTURE(edge);
	Session s(true);
	const V low = {kLeft.x, kLeft.y - (edge ? 0.26f : 0.0f), kLeft.z};
	Off left, right;
	int most = 0;
	s.run(
	    4.0,
	    [&](double) {
		    both(low, kRight);
		    g_blind = 1u;
	    },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    if (t > 1.0) {
			    most = std::max<int>(most, g_ut_points);
			    left(l);
			    right(r);
		    }
	    });
	g_blind = 0;
	std::printf("MediaPipe blind, the hand %s (%d points): shown %.0f%%\n", edge ? "at the edge" : "in full view", most, 100 * left.shown());
	CHECK((most < 19) == edge); // else this shows nothing
	if (edge) {
		CHECK(left.shown() == 1.0f);
		CHECK(left.part(0.95) < 10.0f);
	} else {
		CHECK(left.shown() < 0.05f);
	}
	CHECK(right.shown() == 1.0f);
}

TEST_CASE("hand tracking: a hand only one camera has doesn't fly off where MediaPipe sees none")
{
	// 2026-12-25, a headset run: hands left the only camera's picture, UmeTrack followed its own guess for 10 to 45 cm, and that was shown.
	const bool out = GENERATE(false, true); // out of every picture: there MediaPipe isn't even asked
	CAPTURE(out);
	Session s(true);
	s.run(1.5, [](double) {
		both(kLeft, kRight);
		g_hand[0].cameras = 1;
	});
	const V to = out ? V{-0.45f, 1.35f, 0.10f} : V{-0.42f, 1.38f, -0.38f};
	float furthest = 0;
	double last = 0;
	int early = 0, early_there = 0;
	Off other;
	s.run(
	    3.5,
	    [&](double t) {
		    const float k = std::clamp((float)(t / 0.8), 0.0f, 1.0f);
		    both(kLeft, kRight);
		    g_hand[0].there = false;
		    g_cup.there = true;
		    g_cup.cameras = 1;
		    g_cup.pos = m_vec3_add(m_vec3_mul_scalar(kLeft, 1 - k), m_vec3_mul_scalar(to, k));
	    },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    early += t < 0.6;
		    early_there += t < 0.6 && l.there;
		    furthest = l.there ? std::max(furthest, l.off_mm) : furthest;
		    last = l.there ? t : last;
		    other(r);
	    });
	std::printf("one camera, MediaPipe sees none, UmeTrack goes %s: shown up to %.0f mm off, for %.1f s\n", out ? "out of the pictures" : "aside",
	            furthest, last);
	CHECK(early_there > 0.9 * early); // it isn't just gone
	// UT_ALONE_NS of it, and what the hand is carried on by: 0.2 s at its speed.
	CHECK(furthest < 200.0f * m_vec3_len(m_vec3_sub(to, kLeft)) / 0.8f);
	CHECK(last < 1.8);
	CHECK(other.shown() == 1.0f);
	CHECK(other.part(0.95) < 8.0f);
}

TEST_CASE("hand tracking: a hand both cameras seem to have doesn't run off for long where MediaPipe sees none")
{
	// Headset run 2026-12-25 12:43: the left "hand" went 32 cm across and 25 cm away within 0.8 s, both cameras' pictures agreeing
	// (uncertainty 0.009), with MediaPipe seeing none there. The hand itself was 19 cm from where it had last been seen.
	Session s(true);
	const V to = {kLeft.x + 0.32f, kLeft.y, kLeft.z - 0.25f};
	float furthest = 0;
	int shown = 0, n = 0;
	s.run(
	    2.6,
	    [&](double t) {
		    const float k = std::clamp((float)((t - 1.2) / 0.8), 0.0f, 1.0f);
		    both(kLeft, kRight);
		    g_hand[0].there = t < 1.2;
		    g_cup.there = t >= 1.2;
		    g_cup.pos = m_vec3_add(m_vec3_mul_scalar(kLeft, 1 - k), m_vec3_mul_scalar(to, k));
	    },
	    [&](double t, Session::Shown l, Session::Shown) {
		    n += t > 0.8 && t < 1.2;
		    shown += t > 0.8 && t < 1.2 && l.there;
		    furthest = t > 1.2 && l.there ? std::max(furthest, l.off_mm) : furthest;
	    });
	std::printf("two cameras, no hand there: shown up to %.0f mm off\n", furthest);
	CHECK(shown == n);
	// UT_ALONE_SURE_NS of it, and what the hand is carried on by. It was 100 mm with UT_ALONE_NS, which also stopped hands that were there.
	CHECK(furthest < 400.0f);
}

TEST_CASE("hand tracking: a hand found by one camera, that MediaPipe sees late, doesn't fly off either")
{
	const double sees_s = GENERATE(0.22, 0.28, 0.34);
	CAPTURE(sees_s);
	Session s(true);
	g_blind = 1u;
	const V to = {-0.42f, 1.38f, -0.38f};
	float furthest = 0;
	bool shown = false;
	s.run(
	    2.6,
	    [&](double t) {
		    const float k = std::clamp((float)((t - 1.2) / 0.8), 0.0f, 1.0f);
		    both(kLeft, kRight);
		    g_hand[0].cameras = 1;
		    g_blind = t < sees_s ? 1u : 0u;
		    g_hand[0].there = t < 1.2;
		    g_cup.there = t >= 1.2;
		    g_cup.cameras = 1;
		    g_cup.pos = m_vec3_add(m_vec3_mul_scalar(kLeft, 1 - k), m_vec3_mul_scalar(to, k));
	    },
	    [&](double t, Session::Shown l, Session::Shown) {
		    shown = shown || (t < 1.2 && l.there);
		    furthest = t > 1.2 && l.there ? std::max(furthest, l.off_mm) : furthest;
	    });
	g_blind = 0;
	std::printf("one camera, MediaPipe late: shown up to %.0f mm off\n", furthest);
	CHECK(shown);
	CHECK(furthest < 100.0f);
}

TEST_CASE("hand tracking: a hand only one camera has is followed, and again once MediaPipe is back")
{
	const bool blind = GENERATE(false, true);
	CAPTURE(blind);
	Session s(true);
	s.run(1.0, [](double) {
		both(kLeft, kRight);
		g_hand[0].cameras = 1;
	});
	Off moving, after;
	s.run(
	    2.5,
	    [&](double t) {
		    both({kLeft.x + 0.06f * sinf(4.0f * (float)t), kLeft.y, kLeft.z}, kRight); // 0.24 m/s at most
		    g_hand[0].cameras = 1;
		    g_blind = blind && t > 0.5 && t < 1.1 ? 1u : 0u;
	    },
	    [&](double t, Session::Shown l, Session::Shown) {
		    moving(l);
		    if (t > 1.6) {
			    after(l);
		    }
	    });
	g_blind = 0;
	std::printf("one camera, a moving hand%s: shown %.0f%%, off by %.1f mm (most %.1f), then %.1f\n", blind ? ", MediaPipe blind for 0.6 s" : "",
	            100 * moving.shown(), moving.part(0.5), moving.part(1), after.part(0.95));
	CHECK(moving.shown() > 0.97f);
	CHECK(after.shown() == 1.0f);
	CHECK(after.part(0.95) < 25.0f);
	CHECK(moving.part(blind ? 1 : 0.95) < (blind ? 130.0f : 25.0f)); // held, it can't be further off than the movement is wide
}

TEST_CASE("hand tracking: a hand only one camera has isn't pulled to and fro by a reading of MediaPipe's now and then")
{
	Session s(true);
	s.run(1.0, [](double) {
		both(kLeft, kRight);
		g_hand[0].cameras = 1;
	});
	Off left;
	float travel = 0;
	V last = {};
	bool any = false;
	s.run(
	    1.3, // not much longer: seen that seldom it's dropped (UT_NOBODY_NS), and that's right
	    [&](double t) {
		    both({kLeft.x + 0.06f * sinf(6.0f * (float)t), kLeft.y, kLeft.z}, kRight);
		    g_hand[0].cameras = 1;
		    g_blind = fmod(t, 0.4) > 0.02 ? 1u : 0u;
	    },
	    [&](double t, Session::Shown l, Session::Shown) {
		    left(l);
		    if (t > 0.35 && l.there) {
			    travel += any ? 1000 * m_vec3_len(m_vec3_sub(l.palm, last)) : 0.0f;
			    last = l.palm;
			    any = true;
		    }
	    });
	g_blind = 0;
	std::printf("one camera, MediaPipe now and then: shown %.0f%%, went %.0f mm\n", 100 * left.shown(), travel);
	CHECK(left.shown() > 0.98f);
	CHECK(travel < 25.0f);
}

TEST_CASE("hand tracking: a hand only one camera has goes on after a moment without pictures")
{
	// A change of cameras is 0.25 to 0.5 s without any: that's no time in which nothing else saw the hand.
	Session s(true);
	Off after;
	double stalled = -1;
	s.run(
	    2.6,
	    [&](double t) {
		    both({kLeft.x + 0.10f * (float)std::clamp(t - 1.5, 0.0, 1.0), kLeft.y, kLeft.z}, kRight);
		    g_hand[0].cameras = 1;
		    g_blind = t > 1.5 ? 1u : 0u;
		    if (t > 1.5 && stalled < 0) {
			    stalled = t;
			    g_ut_stall_ms = 250;
		    }
	    },
	    [&](double t, Session::Shown l, Session::Shown) {
		    if (stalled > 0 && t > stalled + 0.30 && t < stalled + 0.36) {
			    after(l);
		    }
	    });
	g_blind = 0;
	std::printf("one camera, 0.25 s without pictures: shown %.0f%%, off by %.1f mm\n", 100 * after.shown(), after.part(1));
	CHECK(after.shown() == 1.0f);
	CHECK(after.part(1) < 15.0f);
}

TEST_CASE("hand tracking: while UmeTrack is late the detector's hand doesn't stand in for its hand")
{
	// 2026-12-23: with the PC's cores taken by something else a hand jumped up to 60 cm, to where Mercury's own 3D hand was.
	Session s(true);
	double stalled = -1;
	int asked = 0, wrong = 0, back = 0;
	s.run(
	    4.0,
	    [&](double t) {
		    both(kLeft, kRight);
		    if (t > 2.0 && stalled < 0) {
			    stalled = t;
			    g_cup.pos = {kLeft.x - 0.05f, kLeft.y - 0.05f, kLeft.z - 0.35f};
			    g_lure = true;
			    g_ut_stall_ms = 600;
		    }
	    },
	    [&](double t, Session::Shown l, Session::Shown) {
		    if (t > 2.0) {
			    asked++;
			    wrong += l.there && l.off_mm > 100.0f;
			    back += t > 3.2 && l.there && l.off_mm < 30.0f;
		    }
	    });
	g_lure = false;
	std::printf("UmeTrack 0.6 s late: %d of %d times a hand somewhere else\n", wrong, asked);
	CHECK(asked > 50);
	CHECK(wrong == 0);
	CHECK(back > 0);
}

TEST_CASE("hand tracking: a followed hand doesn't wait while the other one is looked for")
{
	Session s(true);
	s.run(1.2, [](double) { both(kLeft, kRight); });
	// The left one is gone, and looking for it takes long: the right one is always done first.
	g_lure = true;
	g_ut_look_ms = 12;
	g_ut_no = 0.025f;
	g_ut_late_hand = g_ut_looks = g_ut_most = 0;
	Off other;
	s.run(
	    2.0,
	    [&](double) {
		    both(kLeft, kRight);
		    g_hand[0].there = false;
		    g_cup.there = true;
		    g_cup.pos = {-0.02f, 1.30f, -0.60f};
	    },
	    [&](double, Session::Shown, Session::Shown r) { other(r); });
	g_lure = false;
	g_ut_no = 0.05f;
	g_ut_look_ms = 0;
	std::printf("%d looks for a missing hand, at most %d in a picture, %d before the one that was there was done\n", (int)g_ut_looks, (int)g_ut_most,
	            (int)g_ut_late_hand);
	CHECK(g_ut_looks > 5);
	CHECK(g_ut_late_hand == 0);
	CHECK(g_ut_most == 1); // each keeps the followed hand from its next picture
	CHECK(other.shown() == 1.0f);
}

TEST_CASE("hand tracking: every picture is looked at, or 30 a second when asked, and moving hands are followed")
{
	const bool half = GENERATE(false, true);
	if (half) {
		setenv("PSVR2_HAND_RATE", "30", 1);
	}
	Session s(true);
	unsetenv("PSVR2_HAND_RATE");
	s.run(1.0, [](double) { both(kLeft, kRight); });
	const int before = g_ut_runs;
	Off left, right;
	s.run(
	    3.0,
	    [&](double t) {
		    const float x = 0.06f * sinf((float)t * 3.0f); // up to 18 cm/s
		    both({kLeft.x + x, kLeft.y, kLeft.z}, {kRight.x + x, kRight.y, kRight.z});
	    },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    if (t > 0.5) {
			    left(l);
			    right(r);
		    }
	    });
	const float rate = (float)(g_ut_runs - before) / 3.0f;
	std::printf("UmeTrack: %.0f pictures a second; moving hands %.1f / %.1f mm off\n", rate, left.part(0.95), right.part(0.95));
	CHECK(rate > (half ? 20.0f : 40.0f));
	CHECK(rate < (half ? 36.0f : 66.0f));
	CHECK(left.shown() == 1.0f);
	CHECK(right.shown() == 1.0f);
	CHECK(left.part(0.95) < 15.0f);
	CHECK(right.part(0.95) < 15.0f);
}

namespace {

constexpr V kUpSide = {-0.38f, 1.76f, -0.22f}; //!< only the top left camera has it
constexpr V kLow = {0.12f, 1.24f, -0.22f};     //!< only the full-size pictures have it

//! From @p a to @p b between the seconds @p from and @p to.
V
going(V a, V b, double t, double from, double to)
{
	const float k = (float)std::clamp((t - from) / (to - from), 0.0, 1.0);
	return m_vec3_add(a, m_vec3_mul_scalar(m_vec3_sub(b, a), k));
}

} // namespace

TEST_CASE("hand tracking: a hand the small pictures would cut off stays, in the full-size ones")
{
	Session s(true);
	s.obeys = true;
	Off off;
	s.run(
	    3.0, [](double t) { both(kLeft, going(kRight, kLow, t, 1.0, 1.5)); },
	    [&](double t, Session::Shown, Session::Shown r) {
		    if (t > 0.8) {
			    off(r);
		    }
	    });
	CHECK(off.shown() > 0.99f);
	CHECK(off.part(0.95) < 40.0f); // on its way it's a moment behind
	CHECK(Session::steady(true));
}

TEST_CASE("hand tracking: a hand that goes up and to the side gets the top cameras, and the other one goes on at once")
{
	Session s(true);
	s.obeys = true;
	s.switch_s = 0.45;
	double asked_all = 0, asked_back = 0, other_gone = 0, back_at = 0;
	Off up, other;
	s.run(
	    5.5, [](double t) { both(t < 3.0 ? going(kLeft, kUpSide, t, 1.0, 1.4) : going(kUpSide, kLeft, t, 3.0, 3.4), kRight); },
	    [&](double t, Session::Shown l, Session::Shown r) {
		    const bool all = g_want == PSVR2_CAMERA_WANT_ALL;
		    asked_all = all && asked_all == 0 ? t : asked_all;
		    asked_back = !all && asked_all != 0 && asked_back == 0 ? t : asked_back;
		    if (t > 0.8 && t < 3.0 && !r.there) {
			    other_gone = other_gone == 0 ? t : other_gone;
			    back_at = t;
		    }
		    if (t > 2.6 && t < 3.0) {
			    up(l), other(r);
		    }
	    });
	INFO("all four asked for at " << asked_all << " s, the pair at " << asked_back << " s; the other hand away from " << other_gone << " to " << back_at);
	CHECK(asked_all > 1.1);
	CHECK(asked_all < 1.65);
	CHECK(up.shown() == 1.0f);
	CHECK(up.part(0.95) < 12.0f);
	CHECK(other.shown() == 1.0f);
	CHECK(other.part(0.95) < 12.0f);
	CHECK(back_at < asked_all + 0.45 + 0.12); // it isn't looked for anew
	CHECK(asked_back > 3.7); // 0.7 s after it's back in the full-size pictures' reach
	CHECK(asked_back < 4.4);
}

TEST_CASE("hand tracking: the top cameras stay off when the other hand would be lost by it, with 2 cameras picked, and for a hand gone in front")
{
	const int why = GENERATE(0, 1, 2);
	CAPTURE(why);
	if (why == 1) {
		setenv("PSVR2_HAND_CAMERAS", "2", 1);
	}
	Session s(true);
	unsetenv("PSVR2_HAND_CAMERAS");
	s.obeys = true;
	s.run(3.0, [&](double t) {
		both(why == 2 ? kLeft : going(kLeft, kUpSide, t, 1.0, 1.4), why == 0 ? kLow : kRight);
		g_hand[0].there = why != 2 || t < 1.0;
	});
	CHECK(Session::steady(true));
}

TEST_CASE("hand tracking: switched off and on again it starts with the full-size pair")
{
	Session s(true);
	s.obeys = true;
	s.run(2.5, [](double t) { both(going(kLeft, kUpSide, t, 1.0, 1.4), kRight); });
	CHECK(g_want == PSVR2_CAMERA_WANT_ALL);
	psvr2_hand_tracking_set_active(s.ht, false);
	CHECK(g_want == PSVR2_CAMERA_WANT_NONE);
	s.run(0.3, [](double) { both(kUpSide, kRight); }); // pictures still on their way ask for nothing
	CHECK(g_want == PSVR2_CAMERA_WANT_NONE);
	psvr2_hand_tracking_set_active(s.ht, true);
	CHECK(g_want == PSVR2_CAMERA_WANT_BOTTOM);
}
