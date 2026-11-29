// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: cutting a crop out of a camera image, with the camera model only on a grid (no OpenCV:
 *         testable).
 * @ingroup tracking
 */
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace xrt::tracking::hand::mercury {

/*!
 * Fills a @p size x @p size crop: @p project (x, y, &px, &py) gives where crop pixel (x, y) is in the image (pixel
 * centres at whole numbers), false where it isn't in front of the camera. It's only asked every @p step pixels, and the
 * places between are interpolated: the mapping is smooth, for a 224 pixel hand crop every 4 pixels it is at most 0.12
 * pixels (the largest crop, at the edge of a 120 degree view), and the camera model was most of what a crop cost. Cells with a corner that can't be projected ask for
 * every pixel. Pixels outside the image stay 0; the others are interpolated between their four neighbours.
 */
template <typename Project>
void
grid_warp(const uint8_t *image,
          int width,
          int height,
          size_t stride,
          uint8_t *out,
          size_t out_stride,
          int size,
          int step,
          Project &&project)
{
	struct Node
	{
		float x, y;
		bool ok;
	};
	const auto sample = [&](float px, float py, uint8_t &pixel) {
		const int ix = (int)floorf(px), iy = (int)floorf(py);
		if (ix < 0 || iy < 0 || ix + 1 >= width || iy + 1 >= height) {
			return;
		}
		const float fx = px - ix, fy = py - iy;
		const uint8_t *r0 = image + (size_t)iy * stride + ix;
		const uint8_t *r1 = r0 + stride;
		const float top = r0[0] + (r0[1] - r0[0]) * fx, bot = r1[0] + (r1[1] - r1[0]) * fx;
		pixel = (uint8_t)(top + (bot - top) * fy + 0.5f);
	};
	const int cells = (size + step - 1) / step;
	const int row = cells + 1;
	std::vector<Node> nodes((size_t)row * row);
	for (int j = 0; j < row; j++) {
		for (int i = 0; i < row; i++) {
			Node &n = nodes[(size_t)j * row + i];
			n.ok = project((float)(i * step), (float)(j * step), &n.x, &n.y);
		}
	}
	for (int j = 0; j < cells; j++) {
		for (int i = 0; i < cells; i++) {
			const Node &a = nodes[(size_t)j * row + i], &b = nodes[(size_t)j * row + i + 1];
			const Node &c = nodes[(size_t)(j + 1) * row + i], &d = nodes[(size_t)(j + 1) * row + i + 1];
			const int x_end = (i + 1) * step < size ? step : size - i * step;
			const int y_end = (j + 1) * step < size ? step : size - j * step;
			const bool whole = a.ok && b.ok && c.ok && d.ok;
			for (int v = 0; v < y_end; v++) {
				uint8_t *line = out + (size_t)(j * step + v) * out_stride + i * step;
				const float t = (float)v / step;
				const float lx = a.x + (c.x - a.x) * t, rx = b.x + (d.x - b.x) * t;
				const float ly = a.y + (c.y - a.y) * t, ry = b.y + (d.y - b.y) * t;
				const float sx = (rx - lx) / step, sy = (ry - ly) / step;
				for (int u = 0; u < x_end; u++) {
					if (whole) {
						sample(lx + sx * u, ly + sy * u, line[u]);
						continue;
					}
					float px, py;
					if (project((float)(i * step + u), (float)(j * step + v), &px, &py)) {
						sample(px, py, line[u]);
					}
				}
			}
		}
	}
}

} // namespace xrt::tracking::hand::mercury
