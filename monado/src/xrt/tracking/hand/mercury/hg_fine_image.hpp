// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Mercury hand tracking: the camera's own picture beside the view made from it (no models, no OpenCV: testable).
 * @ingroup tracking
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace xrt::tracking::hand::mercury {

/*!
 * The view Mercury gets can have less detail than the camera's picture it's made from (PS VR2: 185 of 382 pixels per
 * radian in the middle), so a hand at arm's length reached MediaPipe's model enlarged from half the pixels there were.
 * A frame can carry the camera's picture after the view's rows, and the 256 byte tone curve the view was made with.
 */
struct FineImage
{
	const uint8_t *data = nullptr;
	const uint8_t *tones = nullptr;
	int width = 0, height = 0;
};

//! The camera's picture in a frame of @p size bytes with @p stride * @p rows of view in front; empty if it carries none.
inline FineImage
fine_in_frame(const uint8_t *data, size_t size, size_t stride, size_t rows, int width, int height)
{
	FineImage f;
	if (data == nullptr || width <= 0 || height <= 0) {
		return f;
	}
	const size_t at = stride * rows, pixels = (size_t)width * (size_t)height;
	if (size < at + pixels + 256) {
		return f;
	}
	f.data = data + at;
	f.tones = f.data + pixels;
	f.width = width;
	f.height = height;
	return f;
}

/*!
 * Which picture one camera's crop of a hand is cut from: the camera's own while the crop isn't shrunk much from it. A hand
 * up close has detail enough in the view, and skipping the camera's pixels would only add noise.
 */
class FineChoice
{
public:
	static constexpr float kUpTo = 1.6f, kBackAt = 1.3f;

	//! @p pixels the camera's pixels per crop pixel.
	bool
	use(float pixels)
	{
		m_fine = m_fine ? pixels <= kUpTo : pixels <= kBackAt;
		return m_fine;
	}

private:
	bool m_fine = false;
};

} // namespace xrt::tracking::hand::mercury
