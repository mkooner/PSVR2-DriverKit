// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  From the driver's joints to the pose shown: joints that are missing, a hand that is lost and found again, and
 *         the extra smoothing. By time, not by frame. Nothing is predicted.
 */
#pragma once

#include "hv_model.hpp"

#include <cstdint>

namespace hv {

struct TrackConfig
{
	float smooth_ms = 0; //!< extra smoothing (time constant); the driver's joints are smoothed already
	float hold_ms = 120; //!< a lost hand stays where it was
	float fade_ms = 150; //!< and then goes; it comes the same way
	float dim_ms = 400;  //!< one the driver only keeps in place goes this slowly from the start: a short gap hardly shows
	float scale = 1;
};

class Track
{
public:
	/*!
	 * @p tracked: the joints are the driver's now, @p held: but only kept where the hand was lost; a joint not in @p valid (bits) stays where it was on the hand.
	 * True: show @ref pose with @ref opacity.
	 */
	bool
	update(int64_t now, bool tracked, bool held, uint32_t valid, const V joints[kJoints], const TrackConfig &c)
	{
		const float dt = m_last == 0 ? 0 : std::clamp((now - m_last) * 1e-6f, 0.0f, 100.0f);
		m_last = now;
		// Without the wrist and the knuckles there is no hand to hang the rest on.
		constexpr uint32_t need = 1u << 1 | 1u << 7 | 1u << 12 | 1u << 17 | 1u << 22;
		Pose in;
		tracked = tracked && (valid & need) == need && read(valid, joints, in);
		if (tracked && held) {
			// It stays as it was, and is on its way out; found again it comes back from here (the blend below).
			if (opacity > 0) {
				m_lost = true;
				opacity = std::max(0.0f, opacity - dt / std::max(c.dim_ms, 1.0f));
			}
		} else if (tracked) {
			if (opacity <= 0) {
				pose = in; // not shown: straight there
				m_blend_ms = 0;
			} else if (m_lost) {
				// Back while still shown: the way there is made within the blend below, unless it's far.
				const float away = len(in.p[1] - pose.p[1]);
				if (away > 0.12f) {
					opacity = 0;
					pose = in;
					m_blend_ms = 0;
				} else {
					for (int i = 0; i < kJoints; i++) {
						m_off[i] = pose.p[i] - in.p[i];
					}
					m_blend_ms = kBlendMs;
				}
			}
			m_lost = false;
			m_seen = now;
			m_blend_ms = std::max(0.0f, m_blend_ms - dt);
			const float k = m_blend_ms / kBlendMs, rest = k * k * (3 - 2 * k);
			const float follow = c.smooth_ms > 0 ? 1 - std::exp(-dt / c.smooth_ms) : 1;
			for (int i = 0; i < kJoints; i++) {
				const V target = in.p[i] + m_off[i] * rest;
				pose.p[i] = m_blend_ms > 0 || opacity <= 0 ? target : mix(pose.p[i], target, follow);
			}
			opacity = std::min(1.0f, opacity + std::max(dt, 1.0f) / std::max(c.fade_ms, 1.0f));
		} else if (opacity > 0) {
			m_lost = true;
			if ((now - m_seen) * 1e-6f > c.hold_ms) {
				opacity = std::max(0.0f, opacity - dt / std::max(c.fade_ms, 1.0f));
			}
		}
		shown = pose;
		for (V &v : shown.p) {
			v = pose.p[1] + (v - pose.p[1]) * c.scale;
		}
		return opacity > 0;
	}

	Pose shown;
	float opacity = 0;

private:
	static constexpr float kBlendMs = 80;

	//! Missing joints stay where they were in the palm's frame (at rest before the first).
	bool
	read(uint32_t valid, const V joints[kJoints], Pose &out)
	{
		for (int i = 0; i < kJoints; i++) {
			const V &v = joints[i];
			if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
				valid &= ~(1u << i);
			}
			out.p[i] = v;
		}
		constexpr uint32_t need = 1u << 1 | 1u << 7 | 1u << 12 | 1u << 17 | 1u << 22;
		if ((valid & need) != need) {
			return false;
		}
		const M3 f = palmFrame(out);
		const M3 back = transpose(f);
		const V wrist = out.p[1];
		if (!m_have) {
			const Pose r = restPose(false);
			const M3 rb = transpose(palmFrame(r));
			const float s = palmSize(out) / palmSize(r);
			for (int i = 0; i < kJoints; i++) {
				m_local[i] = rb * (r.p[i] - r.p[1]) * s;
			}
			// A left hand's frame has its X from the index to the little finger too, so the same rest hand fits,
			// with its back (Y) the other way.
			if (m_left) {
				for (V &l : m_local) {
					l.y = -l.y;
				}
			}
			m_have = true;
		}
		for (int i = 0; i < kJoints; i++) {
			if (valid & (1u << i)) {
				m_local[i] = back * (out.p[i] - wrist);
			} else {
				out.p[i] = wrist + f * m_local[i];
			}
		}
		return true;
	}

public:
	explicit Track(bool left = false) : m_left(left) {}

private:
	Pose pose;
	bool m_left;
	bool m_lost = false, m_have = false;
	int64_t m_last = 0, m_seen = 0;
	float m_blend_ms = 0; //!< of the blend, ms
	V m_off[kJoints];
	V m_local[kJoints];
};

} // namespace hv
