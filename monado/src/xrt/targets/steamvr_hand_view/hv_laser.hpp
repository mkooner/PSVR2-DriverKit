// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Whether the laser is on the dashboard's own panels: with a flat game on Steam's theater screen (which is in the
 *         dashboard) the driver gives the buttons to SteamVR then, and to the game everywhere else.
 *
 * SteamVR says which panel the laser came on (VREvent_OverlayFocusChanged, which knows what's in front), but not that it
 * left one for no other. So we look along the controller too, but only to tell that it left: SteamVR's word that it came on
 * a panel counts at once, and a single look that misses doesn't end it (2026-12-21: it did, and of 3 s on the dashboard's bar
 * SteamVR had the buttons for a tenth of a second).
 */
#pragma once

#include <openvr.h>

#include <cctype>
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

//! On the panels or not, from what's known each pass. Plain logic, tested on its own.
class OnMenus
{
public:
	static constexpr int64_t kMs = 1000000;
	static constexpr int64_t kLeftNs = 500 * kMs;     //!< not seen on the panel for this long: it left
	static constexpr int64_t kUnseenNs = 3000 * kMs;  //!< a panel we never see it on: SteamVR's word alone, for this long
	static constexpr int64_t kGameNs = 150 * kMs;     //!< seen on the game's screen instead for this long

	//! SteamVR: the laser came on a panel, the dashboard's (@p menu) or another.
	void
	cameOn(int64_t now, bool menu)
	{
		m_on = menu;
		m_since = now;
		m_seen = 0;
		m_game = 0;
	}

	//! Once a pass: whether the controller points at that panel, and at the game's screen.
	bool
	update(int64_t now, bool there, bool panel, bool game)
	{
		if (!there) {
			m_on = false; // the panel or the dashboard is gone
		}
		if (!m_on) {
			return false;
		}
		m_seen = panel ? now : m_seen;
		m_game = !game || panel ? 0 : m_game != 0 ? m_game : now;
		if ((m_seen != 0 && now - m_seen > kLeftNs) || (m_seen == 0 && now - m_since > kUnseenNs) ||
		    (m_game != 0 && now - m_game > kGameNs)) {
			m_on = false;
		}
		// (Back on the same panel SteamVR says nothing: seeing it there is enough.)
		return m_on;
	}

	//! It was on this panel and left; seen on it again.
	void
	back(int64_t now)
	{
		m_on = true;
		m_since = m_seen = now;
		m_game = 0;
	}

	bool
	on() const
	{
		return m_on;
	}

private:
	bool m_on = false;
	int64_t m_since = 0, m_seen = 0, m_game = 0;
};

class LaserPanel
{
public:
	void
	event(const vr::VREvent_t &e, vr::IVROverlay *over, int64_t now)
	{
		if (e.eventType != vr::VREvent_OverlayFocusChanged) {
			return;
		}
		if (e.data.overlay.overlayHandle != m_panel) {
			char key[vr::k_unVROverlayMaxKeyLength] = {};
			vr::EVROverlayError err = vr::VROverlayError_None;
			over->GetOverlayKey(e.data.overlay.overlayHandle, key, sizeof(key), &err);
			m_panel = e.data.overlay.overlayHandle;
			m_key = err == vr::VROverlayError_None ? key : "";
			if (m_key.rfind("valve.steam.desktopgame.", 0) == 0 && isdigit((unsigned char)m_key.back())) {
				m_screen = m_panel;
			}
		}
		m_state.cameOn(now, isMenu(m_key));
	}

	//! Once a pass; @p device has the laser.
	bool
	onMenus(int64_t now, bool dashboard, uint32_t device, vr::IVROverlay *over, vr::IVRSystem *sys,
	        vr::IVRRenderModels *models)
	{
		const bool there = dashboard && isMenu(m_key) && over->IsOverlayVisible(m_panel);
		bool panel = false, game = false;
		vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
		if (there && device < vr::k_unMaxTrackedDeviceCount) {
			sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseRawAndUncalibrated, 0, poses, device + 1);
			if (poses[device].bPoseIsValid) {
				const vr::VROverlayIntersectionParams_t ray =
				    rayOfPart(poses[device].mDeviceToAbsoluteTracking, tipOf(device, sys, models));
				vr::VROverlayIntersectionResults_t hit;
				panel = over->ComputeOverlayIntersection(m_panel, &ray, &hit);
				game = m_screen != vr::k_ulOverlayHandleInvalid &&
				       over->ComputeOverlayIntersection(m_screen, &ray, &hit);
			}
		}
		bool on = m_state.update(now, there, panel, game);
		if (!on && there && panel) {
			m_state.back(now);
			on = true;
		}
		if (on != m_told && m_lines < 400) {
			m_lines++;
			std::fprintf(stderr, "hand view: %.2f s laser %s the dashboard's panels (%s%s)\n", (double)now / 1e9,
			             on ? "on" : "off", m_key.c_str(), panel ? ", seen there" : game ? ", seen on the game" : "");
		}
		m_told = on;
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
	vr::VROverlayHandle_t m_screen = vr::k_ulOverlayHandleInvalid; //!< the game's
	OnMenus m_state;
	bool m_told = false;
	int m_lines = 0;
};

} // namespace hv
