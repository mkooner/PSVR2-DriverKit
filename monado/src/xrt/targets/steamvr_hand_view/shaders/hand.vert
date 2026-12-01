// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
#version 450

layout(push_constant) uniform Push { mat4 clip; vec4 eye; vec4 color; vec4 look; vec4 glow; } pc;
layout(set = 0, binding = 0) uniform Bones { vec4 row[60]; vec4 joint[20]; vec4 up[5]; } bones;

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in uvec4 in_bone;
layout(location = 3) in vec4 in_weight;
layout(location = 4) in vec3 in_fade_tip; // and how open it is there

layout(location = 0) out vec3 out_normal;
layout(location = 1) out vec3 out_to_eye;
layout(location = 2) out vec3 out_fade_tip;
layout(location = 3) out vec3 out_rest; // on the hand itself: what is drawn on it stays there; a right hand's
layout(location = 4) out vec3 out_rest_normal;

void main()
{
	vec4 r0 = vec4(0), r1 = vec4(0), r2 = vec4(0);
	for (int i = 0; i < 4; i++) {
		uint b = in_bone[i] * 3u;
		r0 += bones.row[b] * in_weight[i];
		r1 += bones.row[b + 1u] * in_weight[i];
		r2 += bones.row[b + 2u] * in_weight[i];
	}
	vec4 p = vec4(in_pos + in_normal * pc.eye.w, 1); // the outline: a slightly larger hand
	vec3 world = vec3(dot(r0, p), dot(r1, p), dot(r2, p));
	out_normal = vec3(dot(r0.xyz, in_normal), dot(r1.xyz, in_normal), dot(r2.xyz, in_normal));
	out_to_eye = pc.eye.xyz - world;
	out_fade_tip = in_fade_tip;
	vec3 right = vec3(bones.up[0].w, 1, 1);
	out_rest = in_pos * right;
	out_rest_normal = in_normal * right;
	gl_Position = pc.clip * vec4(world, 1);
}
