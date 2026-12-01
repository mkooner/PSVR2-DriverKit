// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-hand-make > hv_hand_mesh.inc: to be run again when hv_hand_make.hpp or the rest hand changes.
 */

#include "hv_hand_make.hpp"

#include <cstdio>

int
main()
{
	const hv::Mesh m = hv::make::hand();
	const hv::make::Solid s;
	if (m.vertices.size() > 65535) {
		return 1;
	}
	std::printf("// Copyright 2026, Mehrab Kooner\n// SPDX-License-Identifier: BSL-1.0\n"
	            "// Made by psvr2-hand-make (hv_hand_make.hpp). Not to be edited.\n"
	            "// Position in 10 um, normal in 1/32767, bones, weights, openness in 1/255.\n");
	std::printf("static const int16_t kHandVertices[][15] = {\n");
	for (const hv::Vertex &v : m.vertices) {
		std::printf("{");
		for (float x : v.pos) std::printf("%ld,", std::lround(x * 1e5f));
		for (float x : v.normal) std::printf("%ld,", std::lround(x * 32767));
		for (int x : v.bone) std::printf("%d,", x);
		for (int x : v.weight) std::printf("%d,", x);
		std::printf("%ld},\n", std::lround(v.open * 255));
	}
	std::printf("};\nstatic const uint16_t kHandIndices[] = {\n");
	for (size_t i = 0; i < m.indices.size(); i++) {
		std::printf("%u,%s", m.indices[i], i % 24 == 23 ? "\n" : "");
	}
	std::printf("};\n// A finger's joints (thumb first), metres, and the radius there.\nstatic const float kHandJoints[20][4] = {\n");
	for (int f = 0; f < 5; f++) {
		for (int i = 0; i < 4; i++) {
			const hv::V p = s.joint(f, i);
			std::printf("{%.6ff, %.6ff, %.6ff, %.6ff},\n", p.x, p.y, p.z, s.radius[f][i]);
		}
	}
	std::printf("};\n// The nail's side of each fingertip.\nstatic const float kHandUp[5][4] = {\n");
	for (const hv::V &u : s.up) {
		std::printf("{%.6ff, %.6ff, %.6ff, 0},\n", u.x, u.y, u.z);
	}
	std::printf("};\n");
	std::fprintf(stderr, "%zu vertices, %zu triangles\n", m.vertices.size(), m.indices.size() / 3);
	return 0;
}
