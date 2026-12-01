// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The room's colours: learned from many of the model's guesses, then locked.
 *
 * A place's colour is the mean of the guesses made of it. Once there are enough, and it looked the same all along, it's
 * locked: from then on the guesses, also those from elsewhere, change it only over minutes, so it can't blink, and a wrong
 * start doesn't stay. A place that looks different for long (a hand that was there
 * while it was learned, furniture that moved) is learned again.
 */
#pragma once

#include "main/comp_recolor_shm.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

namespace recolor {

constexpr int N = RECOLOR_SIZE, PIXELS = N * N, W = RECOLOR_ROOM_W, H = RECOLOR_ROOM_H, ROOM = W * H;

inline float
encode(float l)
{
	return l <= 0.0031308f ? 12.92f * l : 1.055f * powf(l, 1 / 2.4f) - 0.055f;
}

class Room
{
public:
	float need = 40;        //!< Guesses until a place is locked.
	float colour = 12; //!< How far apart the room's colours are made, RMS.
	float bright = 0.48f; //!< The middle of the room's brightness is brought here.
	float rest = 3;     //!< The model's runs a second when nothing in view is new. 0: never rests.
	float soft = 120;   //!< Seconds in which guesses change what's locked (by two thirds). 0: not at all.
	float most_gain = 2.5f; //!< The colours are made no further apart than this, however pale they were guessed.
	bool styled = true; //!< Tint out, colours apart, brightness curve. Off: as guessed.
	float angle = 2.617994f; //!< What a picture covers, both ways.

	Room() { forget(); }

	void
	forget()
	{
		m_a.assign(ROOM, 0);
		m_b.assign(ROOM, 0);
		m_n.assign(ROOM, 0);
		m_ref.assign(ROOM, -1);
		m_odd.assign(ROOM, 0);
		m_tries.assign(ROOM, 0);
		m_ran_ms = -1;
		m_first = true;
		m_style = Style{};
		m_amount = 0;
		m_styled_ms = m_last_ms = m_measured_ms = -1;
	}

	//! The room's own tint, spread of colours and brightness, from what's locked. Eases in, follows for 5 s, the brightness only a little. Then
	//! the brightness is locked, and the tint and the spread follow over a minute, as the colours do. True: it changed.
	bool
	style(double now_ms)
	{
		if (!styled) {
			return false;
		}
		if (m_styled_ms >= 0 && now_ms - m_styled_ms > 5000) {
			follow(now_ms);
			return false; // shown with the next guess
		}
		if (m_styled_ms < 0) {
			if (learned < 0.9f) {
				return false;
			}
			m_styled_ms = m_last_ms = now_ms;
		}
		if (m_measured_ms < 0 || now_ms - m_measured_ms > 1000) {
			const bool first = m_measured_ms < 0;
			m_measured_ms = now_ms;
			measure();
			if (first) {
				m_style = m_first_style = m_goal;
			}
			const float far[3] = {0.02f, 0.05f, 0.05f};
			for (int i = 0; i < 3; i++) {
				const float f = m_first_style.v[3 + i];
				m_goal.v[3 + i] = std::clamp(m_goal.v[3 + i], f - far[i], f + far[i]);
			}
		}
		const float dt = (float)(now_ms - m_last_ms) / 1000, k = std::clamp(dt, 0.0f, 1.0f);
		m_last_ms = now_ms;
		m_amount = std::min(1.0f, m_amount + dt / 1.5f);
		for (int i = 0; i < 6; i++) {
			m_style.v[i] += (m_goal.v[i] - m_style.v[i]) * k;
		}
		return true;
	}

	/*!
	 * Whether the model runs now, for the picture @ref look was called with and returned true for. At once for places that
	 * are new; what was locked before, or won't lock however often it's guessed (a hand passing), can wait. Until the
	 * room's look is settled it's always at once.
	 */
	bool
	due(double now_ms)
	{
		m_since_ms = 0;
		const bool settled = !styled || (m_styled_ms >= 0 && now_ms - m_styled_ms > 5000);
		if (rest > 0 && settled && unknown <= 0.01f && m_ran_ms >= 0 && now_ms - m_ran_ms < 1000 / rest) {
			return false;
		}
		m_since_ms = m_ran_ms >= 0 ? std::min(now_ms - m_ran_ms, 1000.0) : 0;
		m_ran_ms = now_ms;
		return true;
	}

	//! Takes in how the picture looks. True: something in view has no locked colour yet, the model is wanted.
	bool
	look(const recolor_shm &s)
	{
		m_s.resize(2 * PIXELS);
		for (int i = 0; i < 2 * PIXELS; i++) {
			m_s[i] = s.y[i / PIXELS][i % PIXELS] > 0.0005f ? encode(s.y[i / PIXELS][i % PIXELS]) : -1;
		}
		place(s);
		int in = 0, open = 0, fresh = 0;
		for (int i = 0; i < ROOM; i++) {
			if (!seen(i)) {
				continue;
			}
			const float v = luma(i);
			if (v < 0) {
				continue;
			}
			in++;
			if (m_n[i] >= need) {
				const float d = fabsf(v - m_ref[i]);
				if (d < 0.06f) {
					m_ref[i] += (v - m_ref[i]) * 0.02f; // the light's slow changes
					m_odd[i] = std::max(0.0f, m_odd[i] - 1);
				} else if (d < 0.12f) {
					m_odd[i] = std::max(0.0f, m_odd[i] - 0.25f);
				} else if (++m_odd[i] > 60) {
					m_n[i] = 0; // not what it was: again
					m_odd[i] = 0;
					m_ref[i] = v;
				}
			}
			if (m_n[i] >= need) {
				m_tries[i] = TRIED; // learned once: never new again
			} else {
				open++;
				fresh += m_tries[i] < 3 * need ? 1 : 0;
			}
		}
		unknown = in > 0 ? fresh / (float)in : 0;
		learned = in > 0 ? 1 - open / (float)in : 1;
		return open > in * 0.01f;
	}

	//! The model's input: both eyes, 3 equal channels each, the contrast stretched.
	void
	input(std::vector<float> &out)
	{
		std::vector<float> seen;
		for (float v : m_s) {
			if (v >= 0) {
				seen.push_back(v * v);
			}
		}
		float lo = 0, hi = 1;
		if (seen.size() > 1000) {
			auto at = [&](double p) {
				auto it = seen.begin() + (ptrdiff_t)(p * (seen.size() - 1));
				std::nth_element(seen.begin(), it, seen.end());
				return *it;
			};
			lo = at(0.01);
			hi = std::max(at(0.997), lo + 0.02f);
		}
		const float k = m_first ? 1.0f : 0.2f;
		m_lo += (lo - m_lo) * k;
		m_hi += (hi - m_hi) * k;
		m_first = false;
		out.resize(6 * PIXELS);
		for (int e = 0; e < 2; e++) {
			for (int i = 0; i < PIXELS; i++) {
				const float v = m_s[e * PIXELS + i];
				const float g = v < 0 ? 0.0f : powf(std::clamp((v * v - m_lo) / (m_hi - m_lo), 0.0f, 1.0f), 0.45f);
				for (int c = 0; c < 3; c++) {
					out[(e * 3 + c) * PIXELS + i] = g;
				}
			}
		}
	}

	//! A guess (both eyes, a plane then b plane) for the picture @ref look was called with.
	void
	add(const std::vector<float> &ab)
	{
		// Every guess is worth the same: one with nearly no colour, or far too much, is brought to the usual.
		double sum = 0;
		int cnt = 0;
		for (int e = 0; e < 2; e++) {
			for (int i = 0; i < PIXELS; i++) {
				if (m_s[e * PIXELS + i] >= 0) {
					sum += hypotf(ab[e * 2 * PIXELS + i], ab[(e * 2 + 1) * PIXELS + i]);
					cnt++;
				}
			}
		}
		const float mean = cnt > 0 ? (float)(sum / cnt) : 0;
		const float gain = std::clamp(9.0f / std::max(mean, 1.0f), 0.4f, 2.5f);
		const float slow = soft > 0 ? (float)std::min(m_since_ms / 1000 / soft, 1.0 / need) : 0;
		for (int i = 0; i < ROOM; i++) {
			const bool locked = m_n[i] >= need;
			if ((locked && slow <= 0) || !seen(i)) {
				continue;
			}
			const float v = luma(i);
			if (v < 0 || (locked && fabsf(v - m_ref[i]) > 0.06f)) {
				continue; // locked, and something else is there
			}
			if (locked) {
				float a = 0, b = 0;
				if (guess(ab, i, a, b)) {
					m_a[i] += (a * gain - m_a[i]) * slow;
					m_b[i] += (b * gain - m_b[i]) * slow;
				}
				continue;
			}
			if (m_ref[i] < 0) {
				m_ref[i] = v;
			}
			if (fabsf(v - m_ref[i]) > 0.12f) {
				m_n[i] *= 0.6f; // something passes here: not learned from
				m_ref[i] += (v - m_ref[i]) * 0.3f;
			} else {
				m_ref[i] += (v - m_ref[i]) * 0.1f;
			}
			float a = 0, b = 0;
			if (!guess(ab, i, a, b)) {
				continue;
			}
			m_n[i] += 1;
			m_tries[i] = std::min(m_tries[i] + 1, TRIED);
			m_a[i] += (a * gain - m_a[i]) / std::max(m_n[i], 1.0f);
			m_b[i] += (b * gain - m_b[i]) / std::max(m_n[i], 1.0f);
		}
	}

	void
	publish(recolor_map &out) const
	{
		// What's dark or bright close by counts as seen here too: leaning a little shifts edges.
		constexpr int R = 4;
		std::vector<float> lo(ROOM), hi(ROOM);
		for (int y = 0; y < H; y++) {
			for (int x = 0; x < W; x++) {
				float a = 2, b = -1;
				for (int d = -R; d <= R; d++) {
					const float v = m_ref[y * W + (x + d + W) % W];
					if (v >= 0) {
						a = std::min(a, v);
						b = std::max(b, v);
					}
				}
				lo[y * W + x] = a;
				hi[y * W + x] = b;
			}
		}
		for (int y = 0; y < H; y++) {
			for (int x = 0; x < W; x++) {
				float a = 2, b = -1;
				for (int d = -R; d <= R; d++) {
					const int yy = std::clamp(y + d, 0, H - 1);
					a = std::min(a, lo[yy * W + x]);
					b = std::max(b, hi[yy * W + x]);
				}
				const int i = y * W + x;
				const float in = std::clamp(m_n[i] / (need * 0.7f), 0.0f, 1.0f); // fades in while it's learned
				float *o = out.room[y][x];
				// The tint out, the rest apart: here, so that a place not learned yet stays grey.
				const float gain = styled ? 1.5f + (m_style.v[2] - 1.5f) * m_amount : 1;
				float a2 = (m_a[i] - m_style.v[0] * m_amount) * gain, b2 = (m_b[i] - m_style.v[1] * m_amount) * gain;
				if (styled) {
					const float most = 1 / sqrtf(1 + (a2 * a2 + b2 * b2) / (40.0f * 40.0f));
					a2 *= most;
					b2 *= most;
				}
				o[0] = a2 * in;
				o[1] = b2 * in;
				o[2] = m_n[i] >= need ? a : -1; // not locked: nothing there counts as moving
				o[3] = m_n[i] >= need ? b : 2;
			}
		}
		out.learned = learned;
		out.unknown = unknown;
		out.black = m_style.v[3];
		out.white = m_style.v[4];
		out.gamma = m_style.v[5];
		out.amount = m_amount;
	}

	float learned = 0;
	float unknown = 1; //!< Of what's in view: not learned yet and new.

private:
	//! What's guessed of a place, the mean of both eyes. False: neither sees it.
	bool
	guess(const std::vector<float> &ab, int i, float &a, float &b) const
	{
		int k = 0;
		a = b = 0;
		for (int e = 0; e < 2; e++) {
			const float u = m_u[e][i], w = m_v[e][i];
			if (u >= 0) {
				a += pick(&ab[e * 2 * PIXELS], u, w);
				b += pick(&ab[(e * 2 + 1) * PIXELS], u, w);
				k++;
			}
		}
		if (k > 0) {
			a /= k;
			b /= k;
		}
		return k > 0;
	}

	//! After the first 5 s: the tint and the spread only, over a minute.
	void
	follow(double now_ms)
	{
		if (soft <= 0) {
			return;
		}
		if (now_ms - m_measured_ms > 5000) {
			m_measured_ms = now_ms;
			measure();
		}
		const float k = std::clamp((float)(now_ms - m_last_ms) / 60000, 0.0f, 0.02f);
		m_last_ms = now_ms;
		for (int i = 0; i < 3; i++) {
			m_style.v[i] += (m_goal.v[i] - m_style.v[i]) * k;
		}
	}

	static constexpr float TRIED = 1e6f;
	struct Style
	{
		float v[6] = {0, 0, 1.5f, 0, 1, 1}; // tint a, b, gain, black, white, gamma
	};

	void
	measure()
	{
		double a = 0, b = 0, aa = 0, sum = 0;
		std::vector<float> l;
		for (int i = 0; i < ROOM; i++) {
			if (m_n[i] >= need && m_ref[i] >= 0) {
				const double w = cos((0.5 - (i / W + 0.5) / H) * M_PI); // places near the poles are smaller
				sum += w;
				a += m_a[i] * w;
				b += m_b[i] * w;
				aa += (m_a[i] * m_a[i] + m_b[i] * m_b[i]) * w;
				l.push_back(m_ref[i]);
			}
		}
		if (l.size() < 500) {
			return;
		}
		a /= sum;
		b /= sum;
		const float spread = sqrtf((float)std::max(aa / sum - a * a - b * b, 0.01));
		m_goal.v[0] = (float)a * 0.85f;
		m_goal.v[1] = (float)b * 0.85f;
		m_goal.v[2] = std::clamp(colour / spread, 1.0f, most_gain);
		std::sort(l.begin(), l.end());
		auto at = [&](double p) { return l[(size_t)(p * (l.size() - 1))]; };
		// Not by the brightest thing seen, which changes with where one looks: a fixed range above the room's middle.
		const float black = at(0.01) * 0.75f, white = std::clamp(at(0.5) + 0.375f, black + 0.3f, 1.0f);
		const float mid = std::clamp((at(0.5) - black) / (white - black), 0.02f, 0.95f);
		m_goal.v[3] = black;
		m_goal.v[4] = white;
		m_goal.v[5] = std::clamp(logf(bright) / logf(mid), 0.4f, 1.0f);
		fprintf(stderr, "recolor: tint %.1f %.1f, spread %.1f, gain %.2f; black %.2f middle %.2f white %.2f gamma %.2f\n", a, b,
		        spread, m_goal.v[2], black, at(0.5), white, m_goal.v[5]);
	}

	Style m_style, m_goal, m_first_style;
	float m_amount = 0;
	double m_styled_ms = -1, m_last_ms = -1, m_measured_ms = -1;
	double m_ran_ms = -1, m_since_ms = 0;

	bool
	seen(int i) const
	{
		return m_u[0][i] >= 0 || m_u[1][i] >= 0;
	}

	float
	luma(int i) const
	{
		float v = 0;
		int k = 0;
		for (int e = 0; e < 2; e++) {
			if (m_u[e][i] >= 0) {
				const float x = pick(&m_s[e * PIXELS], m_u[e][i], m_v[e][i]);
				if (x >= 0) {
					v += x;
					k++;
				}
			}
		}
		return k > 0 ? v / k : -1;
	}

	//! Where every place of the room is in both pictures, -1: not in it.
	void
	place(const recolor_shm &s)
	{
		if (m_dir.empty()) {
			m_dir.resize(ROOM * 3);
			for (int y = 0; y < H; y++) {
				for (int x = 0; x < W; x++) {
					const float ax = ((x + 0.5f) / W - 0.5f) * 2 * (float)M_PI, ay = (0.5f - (y + 0.5f) / H) * (float)M_PI;
					float *d = &m_dir[(y * W + x) * 3];
					d[0] = sinf(ax) * cosf(ay);
					d[1] = sinf(ay);
					d[2] = -cosf(ax) * cosf(ay);
				}
			}
			for (int e = 0; e < 2; e++) {
				m_u[e].assign(ROOM, -1);
				m_v[e].assign(ROOM, -1);
			}
		}
		auto eye = [&](int e) {
			const float x = -s.q[e][0], y = -s.q[e][1], z = -s.q[e][2], w = s.q[e][3];
			const float m[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
			                    2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
			                    2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)};
			const float reach = cosf(angle * 0.47f);
			for (int i = 0; i < ROOM; i++) {
				const float *d = &m_dir[i * 3];
				const float oz = -(m[6] * d[0] + m[7] * d[1] + m[8] * d[2]);
				m_u[e][i] = -1;
				if (oz < reach) {
					continue;
				}
				const float ox = m[0] * d[0] + m[1] * d[1] + m[2] * d[2], oy = m[3] * d[0] + m[4] * d[1] + m[5] * d[2];
				const float u = (atan2f(ox, oz) / angle + 0.5f) * N - 0.5f,
				            v = (0.5f - asinf(std::clamp(oy, -1.0f, 1.0f)) / angle) * N - 0.5f;
				if (u >= 2 && v >= 2 && u < N - 3 && v < N - 3) {
					m_u[e][i] = u;
					m_v[e][i] = v;
				}
			}
		};
		std::thread other(eye, 1);
		eye(0);
		other.join();
	}

	static float
	pick(const float *p, float u, float v)
	{
		const int x = (int)u, y = (int)v;
		const float fx = u - x, fy = v - y;
		return (p[y * N + x] * (1 - fx) + p[y * N + x + 1] * fx) * (1 - fy) +
		       (p[(y + 1) * N + x] * (1 - fx) + p[(y + 1) * N + x + 1] * fx) * fy;
	}

	bool m_first = true;
	float m_lo = 0, m_hi = 1;
	std::vector<float> m_s, m_dir, m_u[2], m_v[2];
	std::vector<float> m_a, m_b, m_n, m_ref, m_odd, m_tries;
};

} // namespace recolor
