// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
#version 450

// look: x opacity, y 1 = mark the fingertips, z 1 = show the wrist, w the look (kProfiles in hv_config.hpp); eye.w > 0: the outline
layout(push_constant) uniform Push { mat4 clip; vec4 eye; vec4 color; vec4 look; vec4 glow; } pc;

layout(location = 0) in vec3 in_normal;
layout(location = 1) in vec3 in_to_eye;
layout(location = 2) in vec3 in_fade_tip;
layout(location = 3) in vec3 in_rest;
layout(location = 4) in vec3 in_rest_normal;

layout(set = 0, binding = 0) uniform Bones { vec4 row[60]; vec4 joint[20]; vec4 up[5]; } hand;

layout(location = 0) out vec4 out_color;

// The fingertips' signal, in every look: pc.glow's color, its w the strength. Not on the outline.
void glowing(inout vec3 c, inout float a, float there)
{
	if (pc.eye.w > 0.0) {
		return;
	}
	float g = pc.glow.a * smoothstep(0.05, 0.75, in_fade_tip.y);
	c = mix(c, pc.glow.rgb, g);
	a = max(a, g * there);
}

// Glass: a faint body, a glowing outline, thin lines across the hand and its fingers, light at the fingertips.
void glass(float facing, vec3 n, float fade)
{
	float rim = pow(1.0 - facing, 2.2);
	float edge = smoothstep(0.62, 0.95, 1.0 - facing);
	// A line every 8 mm of the hand, as wide as it is on screen at least, gone where they would run together.
	float at = in_rest.z / 0.008;
	float w = fwidth(at);
	float line = 1.0 - smoothstep(0.06 + w * 0.5, 0.06 + w * 1.5, abs(fract(at) - 0.5));
	line *= 1.0 - smoothstep(0.25, 0.6, w);
	float tip = pc.look.y * smoothstep(0.05, 0.85, in_fade_tip.y);
	vec3 deep = pc.color.rgb * vec3(0.45, 0.65, 0.9);
	vec3 light = mix(pc.color.rgb, vec3(0.75, 0.95, 1.0), 0.45);
	vec3 c = mix(deep, pc.color.rgb, 0.35 + 0.35 * (0.5 + 0.5 * n.y));
	c = mix(c, light, clamp(rim * 0.8 + edge * 0.5 + line * 0.35 + tip * 0.8, 0.0, 1.0));
	float a = pc.look.x + (1.0 - pc.look.x) * clamp(rim * 0.55 + edge * 0.45 + line * 0.14 + tip * 0.45, 0.0, 1.0);
	a *= fade * pc.color.a;
	if (a < 0.004) {
		discard;
	}
	glowing(c, a, fade * pc.color.a);
	out_color = vec4(min(c, vec3(1)) * a, a);
}

// Shadow: a dark, nearly flat hand with a thin light outline.
void shadow(float facing, vec3 n, float fade)
{
	bool outline = pc.eye.w > 0.0;
	vec3 c = pc.color.rgb * (0.80 + 0.14 * (0.5 + 0.5 * n.y) + 0.12 * facing);
	float a = pc.look.x;
	if (outline) {
		c = mix(pc.color.rgb, vec3(0.82, 0.80, 0.78), 0.85);
		a = 0.70;
	} else {
		// Keeps fingers apart from the palm behind them.
		c += vec3(0.10) * smoothstep(0.70, 1.0, 1.0 - facing);
	}
	a *= fade * pc.color.a;
	if (a < 0.004) {
		discard;
	}
	glowing(c, a, fade * pc.color.a);
	out_color = vec4(min(c, vec3(1)) * a, a);
}

// ---- Looks with a material of their own. Their light is worked out linear; what comes out is sRGB, as everywhere here.

vec3 hex(int h)
{
	return pow(vec3((h >> 16) & 255, (h >> 8) & 255, h & 255) / 255.0, vec3(2.2));
}

float bell(float x, float s)
{
	x /= s;
	return exp(-x * x);
}

//! Falls from 1 at @p a to 0 at @p b.
float falls(float a, float b, float x)
{
	return 1.0 - smoothstep(a, b, x);
}

// Where on the hand: the nearest finger, how far along it (1 and 2 its joints, 3 the tip), up (1 its back, -1 its pad) and
// across it.
int w_finger;
float w_along, w_up, w_across;

void where()
{
	float nearest = 1e9;
	w_finger = 0, w_along = 0.0, w_up = 0.0, w_across = 0.0;
	for (int f = 0; f < 5; f++) {
		for (int i = f == 0 ? 1 : 0; i < 3; i++) {
			vec3 a = hand.joint[f * 4 + i].xyz, e = hand.joint[f * 4 + i + 1].xyz;
			float t0 = dot(in_rest - a, e - a) / dot(e - a, e - a), t = clamp(t0, 0.0, 1.0);
			vec3 q = in_rest - a - (e - a) * t;
			float l = length(q);
			if (l < nearest) {
				nearest = l;
				w_finger = f;
				w_along = float(i) + (i == (f == 0 ? 1 : 0) ? min(t0, 1.0) : t);
				w_up = dot(q, hand.up[f].xyz) / max(l, 1e-6);
				w_across = dot(q, normalize(cross(e - a, hand.up[f].xyz))) / hand.joint[f * 4 + i].w;
			}
		}
	}
}

// 1 on a nail; edge: 1 on its rim.
float nail(out float edge)
{
	float on = 0.0;
	edge = 0.0;
	for (int f = 0; f < 5; f++) {
		vec3 a = hand.joint[f * 4 + 2].xyz, b = hand.joint[f * 4 + 3].xyz, along = normalize(b - a), up = hand.up[f].xyz;
		float l = length(b - a), r = hand.joint[f * 4 + 3].w;
		vec3 d = in_rest - (a + along * l * 0.72);
		float u = abs(dot(d, cross(along, up))) / (r * (f == 0 ? 0.80 : 0.74));
		float y = dot(d, along) / (l * (f == 0 ? 0.29 : 0.265)), v = abs(y);
		if (dot(d, up) < r * 0.28 || u > 1.6 || v > 1.6) {
			continue;
		}
		float e = pow(pow(u, 3.2) + pow(v, y > 0.0 ? 3.5 : 2.4), 1.0 / 2.9);
		on = max(on, clamp((1.0 - e) / 0.07 + 0.5, 0.0, 1.0));
		edge = max(edge, clamp(1.0 - abs(e - 1.0) / 0.12, 0.0, 1.0));
	}
	return on;
}

// Veil: dark and see-through, gathered toward the fingertips, with a soft light edge.
vec3 veil(float facing, vec3 n, float open, inout float a)
{
	float rim = pow(1.0 - facing, 2.4);
	vec3 c = mix(hex(0x0E1014), hex(0x343A46), 0.35 * (0.5 + 0.5 * n.y) + 0.25 * open);
	c = mix(c, hex(0xC9D8F5), clamp(0.92 * smoothstep(0.25, 1.0, rim) + 0.10 * rim, 0.0, 1.0));
	a *= min(1.0, pc.look.x + 0.24 * falls(-0.17, 0.06, in_rest.z) + 0.14 * rim);
	return c;
}

// Natural: skin light goes into: warm where it turns away, a paler palm, pink knuckles and tips, creases, quiet nails.
vec3 natural(vec3 n, vec3 v, vec3 key, float facing, float open)
{
	where();
	vec3 tone = pow(pc.color.rgb, vec3(2.2));
	vec3 base = mix(tone, tone * 0.80 + hex(0xF2C7B0) * 0.26, falls(-0.65, 0.35, normalize(in_rest_normal).y));
	float red = 0.8 * bell(w_along - 1.0, 0.13) + 0.6 * bell(w_along - 2.0, 0.13);
	red = (red + (w_finger == 0 ? 0.0 : 0.5) * bell(w_along - 0.02, 0.20)) * smoothstep(-0.2, 0.6, w_up);
	red = max(red, 0.75 * smoothstep(2.35, 3.0, w_along));
	base *= mix(vec3(1), vec3(1.0, 0.86, 0.83), red * 0.75);
	vec3 light = clamp((vec3(dot(n, key)) + vec3(0.45, 0.28, 0.22)) / vec3(1.45, 1.28, 1.22), 0.0, 1.0) * 0.88 +
	             mix(vec3(0.15, 0.13, 0.135), vec3(0.28, 0.30, 0.34), 0.5 + 0.5 * n.y);
	vec3 c = base * light * vec3(0.45 + 0.55 * pow(open, 0.7), 0.30 + 0.70 * open, 0.28 + 0.72 * open);
	if (w_along > 0.5) {
		float k = max(max(bell(w_along - 0.955, 0.01), bell(w_along - 1.0, 0.01)), bell(w_along - 1.045, 0.01));
		k = max(k, 0.8 * max(bell(w_along - 1.96, 0.011), bell(w_along - 2.03, 0.011)));
		k *= smoothstep(0.45, 0.85, abs(w_up)) * (w_up > 0.0 ? 0.20 : 0.16);
		c *= vec3(1.0 - 0.8 * k, 1.0 - k, 1.0 - k);
	}
	float edge, on = nail(edge);
	c = mix(c, (base * 0.72 + hex(0xF0C9BF) * 0.34) * light, on * 0.9) * (1.0 - 0.16 * edge);
	float shine = max(dot(n, normalize(v + key)), 0.0);
	c += (on > 0.5 ? 0.16 * pow(shine, 60.0) : 0.055 * pow(shine, 22.0)) * open;
	return c + base * pow(1.0 - facing, 3.2) * 0.16 * vec3(1.3, 0.8, 0.7);
}

// Clay: one pale matte material, all shape and no detail.
vec3 clay(vec3 n, vec3 key, float facing, float open)
{
	vec3 base = hex(0xE8D9C8);
	float above = 0.5 + 0.5 * n.y, d = smoothstep(-0.35, 0.95, dot(n, key)) * (0.35 + 0.65 * open);
	vec3 c = mix(base * hex(0x9A6F63) * 1.25, base, d) + hex(0xB9C7E6) * 0.20 * above * base;
	c *= vec3(0.62 + 0.38 * open, 0.55 + 0.45 * open, 0.52 + 0.48 * open);
	return c + hex(0xFFE9D6) * 0.18 * pow(1.0 - facing, 2.6) * (0.4 + 0.6 * above);
}

// Shell: white plates over the back, soft black inside and at the joints, a line of light round the wrist.
vec3 shell(vec3 n, vec3 v, vec3 key, float facing, float open, inout float a)
{
	where();
	float e; // > 0: on a plate, in about mm
	if (w_along > (w_finger == 0 ? 1.02 : 0.42)) {
		e = -9.0;
		for (int i = w_finger == 0 ? 1 : 0; i < 3; i++) {
			float from = i == 0 ? 0.52 : i == 1 ? (w_finger == 0 ? 1.18 : 1.055) : 2.065;
			float to = i == 0 ? 0.945 : i == 1 ? 1.935 : 2.86;
			e = max(e, min(min(w_along - from, to - w_along) * 26.0, (w_up - 0.10) * 9.0));
		}
	} else {
		e = min((in_rest.y + 0.0005) * 800.0, (0.012 - in_rest.z) * 1000.0);
		e = min(e, w_finger == 0 ? 9.0 : (0.34 - w_along) * 40.0);
		e = min(e, (length(hand.joint[1].xyz - in_rest) - 0.0165) * 1000.0);
	}
	float plate = smoothstep(-0.25, 0.25, e), d = clamp((dot(n, key) + 0.25) / 1.25, 0.0, 1.0);
	float around = 0.20 + 0.20 * (0.5 + 0.5 * n.y), shade = 0.40 + 0.60 * open, z = in_rest.z * 1000.0;
	vec3 black = hex(0x2A2C31);
	vec3 c = mix(black, hex(0xECEAE6), plate) * (0.82 * d + around) * shade * (1.0 - 0.55 * bell(e, 0.55) * plate);
	float shine = max(dot(n, normalize(v + key)), 0.0);
	c += plate * 0.10 * pow(shine, 48.0) + (1.0 - plate) * 0.035 * pow(shine, 10.0);
	c += mix(hex(0x6C7A96) * 0.30, hex(0x9FB4D8) * 0.16, plate) * pow(1.0 - facing, 3.0);
	float ring = bell(z - 22.0, 1.1);
	c = mix(c, hex(0x7FB2FF) + 0.10, ring * 0.95);
	c = mix(c, black * (0.6 * d + around) * shade, smoothstep(24.0, 24.6, z) * (1.0 - ring));
	a *= falls(33.5, 34.5, z);
	return c;
}

// Ink: drawn: three flat tones, creases and nails as strokes, an ink outline.
vec3 ink(vec3 n, vec3 key, float facing, float open, float fade, inout float a)
{
	vec3 line = hex(0x3A2430);
	if (pc.eye.w > 0.0) {
		a *= smoothstep(0.70, 0.98, in_fade_tip.x);
		return line;
	}
	where();
	float tone = dot(n, key) * 0.8 + (open - 0.75) * 0.7, k = 0.0;
	vec3 c = mix(mix(hex(0xA9635B), hex(0xDFA385), smoothstep(-0.16, -0.13, tone)), hex(0xF6D3B3),
	             smoothstep(0.34, 0.37, tone));
	float across = w_across * w_across;
	if (w_along > 0.5 && w_up > 0.0) {
		k = max(bell(w_along - 0.975 + 0.05 * across, 0.011), 0.8 * bell(w_along - 1.045 - 0.04 * across, 0.011));
		k = max(k, 0.9 * bell(w_along - 2.0, 0.012)) * smoothstep(0.62, 0.75, w_up);
	} else if (w_along > 0.3 && w_up < 0.0) {
		k = max(bell(w_along - 1.0, 0.010), bell(w_along - 2.0, 0.010)) * smoothstep(0.35, 0.55, -w_up);
	}
	if (w_along < 0.3 && in_rest.y < -0.004) { // the palm's lines
		float x = in_rest.x * 1000.0, z = in_rest.z * 1000.0;
		k = max(k, bell(z + 79.0 - 0.10 * (x + 5.0) + 0.006 * (x - 10.0) * (x - 10.0), 0.75) *
		               smoothstep(-16.0, -8.0, x) * falls(28.0, 34.0, x));
		k = max(k, bell(z + 66.0 + 0.16 * x - 0.004 * (x + 20.0) * (x + 20.0), 0.75) *
		               smoothstep(-26.0, -20.0, x) * falls(16.0, 24.0, x));
		float r = sqrt((x + 30.0) * (x + 30.0) + (z + 30.0) * (z + 30.0) * 0.8);
		k = max(k, bell(r - 32.0, 0.8) * smoothstep(-22.0, -12.0, x) * smoothstep(-72.0, -62.0, z) *
		               falls(-14.0, -2.0, z));
	}
	c = mix(c, line, clamp(k, 0.0, 1.0) * 0.75);
	float edge, on = nail(edge);
	c = mix(c, tone > 0.3 ? hex(0xFFE9DA) : hex(0xEFC0AC), on > 0.3 ? 0.85 : 0.0);
	c = mix(c, line, smoothstep(0.35, 0.75, edge) * 0.65);
	return mix(c, line, falls(0.12, 0.20, facing) * 0.85);
}

void material(vec3 n, vec3 v, float facing, float fade)
{
	// Light from above, a little from the viewer's side and left.
	vec3 side = cross(vec3(0, 1, 0), v);
	vec3 key = normalize(vec3(0, 0.80, 0) + v * 0.42 - side * 0.45);
	float open = in_fade_tip.z, a = fade;
	vec3 c;
	if (pc.look.w < 3.5) {
		c = veil(facing, n, open, a);
	} else if (pc.look.w < 4.5) {
		c = natural(n, v, key, facing, open);
		a *= pc.look.x;
	} else if (pc.look.w < 5.5) {
		c = clay(n, key, facing, open);
		a *= pc.look.x;
	} else if (pc.look.w < 6.5) {
		c = shell(n, v, key, facing, open, a);
		a *= pc.look.x;
	} else {
		c = ink(n, key, facing, open, fade, a);
		a *= pc.look.x;
	}
	a *= pc.color.a;
	if (a < 0.004) {
		discard;
	}
	c = pow(max(c, vec3(0)), vec3(1.0 / 2.2));
	glowing(c, a, fade * pc.color.a);
	out_color = vec4(min(c, vec3(1)) * a, a);
}

void main()
{
	vec3 n = normalize(in_normal), v = normalize(in_to_eye);
	float facing = clamp(dot(n, v), 0.0, 1.0);
	float fade = pc.look.z < 0.5 ? smoothstep(0.88, 1.0, in_fade_tip.x) : smoothstep(0.0, 1.0, in_fade_tip.x);
	if (pc.look.w > 2.5) {
		material(n, v, facing, fade);
		return;
	}
	if (pc.look.w > 1.5) {
		shadow(facing, n, fade);
		return;
	}
	if (pc.look.w > 0.5) {
		glass(facing, n, fade);
		return;
	}
	float rim = pow(1.0 - facing, 2.5);
	// A soft light from above and one from the eye, the way skin takes it: wrapped, never black.
	float above = 0.5 + 0.5 * n.y;
	vec3 c = pc.color.rgb * (0.42 + 0.33 * above + 0.30 * facing);
	// What light goes through the skin at the edges.
	c += pc.color.rgb * vec3(0.22, 0.08, 0.05) * rim;
	c += vec3(0.10) * pow(max(dot(n, normalize(v + vec3(0, 1, 0))), 0.0), 32.0);
	c = mix(c, vec3(0.45, 0.85, 1.0), pc.look.y * smoothstep(0.15, 0.7, in_fade_tip.y) * 0.8);
	float a = clamp(pc.look.x * (1.0 - 0.15 * facing + 0.15 * rim), 0.0, 1.0) * fade * pc.color.a;
	if (a < 0.004) {
		discard;
	}
	glowing(c, a, fade * pc.color.a);
	out_color = vec4(min(c, vec3(1)) * a, a);
}
