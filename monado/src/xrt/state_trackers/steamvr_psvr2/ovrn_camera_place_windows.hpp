// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: where the passthrough cameras sit in the headset, for SteamVR's camera picture.
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_backend.hpp"

#include <cmath>

namespace ovrn {

/*!
 * psvr2_bottom_cameras_in_head() has the cameras' directions and their distance to each other right, but takes the head
 * origin to be midway between them. They are at the front of the visor, so SteamVR got them about 11 cm too far back.
 *
 * Down and forward as the controller tracking has them (psvr2_constellation_tracking.c, fitted on Linux 2026-11-19 from
 * controllers resting on a desk: camera 0 at -2.9 -1.6 -11.3 cm). A Windows recording it wasn't fitted from
 * (2026-12-24, 16:28) gives 10.7 to 12.4 cm forward and a little less down, 0.3 to 1.4 cm. Sideways it gives camera 0
 * 3.1 to 4.2 cm left, so the middle between the cameras stays on the head's own middle (half their distance is 3.95 cm),
 * about 1 cm from where the controller tracking has it. PSVR2_CAM_RIG_OFFSET is the controllers' alone.
 *
 * It doesn't make near things fit in Room View: SteamVR draws the picture at one distance (user's test, 2026-12-24).
 */
constexpr Vec3 kCamerasFromHead{0.0, -0.016, -0.113};

/*!
 * Moves both cameras to their place in the headset, if they are given as described: the head origin midway between them.
 * Otherwise (the controller tracker's poses, asked for or because the calibration has no camera relation) they stay as they
 * are. True if moved.
 */
inline bool
place_cameras_in_head(Pose cams[2])
{
	const Vec3 &a = cams[0].position, &b = cams[1].position;
	const double x = (a.x + b.x) / 2, y = (a.y + b.y) / 2, z = (a.z + b.z) / 2;
	if (std::sqrt(x * x + y * y + z * z) > 0.002) {
		return false;
	}
	for (int c = 0; c < 2; c++) {
		cams[c].position.x += kCamerasFromHead.x;
		cams[c].position.y += kCamerasFromHead.y;
		cams[c].position.z += kCamerasFromHead.z;
	}
	return true;
}

} // namespace ovrn
