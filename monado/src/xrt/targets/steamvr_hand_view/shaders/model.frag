// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
#version 450

layout(push_constant) uniform Push { mat4 clip; vec4 eye; vec4 up; vec4 look; } pc;
layout(set = 0, binding = 0) uniform sampler2D color;

layout(location = 0) in vec3 in_normal;
layout(location = 1) in vec3 in_to_eye;
layout(location = 2) in vec2 in_uv;

layout(location = 0) out vec4 out_color;

void main()
{
	vec3 n = normalize(in_normal), v = normalize(in_to_eye), up = pc.up.xyz;
	// A soft light from above and one from the eye, so a dark controller still has a shape.
	float light = 0.68 + 0.34 * (0.5 + 0.5 * dot(n, up)) + 0.30 * max(dot(n, v), 0.0);
	vec3 c = texture(color, in_uv).rgb * light;
	c += vec3(0.10) * pow(max(dot(n, normalize(v + up)), 0.0), 24.0);
	c += vec3(0.05) * pow(1.0 - clamp(dot(n, v), 0.0, 1.0), 3.0);
	out_color = vec4(min(c, vec3(1)) * pc.look.x, pc.look.x);
}
