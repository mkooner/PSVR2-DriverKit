// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Measures how far the floor is under the headset, from the pictures the headset sends for room recognition.
 *
 * Two pictures of the same camera from two places, each with the headset's own position for that picture. A level
 * patch of the first picture is laid at every height under the camera and looked up in the second one: only at the
 * height where a level surface really is do the two agree. One camera at a time, so an error between two cameras
 * doesn't matter. That gives 3D points of level surfaces. The lowest group with enough support is the candidate for
 * the floor; a plane is fitted to it (RANSAC, its normal held to gravity, then least squares), and two halves of the
 * points have to give the same plane. Nothing here knows a room, a person's height or how the session started.
 * @ingroup st_ovrn
 */

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <set>
#include <utility>
#include <vector>

namespace ovrn {

class FloorMeasure
{
public:
	//! A pinhole picture (OpenCV axes: x right, y down, z ahead) and where its camera was (y up).
	struct Picture
	{
		int cam = 0;
		const uint8_t *data = nullptr;
		int width = 0, height = 0, stride = 0;
		double fx = 0, fy = 0, cx = 0, cy = 0;
		double R[9] = {}; //!< camera -> world, row major
		double p[3] = {}; //!< the camera's place in the world, metres
	};
	struct Answer
	{
		double y = 0;      //!< the floor's height in the world
		double spread = 0; //!< middle half of the points around the plane, metres
		double tilt_deg = 0; //!< the plane against gravity
		int votes = 0;
		int spots = 0;     //!< different 30 cm squares of the floor
	};

	static constexpr double kNearest = 0.35, kFarthest = 2.6; //!< camera above the surface, metres
	static constexpr double kStep = 1.012;
	static constexpr double kBaseline = 0.12, kBaselineMost = 0.8;
	static constexpr double kKeyMove = 0.05;
	static constexpr size_t kKeys = 40;
	static constexpr double kScore = 0.80;  //!< the two pictures agree this well
	static constexpr double kUnique = 0.12; //!< and at no other height nearly as well
	static constexpr double kNear = 0.12;     //!< a surface's points lie this close to its height
	static constexpr double kInlier = 0.05;   //!< and this close to its plane
	static constexpr double kTiltMost = 1.5;  //!< the plane's normal against gravity, degrees
	static constexpr double kShare = 0.2;     //!< of the strongest surface: less isn't one of its own
	static constexpr double kUnder = 0.15;    //!< more than this share under it: it isn't the floor
	static constexpr double kHalves = 0.03;   //!< the two halves' planes agree this well, metres
	static constexpr double kBeside = 0.35;   //!< points just above and under it, against those on it: one clear surface
	static constexpr double kSpreadMost = 0.085;
	static constexpr int kVotes = 400, kSpots = 20, kPlaces = 24;

	//! The world the poses are in was started anew: nothing seen before fits.
	void
	restart()
	{
		m_keys.clear();
		m_votes.clear();
		m_place = 0;
	}

	//! A new picture; returns how many patches gave a height.
	int
	add(const Picture &p)
	{
		const Key *best = nullptr;
		double best_d = 1e9, nearest = 1e9;
		for (const Key &k : m_keys) {
			if (k.cam != p.cam) {
				continue;
			}
			const double d = std::sqrt(sq(k.p[0] - p.p[0]) + sq(k.p[1] - p.p[1]) + sq(k.p[2] - p.p[2]));
			nearest = std::min(nearest, d);
			// The longer the way between the two, the finer the height; too long and little is in both.
			if (d >= kBaseline && d <= kBaselineMost && std::abs(d - 0.5) < best_d) {
				best_d = std::abs(d - 0.5);
				best = &k;
			}
		}
		if (nearest < kKeyMove) {
			return 0; // the head stayed: nothing new to learn
		}
		Key now;
		now.cam = p.cam;
		std::copy(p.R, p.R + 9, now.R);
		std::copy(p.p, p.p + 3, now.p);
		now.fx = p.fx, now.fy = p.fy, now.cx = p.cx, now.cy = p.cy;
		now.w = p.width, now.h = p.height;
		now.img.resize((size_t)p.width * p.height);
		smooth(p, now.img);
		int n = 0;
		if (best != nullptr) {
			n = compare(now, *best);
			m_place++;
		}
		m_keys.push_back(std::move(now));
		if (m_keys.size() > kKeys) {
			m_keys.pop_front();
		}
		return n;
	}

	//! The floor, once enough agrees.
	bool
	answer(Answer &out) const
	{
		if ((int)m_votes.size() < kVotes) {
			return false;
		}
		// 1. Surfaces: how many points at each height, smoothed (sigma 3 cm).
		constexpr double bin = 0.01;
		double lo = 1e9, hi = -1e9;
		for (const Vote &v : m_votes) {
			lo = std::min(lo, v.y);
			hi = std::max(hi, v.y);
		}
		const int n = (int)((hi - lo) / bin) + 1;
		std::vector<double> count(n, 0.0), dense(n, 0.0);
		for (const Vote &v : m_votes) {
			count[(size_t)((v.y - lo) / bin)] += 1;
		}
		double most = 0;
		for (int i = 0; i < n; i++) {
			for (int j = std::max(0, i - 9); j <= std::min(n - 1, i + 9); j++) {
				dense[i] += count[j] * std::exp(-0.5 * sq((i - j) * bin / 0.03));
			}
			most = std::max(most, dense[i]);
		}
		// 2. The lowest one with support.
		for (int i = 0; i < n; i++) {
			bool top = dense[i] >= kShare * most;
			for (int j = std::max(0, i - 8); top && j <= std::min(n - 1, i + 8); j++) {
				top = dense[j] < dense[i] || (dense[j] == dense[i] && j >= i);
			}
			if (!top) {
				continue;
			}
			const double y = lo + (i + 0.5) * bin;
			std::vector<Vote> s, half[2];
			std::set<std::pair<int, int>> spots;
			std::set<int> places;
			int under = 0, beside = 0;
			for (const Vote &v : m_votes) {
				under += v.y < y - 2 * kNear ? 1 : 0;
				beside += std::abs(v.y - y) > kNear && std::abs(v.y - y) <= 2 * kNear ? 1 : 0;
				if (std::abs(v.y - y) <= kNear) {
					s.push_back(v);
					half[(v.place / 8) & 1].push_back(v); // by time: both cameras are in each half
					spots.insert({(int)std::floor(v.x / 0.3), (int)std::floor(v.z / 0.3)});
					places.insert(v.place);
				}
			}
			if ((int)s.size() < kVotes || (int)spots.size() < kSpots || (int)places.size() < kPlaces) {
				continue;
			}
			// 3. Its plane, from all points and from each half.
			double mx = 0, mz = 0;
			for (const Vote &v : s) {
				mx += v.x / (double)s.size();
				mz += v.z / (double)s.size();
			}
			Plane all, h0, h1;
			if (under > kUnder * (double)s.size() || beside > kBeside * (double)s.size() || !plane(s, mx, mz, all) || !plane(half[0], mx, mz, h0) ||
			    !plane(half[1], mx, mz, h1) || std::abs(h0.y - h1.y) > kHalves) {
				return false;
			}
			std::vector<double> off;
			for (const Vote &v : s) {
				off.push_back(v.y - all.at(v.x - mx, v.z - mz));
			}
			std::sort(off.begin(), off.end());
			out.y = all.y;
			out.spread = off[off.size() * 3 / 4] - off[off.size() / 4];
			out.tilt_deg = std::atan(std::hypot(all.a, all.b)) * 180 / M_PI;
			out.votes = (int)s.size();
			out.spots = (int)spots.size();
			return out.spread <= kSpreadMost;
		}
		return false;
	}

	size_t
	votes() const
	{
		return m_votes.size();
	}

	//! Pairs of pictures compared so far.
	int
	pairs() const
	{
		return m_place;
	}

	//! Tests: every height found so far.
	std::vector<double>
	heights() const
	{
		std::vector<double> h;
		for (const Vote &v : m_votes) {
			h.push_back(v.y);
		}
		return h;
	}

private:
	struct Key
	{
		int cam = 0, w = 0, h = 0;
		double R[9], p[3], fx, fy, cx, cy;
		std::vector<uint8_t> img;
	};
	struct Vote
	{
		double x, y, z;
		int place;
	};
	//! height = y + a * x + b * z, x and z from the points' middle: a level plane but for a small tilt.
	struct Plane
	{
		double y = 0, a = 0, b = 0;
		double
		at(double x, double z) const
		{
			return y + a * x + b * z;
		}
	};
	static constexpr int kW = 4, kN = (2 * kW + 1) * (2 * kW + 1);
	static constexpr double kPatch = 0.014; //!< between a patch's points, per metre of height

	static double
	sq(double a)
	{
		return a * a;
	}

	static void
	smooth(const Picture &p, std::vector<uint8_t> &out)
	{
		for (int y = 0; y < p.height; y++) {
			const uint8_t *r[3] = {p.data + (size_t)std::max(0, y - 1) * p.stride, p.data + (size_t)y * p.stride,
			                       p.data + (size_t)std::min(p.height - 1, y + 1) * p.stride};
			for (int x = 0; x < p.width; x++) {
				const int a = std::max(0, x - 1), b = std::min(p.width - 1, x + 1);
				int s = 0;
				for (const uint8_t *q : r) {
					s += q[a] + q[x] + q[b];
				}
				out[(size_t)y * p.width + x] = (uint8_t)((s + 4) / 9);
			}
		}
	}

	//! The picture's brightness in the direction @p d (world); negative when it's not in the picture.
	static float
	look(const Key &k, double dx, double dy, double dz)
	{
		const double z = k.R[2] * dx + k.R[5] * dy + k.R[8] * dz;
		if (z < 0.05) {
			return -1;
		}
		const double u = k.cx + k.fx * (k.R[0] * dx + k.R[3] * dy + k.R[6] * dz) / z;
		const double v = k.cy + k.fy * (k.R[1] * dx + k.R[4] * dy + k.R[7] * dz) / z;
		if (!(u >= 1 && v >= 1 && u < k.w - 2 && v < k.h - 2)) {
			return -1;
		}
		const int x = (int)u, y = (int)v;
		const float a = (float)(u - x), b = (float)(v - y);
		const uint8_t *q = &k.img[(size_t)y * k.w + x];
		return (1 - b) * ((1 - a) * q[0] + a * q[1]) + b * ((1 - a) * q[k.w] + a * q[k.w + 1]);
	}

	int
	compare(const Key &a, const Key &b)
	{
		const double heading = std::atan2(a.R[2], -a.R[8]); // the camera's z in the world, level part
		int found = 0;
		for (double el = 30; el <= 86; el += 7) {
			const double e = el * M_PI / 180, r = 1 / std::sin(e), away = 1 / std::tan(e);
			for (double az = -90; az <= 90; az += 9 / std::max(0.3, std::cos(e))) {
				const double t = heading + az * M_PI / 180, s = std::sin(t), c = std::cos(t);
				std::array<double, kN> qx, qz;
				std::array<float, kN> A;
				double m = 0, var = 0;
				int n = 0;
				bool ok = true;
				for (int i = -kW; i <= kW && ok; i++) {
					for (int j = -kW; j <= kW; j++) {
						const double f = away + i * kPatch * r * r, g = j * kPatch * r; // even in the picture
						qx[n] = f * s + g * c;
						qz[n] = -f * c + g * s;
						A[n] = look(a, qx[n], -1, qz[n]);
						if (A[n] < 0) {
							ok = false;
							break;
						}
						m += A[n++];
					}
				}
				if (!ok) {
					continue;
				}
				m /= kN;
				for (float x : A) {
					var += sq(x - m);
				}
				if (var < kN * sq(1.5)) {
					continue; // nothing to recognise
				}
				double y = 0;
				if (height(a, b, qx, qz, A, m, var, y)) {
					const double h = a.p[1] - y;
					m_votes.push_back({a.p[0] + away * s * h, y, a.p[2] - away * c * h, m_place});
					if (m_votes.size() > 6000) {
						m_votes.pop_front();
					}
					found++;
				}
			}
		}
		return found;
	}

	static bool
	height(const Key &a, const Key &b, const std::array<double, kN> &qx, const std::array<double, kN> &qz,
	       const std::array<float, kN> &A, double m, double var, double &out)
	{
		const double dx = a.p[0] - b.p[0], dy = a.p[1] - b.p[1], dz = a.p[2] - b.p[2];
		std::array<double, 200> S;
		int n = 0, best = -1;
		for (double h = kNearest; h < kFarthest && n < (int)S.size(); h *= kStep, n++) {
			std::array<float, kN> B;
			double mb = 0, vb = 0, c = 0;
			bool ok = true;
			for (int i = 0; i < kN; i++) {
				B[i] = look(b, qx[i] * h + dx, dy - h, qz[i] * h + dz);
				if (B[i] < 0) {
					ok = false;
					break;
				}
				mb += B[i];
			}
			S[n] = -2;
			if (!ok) {
				continue;
			}
			mb /= kN;
			for (int i = 0; i < kN; i++) {
				vb += sq(B[i] - mb);
				c += (B[i] - mb) * (A[i] - m);
			}
			S[n] = c / std::sqrt(vb * var + 1e-9);
			if (best < 0 || S[n] > S[best]) {
				best = n;
			}
		}
		if (best < 1 || best + 1 >= n || S[best] < kScore || S[best - 1] < -1 || S[best + 1] < -1) {
			return false;
		}
		// The peak has to stand alone, and be narrow enough to tell a height at all.
		int lo = best, hi = best;
		while (lo > 0 && S[lo - 1] > -1 && S[lo - 1] <= S[lo]) {
			lo--;
		}
		while (hi + 1 < n && S[hi + 1] > -1 && S[hi + 1] <= S[hi]) {
			hi++;
		}
		for (int i = 0; i < n; i++) {
			if ((i < lo || i > hi) && S[i] > S[best] - kUnique) {
				return false;
			}
		}
		if (S[best] - std::max(S[lo], S[hi]) < kUnique) {
			return false;
		}
		const double o = 0.5 * (S[best - 1] - S[best + 1]) / (S[best - 1] - 2 * S[best] + S[best + 1]);
		out = a.p[1] - kNearest * std::pow(kStep, best + o);
		return true;
	}

	//! RANSAC with the normal held to gravity, then least squares on its points.
	static bool
	plane(const std::vector<Vote> &s, double mx, double mz, Plane &out)
	{
		if (s.size() < 60) {
			return false;
		}
		const double steepest = std::tan(kTiltMost * M_PI / 180);
		uint32_t seed = 1;
		auto pick = [&]() -> const Vote & {
			seed = seed * 1664525u + 1013904223u;
			return s[(size_t)(seed >> 8) % s.size()];
		};
		int best = 0;
		for (int t = 0; t < 200; t++) {
			const Vote &p = pick(), &q = pick(), &r = pick();
			const double x1 = q.x - p.x, z1 = q.z - p.z, x2 = r.x - p.x, z2 = r.z - p.z;
			const double det = x1 * z2 - x2 * z1;
			if (std::abs(det) < 0.05) {
				continue; // too close together, or in a line
			}
			Plane c;
			c.a = ((q.y - p.y) * z2 - (r.y - p.y) * z1) / det;
			c.b = ((r.y - p.y) * x1 - (q.y - p.y) * x2) / det;
			if (std::hypot(c.a, c.b) > steepest) {
				continue;
			}
			c.y = p.y - c.a * (p.x - mx) - c.b * (p.z - mz);
			int in = 0;
			for (const Vote &v : s) {
				in += std::abs(v.y - c.at(v.x - mx, v.z - mz)) < kInlier ? 1 : 0;
			}
			if (in > best) {
				best = in;
				out = c;
			}
		}
		if (best < (int)s.size() / 3) {
			return false;
		}
		for (int pass = 0; pass < 3; pass++) {
			double k = 0, X = 0, Z = 0, Y = 0, xx = 0, zz = 0, xz = 0, xy = 0, zy = 0;
			for (const Vote &v : s) {
				const double x = v.x - mx, z = v.z - mz;
				if (std::abs(v.y - out.at(x, z)) >= kInlier) {
					continue;
				}
				k++, X += x, Z += z, Y += v.y;
				xx += x * x, zz += z * z, xz += x * z, xy += x * v.y, zy += z * v.y;
			}
			X /= k, Z /= k, Y /= k;
			xx = xx / k - X * X, zz = zz / k - Z * Z, xz = xz / k - X * Z, xy = xy / k - X * Y, zy = zy / k - Z * Y;
			const double det = xx * zz - xz * xz;
			Plane c;
			if (det > 1e-4) {
				c.a = (xy * zz - zy * xz) / det;
				c.b = (zy * xx - xy * xz) / det;
			}
			const double g = std::hypot(c.a, c.b);
			if (g > steepest) {
				c.a *= steepest / g;
				c.b *= steepest / g;
			}
			c.y = Y - c.a * X - c.b * Z;
			out = c;
		}
		return true;
	}

	std::deque<Key> m_keys;
	std::deque<Vote> m_votes;
	int m_place = 0;
};

} // namespace ovrn
