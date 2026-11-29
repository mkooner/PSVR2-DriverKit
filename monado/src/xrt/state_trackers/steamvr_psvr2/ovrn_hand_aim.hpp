// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Where a bare hand points: SteamVR's dashboard laser (/pose/tip). Plain math, tested on its own.
 * @ingroup st_ovrn
 */
#pragma once

#include <cmath>
#include <cstdint>

namespace ovrn::aim {

struct V
{
	float x = 0, y = 0, z = 0;
};

struct Q
{
	float w = 1, x = 0, y = 0, z = 0;
};

inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(V a) { return std::sqrt(dot(a, a)); }
inline V unit(V a, V fallback) { const float l = length(a); return l > 1e-5f ? a * (1 / l) : fallback; }
inline Q conj(Q q) { return {q.w, -q.x, -q.y, -q.z}; }

inline Q
operator*(Q a, Q b)
{
	return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z, a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
	        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}

inline V
rotate(Q q, V v)
{
	const V u{q.x, q.y, q.z};
	const V t = cross(u, v) * 2;
	return v + t * q.w + cross(u, t);
}

//! The rotation whose -Z is @p dir (unit), its +Y as far up as that allows.
inline Q
looking(V dir)
{
	const V z = dir * -1;
	const V x = unit(cross(V{0, 1, 0}, z), V{1, 0, 0});
	const V y = cross(z, x);
	const float t = x.x + y.y + z.z;
	Q q;
	if (t > 0) {
		const float s = std::sqrt(t + 1) * 2;
		q = {s / 4, (y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s};
	} else if (x.x > y.y && x.x > z.z) {
		const float s = std::sqrt(1 + x.x - y.y - z.z) * 2;
		q = {(y.z - z.y) / s, s / 4, (y.x + x.y) / s, (z.x + x.z) / s};
	} else if (y.y > z.z) {
		const float s = std::sqrt(1 + y.y - x.x - z.z) * 2;
		q = {(z.x - x.z) / s, (y.x + x.y) / s, s / 4, (z.y + y.z) / s};
	} else {
		const float s = std::sqrt(1 + z.z - x.x - y.y) * 2;
		q = {(x.y - y.x) / s, (z.x + x.z) / s, (z.y + y.z) / s, s / 4};
	}
	return q;
}

struct In
{
	int64_t t_ns = 0;
	V head;
	Q head_rot;
	V knuckle;           //!< the index knuckle: where the laser starts
	Q palm_rot;
	bool pinch_known = false;
	float thumb_index = 0; //!< thumb tip to index tip / palm width
	float pinch_on = 0.5f; //!< at or below this it's a pinch
	bool pinched = false;
};

struct Ray
{
	V pos;
	V dir{0, 0, -1};
};

/*!
 * One hand's laser. Along the palm (before 2026-11-29) it swung with the wrist, above all as the fingers closed to a
 * pinch. From the shoulder through the knuckle a turn of the wrist leaves it where it was.
 * When a pinch registers, the laser goes back to where it pointed before the fingers began to close, so the click lands
 * there; SteamVR's own lock takes over at the click. Nothing is held before that: held as the fingers came close, it
 * stopped 70 times a minute in recordings without a pinch following, and no threshold told those from real ones.
 */
class Aim
{
public:
	bool from_shoulder = true, hold_on_pinch = true;

	// The shoulder from the eyes, in the body's frame (m). The body turns after the head, slowly.
	static constexpr float kSide = 0.17f, kDown = 0.22f, kBack = 0.05f, kBodyTurnS = 0.5f;
	// One Euro: cutoff (Hz) when still, and per m/s or rad/s.
	static constexpr float kPosHz = 2.0f, kPosBeta = 20.0f, kDirHz = 2.0f, kDirBeta = 20.0f;
	//! How far a pinch may have turned the laser (rad) for the click to go back; more is the hand moving on.
	static constexpr float kMaxBack = 0.14f;
	static constexpr float kMaxBackM = 0.05f; //!< likewise, how far it may have moved (m)
	static constexpr int64_t kHoldAfterClickNs = 100'000'000;
	static constexpr int64_t kBlendNs = 200'000'000;

	explicit Aim(bool left) : m_left(left) {}

	//! The hand was lost: nothing from before counts.
	void
	reset()
	{
		const bool s = from_shoulder, h = hold_on_pinch, l = m_left;
		*this = Aim(l);
		from_shoulder = s;
		hold_on_pinch = h;
	}

	Ray
	update(const In &in)
	{
		const float dt = m_last ? (float)(in.t_ns - m_last) / 1e9f : 0.0f;
		const bool fresh = m_last == 0 || dt <= 0.0f || dt > 0.2f;
		m_last = in.t_ns;

		// The body's heading follows the head's (its flat part; looking straight up or down keeps it).
		V ahead = rotate(in.head_rot, V{0, 0, -1});
		ahead.y = 0;
		if (length(ahead) > 0.2f) {
			ahead = unit(ahead, m_body);
			m_body = fresh ? ahead : unit(m_body + (ahead - m_body) * (1 - std::exp(-dt / kBodyTurnS)), m_body);
		}
		const V right = cross(m_body, V{0, 1, 0});
		const V shoulder = in.head + right * (m_left ? -kSide : kSide) + V{0, -kDown, 0} + m_body * -kBack;
		const V palm_dir = rotate(in.palm_rot, V{0, 0, -1});
		const V dir = from_shoulder ? unit(in.knuckle - shoulder, palm_dir) : palm_dir;
		if (fresh) {
			m_ray = {in.knuckle, dir};
			m_posSpeed = m_dirSpeed = 0;
		} else {
			const V dp = in.knuckle - m_ray.pos, dd = dir - m_ray.dir;
			m_posSpeed += alpha(4, dt) * (length(dp) / dt - m_posSpeed);
			m_dirSpeed += alpha(4, dt) * (length(dd) / dt - m_dirSpeed);
			m_ray.pos = m_ray.pos + dp * alpha(kPosHz + kPosBeta * m_posSpeed, dt);
			m_ray.dir = unit(m_ray.dir + dd * alpha(kDirHz + kDirBeta * m_dirSpeed, dt), dir);
		}
		m_past[m_next] = {in.t_ns, m_ray, in.pinch_known ? in.thumb_index : -1.0f};
		m_next = (m_next + 1) % kPast;
		hold(in);
		if (m_hold) {
			return m_held;
		}
		const int64_t since = in.t_ns - m_freed;
		if (m_freed != 0 && since < kBlendNs) {
			const float f = 1.0f - (float)since / kBlendNs;
			return {m_ray.pos + (m_held.pos - m_ray.pos) * f, unit(m_ray.dir + (m_held.dir - m_ray.dir) * f, m_ray.dir)};
		}
		return m_ray;
	}

	bool
	holding() const
	{
		return m_hold;
	}

private:
	static constexpr int kPast = 32;
	struct Past
	{
		int64_t t = 0;
		Ray ray;
		float thumb_index = -1;
	};

	static float
	alpha(float hz, float dt)
	{
		const float r = 6.2831853f * hz * dt;
		return r / (r + 1);
	}

	//! Where it pointed when the fingers were last open, as far as m_past goes (nullptr: not known).
	const Ray *
	beforeClosing() const
	{
		const Past *best = nullptr;
		for (int k = 1; k <= kPast; k++) { // newest first
			const Past &p = m_past[(m_next + kPast - k) % kPast];
			if (p.t == 0 || p.thumb_index < 0) {
				break;
			}
			if (best == nullptr || p.thumb_index > best->thumb_index + 0.01f) {
				best = &p;
			}
		}
		return best != nullptr ? &best->ray : nullptr;
	}

	void
	hold(const In &in)
	{
		const bool click = in.pinched && !m_pinched;
		m_pinched = in.pinched;
		if (m_hold && (!in.pinched || in.t_ns - m_since >= kHoldAfterClickNs)) {
			m_hold = false;
			m_freed = in.t_ns;
		}
		if (!click || !hold_on_pinch || !in.pinch_known) {
			return;
		}
		const Ray *was = beforeClosing();
		if (was == nullptr || length(was->dir - m_ray.dir) > kMaxBack || length(was->pos - m_ray.pos) > kMaxBackM) {
			return;
		}
		m_hold = true;
		m_held = *was;
		m_since = in.t_ns;
	}

	bool m_left;
	int64_t m_last = 0;
	V m_body{0, 0, -1};
	Ray m_ray;
	float m_posSpeed = 0, m_dirSpeed = 0;
	Past m_past[kPast];
	int m_next = 0;
	bool m_hold = false, m_pinched = false;
	Ray m_held;
	int64_t m_since = 0, m_freed = 0;
};

} // namespace ovrn::aim
