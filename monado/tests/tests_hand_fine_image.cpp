// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for hand crops cut from the camera's own picture (hg_fine_image.hpp, hg_grid_warp.hpp).
 */
#include "catch_amalgamated.hpp"

#include "tracking/t_camera_models.h"

#include "hg_fine_image.hpp"
#include "hg_grid_warp.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace xrt::tracking::hand::mercury;

namespace {

constexpr int CAM = 1016, VIEW = 640, CROP = 224;
constexpr float kPi = 3.14159265f;

//! A fisheye as wide as the PS VR2's.
t_camera_model_params
fisheye()
{
	t_camera_model_params p = {};
	p.model = T_DISTORTION_FISHEYE_KB4;
	p.fx = p.fy = 382;
	p.cx = 508.6f, p.cy = 507.0f;
	p.fisheye.k1 = 0.01f, p.fisheye.k2 = -0.004f;
	return p;
}

//! The camera's picture of a soft spot in direction (@p x, @p y, 1), dark elsewhere.
std::vector<uint8_t>
camera_picture(const t_camera_model_params &cam, float x, float y)
{
	float sx = 0, sy = 0;
	REQUIRE(t_camera_models_project(&cam, x, y, 1, &sx, &sy));
	std::vector<uint8_t> img(CAM * CAM);
	for (int v = 0; v < CAM; v++) {
		for (int u = 0; u < CAM; u++) {
			const float d = ((u - sx) * (u - sx) + (v - sy) * (v - sy)) / (2 * 4.0f * 4.0f);
			img[v * CAM + u] = (uint8_t)(10 + 220 * expf(-d));
		}
	}
	return img;
}

//! The 120 degree view, as the PS VR2 driver makes it (build_unwarp and decode_and_push).
std::vector<uint8_t>
view_of(const std::vector<uint8_t> &img, const t_camera_model_params &cam, float f)
{
	std::vector<uint8_t> out(VIEW * VIEW);
	for (int y = 0; y < VIEW; y++) {
		for (int x = 0; x < VIEW; x++) {
			float sx, sy;
			if (!t_camera_models_project(&cam, (x - VIEW / 2.0f) / f, (y - VIEW / 2.0f) / f, 1, &sx, &sy) || sx < 0 ||
			    sy < 0 || sx >= CAM - 1 || sy >= CAM - 1) {
				continue;
			}
			const int x0 = (int)sx, y0 = (int)sy;
			const float fx = sx - x0, fy = sy - y0;
			const uint8_t *p = &img[(size_t)y0 * CAM + x0];
			const float a = p[0] + (p[1] - p[0]) * fx, b = p[CAM] + (p[CAM + 1] - p[CAM]) * fx;
			out[y * VIEW + x] = (uint8_t)(a + (b - a) * fy + 0.5f);
		}
	}
	return out;
}

struct Spot
{
	float x, y;
};

//! Where the spot is in a crop around (@p yaw, @p pitch), cut with @p project.
template <typename Project>
Spot
spot_in_crop(const std::vector<uint8_t> &img, int w, int h, float r, float yaw, float pitch, Project &&project)
{
	std::vector<uint8_t> out(CROP * CROP, 0);
	grid_warp(img.data(), w, h, w, out.data(), CROP, CROP, 4, [&](float x, float y, float *px, float *py) {
		const float sx = -r + 2 * r * (x + 0.5f) / CROP, sy = -r + 2 * r * (y + 0.5f) / CROP;
		const float k = 1 + sx * sx + sy * sy;
		const float vx = 2 * sx / k, vy = 2 * sy / k, vz = (1 - sx * sx - sy * sy) / k;
		const float ay = vy * cosf(pitch) + vz * sinf(pitch), az = vz * cosf(pitch) - vy * sinf(pitch);
		return project(vx * cosf(yaw) + az * sinf(yaw), ay, az * cosf(yaw) - vx * sinf(yaw), px, py);
	});
	double s = 0, mx = 0, my = 0;
	for (int y = 0; y < CROP; y++) {
		for (int x = 0; x < CROP; x++) {
			const double g = std::max(0, out[y * CROP + x] - 40);
			s += g, mx += g * x, my += g * y;
		}
	}
	REQUIRE(s > 1000);
	return {(float)(mx / s), (float)(my / s)};
}

} // namespace

TEST_CASE("fine image: a point is in the same place in a crop of the camera's picture and in one of the view")
{
	const t_camera_model_params cam = fisheye();
	const float f = (VIEW / 2.0f) / tanf(60 * kPi / 180);
	t_camera_model_params pin = {};
	pin.model = T_DISTORTION_OPENCV_RADTAN_8;
	pin.fx = pin.fy = f;
	pin.cx = pin.cy = VIEW / 2.0f;
	for (float yaw : {0.0f, 0.35f, -0.6f}) {
		for (float pitch : {0.0f, 0.4f}) {
			// The spot a little beside the crop's middle.
			const float dx = 0.03f, dy = -0.02f;
			const float ay = dy * cosf(pitch) + sinf(pitch), az = cosf(pitch) - dy * sinf(pitch);
			const float x = dx * cosf(yaw) + az * sinf(yaw), z = az * cosf(yaw) - dx * sinf(yaw);
			const std::vector<uint8_t> own = camera_picture(cam, x / z, ay / z);
			const std::vector<uint8_t> view = view_of(own, cam, f);
			const float r = 0.15f;
			const auto with = [](const t_camera_model_params &m) {
				return [&m](float a, float b, float c, float *px, float *py) {
					return c > 0.2f && t_camera_models_project(&m, a, b, c, px, py);
				};
			};
			const Spot fine = spot_in_crop(own, CAM, CAM, r, yaw, pitch, with(cam));
			const Spot coarse = spot_in_crop(view, VIEW, VIEW, r, yaw, pitch, with(pin));
			CAPTURE(yaw, pitch, fine.x, fine.y, coarse.x, coarse.y);
			CHECK(fabsf(fine.x - coarse.x) < 0.5f); // crop pixels, of 224
			CHECK(fabsf(fine.y - coarse.y) < 0.5f);
			// And that's where it is: 2 * atan(s) is the angle off the crop's middle.
			const float sx = dx / (1 + sqrtf(1 + dx * dx + dy * dy)), sy = dy / (1 + sqrtf(1 + dx * dx + dy * dy));
			CHECK(fabsf(fine.x - ((sx + r) / (2 * r) * CROP - 0.5f)) < 0.6f);
			CHECK(fabsf(fine.y - ((sy + r) / (2 * r) * CROP - 0.5f)) < 0.6f);
		}
	}
}

TEST_CASE("fine image: only from a frame big enough to carry it, and its tones after it")
{
	std::vector<uint8_t> frame(640 * 640 + 1016 * 1016 + 256);
	frame[640 * 640] = 7;
	frame[640 * 640 + 1016 * 1016] = 9;
	const FineImage f = fine_in_frame(frame.data(), frame.size(), 640, 640, 1016, 1016);
	REQUIRE(f.data != nullptr);
	CHECK(f.data[0] == 7);
	CHECK(f.tones[0] == 9);
	CHECK(f.width == 1016);
	CHECK(fine_in_frame(frame.data(), frame.size() - 1, 640, 640, 1016, 1016).data == nullptr);
	CHECK(fine_in_frame(frame.data(), 640 * 640, 640, 640, 1016, 1016).data == nullptr);
	CHECK(fine_in_frame(frame.data(), frame.size(), 640, 640, 0, 0).data == nullptr);
	CHECK(fine_in_frame(nullptr, frame.size(), 640, 640, 1016, 1016).data == nullptr);
}

TEST_CASE("fine image: for a hand the crop isn't shrunk for, without going back and forth at the limit")
{
	FineChoice c;
	CHECK_FALSE(c.use(1.5f)); // up close
	CHECK(c.use(1.0f));
	CHECK(c.use(1.5f));
	CHECK_FALSE(c.use(1.7f));
	CHECK_FALSE(c.use(1.5f));
	CHECK(c.use(1.3f));
}
