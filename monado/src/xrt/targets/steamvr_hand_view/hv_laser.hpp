// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Whether the laser is on the dashboard's own panels: with a flat game on Steam's theater screen (which is in the
 *         dashboard) the driver gives the buttons to SteamVR then, and to the game everywhere else.
 *
 * SteamVR says which panel the laser came on (VREvent_OverlayFocusChanged, which knows what's in front), but not that it
 * left one: a panel stays the "hover target" until another is. So it's on one while the controller also points at it.
 */
#pragma once

#include <openvr.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace hv {

//! A panel the buttons are for; not the game's screen (nor the pointer drawn on it) and not our own hands.
inline bool
isMenu(const std::string &key)
{
	const auto starts = [&](const char *p) { return key.rfind(p, 0) == 0; };
	return !key.empty() && !starts("valve.steam.desktopgame.") && !starts("psvr2.handview.");
}

//! The ray of a component (its -z) of a device: @p device its pose, @p part the component's in it.
inline vr::VROverlayIntersectionParams_t
rayOfPart(const vr::HmdMatrix34_t &device, const vr::HmdMatrix34_t &part)
{
	vr::VROverlayIntersectionParams_t ray = {};
	for (int r = 0; r < 3; r++) {
		ray.vSource.v[r] = device.m[r][3];
		for (int k = 0; k < 3; k++) {
			ray.vSource.v[r] += device.m[r][k] * part.m[k][3];
			ray.vDirection.v[r] -= device.m[r][k] * part.m[k][2];
		}
	}
	ray.eOrigin = vr::TrackingUniverseRawAndUncalibrated;
	return ray;
}

class LaserPanel
{
public:
	void
	event(const vr::VREvent_t &e, vr::IVROverlay *over)
	{
		if (e.eventType != vr::VREvent_OverlayFocusChanged || e.data.overlay.overlayHandle == m_panel) {
			return;
		}
		char key[vr::k_unVROverlayMaxKeyLength] = {};
		vr::EVROverlayError err = vr::VROverlayError_None;
		over->GetOverlayKey(e.data.overlay.overlayHandle, key, sizeof(key), &err);
		m_panel = e.data.overlay.overlayHandle;
		m_key = err == vr::VROverlayError_None ? key : "";
	}

	//! Once a pass; @p device has the laser.
	bool
	onMenus(bool dashboard, uint32_t device, vr::IVROverlay *over, vr::IVRSystem *sys, vr::IVRRenderModels *models)
	{
		bool on = false;
		vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
		if (dashboard && device < vr::k_unMaxTrackedDeviceCount && isMenu(m_key) && over->IsOverlayVisible(m_panel)) {
			sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseRawAndUncalibrated, 0, poses, device + 1);
			vr::VROverlayIntersectionResults_t hit;
			if (poses[device].bPoseIsValid) {
				const vr::VROverlayIntersectionParams_t ray =
				    rayOfPart(poses[device].mDeviceToAbsoluteTracking, tipOf(device, sys, models));
				on = over->ComputeOverlayIntersection(m_panel, &ray, &hit);
			}
		}
		if (on != m_on && m_lines < 400) {
			m_lines++;
			std::fprintf(stderr, "hand view: laser %s the dashboard's panels (%s)\n", on ? "on" : "off", m_key.c_str());
		}
		m_on = on;
		return on;
	}

private:
	//! Where the laser starts and points: the controller model's "tip".
	const vr::HmdMatrix34_t &
	tipOf(uint32_t device, vr::IVRSystem *sys, vr::IVRRenderModels *models)
	{
		if (device != m_device) {
			// The PS VR2 Sense's, should SteamVR not say (its model file: 37.4 degrees down).
			m_tip = {{{1, 0, 0, 0}, {0, 0.7944f, 0.6074f, -0.0252f}, {0, -0.6074f, 0.7944f, 0.0247f}}};
			char model[vr::k_unMaxPropertyStringSize] = {};
			sys->GetStringTrackedDeviceProperty(device, vr::Prop_RenderModelName_String, model, sizeof(model));
			vr::VRControllerState_t state = {};
			vr::RenderModel_ControllerMode_State_t mode = {};
			vr::RenderModel_ComponentState_t part = {};
			if (models != nullptr && model[0] != 0 && models->GetComponentState(model, "tip", &state, &mode, &part)) {
				m_tip = part.mTrackingToComponentLocal;
				m_device = device;
			}
		}
		return m_tip;
	}

	vr::VROverlayHandle_t m_panel = vr::k_ulOverlayHandleInvalid; //!< the one the laser came on last
	std::string m_key;
	uint32_t m_device = vr::k_unTrackedDeviceIndexInvalid;
	vr::HmdMatrix34_t m_tip = {};
	bool m_on = false;
	int m_lines = 0;
};

} // namespace hv
