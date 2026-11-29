// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for Mercury's hand crops with the camera model on a grid (hg_grid_warp.hpp).
 */
#include "catch_amalgamated.hpp"

#include "hg_grid_warp.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

using xrt::tracking::hand::mercury::grid_warp;

namespace {

constexpr int W = 640, H = 640, S = 224;

//! A crop of radius @p r looking @p yaw, @p pitch (rad) off a 120 degree pinhole view's middle, turned by @p roll.
struct Crop
{
	float r, yaw, pitch, roll;

	bool
	operator()(float x, float y, float *px, float *py) const
	{
		const float sx = -r + 2 * r * (x + 0.5f) / S, sy = r - 2 * r * (y + 0.5f) / S;
		const float k = 1 + sx * sx + sy * sy;
		float vx = 2 * sx / k, vy = 2 * sy / k, vz = (1 - sx * sx - sy * sy) / k;
		const float tx = vx * cosf(roll) - vy * sinf(roll), ty = vx * sinf(roll) + vy * cosf(roll);
		vx = tx, vy = ty;
		const float ay = vy * cosf(pitch) + vz * sinf(pitch), az = vz * cosf(pitch) - vy * sinf(pitch);
		const float bx = vx * cosf(yaw) + az * sinf(yaw), bz = az * cosf(yaw) - vx * sinf(yaw);
		if (bz <= 0.05f) {
			return false;
		}
		const float f = W / 2 / tanf(1.0472f);
		*px = W / 2 + f * bx / bz - 0.5f;
		*py = H / 2 - f * ay / bz - 0.5f;
		return true;
	}
};

std::vector<uint8_t>
picture()
{
	std::vector<uint8_t> img(W * H);
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			img[y * W + x] = (uint8_t)(128 + 60 * sinf(x * 0.2f) + 60 * cosf(y * 0.17f + x * 0.05f));
		}
	}
	return img;
}

std::vector<uint8_t>
cut(const std::vector<uint8_t> &img, const Crop &c, int step, int *calls = nullptr)
{
	std::vector<uint8_t> out(S * S, 0);
	int n = 0;
	grid_warp(img.data(), W, H, W, out.data(), S, S, step, [&](float x, float y, float *px, float *py) {
		n++;
		return c(x, y, px, py);
	});
	if (calls != nullptr) {
		*calls = n;
	}
	return out;
}

} // namespace

TEST_CASE("grid warp: as every pixel through the camera model, for hand crops")
{
	const std::vector<uint8_t> img = picture();
	// A hand 0.25 to 0.7 m away (crop radius), in the middle and toward the edges, turned.
	for (float r : {0.08f, 0.15f, 0.25f}) {
		for (float yaw : {0.0f, 0.4f, -0.6f}) {
			for (float roll : {0.0f, 0.8f, 2.6f}) {
				const Crop c{r, yaw, 0.3f, roll};
				// Step 1 asks for every pixel: the reference.
				const std::vector<uint8_t> every = cut(img, c, 1);
				int calls = 0;
				const std::vector<uint8_t> grid = cut(img, c, 4, &calls);
				CHECK(calls == 57 * 57);
				double sum = 0;
				int most = 0;
				for (int i = 0; i < S * S; i++) {
					if ((every[i] == 0) != (grid[i] == 0)) {
						continue; // the image's edge, see below
					}
					const int d = std::abs(every[i] - grid[i]);
					sum += d;
					most = std::max(most, d);
				}
				CAPTURE(r, yaw, roll);
				CHECK(sum / (S * S) < 0.6); // grey levels of 255, mean
				CHECK(most <= 8);
			}
		}
	}
}

TEST_CASE("grid warp: the interpolated places are within 0.15 pixels")
{
	for (float r : {0.08f, 0.15f, 0.25f}) {
		for (float yaw : {0.0f, 0.4f, -0.6f}) {
			const Crop c{r, yaw, 0.3f, 0.7f};
			float worst = 0;
			constexpr int k_step = 4; // what the landmark crop uses
			for (int y = 0; y + k_step < S; y += k_step) {
				for (int x = 0; x + k_step < S; x += k_step) {
					float p[5][2];
					const float h = k_step / 2.0f, e = (float)k_step;
					if (!c((float)x, (float)y, &p[0][0], &p[0][1]) || !c(x + e, (float)y, &p[1][0], &p[1][1]) ||
					    !c((float)x, y + e, &p[2][0], &p[2][1]) || !c(x + e, y + e, &p[3][0], &p[3][1]) ||
					    !c(x + h, y + h, &p[4][0], &p[4][1])) {
						continue;
					}
					if (p[4][0] < 0 || p[4][1] < 0 || p[4][0] > W - 1 || p[4][1] > H - 1) {
						continue; // not in the image
					}
					for (int k = 0; k < 2; k++) {
						worst = std::max(worst, fabsf((p[0][k] + p[1][k] + p[2][k] + p[3][k]) / 4 - p[4][k]));
					}
				}
			}
			CAPTURE(r, yaw, worst);
			CHECK(worst < 0.15f);
		}
	}
}

TEST_CASE("grid warp: pixels outside the image stay 0, cells behind the camera are asked pixel by pixel")
{
	const std::vector<uint8_t> img(W * H, 200);
	// Half the crop past the image's edge.
	const Crop edge{0.25f, 1.0f, 0.0f, 0.0f};
	const std::vector<uint8_t> every = cut(img, edge, 1), grid = cut(img, edge, 8);
	int black = 0, differ = 0;
	for (int i = 0; i < S * S; i++) {
		black += every[i] == 0 ? 1 : 0;
		differ += (every[i] == 0) != (grid[i] == 0) ? 1 : 0;
	}
	CHECK(black > 1000);
	CHECK(differ < S * 2); // the edge's line may move by a pixel, not more
	// A crop that reaches behind the camera: nothing is made up there.
	const Crop behind{0.6f, 1.3f, 0.0f, 0.0f};
	const std::vector<uint8_t> e2 = cut(img, behind, 1), g2 = cut(img, behind, 8);
	differ = 0;
	for (int i = 0; i < S * S; i++) {
		differ += (e2[i] == 0) != (g2[i] == 0) ? 1 : 0;
	}
	CHECK(differ < S * 2);
}

TEST_CASE("grid warp: a size that isn't a multiple of the step, and a padded output")
{
	const std::vector<uint8_t> img = picture();
	std::vector<uint8_t> out(50 * 40, 77);
	grid_warp(img.data(), W, H, W, out.data(), 50, 37, 8, [](float x, float y, float *px, float *py) {
		*px = 100 + x, *py = 50 + y;
		return true;
	});
	for (int y = 0; y < 40; y++) {
		for (int x = 0; x < 50; x++) {
			CHECK(out[y * 50 + x] == (x < 37 && y < 37 ? img[(50 + y) * W + 100 + x] : 77));
		}
	}
}
