// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <cmath>

namespace hv {

struct V
{
	float x = 0, y = 0, z = 0;
};
inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V operator*(V a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float len(V a) { return std::sqrt(dot(a, a)); }
inline V unit(V a, V fallback = {0, 0, -1})
{
	const float l = len(a);
	return l > 1e-6f ? a * (1 / l) : fallback;
}
inline V mix(V a, V b, float t) { return a + (b - a) * t; }

//! Columns.
struct M3
{
	V x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
};
inline V operator*(const M3 &m, V v) { return m.x * v.x + m.y * v.y + m.z * v.z; }
inline M3 operator*(const M3 &a, const M3 &b) { return {a * b.x, a * b.y, a * b.z}; }
inline M3 transpose(const M3 &m)
{
	return {{m.x.x, m.y.x, m.z.x}, {m.x.y, m.y.y, m.z.y}, {m.x.z, m.y.z, m.z.z}};
}

//! About the unit axis @p a.
inline M3 turn(V a, float rad)
{
	const float c = std::cos(rad), s = std::sin(rad), k = 1 - c;
	return {{c + a.x * a.x * k, a.y * a.x * k + a.z * s, a.z * a.x * k - a.y * s},
	        {a.x * a.y * k - a.z * s, c + a.y * a.y * k, a.z * a.y * k + a.x * s},
	        {a.x * a.z * k + a.y * s, a.y * a.z * k - a.x * s, c + a.z * a.z * k}};
}

//! The smallest turn taking unit @p a to unit @p b.
inline M3 between(V a, V b)
{
	const V n = cross(a, b);
	const float s = len(n), c = dot(a, b);
	if (s < 1e-6f) {
		if (c > 0) {
			return {};
		}
		return turn(unit(cross(a, std::fabs(a.x) < 0.8f ? V{1, 0, 0} : V{0, 1, 0})), 3.14159265f);
	}
	return turn(n * (1 / s), std::atan2(s, c));
}

} // namespace hv
