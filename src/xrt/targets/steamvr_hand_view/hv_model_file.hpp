// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A controller's model as SteamVR has them (a folder with OBJ, MTL and JSON), read from the player's own install.
 *         At rest: buttons and sticks don't move.
 */
#pragma once

#include "hv_math.hpp"

#include <cjson/cJSON.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace hv {

struct ModelVertex
{
	float pos[3], normal[3], uv[2];
};

struct ModelMesh
{
	std::vector<ModelVertex> vertices;
	std::vector<uint32_t> indices;
	std::string texture; //!< its color picture's path
	V lo, hi;            //!< its box
};

inline std::string
fileText(const std::string &path)
{
	std::ifstream f(path, std::ios::binary);
	std::stringstream s;
	s << f.rdbuf();
	return s.str();
}

//! The color picture an MTL names; empty: none. Only a name in the model's own folder.
inline std::string
mtlTexture(const std::string &text)
{
	std::stringstream in(text);
	for (std::string line; std::getline(in, line);) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
			line.pop_back();
		}
		const size_t at = line.find_first_not_of(" \t");
		if (at != std::string::npos && line.compare(at, 7, "map_Kd ") == 0) {
			const std::string name = line.substr(at + 7);
			return name.find('/') == std::string::npos ? name : "";
		}
	}
	return "";
}

//! Adds an OBJ's faces; false: not one we understand (nothing is added then). @p mtl: the MTL it names.
inline bool
addObj(const std::string &text, ModelMesh &mesh, std::string &mtl)
{
	std::vector<V> pos, normal;
	std::vector<std::pair<float, float>> uv;
	std::map<std::tuple<int, int, int>, uint32_t> seen;
	ModelMesh out;
	const char *p = text.c_str();
	const auto numbers = [](const char *s, float *f, int n) {
		for (int i = 0; i < n; i++) {
			char *end = nullptr;
			f[i] = std::strtof(s, &end);
			if (end == s || !std::isfinite(f[i])) {
				return false;
			}
			s = end;
		}
		return true;
	};
	while (*p != 0) {
		const char *eol = std::strchr(p, '\n');
		const std::string line = eol != nullptr ? std::string(p, eol) : std::string(p);
		p = eol != nullptr ? eol + 1 : p + line.size();
		float f[3];
		if (line.compare(0, 2, "v ") == 0) {
			if (!numbers(line.c_str() + 2, f, 3)) {
				return false;
			}
			pos.push_back({f[0], f[1], f[2]});
		} else if (line.compare(0, 3, "vn ") == 0) {
			if (!numbers(line.c_str() + 3, f, 3)) {
				return false;
			}
			normal.push_back({f[0], f[1], f[2]});
		} else if (line.compare(0, 3, "vt ") == 0) {
			if (!numbers(line.c_str() + 3, f, 2)) {
				return false;
			}
			uv.push_back({f[0], 1 - f[1]}); // a picture's first row is its top
		} else if (line.compare(0, 7, "mtllib ") == 0) {
			mtl = line.substr(7, line.find_last_not_of(" \t\r") - 6);
		} else if (line.compare(0, 2, "f ") == 0) {
			std::vector<uint32_t> face;
			const char *s = line.c_str() + 2;
			while (true) {
				while (*s == ' ' || *s == '\t' || *s == '\r') {
					s++;
				}
				if (*s == 0) {
					break;
				}
				// position[/[uv][/normal]], counted from 1, or from the last one back
				int at[3] = {-1, -1, -1};
				const size_t size[3] = {pos.size(), uv.size(), normal.size()};
				for (int k = 0; k < 3; k++) {
					char *end = nullptr;
					const long n = std::strtol(s, &end, 10);
					if (end != s) {
						const long i = n > 0 ? n - 1 : (long)size[k] + n;
						if (n == 0 || i < 0 || i >= (long)size[k]) {
							return false;
						}
						at[k] = (int)i;
						s = end;
					}
					if (*s != '/') {
						break;
					}
					s++;
				}
				if (at[0] < 0 || (*s != 0 && *s != ' ' && *s != '\t' && *s != '\r')) {
					return false;
				}
				const auto key = std::make_tuple(at[0], at[1], at[2]);
				const auto found = seen.find(key);
				if (found != seen.end()) {
					face.push_back(found->second);
					continue;
				}
				const V a = pos[at[0]], n = at[2] >= 0 ? normal[at[2]] : V{0, 1, 0};
				ModelVertex v = {{a.x, a.y, a.z}, {n.x, n.y, n.z}, {0, 0}};
				if (at[1] >= 0) {
					v.uv[0] = uv[at[1]].first, v.uv[1] = uv[at[1]].second;
				}
				face.push_back((uint32_t)out.vertices.size());
				seen[key] = face.back();
				out.vertices.push_back(v);
			}
			if (face.size() < 3) {
				return false;
			}
			for (size_t i = 2; i < face.size(); i++) {
				out.indices.insert(out.indices.end(), {face[0], face[i - 1], face[i]});
			}
		}
	}
	if (out.indices.empty()) {
		return false;
	}
	const uint32_t first = (uint32_t)mesh.vertices.size();
	for (const ModelVertex &v : out.vertices) {
		const V a = {v.pos[0], v.pos[1], v.pos[2]};
		if (mesh.vertices.empty()) {
			mesh.lo = mesh.hi = a;
		}
		mesh.lo = {std::min(mesh.lo.x, a.x), std::min(mesh.lo.y, a.y), std::min(mesh.lo.z, a.z)};
		mesh.hi = {std::max(mesh.hi.x, a.x), std::max(mesh.hi.y, a.y), std::max(mesh.hi.z, a.z)};
		mesh.vertices.push_back(v);
	}
	for (uint32_t i : out.indices) {
		mesh.indices.push_back(first + i);
	}
	return true;
}

//! The OBJ files of a model's JSON that are shown at rest, by name.
inline std::vector<std::string>
modelParts(const std::string &json)
{
	std::vector<std::string> out;
	cJSON *root = cJSON_Parse(json.c_str());
	const cJSON *c = nullptr;
	cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(root, "components"))
	{
		const cJSON *name = cJSON_GetObjectItemCaseSensitive(c, "filename");
		const cJSON *shown =
		    cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(c, "visibility"), "default");
		if (cJSON_IsString(name) && std::strchr(name->valuestring, '/') == nullptr && !cJSON_IsFalse(shown)) {
			out.push_back(name->valuestring);
		}
	}
	cJSON_Delete(root);
	return out;
}

//! SteamVR's model in @p dir, named as that folder.
inline bool
loadModel(const std::string &dir, ModelMesh &out)
{
	const std::string name = dir.substr(dir.find_last_of('/') + 1);
	out = {};
	for (const std::string &part : modelParts(fileText(dir + "/" + name + ".json"))) {
		std::string mtl;
		// A part that isn't there or isn't understood is left out, not the controller.
		if (addObj(fileText(dir + "/" + part), out, mtl) && out.texture.empty() &&
		    mtl.find('/') == std::string::npos) {
			const std::string picture = mtlTexture(fileText(dir + "/" + mtl));
			out.texture = picture.empty() ? "" : dir + "/" + picture;
		}
	}
	return !out.indices.empty();
}

//! Where a Steam library is, from libraryfolders.vdf's "path" lines.
inline std::vector<std::string>
steamLibraries(const std::string &vdf)
{
	std::vector<std::string> out;
	std::stringstream in(vdf);
	for (std::string line; std::getline(in, line);) {
		const size_t key = line.find("\"path\"");
		const size_t a = key == std::string::npos ? key : line.find('"', key + 6);
		const size_t b = a == std::string::npos ? a : line.find('"', a + 1);
		if (b != std::string::npos) {
			out.push_back(line.substr(a + 1, b - a - 1));
		}
	}
	return out;
}

/*!
 * The folders a hand's model is looked for in, first the best: Sony's (the copy build-driver.sh made in the driver's
 * resources, then the PlayStation VR2 App's own), else SteamVR's Touch controller, as in our SteamVR driver.
 */
inline std::vector<std::string>
modelFolders(bool left, const std::string &driver_resources, const std::vector<std::string> &libraries)
{
	const std::string side = left ? "left" : "right";
	const std::string sony = "/rendermodels/playstation_vr2_sense_" + side;
	std::vector<std::string> out = {driver_resources + sony};
	for (const std::string &l : libraries) {
		out.push_back(l + "/steamapps/common/PlayStation VR2 App/SteamVR_Plug-In/resources" + sony);
	}
	for (const std::string &l : libraries) {
		out.push_back(l + "/steamapps/common/SteamVR/resources/rendermodels/oculus_cv1_controller_" + side);
	}
	return out;
}

} // namespace hv
