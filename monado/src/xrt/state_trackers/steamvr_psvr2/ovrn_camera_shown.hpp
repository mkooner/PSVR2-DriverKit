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

namespace ovrn {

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
		bool walls = true;           //!< someone is near them, or that isn't known (ovrd_room_at_walls)
	};

	//! After the last reason is gone, so the headset isn't switched back and forth (as PT_LINGER_NS on monado-service).
	static constexpr int64_t kLingerNs = 2000000000;
	/*!
	 * How much further from a wall than where SteamVR starts to show it (collisionBounds/CollisionBoundsFadeDistance): the
	 * headset has changed its pictures by the time a hand at 1.5 m/s is there. A playspace with walls by itself is no reason:
	 * it kept hand tracking on two cameras the whole session, wherever the user stood.
	 */
	static constexpr float kWallAhead = 0.25f;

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
