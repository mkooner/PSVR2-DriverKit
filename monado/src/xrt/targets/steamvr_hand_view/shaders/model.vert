// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
#version 450

// eye and up in the model's own space; look.x: 0 to 1, coming and going
layout(push_constant) uniform Push { mat4 clip; vec4 eye; vec4 up; vec4 look; } pc;

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;

layout(location = 0) out vec3 out_normal;
layout(location = 1) out vec3 out_to_eye;
layout(location = 2) out vec2 out_uv;

void main()
{
	out_normal = in_normal;
	out_to_eye = pc.eye.xyz - in_pos;
	out_uv = in_uv;
	gl_Position = pc.clip * vec4(in_pos, 1);
}
