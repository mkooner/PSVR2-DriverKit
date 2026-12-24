// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: driver direct mode isn't there. The class with what the backend and the headset use of it, never made:
 *         direct_mode_wanted (ovrn_settings.hpp) is false on Windows and says so in the log.
 *
 * On Linux SteamVR's images reach Monado's compositor as dma-bufs with Vulkan timeline semaphores; on Windows they are
 * D3D11 shared textures, which needs an implementation of its own (windows/steamvr-plugin.md). SteamVR shows the picture.
 * @ingroup st_ovrn
 */
#pragma once

// Included by ovrn_direct_mode.hpp, after what both systems share.

class OvrnDirectMode : public vr::IVRDriverDirectModeComponent
{
public:
	struct Output
	{
		struct xrt_compositor_native *xcn = NULL;
		struct xrt_device *head = NULL;
		struct xrt_fov fov[2] = {};
		struct xrt_pose eye_in_head[2] = {XRT_POSE_IDENTITY, XRT_POSE_IDENTITY};
	};

	std::function<struct xrt_pose(const struct xrt_pose &)> world_to_device;
	std::function<void(int64_t display_ns)> on_frame_start;
	struct xrt_device *check_head = NULL;
	bool gpu_sync = true;
	bool copy_mode = true;
	bool learn_lead = true;
	bool hold = true;
	int max_layers = 8;
	int64_t vsync_lead_ns = 12000000;
	double capture_after_s = 0.0;
	ovrn::DirectRoom room;

	void
	setOutput(const Output &)
	{}

	void
	start(float, const char *)
	{}

	void
	stop()
	{}

	void
	setEyes(const struct xrt_pose[2])
	{}

	//! 0: no frame, so the headset's usual pose goes to SteamVR.
	int64_t
	displayTarget() const
	{
		return 0;
	}

	void
	logSubmittedPose(int64_t, const vr::DriverPose_t &)
	{}
};
