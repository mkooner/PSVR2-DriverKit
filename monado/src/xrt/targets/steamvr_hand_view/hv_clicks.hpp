// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  For the log: what SteamVR has under the laser from a pinch until after its click. Only asks, and only then.
 */
#pragma once

#include "hv_rest.hpp"

#include "ovrn_hand_share.hpp"

#include <openvr.h>

#include <cstdio>
#include <string>
#include <vector>

namespace hv {

class ClickLog
{
public:
	//! SteamVR's panels can't be listed: the ones known by name, and any an event names.
	void
	event(const vr::VREvent_t &e, vr::IVROverlay *over)
	{
		switch (e.eventType) {
		case vr::VREvent_OverlayShown:
		case vr::VREvent_OverlayCreated:
		case vr::VREvent_OverlayFocusChanged: {
			char key[vr::k_unVROverlayMaxKeyLength] = {};
			vr::EVROverlayError err = vr::VROverlayError_None;
			over->GetOverlayKey(e.data.overlay.overlayHandle, key, sizeof(key), &err);
			if (err == vr::VROverlayError_None && key[0] != 0) {
				know(key, e.data.overlay.overlayHandle);
			}
			break;
		}
		default: break;
		}
	}

	//! Once a pass: whether the hand with the laser has it on Steam's side menu.
	void
	menu(int64_t now, bool dashboard, uint32_t laser, const ovrn::share::Hand &left, const ovrn::share::Hand &right,
	     vr::IVROverlay *over, vr::IVRSystem *sys)
	{
		const vr::ETrackedControllerRole role =
		    laser != ovrn::share::kNoDevice ? sys->GetControllerRoleForTrackedDeviceIndex(laser)
		                                    : vr::TrackedControllerRole_Invalid;
		for (int h = 0; h < 2; h++) {
			const ovrn::share::Hand &s = h == 0 ? left : right;
			bool on = false;
			vr::VROverlayIntersectionResults_t r = {};
			const bool laser = s.ray_dir[0] != 0 || s.ray_dir[1] != 0 || s.ray_dir[2] != 0;
			if (dashboard && s.active != 0 && laser &&
			    role == (h == 0 ? vr::TrackedControllerRole_LeftHand : vr::TrackedControllerRole_RightHand)) {
				const vr::VROverlayIntersectionParams_t ray = rayOf(s);
				for (const Panel &p : m_panels) {
					if (p.menu && over->IsOverlayVisible(p.handle) && over->IsHoverTargetOverlay(p.handle) &&
					    over->ComputeOverlayIntersection(p.handle, &ray, &r)) {
						on = true;
						break;
					}
				}
			}
			m_rest[h].update(now, on, r.vUVs.v[0], r.vUVs.v[1], s.active != 0 && s.click_down != 0);
			m_pinch[h] = dashboard && s.active != 0 && s.pinch_down != 0;
		}
	}

	Glow
	glowOf(int64_t now, int hand) const
	{
		return glow(m_pinch[hand], m_rest[hand].on(), m_rest[hand].open(now));
	}

	//! Once a pass for each hand (0 left, 1 right) with the driver's newest.
	void
	update(int64_t now, int hand, const ovrn::share::Hand &h, vr::IVROverlay *over, vr::IVRSystem *sys)
	{
		Trace &t = m_trace[hand];
		const bool active = h.active != 0, pinch = active && h.pinch_down != 0, down = active && h.click_down != 0;
		if (pinch && !t.pinch) {
			t.begin_ns = now;
			t.until_ns = INT64_MAX;
			t.last.clear();
			find(over);
			const Rest &r = m_rest[hand];
			std::fprintf(stderr,
			             "hand view: %s pinch: before it, side menu: %s, rested %lld ms, slipped off %d times in 2 s, wandered "
			             "%.2f of it in 1 s, %s by its rules\n",
			             hand == 0 ? "left" : "right", r.on() ? "on it" : "not on it", (long long)(r.restedNs(now) / 1000000),
			             r.slips(), r.wander(), r.open(now) ? "open" : "not open");
		}
		if (!pinch && !down && (t.pinch || t.down)) {
			t.until_ns = now + 300000000;
		}
		const bool edge = pinch != t.pinch || down != t.down;
		t.pinch = pinch;
		t.down = down;
		if (now > t.until_ns || t.begin_ns == 0) {
			return;
		}
		if (!edge && now - t.begin_ns > 2000000000) {
			return; // a long drag: its end still counts
		}
		const std::string s = look(hand, h, over, sys);
		if (edge || s != t.last) {
			t.last = s;
			std::fprintf(stderr, "hand view: %s +%lld ms pinch %s lock %s click %s: %s\n", hand == 0 ? "left" : "right",
			             (long long)((now - t.begin_ns) / 1000000), pinch ? "on" : "off", h.lock_down ? "on" : "off",
			             down ? "DOWN" : "up", s.c_str());
		}
	}

private:
	struct Trace
	{
		int64_t begin_ns = 0, until_ns = 0;
		bool pinch = false, down = false;
		std::string last;
	};
	struct Panel
	{
		std::string key;
		vr::VROverlayHandle_t handle;
		bool menu; //!< Steam's side menu
	};

	static vr::VROverlayIntersectionParams_t
	rayOf(const ovrn::share::Hand &h)
	{
		vr::VROverlayIntersectionParams_t ray = {};
		for (int i = 0; i < 3; i++) {
			ray.vSource.v[i] = h.ray_pos[i];
			ray.vDirection.v[i] = h.ray_dir[i];
		}
		ray.eOrigin = vr::TrackingUniverseRawAndUncalibrated;
		return ray;
	}

	void
	know(const std::string &key, vr::VROverlayHandle_t handle)
	{
		for (Panel &p : m_panels) {
			if (p.key == key) {
				p.handle = handle;
				return;
			}
		}
		if (m_panels.size() < 60) {
			m_panels.push_back({key, handle, key.find("gamepadui.frame.menu") != std::string::npos});
			std::fprintf(stderr, "hand view: panel %s\n", key.c_str());
		}
	}

	void
	find(vr::IVROverlay *over)
	{
		static const char *const keys[] = {"system.systemui", "system.dashboard", "system.window", "system.settings",
		                                   "system.keyboard", "system.desktop.1", "valve.steam.desktop",
		                                   "valve.steam.gamepadui.bar", "valve.steam.gamepadui.main",
		                                   "valve.steam.gamepadui.keyboard", "valve.steam.gamepadui.floatingfooter",
		                                   "psvr2.handview.left", "psvr2.handview.right"};
		// Steam's pop-ups, alone (the name) or several of a kind (the name and a number).
		static const char *const pooled[] = {"mainmenu", "barpopup", "frame.menu", "appoverlay", "tooltip"};
		vr::VROverlayHandle_t o;
		for (const char *k : keys) {
			if (over->FindOverlay(k, &o) == vr::VROverlayError_None) {
				know(k, o);
			}
		}
		for (const char *p : pooled) {
			const std::string base = std::string("valve.steam.gamepadui.") + p;
			if (over->FindOverlay(base.c_str(), &o) == vr::VROverlayError_None) {
				know(base, o);
			}
			for (int n = 0; n < 8; n++) {
				const std::string k = base + "." + std::to_string(n);
				if (over->FindOverlay(k.c_str(), &o) == vr::VROverlayError_None) {
					know(k, o);
				}
			}
		}
	}

	//! In words that change only when something does: where exactly the laser is, in hundredths.
	std::string
	look(int hand, const ovrn::share::Hand &h, vr::IVROverlay *over, vr::IVRSystem *sys)
	{
		const vr::VROverlayIntersectionParams_t ray = rayOf(h);
		std::string under, on, menu;
		for (const Panel &p : m_panels) {
			const bool visible = over->IsOverlayVisible(p.handle);
			if (p.key.find("mainmenu") != std::string::npos || p.key.find("barpopup") != std::string::npos) {
				menu += " " + p.key.substr(p.key.find("gamepadui.") + 10) +
				        (visible ? "=shown" : "=hidden");
			}
			if (!visible) {
				continue;
			}
			if (over->IsHoverTargetOverlay(p.handle)) {
				on += " " + p.key;
			}
			vr::VROverlayIntersectionResults_t r = {};
			if (over->ComputeOverlayIntersection(p.handle, &ray, &r)) {
				char text[128];
				std::snprintf(text, sizeof(text), " %s(%.2f %.2f)", p.key.c_str(), r.vUVs.v[0], r.vUVs.v[1]);
				under += text;
			}
		}
		const vr::ETrackedControllerRole role =
		    sys->GetControllerRoleForTrackedDeviceIndex(over->GetPrimaryDashboardDevice());
		const char *laser = role == vr::TrackedControllerRole_LeftHand    ? "left"
		                    : role == vr::TrackedControllerRole_RightHand ? "right"
		                                                                  : "none";
		(void)hand;
		return std::string(over->IsDashboardVisible() ? "dashboard open" : "dashboard closed") + ", laser " + laser +
		       (h.ray_held ? " (held)" : "") + ", under it:" + (under.empty() ? " nothing known" : under) +
		       ", on:" + (on.empty() ? " nothing known" : on) + (menu.empty() ? "" : ", pop-ups:" + menu);
	}

	std::vector<Panel> m_panels;
	Trace m_trace[2];
	Rest m_rest[2];
	bool m_pinch[2] = {};
};

} // namespace hv
