// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Whether SteamVR may be showing the headset's cameras: what hand tracking's four cameras wait for.
 *
 * SteamVR's compositor reads the camera all session long, shown or not, so its reading says nothing. Everything that can
 * put the cameras on the screen is listed here; whatever isn't known counts as showing them. Only asked while hand
 * tracking is on: with both controllers on, SteamVR has the cameras all session, as ever.
 * @ingroup st_ovrn
 */
#pragma once

#include <cstdint>
#include <string>

namespace ovrn {

//! Whether the playspace handed to SteamVR has walls (@p chaperone_json; empty: SteamVR uses its own, which may).
inline bool
playspace_has_walls(const std::string &chaperone_json)
{
	static const std::string key = "\"collision_bounds\"";
	const size_t at = chaperone_json.find(key);
	if (at == std::string::npos) {
		return chaperone_json.empty();
	}
	const size_t open = chaperone_json.find('[', at + key.size());
	const size_t next = open == std::string::npos ? open : chaperone_json.find_first_not_of(" \t\r\n", open + 1);
	return next == std::string::npos || chaperone_json[next] != ']';
}

struct CameraShown
{
	struct In
	{
		bool setting_known = false;  //!< camera/enableConstructRoomView was read
		bool setting = false;        //!< Room View without a game
		bool room_view = false;      //!< Room View over a game (SteamVR's events), or the headset's button
		bool room_view_3d = false;   //!< SteamVR runs Room View 3D (processingMode)
		bool stream = false;         //!< an app has the camera (IVRTrackedCamera)
		bool room_setup = false;     //!< the playspace is being set up
		bool head_tracked = false;   //!< before that SteamVR shows its camera
		bool sending = false;        //!< a SteamVR that aborts needs pictures until its transfer buffer starts over
		bool camera_on = true;       //!< SteamVR's "Enable camera"
		bool window = true;          //!< camera/showOnController: a camera window with the dashboard
		bool dashboard = true;       //!< open, or not known to be closed
		bool bounds = true;          //!< camera/enableCameraForCollisionBounds: the cameras near the playspace's walls
		bool walls = true;           //!< SteamVR has a playspace with walls
	};

	//! After the last reason is gone, so the headset isn't switched back and forth (as PT_LINGER_NS on monado-service).
	static constexpr int64_t kLingerNs = 2000000000;

	//! Why the cameras may be on the screen; nullptr: they're not.
	static const char *
	reason(const In &in)
	{
		return !in.setting_known                                ? "SteamVR doesn't say whether Room View is open"
		       : in.setting                                     ? "Room View is on"
		       : in.room_view                                   ? "Room View is open"
		       : in.room_view_3d                                ? "SteamVR draws Room View 3D"
		       : in.stream                                      ? "an app uses the cameras"
		       : in.room_setup                                  ? "room setup"
		       : !in.head_tracked                               ? "the headset isn't tracked"
		       : in.sending                                     ? "SteamVR's transfer buffer"
		       : in.camera_on && in.window && in.dashboard      ? "the dashboard with SteamVR's camera window"
		       : in.camera_on && in.bounds && in.walls          ? "SteamVR's camera view at the playspace's walls"
		                                                        : nullptr;
	}

	//! At once when there's a reason, kLingerNs after the last one is gone.
	bool
	update(const In &in, int64_t now)
	{
		const char *r = reason(in);
		if (r != nullptr) {
			why = r;
			m_lastNs = now;
			shown = true;
		} else if (shown && now - m_lastNs >= kLingerNs) {
			why = "SteamVR doesn't show the cameras";
			shown = false;
		}
		return shown;
	}

	bool shown = true;
	const char *why = "SteamVR just started";

private:
	int64_t m_lastNs = 0;
};

} // namespace ovrn
