// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
#version 450

// look: x opacity, y 1 = mark the fingertips, z 1 = show the wrist, w 0 skin, 1 glass, 2 shadow; eye.w > 0: the outline
layout(push_constant) uniform Push { mat4 clip; vec4 eye; vec4 color; vec4 look; vec4 glow; } pc;

layout(location = 0) in vec3 in_normal;
layout(location = 1) in vec3 in_to_eye;
layout(location = 2) in vec2 in_fade_tip;
layout(location = 3) in vec3 in_rest;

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

void main()
{
	vec3 n = normalize(in_normal), v = normalize(in_to_eye);
	float facing = clamp(dot(n, v), 0.0, 1.0);
	float fade = pc.look.z < 0.5 ? smoothstep(0.88, 1.0, in_fade_tip.x) : smoothstep(0.0, 1.0, in_fade_tip.x);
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
