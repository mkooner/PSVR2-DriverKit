// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The driver's provider: backend, devices and the pose thread (after ALVR's DriverProvider,
 *         alvr_server.cpp:79-174).
 * @ingroup st_ovrn
 */

#include "util/u_startup_log.h"
#include "ovrn_backend.hpp"
#include "ovrn_brightness.hpp"
#include "ovrn_controller.hpp"
#include "ovrn_driver_log.hpp"
#include "ovrn_gamepad.hpp"
#include "ovrn_hand.hpp"
#include "ovrn_hmd.hpp"
#include "ovrn_interface.h"
#include "ovrn_log.hpp"
#include "ovrn_mode_order.hpp"
#include "ovrn_settings.hpp"
#include "ovrn_room.hpp"
#include "math/m_api.h"
#include "ovrn_theater_screen.hpp"
#ifdef _WIN32
#include "ovrn_timer_windows.hpp"
#endif

#include "util/u_git_tag.h"

#include <pthread.h>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace ovrn {

//! SteamVR's room setup step (CVRChaperoneClient::NotifyRoomSetupStep; "VREvent_Reserved_0809" in openvr_driver.h).
constexpr uint32_t kRoomSetupStepEvent = 809;
#ifdef _WIN32
// Windows: OpenVR's header leaves out its 4-byte packing of Linux, so the data (it has 64-bit members) starts at 16.
static_assert(offsetof(vr::VREvent_t, data) == 16, "VREvent_t's data must start at byte 16, as OpenVR has it on Windows");
#else
// SteamVR writes the step at byte 12 of the event (vrclient 2.19); our header's VREvent_t must put its data there.
static_assert(offsetof(vr::VREvent_t, data) == 12, "VREvent_t's data must start at byte 12, as SteamVR writes the step");
#endif


namespace {

class Provider final : public vr::IServerTrackedDeviceProvider
{
public:
	//! The driver unloaded without Cleanup: the pose thread must not outlive the provider.
	~Provider()
	{
		if (m_running.exchange(false) && m_poseThread.joinable()) {
			m_poseThread.join();
		}
#ifdef _WIN32
		m_poseReady.stop();
#endif
	}

	vr::EVRInitError
	Init(vr::IVRDriverContext *context) override
	{
		VR_INIT_SERVER_DRIVER_CONTEXT(context);
		u_startup_mark("driver: Init begins");
		// Which build this is (git describe of the source at configure time), to compare users' logs.
		log("ovrn: driver build %s\n", u_git_tag);
		applyKeptSettings();
#ifdef _WIN32
		log("ovrn: 1 ms timers for the driver's threads: %s\n", m_timers.begin());
		// The pose thread, long before it's needed: on a busy PC a new thread is held up for 10 ms and more, at any priority.
		m_poseReady.start(THREAD_PRIORITY_HIGHEST);
#endif
		{
			// Before the backend starts: from here every Monado line also goes to DriverKit's logs folder.
			std::string path;
			if (m_driverLog.start(getenv("PSVR2_DRIVER_LOG_DIR"), &path)) {
				log("ovrn: driver log (Monado's lines: headset, controllers, LED tracker): %s\n", path.c_str());
			}
		}
		applyCompositorDefaults();
		// OVRN_BACKEND=sim: the simulated headset (tests); otherwise Monado's devices.
		const char *which = getenv("OVRN_BACKEND");
		m_backend = (which != nullptr && strcmp(which, "sim") == 0) ? make_sim_backend() : make_monado_backend();
		std::string why;
		if (!m_backend->start(&why)) {
			log("ovrn: backend %s didn't start: %s\n", m_backend->name(), why.c_str());
			m_backend.reset();
#ifdef _WIN32
			m_poseReady.stop();
			m_timers.end();
#endif
			VR_CLEANUP_SERVER_DRIVER_CONTEXT();
			return vr::VRInitError_Driver_HmdUnknown;
		}
		// SteamVR's compositor keeps the headset's refresh rate (119.88 Hz was paced at 90, issue #10). Not for the
		// simulated backend (tests), nor with OVRN_MODE_ORDER=0.
		const char *mode_order = getenv("OVRN_MODE_ORDER");
		if (strcmp(m_backend->name(), "sim") != 0 && !(mode_order != nullptr && strcmp(mode_order, "0") == 0)) {
			mode_order_setup(m_backend->directMode() == nullptr, m_backend->display().refresh_hz);
			room_view_capture_setup();
			m_padWanted = theater_gamepad_wanted();
			// Whatever the gamepad setting is: they count as gamepads in every game. Starfield picks none when there
			// is more than one, and its VR mod reads the controllers only when the game reads its gamepad (2026-12-31).
			if (!hide_half_gamepads()) {
				log("ovrn: Linux's own gamepads of the Sense controllers aren't hidden: %s: %s\n", kHideHalvesFlag, strerror(errno));
			}
			theater_feed_setup(theater_full_rate_wanted(), m_padWanted);
#ifdef _WIN32
			if (m_padWanted) {
				log("ovrn: theater gamepad: it's on, but not available on Windows yet: the controllers stay SteamVR's\n");
				m_padWanted = false;
			}
#endif
		} else if (getenv("OVRN_SIM_SENSE") != nullptr) {
#ifndef _WIN32
			m_padWanted = theater_gamepad_wanted(); // the harness's gamepad test
#endif
		}
		// After the backend: in driver direct mode there's no camera for SteamVR (ovrn_hmd.hpp setupCamera).
		applySeeThroughSettings(m_backend->directMode() != nullptr && !Hmd::directCameraPage(m_backend.get()) &&
		                        !direct_mode_camera_test());
		m_hmd.reset(new Hmd(m_backend.get()));
		if (!m_hmd->registerDevice()) {
			Cleanup();
			return vr::VRInitError_Driver_Failed;
		}
		readBrightness(now_ns()); // the brightness last chosen in SteamVR, from the start
		for (Hand hand : {Hand::Left, Hand::Right}) {
			if (m_backend->hasController(hand)) {
				addController(hand);
			}
		}
		addHandsIfTracked();
		m_universe = m_backend->universe();
		m_chaperoneVersion = m_backend->chaperoneVersion(); // the headset's activate() hands SteamVR this one
		m_running = true;
#ifdef _WIN32
		// Started at the top. The poses flow from the moment SteamVR activates a device, so it has to be there by then.
		if (!m_poseReady.in(1000)) {
			log("ovrn: the pose thread hasn't started after 1 s: the first poses come late\n");
		}
		m_poseReady.go([this] { poseLoop(); });
#else
		m_poseThread = std::thread(&Provider::poseLoop, this);
#endif
		log("ovrn: started, backend %s, %zu controllers, %zu tracked hands\n", m_backend->name(), m_controllers.size(),
		    m_hands.size());
		u_startup_mark("driver: Init done (devices added)");
		return vr::VRInitError_None;
	}

	void
	Cleanup() override
	{
		if (m_running.exchange(false) && m_poseThread.joinable()) {
			m_poseThread.join();
		}
#ifdef _WIN32
		m_poseReady.stop();
#endif
		m_gamepad.remove("SteamVR is closing");
		m_padShare.reset();
		m_live[0] = m_live[1] = nullptr;
		m_liveHands[0] = m_liveHands[1] = nullptr;
		for (auto &c : m_controllers) {
			c->hapticLog(now_ns(), true); // what's left of the vibration summary
		}
		if (m_hmd) {
			m_hmd->presenceLog(now_ns(), true); // and of the headset presence summary
		}
		m_controllers.clear();
		m_hands.clear();
		if (m_hmd) {
			m_hmd->restoreBackground();
		}
		m_hmd.reset();
		if (m_backend) {
			m_backend->stop();
			m_backend.reset();
		}
		restoreCompositorDefaults();
		restoreSeeThroughSettings();
		m_driverLog.stop(); // after the backend: its shutdown lines are in the file too
#ifdef _WIN32
		m_timers.end();
#endif
		VR_CLEANUP_SERVER_DRIVER_CONTEXT();
	}

	const char *const *
	GetInterfaceVersions() override
	{
		return vr::k_InterfaceVersions;
	}

	void
	RunFrame() override
	{
		if (!m_backend) {
			return;
		}
		// The backend first (it reads the controllers), then their inputs and the room's universe to SteamVR.
		const int64_t now = now_ns();
		m_backend->runFrame(now);
		mode_order_forward_log(now);
		// A controller that connected after the start (the backend picks it up in runFrame).
		for (Hand hand : {Hand::Left, Hand::Right}) {
			if (m_live[(int)hand] == nullptr && m_backend->hasController(hand)) {
				if (m_hmd) {
					m_hmd->pauseCameraUploads(now, "controller added"); // before SteamVR loads its model
				}
				addController(hand); // its activation sets the current universe
				log("ovrn: %s controller added to SteamVR after the start\n", hand == Hand::Left ? "left" : "right");
			}
		}
		updateGamepad(now); // before their inputs: a press goes to the game or to SteamVR
		for (auto &c : m_controllers) {
			c->updateInputs();
		}
		addHandsIfTracked();
		if (!m_hands.empty()) {
			m_padShare.reset(); // before the hands' own is made, in their first update below
		} else if (m_padWanted) {
			if (!m_padShare) {
				m_padShare.reset(new share::Writer());
			}
			share::Hand none;
			none.stored_ns = now;
			m_padShare->put(0, none);
			m_padShare->put(1, none);
		}
		// Which device has the dashboard's laser: SteamVR tells its clients only (2026-11-29), so from the hand renderer.
		const uint32_t laser = m_hands.empty() ? share::kNoDevice : m_handsBack.laser(now);
		if (laser != m_laserDevice) {
			m_laserDevice = laser;
			log("ovrn: dashboard laser: device %d\n", (int)laser);
		}
		for (auto &h : m_hands) {
			h->setLaserDevice(laser);
		}
		/*
		 * While a bare hand is in use, the headset button opens the dashboard through that hand's system button (the
		 * left hand's when both are in use: SteamVR's own tracked-hand dashboard binding toggles the dashboard from the
		 * left hand's system button only) instead of toggling Room View (Hmd::setButtonToHands).
		 */
		HandDevice *button_hand = nullptr;
		for (auto &h : m_hands) {
			if (h->active() && h->inUse() && (button_hand == nullptr || h->hand() == Hand::Left)) {
				button_hand = h.get();
			}
		}
		if (m_hmd) {
			m_hmd->directButton(button_hand != nullptr, now);
		}
		const bool head_down = m_hmd && button_hand != nullptr && m_hmd->headButtonDown();
		for (auto &h : m_hands) {
			h->setHeadButton(h.get() == button_hand && head_down);
			h->updateInputs(now);
		}
		if (m_hmd) {
			m_hmd->setButtonToHands(button_hand != nullptr);
			m_hmd->updateInputs(now);
		}
		/*
		 * A new playspace before its universe id (as the Steam Frame's driver does): SteamVR reads the JSON for the id.
		 * Only counted as handed over once the headset took it; until then the id stays as it was (an id without its
		 * JSON is what SteamVR must never see).
		 */
		const uint64_t chaperone_version = m_backend->chaperoneVersion();
		bool chaperone_pending = false;
		if (chaperone_version != m_chaperoneVersion) {
			if (m_hmd && m_hmd->setChaperoneJson(m_backend->chaperoneJson())) {
				m_chaperoneVersion = chaperone_version;
			} else {
				chaperone_pending = true;
			}
		}
		const uint64_t universe = m_backend->universe();
		if (universe != m_universe && !chaperone_pending) {
			m_universe = universe;
			if (m_hmd) {
				m_hmd->setUniverse(universe);
			}
			for (auto &c : m_controllers) {
				c->setUniverse(universe);
			}
			for (auto &h : m_hands) {
				h->setUniverse(universe);
			}
		}
		vr::VREvent_t event;
		if (m_hmd && now >= m_constructNextNs) {
			readConstructRoomView(now);
		}
		if (now >= m_brightnessNextNs) {
			readBrightness(now);
		}
		while (vr::VRServerDriverHost()->PollNextEvent(&event, sizeof(event))) {
			if (event.eventType == vr::VREvent_SteamVRSectionSettingChanged) {
				readBrightness(now); // the brightness slider is steamvr/analogGain
				continue;
			}
			if (event.eventType == vr::VREvent_CameraSettingsHaveChanged) {
				if (m_hmd) {
					readConstructRoomView(now);
				}
				continue;
			}
			/*
			 * SteamVR's room setup step (its dashboard's NotifyRoomSetupStep, vrclient 2.19: event 809, data u32 step;
			 * VREvent_t is packed to 4 on Linux, so the data starts at byte 12 as SteamVR writes it).
			 */
			if (event.eventType == kRoomSetupStepEvent) {
				uint32_t step = 0;
				memcpy(&step, &event.data, sizeof(step));
				if (m_hmd) {
					m_hmd->roomSetupStep(step, now);
				}
				continue;
			}
			if (event.eventType == vr::VREvent_ChaperoneRoomSetupStarting ||
			    event.eventType == vr::VREvent_ChaperoneRoomSetupCommitted) {
				m_backend->roomSetupEvent(event.eventType);
				if (m_hmd) {
					m_hmd->setRoomSetup(event.eventType == vr::VREvent_ChaperoneRoomSetupStarting, now);
				}
				continue;
			}
			if (event.eventType == vr::VREvent_DashboardActivated || event.eventType == vr::VREvent_DashboardDeactivated) {
				const bool open = event.eventType == vr::VREvent_DashboardActivated;
				for (auto &h : m_hands) {
					h->setDashboard(open);
				}
				if (m_hmd) {
					m_hmd->setCameraDashboard(open, now);
				}
				log("ovrn: dashboard %s\n", open ? "opened" : "closed");
				continue;
			}
			if (event.eventType == vr::VREvent_RoomViewShown || event.eventType == vr::VREvent_RoomViewHidden) {
				const bool on = event.eventType == vr::VREvent_RoomViewShown;
				if (m_hmd) {
					m_hmd->setSeeThrough(on);
				}
				log("ovrn: see-through %s\n", on ? "on (over the running game)" : "off");
				continue;
			}
			/*
			 * A game starting or ending: its uploads come on top of the passthrough's (Camera::kUploadPauseNs). Logged
			 * whether the camera is in use or not: no saved log shows if a driver gets these.
			 */
			if (event.eventType == vr::VREvent_SceneApplicationStateChanged ||
			    event.eventType == vr::VREvent_SceneApplicationChanged) {
				const bool state = event.eventType == vr::VREvent_SceneApplicationStateChanged;
				log("ovrn: SteamVR's scene application %s (process %u)\n", state ? "state changed" : "changed",
				    state ? 0 : event.data.process.pid);
				if (!state) {
					m_vrGame = scene_is_vr_game(event.data.process.pid);
				}
				if (m_hmd) {
					if (!state) {
						m_hmd->setScene(event.data.process.pid != 0);
					}
					m_hmd->pauseCameraUploads(now, "scene application");
				}
				continue;
			}
			if (m_hmd != nullptr) {
				// SteamVR's own verdict on the headset, for the presence log (logging only).
				const bool head = event.trackedDeviceIndex == m_hmd->objectIndex();
				switch (event.eventType) {
				case vr::VREvent_TrackedDeviceUserInteractionStarted:
					if (head) {
						m_hmd->presenceEvent(PresenceLog::UserInteractionStarted);
					}
					continue;
				case vr::VREvent_TrackedDeviceUserInteractionEnded:
					if (head) {
						m_hmd->presenceEvent(PresenceLog::UserInteractionEnded);
					}
					continue;
				case vr::VREvent_EnterStandbyMode: m_hmd->presenceEvent(PresenceLog::StandbyEntered); continue;
				case vr::VREvent_LeaveStandbyMode: m_hmd->presenceEvent(PresenceLog::StandbyLeft); continue;
				default: break;
				}
			}
			if (event.eventType != vr::VREvent_Input_HapticVibration) {
				continue;
			}
			const vr::VREvent_HapticVibration_t &h = event.data.hapticVibration;
			for (auto &c : m_controllers) {
				if (c->active() && c->container() == h.containerHandle) {
					c->haptic(h.fDurationSeconds, h.fFrequency, h.fAmplitude);
				}
			}
		}
		shareCameras(now);
		for (auto &c : m_controllers) {
			c->hapticLog(now_ns());
		}
		if (m_hmd) {
			m_hmd->presenceLog(now_ns());
		}
	}

	bool
	ShouldBlockStandbyMode() override
	{
		return false;
	}
	void
	EnterStandby() override
	{
		if (m_hmd) {
			m_hmd->presenceEvent(PresenceLog::DriverEnterStandby);
		}
	}
	void
	LeaveStandby() override
	{
		if (m_hmd) {
			m_hmd->presenceEvent(PresenceLog::DriverLeaveStandby);
		}
	}

private:
	/*!
	 * The Sense controllers as one gamepad (ovrn_gamepad.hpp), only with the setting on; without it nothing here happens and
	 * they're SteamVR's alone. There only while a flat game is on Steam's theater screen and no VR game runs: VR is the
	 * default, and a VR game never sees a gamepad of ours, only the VR controllers (the user's rule, 2026-12-21). While it's
	 * there the buttons are the game's, and SteamVR's only while the laser is on the dashboard's own panels:
	 * the screen is in the dashboard, and a game played with it open had no buttons (2026-12-20). The hand renderer says where
	 * the laser is; without it they're all the game's. PS is always SteamVR's. RunFrame thread.
	 */
	void
	updateGamepad(int64_t now)
	{
		if (!m_padWanted) {
			return;
		}
		if (now >= m_theaterNextNs) {
			m_theaterNextNs = now + 250000000;
			const bool up = m_theater.up(now);
			if (up != m_theaterUp) {
				m_theaterUp = up;
				log("ovrn: Steam's theater screen %s\n", up ? "is up" : "is gone");
			}
		}
		const bool any = m_backend->hasController(Hand::Left) || m_backend->hasController(Hand::Right);
		const bool flat = m_theaterUp && !m_vrGame;
		if (!any || !flat) {
			m_gamepad.remove(!any ? "no Sense controller is on" : m_vrGame ? "a VR game is running" : "theater mode is closed");
		}
		if (!any) {
			m_halvesNextNs = 0; // looked at again when one is on
			setControllersAway(false);
			return;
		}
		if (flat != m_flat) {
			m_flat = flat;
			m_halvesNextNs = 0;
		}
		if (!m_gamepad.present() && now >= m_halvesNextNs) {
			m_halvesNextNs = now + 2000000000;
			const bool visible = half_gamepads_visible();
			if (visible != m_halvesVisible) {
				m_halvesVisible = visible;
				if (visible) {
					log("ovrn: theater gamepad: not made: Steam still sees the two Sense controllers as two gamepads (press "
					    "Set XR Hardware Rules in DriverKit once; then turn the controllers off and on)\n");
				}
			}
			if (!visible && flat) {
				m_gamepad.add(now);
			}
		}
		const pad::Sense in = sense();
		if (!flat) {
			m_onMenus = false;
			m_menusSinceNs = 0;
		} else {
			// Not in the middle of a press or with a stick pushed (it ends where it began), nor for a laser that only passes.
			const bool menus = m_handsBack.menus(now);
			m_menusSinceNs = !menus ? 0 : m_menusSinceNs != 0 ? m_menusSinceNs : now;
			const auto still = [](float v) { return v > -0.3f && v < 0.3f; };
			if (m_onMenus && !menus && pad::idle(in)) {
				m_onMenus = false;
			} else if (!m_onMenus && menus && now - m_menusSinceNs >= 60000000 && pad::idle(in) && still(in.lx) &&
			           still(in.ly) && still(in.rx) && still(in.ry)) {
				m_onMenus = true;
			}
		}
		const bool playing = m_gamepad.present() && flat && !m_onMenus;
		if (m_gamepad.present()) {
			m_gamepad.update(in, playing);
		}
		setControllersAway(playing);
	}

	//! The controllers are the game's gamepad and not SteamVR's (Controller::setButtonsAway), or SteamVR's again.
	void
	setControllersAway(bool away)
	{
		if (away != m_away) {
			m_away = away;
			const uint32_t presses = m_gamepad.pressesTake();
			if (away) {
				log("ovrn: the Sense controllers' buttons go to the game (PS: SteamVR)\n");
			} else {
				log("ovrn: the Sense controllers' buttons go to SteamVR (the game had %u presses)\n", presses);
			}
		}
		for (auto &c : m_controllers) {
			c->setButtonsAway(away); // every time: a controller may have been added since
		}
	}

	//! Both controllers' buttons and sticks now; a controller that's off has none pressed.
	pad::Sense
	sense()
	{
		pad::Sense s = {};
		for (Hand hand : {Hand::Left, Hand::Right}) {
			if (!m_backend->hasController(hand)) {
				continue;
			}
			std::vector<std::string> &names = m_padInputs[(int)hand];
			if (names.empty()) {
				std::string haptic;
				for (const InputDesc &d : m_backend->controllerInputDescs(hand, &haptic)) {
					names.push_back(d.path);
				}
			}
			std::vector<float> v(names.size(), 0.0f);
			const size_t n = m_backend->controllerInputs(hand, v.data(), v.size());
			for (size_t i = 0; i < n && i < names.size(); i++) {
				const std::string &p = names[i];
				const bool on = v[i] > 0.5f;
				if (p == "/input/cross/click") {
					s.cross = on;
				} else if (p == "/input/circle/click") {
					s.circle = on;
				} else if (p == "/input/square/click") {
					s.square = on;
				} else if (p == "/input/triangle/click") {
					s.triangle = on;
				} else if (p == "/input/l1/value") {
					s.l1 = on;
				} else if (p == "/input/r1/value") {
					s.r1 = on;
				} else if (p == "/input/left_stick/click") {
					s.l3 = on;
				} else if (p == "/input/right_stick/click") {
					s.r3 = on;
				} else if (p == "/input/create/click") {
					s.create = on;
				} else if (p == "/input/options/click") {
					s.options = on;
				} else if (p == "/input/left_ps/click" || p == "/input/right_ps/click") {
					if (on && !m_psDown[(int)hand] && m_theaterUp) {
						log("ovrn: PS pressed (%s) with a game on the theater screen\n", hand == Hand::Left ? "left" : "right");
					}
					m_psDown[(int)hand] = on;
				} else if (p == "/input/l2/value") {
					s.l2 = v[i];
				} else if (p == "/input/r2/value") {
					s.r2 = v[i];
				} else if (p == "/input/left_stick/x") {
					s.lx = v[i];
				} else if (p == "/input/left_stick/y") {
					s.ly = v[i];
				} else if (p == "/input/right_stick/x") {
					s.rx = v[i];
				} else if (p == "/input/right_stick/y") {
					s.ry = v[i];
				}
			}
		}
		return s;
	}

	Gamepad m_gamepad;
	bool m_padWanted = false;
	bool m_psDown[2] = {}; //!< only for the log
	bool m_theaterUp = false;    //!< Steam's theater screen shows a game
	bool m_vrGame = false;       //!< a VR game runs (scene_is_vr_game)
	bool m_flat = false;         //!< the last frame's: a flat game in theater mode, and no VR game
	TheaterScreen m_theater{theater_screen_path()};
	bool m_onMenus = false;      //!< the laser is on the dashboard's panels: the buttons are SteamVR's
	int64_t m_menusSinceNs = 0;
	std::unique_ptr<share::Writer> m_padShare; //!< without hands: lets the hand renderer run, for the laser
	bool m_away = false;         //!< the controllers are the gamepad now
	int64_t m_theaterNextNs = 0;
	int64_t m_halvesNextNs = 0;
	bool m_halvesVisible = false; //!< Linux's own gamepads of the controllers can be opened (half_gamepads_visible)
	std::vector<std::string> m_padInputs[2]; //!< the backend's input paths, in its order

	static constexpr const char *kAsyncSection = "steamvr";
	static constexpr const char *kAsyncKey = "enableLinuxVulkanAsync";
	//! Our own note in SteamVR's settings that we set kAsyncKey, so a session that ended without Cleanup (a crash)
	//! still gets it taken out again by the next one.
	static constexpr const char *kOwnSection = "driver_monado_psvr2";
	static constexpr const char *kAsyncNoteKey = "asyncReprojectionSetByDriver";

	/*!
	 * DriverKit's kept settings (driver-settings.env, ovrn_settings.hpp) into vrserver's environment, first thing in
	 * Init: DriverKit starts SteamVR through Steam, whose environment doesn't carry the start's settings, and a start
	 * from Steam alone gets the same ones. The compositor, started after Init, inherits them too.
	 */
	void
	applyKeptSettings()
	{
		const std::string switches = apply_tracking_switches();
		if (!switches.empty()) {
			log("ovrn: controller tracking switches from DriverKit's settings: %s\n", switches.c_str());
		}
		const std::string hands = apply_hand_modes();
		if (!hands.empty()) {
			log("ovrn: hand tracking modes from DriverKit's settings: %s\n", hands.c_str());
		}
		const std::string stick = apply_stick_calibration();
		if (!stick.empty()) {
			log("ovrn: thumbstick calibration from DriverKit's settings: %s\n", stick.c_str());
		}
		const std::string path = driverkit_kept_settings_path();
		std::string skipped;
		const std::string applied = apply_kept_settings(path, &skipped);
		if (!applied.empty()) {
			log("ovrn: DriverKit's settings from %s: %s\n", path.c_str(), applied.c_str());
		}
		if (!skipped.empty()) {
			log("ovrn: DriverKit's settings already set by the start (kept as they are): %s\n", skipped.c_str());
		}
	}

	/*!
	 * SteamVR session defaults for this driver, however SteamVR was started (Steam, the DriverKit launcher,
	 * launch-steamvr.sh), set before vrserver starts the compositor (it does so ~20 ms after Init, and the compositor
	 * inherits vrserver's environment and reads its settings at start): the user's best run (2026-11-18 17:44).
	 *
	 * - The SteamVRLinuxFixes Vulkan layer off for the compositor (DISABLE_STEAMVR_LINUX_FIXES, the layer's own switch):
	 *   on SteamVR 2.19.3 its WaitForPendingPresent patch finds nothing, but it still replaces vrcompositor's GPU event
	 *   queries using struct offsets from an older build; with it the user saw clearly more judder (17:46 vs 17:44).
	 *   OVRN_LINUX_FIXES=1 keeps it.
	 * - SteamVR's async reprojection only when asked for (OVRN_ASYNC=1, DriverKit's "SteamVR async reprojection"
	 *   setting, off by default since 2026-11-21): late frames are then moved to the new head pose instead of shown
	 *   again (17:44: 6 frames dropped, 304 reprojected; without it 50 dropped, 60 timed out). For that session only:
	 *   Cleanup takes the setting out again, so other drivers (Sony's) keep SteamVR's default. Otherwise SteamVR's
	 *   own setting is left as it is (a leftover of ours from a session that crashed is taken out).
	 * - SteamVR's Facet renderer (steamvr/useFacetRenderer, an undocumented setting users turn on by hand for speed)
	 *   off for the session: with it the compositor aborted about 1.5 s after every start on a user's PC (2026-11-21,
	 *   SteamVR 2.18.4, RX 7600: ASSERT "NOIMPL" at facetrenderer.cpp:3572, SteamVR error -203), and the same build
	 *   ran with it off. Cleanup turns it back on. OVRN_FACET=1 leaves it on.
	 */
	void
	applyCompositorDefaults()
	{
#ifndef _WIN32 // both are for SteamVR on Linux (windows/steamvr-plugin.md)
		const char *fixes = getenv("OVRN_LINUX_FIXES");
		if (fixes == nullptr || strcmp(fixes, "1") != 0) {
			setenv("DISABLE_STEAMVR_LINUX_FIXES", "1", 1);
			log("ovrn: SteamVRLinuxFixes layer off for the compositor (OVRN_LINUX_FIXES=1 keeps it)\n");
		}
#endif
		vr::IVRSettings *settings = vr::VRSettings();
		if (settings == nullptr) {
			return;
		}
		applyFacetOff(settings);
#ifndef _WIN32
		vr::EVRSettingsError err = vr::VRSettingsError_None;
		const bool noted = settings->GetBool(kOwnSection, kAsyncNoteKey, &err) && err == vr::VRSettingsError_None;
		const char *async = getenv("OVRN_ASYNC");
		if (async == nullptr || strcmp(async, "1") != 0) {
			if (noted) {
				settings->RemoveKeyInSection(kAsyncSection, kAsyncKey);
				settings->RemoveKeyInSection(kOwnSection, kAsyncNoteKey);
				log("ovrn: async reprojection setting left by an earlier session taken out\n");
			}
			log("ovrn: async reprojection: SteamVR's own setting (OVRN_ASYNC=1 asks for it)\n");
			return;
		}
		err = vr::VRSettingsError_None;
		const bool on = settings->GetBool(kAsyncSection, kAsyncKey, &err);
		const bool present = err == vr::VRSettingsError_None;
		if (present && on && !noted) {
			log("ovrn: async reprojection already on in SteamVR's settings (left as it is)\n");
			return; // the user's own setting
		}
		settings->SetBool(kAsyncSection, kAsyncKey, true);
		settings->SetBool(kOwnSection, kAsyncNoteKey, true);
		m_asyncSet = true;
		log("ovrn: SteamVR async reprojection on for this session (OVRN_ASYNC=1)\n");
#endif
	}

	static constexpr const char *kFacetKey = "useFacetRenderer";
	static constexpr const char *kFacetNoteKey = "facetRendererTurnedOffByDriver";

	//! The Facet renderer off for this session if the user's settings have it on (see applyCompositorDefaults).
	void
	applyFacetOff(vr::IVRSettings *settings)
	{
		const char *facet = getenv("OVRN_FACET");
		if (facet != nullptr && strcmp(facet, "1") == 0) {
			log("ovrn: SteamVR's Facet renderer setting left as it is (OVRN_FACET=1)\n");
			return;
		}
		vr::EVRSettingsError err = vr::VRSettingsError_None;
		const bool noted = settings->GetBool(kOwnSection, kFacetNoteKey, &err) && err == vr::VRSettingsError_None;
		err = vr::VRSettingsError_None;
		const bool on = settings->GetBool(kAsyncSection, kFacetKey, &err) && err == vr::VRSettingsError_None;
		if (!on && !noted) {
			return; // off or not set: SteamVR's standard renderer
		}
		// noted: an earlier session turned it off and ended without Cleanup; it still owes the user their setting.
		settings->SetBool(kAsyncSection, kFacetKey, false);
		settings->SetBool(kOwnSection, kFacetNoteKey, true);
		m_facetSet = true;
		log("ovrn: SteamVR's Facet renderer (useFacetRenderer) off for this session: it aborts the compositor at "
		    "start; back on at shutdown (OVRN_FACET=1 leaves it on)\n");
	}

	void
	restoreCompositorDefaults()
	{
		vr::IVRSettings *settings = vr::VRSettings();
		if (settings == nullptr) {
			return;
		}
		if (m_facetSet) {
			settings->SetBool(kAsyncSection, kFacetKey, true);
			settings->RemoveKeyInSection(kOwnSection, kFacetNoteKey);
			m_facetSet = false;
			log("ovrn: SteamVR's Facet renderer setting back on (the user's own)\n");
		}
		if (!m_asyncSet) {
			return;
		}
		settings->RemoveKeyInSection(kAsyncSection, kAsyncKey);
		settings->RemoveKeyInSection(kOwnSection, kAsyncNoteKey);
		m_asyncSet = false;
		log("ovrn: SteamVR async reprojection setting taken out again (SteamVR's default)\n");
	}

	bool m_asyncSet = false;
	bool m_facetSet = false;

	/*
	 * See-through, as on Sony's driver (its see-through mode, 2026-11-19): the headset's function button shows the
	 * whole camera picture, and pressing it again goes back to the game. Drawn by SteamVR, which owns the display here:
	 * the button is bound to SteamVR's Toggle Room View (resources/input/vrcompositor_binding_playstation_vr2_hmd.json)
	 * and, for the session, SteamVR's camera view is the opaque picture (camera/roomViewStyle 4) with no edge or ghost
	 * styles, and the camera on. The user's own camera settings are noted in our section and put back at Cleanup
	 * (also after a crash, by the next start). OVRN_SEE_THROUGH=0 leaves SteamVR's camera settings alone.
	 */
	struct CameraSetting
	{
		const char *key;
		bool is_bool;
		int32_t ours;
	};
	// (as openvr_driver.h's k_pch_Camera_* names, written out: those aren't constant expressions)
	static constexpr CameraSetting kSeeThroughSettings[] = {
	    {"enableCamera", true, 1},
	    {"roomViewStyle", false, vr::CAMERA_ROOMVIEW_STYLE_VIDEO_OPAQUE},
	    {"roomView", false, 1}, // on (2D): SteamVR's camera view may be opened
	};
	static constexpr const char *kSeeThroughNoteKey = "seeThroughSettingsSet";

	static std::string
	savedKey(const char *key, const char *what)
	{
		return std::string("seeThroughUser_") + key + what;
	}

	void
	applySeeThroughSettings(bool no_camera)
	{
		const char *e = getenv("OVRN_SEE_THROUGH");
		vr::IVRSettings *settings = vr::VRSettings();
		// OVRN_SEE_THROUGH=0: the driver's notes left alone too.
		if ((e != nullptr && strcmp(e, "0") == 0) || settings == nullptr) {
			return;
		}
		vr::EVRSettingsError err = vr::VRSettingsError_None;
		const bool noted = settings->GetBool(kOwnSection, kSeeThroughNoteKey, &err) && err == vr::VRSettingsError_None;
		(void)no_camera;
		/*
		 * SteamVR's camera settings are the user's alone (2026-12-04): the driver set the camera on, Room View 2D and
		 * the opaque style for every session (from 2026-11-19), which changed how SteamVR shows its camera
		 * everywhere (Room View without a game, in games, at the bounds), and its put-back could only restore what it
		 * had noted, which an earlier session's leftover made ours. The headset button still toggles SteamVR's Room
		 * View, in the user's style. What an earlier session (ended without Cleanup) left is put back once.
		 */
		if (noted) {
			m_seeThroughSet = true;
			restoreSeeThroughSettings();
		}
		log("ovrn: see-through: the headset button toggles SteamVR's Room View; SteamVR's camera settings are yours "
		    "(not changed)\n");
	}

	void
	restoreSeeThroughSettings()
	{
		vr::IVRSettings *settings = vr::VRSettings();
		if (!m_seeThroughSet || settings == nullptr) {
			return;
		}
		for (const CameraSetting &c : kSeeThroughSettings) {
			vr::EVRSettingsError err = vr::VRSettingsError_None;
			const bool present = settings->GetBool(kOwnSection, savedKey(c.key, "_present").c_str(), &err);
			err = vr::VRSettingsError_None;
			const int32_t v = settings->GetInt32(kOwnSection, savedKey(c.key, "_value").c_str(), &err);
			if (!present) {
				settings->RemoveKeyInSection(vr::k_pch_Camera_Section, c.key);
			} else if (c.is_bool) {
				settings->SetBool(vr::k_pch_Camera_Section, c.key, v != 0);
			} else {
				settings->SetInt32(vr::k_pch_Camera_Section, c.key, v);
			}
			settings->RemoveKeyInSection(kOwnSection, savedKey(c.key, "_present").c_str());
			settings->RemoveKeyInSection(kOwnSection, savedKey(c.key, "_value").c_str());
		}
		settings->RemoveKeyInSection(kOwnSection, kSeeThroughNoteKey);
		m_seeThroughSet = false;
		log("ovrn: see-through: your SteamVR camera settings put back\n");
	}

	bool m_seeThroughSet = false;

	/*!
	 * One thread hands every device's pose to SteamVR on a steady 1 ms grid of absolute deadlines (no drift from the
	 * work done per step, unlike sleep_for(1 ms) loops). A step that overran skips to the next grid point.
	 */
	void
	poseLoop()
	{
		pthread_setname_np(pthread_self(), "OVRN poses");
		const int64_t step = 1000000;
		int64_t next = now_ns() + step;
#ifdef _WIN32
		SleepUntil sleep_until;
#endif
		while (m_running) {
#ifdef _WIN32
			sleep_until(next);
#else
			struct timespec ts = {(time_t)(next / 1000000000LL), (long)(next % 1000000000LL)};
			clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
#endif
			const int64_t now = now_ns();
			if (m_hmd && m_hmd->active()) {
				m_hmd->updatePose(now);
			}
			for (auto &live : m_live) {
				Controller *c = live.load();
				if (c != nullptr && c->active()) {
					c->updatePose(now);
				}
			}
			for (auto &live : m_liveHands) {
				HandDevice *h = live.load();
				if (h != nullptr && h->active()) {
					h->updatePose(now);
				}
			}
			next += step;
			const int64_t after = now_ns();
			if (next <= after) {
				next += ((after - next) / step + 1) * step;
			}
		}
	}

#ifdef _WIN32
	TimerResolution m_timers;
#endif
	DriverLog m_driverLog; //!< the driver's own log file (ovrn_driver_log.hpp)
	std::unique_ptr<Backend> m_backend;
	/*!
	 * SteamVR's Room View without a game (RunFrame thread): opened and closed in the dashboard it's a setting,
	 * camera/enableConstructRoomView (2.18.4 and 2.19.5), and VREvent_RoomViewShown / Hidden don't come. Read at the start, on
	 * VREvent_CameraSettingsHaveChanged, and once a second in case that event isn't sent.
	 */
	void
	readConstructRoomView(int64_t now)
	{
		m_constructNextNs = now + 1000000000;
		vr::EVRSettingsError err = vr::VRSettingsError_None;
		const bool on = vr::VRSettings()->GetBool(vr::k_pch_Camera_Section, "enableConstructRoomView", &err);
		const bool known = err == vr::VRSettingsError_None;
		const char *state = !known ? "none in this SteamVR" : (on ? "on" : "off");
		if (m_constructLogged != state) {
			m_constructLogged = state;
			log("ovrn: SteamVR's Room View setting: %s\n", state);
		}
		// SteamVR's "Enable camera": its own camera goes by it, in direct mode ours does.
		err = vr::VRSettingsError_None;
		const bool camera = vr::VRSettings()->GetBool(vr::k_pch_Camera_Section, vr::k_pch_Camera_EnableCamera_Bool, &err);
		m_hmd->directCamera(err != vr::VRSettingsError_None || camera);
		m_hmd->constructRoomView(known, on);
		// Its other views of the cameras. An answer SteamVR doesn't give counts as on (CameraShown).
		m_cameraViews.camera_on = err != vr::VRSettingsError_None || camera;
		err = vr::VRSettingsError_None;
		const bool window =
		    vr::VRSettings()->GetBool(vr::k_pch_Camera_Section, vr::k_pch_Camera_ShowOnController_Bool, &err);
		m_cameraViews.window = err != vr::VRSettingsError_None || window;
		err = vr::VRSettingsError_None;
		const bool bounds = vr::VRSettings()->GetBool(vr::k_pch_Camera_Section,
		                                              vr::k_pch_Camera_EnableCameraForCollisionBounds_Bool, &err);
		m_cameraViews.bounds = err != vr::VRSettingsError_None || bounds;
		err = vr::VRSettingsError_None;
		const float fade = vr::VRSettings()->GetFloat(vr::k_pch_CollisionBounds_Section,
		                                              vr::k_pch_CollisionBounds_FadeDistance_Float, &err);
		m_wallsFade = err == vr::VRSettingsError_None && fade >= 0.0f ? fade : 0.7f;
	}

	//! After SteamVR's events (RunFrame thread): who has the cameras, SteamVR or hand tracking.
	void
	shareCameras(int64_t now)
	{
		if (!m_hmd) {
			return;
		}
		const uint64_t version = m_backend->chaperoneVersion();
		if (!m_wallsKnown || version != m_wallsVersion) {
			m_wallsKnown = true;
			m_wallsVersion = version;
			// Empty: SteamVR uses a playspace of its own, which may have walls anywhere.
			m_walls = ovrd_room_read_walls(m_backend->chaperoneJson());
		}
		m_cameraViews.walls = !m_walls.known;
		if (m_walls.known && !m_walls.ends.empty() && m_cameraViews.bounds) {
			const auto near = [&](const vr::DriverPose_t &p) {
				const double *v = p.vecPosition, *w = p.vecWorldFromDriverTranslation;
				const vr::HmdQuaternion_t &q = p.qWorldFromDriverRotation;
				const struct xrt_quat turn = {(float)q.x, (float)q.y, (float)q.z, (float)q.w};
				const struct xrt_vec3 at = {(float)v[0], (float)v[1], (float)v[2]};
				struct xrt_vec3 room;
				math_quat_rotate_vec3(&turn, &at, &room);
				room = {room.x + (float)w[0], room.y + (float)w[1], room.z + (float)w[2]};
				return p.poseIsValid && ovrd_room_at_walls(m_walls, room, m_wallsFade + CameraShown::kWallAhead);
			};
			m_cameraViews.walls = near(m_hmd->GetPose());
			for (auto &c : m_controllers) {
				m_cameraViews.walls = m_cameraViews.walls || near(c->GetPose());
			}
			for (auto &h : m_hands) {
				m_cameraViews.walls = m_cameraViews.walls || near(h->GetPose());
			}
		}
		m_hmd->shareCameras(m_cameraViews, now);
	}

	CameraShown::In m_cameraViews;
	bool m_wallsKnown = false;
	uint64_t m_wallsVersion = 0;
	ovrd_room_walls m_walls;
	float m_wallsFade = 0.7f; //!< (m) SteamVR's own default

	int64_t m_constructNextNs = 0;
	std::string m_constructLogged;

	/*!
	 * SteamVR's brightness slider (steamvr/analogGain, ovrn_brightness.hpp) on the headset (RunFrame thread): read
	 * at the start, on VREvent_SteamVRSectionSettingChanged, and every 2 s in case that event isn't sent; sent to
	 * the headset only when it changed (a USB command).
	 */
	void
	readBrightness(int64_t now)
	{
		m_brightnessNextNs = now + 2000000000;
		vr::EVRSettingsError err = vr::VRSettingsError_None;
		const float gain = vr::VRSettings()->GetFloat(vr::k_pch_SteamVR_Section, "analogGain", &err);
		// Not set in this SteamVR: leave the headset as it started.
		if (err != vr::VRSettingsError_None) {
			return;
		}
		const float brightness = brightness_from_analog_gain(gain);
		if (brightness == m_brightness) {
			return;
		}
		const bool ok = m_backend->setDisplayBrightness(brightness);
		log("ovrn: SteamVR brightness %.2f -> headset brightness %.2f (step %d of %d)%s\n", gain, brightness,
		    headset_brightness_step(brightness), kHeadsetBrightnessSteps, ok ? "" : ": couldn't set it");
		m_brightness = brightness; // tried once per value, so a headset that refuses isn't asked every 2 s
	}

	int64_t m_brightnessNextNs = 0;
	float m_brightness = -1.0f; //!< last brightness sent (-1: none yet)

	std::unique_ptr<Hmd> m_hmd;
	std::vector<std::unique_ptr<Controller>> m_controllers; //!< owned; added on the Init / RunFrame thread
	std::atomic<Controller *> m_live[2] = {{nullptr}, {nullptr}}; //!< by hand, for the pose thread

	void
	addController(Hand hand)
	{
		m_controllers.emplace_back(new Controller(m_backend.get(), hand));
		Controller *c = m_controllers.back().get();
		c->registerDevice();
		m_live[(int)hand] = c;
	}
	/*!
	 * Tracked hands: added once the backend has hand tracking (both hands together), as their own devices next to
	 * the controllers; each is connected only while its side's controller isn't there (HandDevice::inUse).
	 */
	void
	addHandsIfTracked()
	{
		if (!m_hands.empty() || !m_backend->hasHandTracking()) {
			return;
		}
		for (Hand hand : {Hand::Left, Hand::Right}) {
			m_hands.emplace_back(new HandDevice(m_backend.get(), hand));
			HandDevice *h = m_hands.back().get();
			h->registerDevice();
			m_liveHands[(int)hand] = h;
		}
	}
	std::vector<std::unique_ptr<HandDevice>> m_hands;               //!< owned; added on the Init / RunFrame thread
	std::atomic<HandDevice *> m_liveHands[2] = {{nullptr}, {nullptr}}; //!< by hand, for the pose thread
	uint64_t m_universe = 0; //!< RunFrame thread
	uint64_t m_chaperoneVersion = 0; //!< RunFrame thread
	share::BackReader m_handsBack;                //!< (RunFrame thread)
	uint32_t m_laserDevice = share::kNoDevice; //!< (RunFrame thread) as last logged
	std::atomic<bool> m_running{false};
	std::thread m_poseThread;
#ifdef _WIN32
	ReadyThread m_poseReady; //!< there it is this one
#endif
};

Provider g_provider;

} // namespace

} // namespace ovrn

void *
ovrn_hmd_driver_impl(const char *pInterfaceName, int *pReturnCode)
{
	if (pInterfaceName != nullptr && strcmp(pInterfaceName, vr::IServerTrackedDeviceProvider_Version) == 0) {
		return static_cast<vr::IServerTrackedDeviceProvider *>(&ovrn::g_provider);
	}
	if (pReturnCode != nullptr) {
		*pReturnCode = vr::VRInitError_Init_InterfaceNotFound;
	}
	return nullptr;
}
