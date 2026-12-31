// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Backend on Monado's devices: an xrt_instance inside vrserver, the head device and the hand controllers
 *         read through the generic xrt_device interface. Without a compositor, except in driver direct mode
 *         (DriverKit's setting, off by default), where Monado's compositor shows SteamVR's frames on the headset.
 *         Nothing in Monado is changed for it.
 * @ingroup st_ovrn
 */

#include "xrt/xrt_config_drivers.h"
#include "ovrn_backend.hpp"
#include "ovrn_brightness.hpp"
#include "ovrn_settings.hpp"
#ifdef _WIN32
#include "ovrn_steamvr_check_windows.hpp"
#endif
#include "ovrn_bluetooth.hpp"

// The room calibration (ovrn_room*, from the previous plugin, removed 2026-11-18): the saved room and its files stay valid.
#include "ovrn_room_state.hpp"
#ifdef OVRN_HAVE_ROOM_RECOGNITION
#include "ovrn_reloc.hpp"
#include "util/u_file.h"
#endif
#include "ovrn_steamvr_internal.hpp"
#include "ovrn_direct_mode.hpp"
#include "xrt/xrt_session.h"

#include "math/m_api.h"
#include "math/m_space.h"
#include "util/u_builder_helpers.h"
#include "util/u_debug.h"
#include "os/os_time.h"
#include "xrt/xrt_device.h"
#include "xrt/xrt_instance.h"
#include "xrt/xrt_space.h"
#include "xrt/xrt_system.h"
#include "xrt/xrt_tracking.h"

#ifdef XRT_BUILD_DRIVER_PSSENSE
#include "pssense/pssense_interface.h"
#endif

#ifdef XRT_BUILD_DRIVER_PSVR2
#include "ovrn_camera_fit.hpp"
#include "psvr2/psvr2_interface.h"
#ifdef XRT_FEATURE_RECOLOR_CAMERA
#include "../../compositor/main/comp_recolor_host.h"
// Weak, as the camera's chroma functions (ovrn_camera.hpp): the driver links the compositor, the tests don't.
extern "C" struct comp_recolor_host *
comp_recolor_host_create(struct xrt_passthrough_source *source) __attribute__((weak));
extern "C" void
comp_recolor_host_destroy(struct comp_recolor_host **host_ptr) __attribute__((weak));
#endif
#include "../../targets/common/target_builder_psvr2.h"
#include "psvr2/psvr2_hand_tracking.h"
#include "tracking/t_hand_tracking.h"
#endif

#if defined(XRT_BUILD_DRIVER_PSVR2) && defined(XRT_BUILD_DRIVER_PSSENSE)
#define OVRN_CONTROLLER_HOTPLUG 1
#include "tracking/t_time_sync.h"
#include "xrt/xrt_frame.h"
#include "util/u_builder_search.h"
#include "xrt/xrt_prober.h"
#include <pthread.h>
#include <chrono>
#include <condition_variable>
#include <thread>
#endif

#include "os/os_rename.h"
#ifdef _WIN32
#include "ovrn_camera_place_windows.hpp"
#include "ovrn_display_edid_windows.hpp"

#include <unistd.h> // clock_gettime, localtime_r, mkdir
#endif

#include <algorithm>
#include <dlfcn.h>
#include <sys/stat.h>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

// Per-eye render target as a percentage of the eye's display size (0: 100 for the PS VR2, the panel's own 2000x2040
// per eye, the user's choice 2026-11-18; 170 = Sony's 3400x3468 was tried at 16:43 with Sony's display properties
// and looked twice as bad; 140 otherwise). psvr2-test/launch-steamvr.sh SCALE=<%> overrides it.
DEBUG_GET_ONCE_NUM_OPTION(ovrn_scale_percentage, "XRT_COMPOSITOR_SCALE_PERCENTAGE", 0)
//! Monado's switch for its simulated system: the only case the backend takes a headset that isn't a PS VR2.
/*!
 * Playspace trace (OVRN_PLAYSPACE_TRACE=1): every 33 ms the head, both controllers' grip and aim poses and triggers,
 * and once a second SteamVR's standing and setup-standing origins, to see what Playspace Setup draws from
 * (psvr2-test analysis replays the laser onto the floor against the committed walls).
 */
DEBUG_GET_ONCE_BOOL_OPTION(ovrn_playspace_trace, "OVRN_PLAYSPACE_TRACE", false)
/*!
 * Room recognition (a saved playspace placed where it was drawn, ovrn_reloc.hpp), on unless OVRN_ROOM_RECOGNITION=0.
 * Unrecognised, the default square stays, as without it. It recognised the room in replays of sessions that looked
 * around the same way, not yet in the user's later live sessions (2026-12-02 21:16-21:41: 0 packets located).
 */
DEBUG_GET_ONCE_BOOL_OPTION(ovrn_room_recognition, "OVRN_ROOM_RECOGNITION", true)
DEBUG_GET_ONCE_BOOL_OPTION(ovrn_simulated_enable, "SIMULATED_ENABLE", false)
// Seconds from vsync to photons / from photons to vblank (-1: 0.00136 / 0.0103 for the PS VR2, the values Sony's
// driver logs: "VsyncToPhotons: 0.001360, PhotonsToVblank: 0.010300", vrserver.txt 2026-11-17).
DEBUG_GET_ONCE_FLOAT_OPTION(ovrn_vsync_to_photons_s, "OVRN_VSYNC_TO_PHOTONS_S", -1.0f)
// The PS VR2's display properties and hidden-area mask as Sony's driver reports them (see headInfo), by group, to find
// which one makes SteamVR pace the game as with Sony's driver: "all", or a comma list of throttle, framerate, syslayer,
// texindex, supersample, dsc, edid, display, mask; "none": none. Tried all at once 2026-11-18 16:43 together with
// Sony's 3400x3468 render size: worse; 17:30 at 2000x2040: "first 20 s good, extended play bugs came back" (the
// game-side pacing problem fixed later). Default "all" since 2026-11-19: everything Sony's driver and PSVR2Toolkit
// report for the headset, so games see the same headset as with Sony's driver. OVRN_HIDDEN_AREA_FILE: another mask.
DEBUG_GET_ONCE_OPTION(ovrn_sony_props, "OVRN_SONY_PROPS", "all")
DEBUG_GET_ONCE_OPTION(ovrn_hidden_area_file, "OVRN_HIDDEN_AREA_FILE", NULL)
DEBUG_GET_ONCE_FLOAT_OPTION(ovrn_photons_to_vblank_s, "OVRN_PHOTONS_TO_VBLANK_S", -1.0f)
DEBUG_GET_ONCE_NUM_OPTION(ovrn_distortion_mesh_res, "OVRN_DISTORTION_MESH_RES", 80)
// Side of the square play area given to SteamVR, metres (psvr2-test/launch-steamvr.sh PLAY_AREA).
DEBUG_GET_ONCE_FLOAT_OPTION(ovrn_play_area_size, "OVRD_PLAY_AREA_SIZE", 2.0f)
// Sony's Sense render models and PS VR2 icons in the driver's resources (copied there by build-driver.sh, linked by
// launch-steamvr.sh): used when they're there. OVRD_PSSENSE_RENDER_MODELS / OVRD_PSVR2_SONY_ICONS = 0 or 1 override.
DEBUG_GET_ONCE_TRISTATE_OPTION(ovrn_pssense_render_models, "OVRD_PSSENSE_RENDER_MODELS")
DEBUG_GET_ONCE_TRISTATE_OPTION(ovrn_psvr2_sony_icons, "OVRD_PSVR2_SONY_ICONS")
// Driver direct mode's tuning (ovrn_direct_mode.hpp), the old plugin's defaults; the switch itself is DriverKit's
// DIRECT_MODE setting or OVRN_DIRECT_MODE (ovrn_settings.hpp).
DEBUG_GET_ONCE_BOOL_OPTION(ovrn_direct_mode_gpu_sync, "OVRN_DIRECT_MODE_GPU_SYNC", true)
DEBUG_GET_ONCE_BOOL_OPTION(ovrn_direct_mode_copy, "OVRN_DIRECT_MODE_COPY", true)
DEBUG_GET_ONCE_BOOL_OPTION(ovrn_direct_mode_hold, "OVRN_DIRECT_MODE_HOLD", true)
DEBUG_GET_ONCE_FLOAT_OPTION(ovrn_direct_mode_vsync_lead_ms, "OVRN_DIRECT_MODE_VSYNC_LEAD_MS", 12.0f)
DEBUG_GET_ONCE_NUM_OPTION(ovrn_direct_mode_layers, "OVRN_DIRECT_MODE_LAYERS", 8)
DEBUG_GET_ONCE_FLOAT_OPTION(ovrn_direct_mode_capture_s, "OVRN_DIRECT_MODE_CAPTURE", 0.0f)

namespace {

//! The driver's folder (<plugin>/bin/linux64/driver_monado_psvr2.so -> <plugin>), from where this library was loaded.
std::string
plugin_dir()
{
	Dl_info info = {};
	if (dladdr(reinterpret_cast<void *>(&plugin_dir), &info) == 0 || info.dli_fname == nullptr) {
		return {};
	}
	std::string p = info.dli_fname;
	for (int i = 0; i < 3; i++) {
		const size_t slash = p.rfind('/');
		if (slash == std::string::npos) {
			return {};
		}
		p.resize(slash);
	}
	return p;
}

bool
plugin_has(const char *relative)
{
	static const std::string dir = plugin_dir();
	struct stat st;
	return !dir.empty() && stat((dir + "/resources/" + relative).c_str(), &st) == 0;
}

//! Sony's Sense render models (resources/rendermodels/playstation_vr2_sense_*), unless the option says otherwise.
bool
use_sense_render_models()
{
	switch (debug_get_tristate_option_ovrn_pssense_render_models()) {
	case DEBUG_TRISTATE_ON: return true;
	case DEBUG_TRISTATE_OFF: return false;
	default:
		return plugin_has("rendermodels/playstation_vr2_sense_left") &&
		       plugin_has("rendermodels/playstation_vr2_sense_right");
	}
}

//! Sony's PS VR2 status icons (resources/icons/playstation_vr2/), unless the option says otherwise.
bool
use_sony_icons()
{
	switch (debug_get_tristate_option_ovrn_psvr2_sony_icons()) {
	case DEBUG_TRISTATE_ON: return true;
	case DEBUG_TRISTATE_OFF: return false;
	default: return plugin_has("icons/playstation_vr2/headset_status_off@2x.png");
	}
}

} // namespace

namespace ovrn {

namespace {

#ifdef _WIN32
/*!
 * Which libusb the headset is read with. Windows gives a program one DLL per name: if another SteamVR driver has loaded its
 * libusb-1.0.dll before us (PSVR2 Toolkit has one), ours is that one too.
 */
void
logLibusb()
{
	struct Version // libusb.h's libusb_version
	{
		uint16_t major, minor, micro, nano;
	};
	void *const lib = (void *)GetModuleHandleA("libusb-1.0.dll");
	const auto get = lib != nullptr ? (const Version *(__stdcall *)())dlsym(lib, "libusb_get_version") : nullptr;
	Dl_info info = {};
	if (get == nullptr || dladdr((void *)get, &info) == 0) {
		ovrd_log("ovrn: libusb: version not known\n");
		return;
	}
	const Version *v = get();
	ovrd_log("ovrn: libusb %u.%u.%u from %s\n", v->major, v->minor, v->micro, info.dli_fname);
}
#endif

//! One SteamVR input component of a controller and the Monado input it reads.
struct InputMap
{
	const char *path;
	enum xrt_input_name name;
	int component;       //!< 0: the value itself, 1: x of a 2D input, 2: y
	bool bool_as_scalar; //!< a Monado button given to SteamVR as a 0/1 value
};

/*!
 * PS VR2 Sense with Sony's input names (playstation_vr2_sense_controller_profile.json, as Sony's driver): L2/R2 the
 * trigger, L1/R1 the grip button (a click on the Sense, given as a 0/1 value as Sony's profile declares it), the
 * _sensor inputs the finger proximity, the face buttons, create/options and PS per hand.
 */
const InputMap kSenseLeft[] = {
    {"/input/l2/value", XRT_INPUT_PSSENSE_TRIGGER_VALUE, 0, false},
    {"/input/l2/touch", XRT_INPUT_PSSENSE_TRIGGER_TOUCH, 0, false},
    {"/input/l2_sensor/value", XRT_INPUT_PSSENSE_TRIGGER_PROXIMITY_FLOAT, 0, false},
    {"/input/l1/value", XRT_INPUT_PSSENSE_SQUEEZE_CLICK, 0, true},
    {"/input/l1/touch", XRT_INPUT_PSSENSE_SQUEEZE_TOUCH, 0, false},
    {"/input/l1_sensor/value", XRT_INPUT_PSSENSE_SQUEEZE_PROXIMITY_FLOAT, 0, false},
    {"/input/left_stick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},
    {"/input/left_stick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},
    {"/input/left_stick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false},
    {"/input/left_stick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false},
    {"/input/square/click", XRT_INPUT_PSSENSE_SQUARE_CLICK, 0, false},
    {"/input/square/touch", XRT_INPUT_PSSENSE_SQUARE_TOUCH, 0, false},
    {"/input/triangle/click", XRT_INPUT_PSSENSE_TRIANGLE_CLICK, 0, false},
    {"/input/triangle/touch", XRT_INPUT_PSSENSE_TRIANGLE_TOUCH, 0, false},
    {"/input/create/click", XRT_INPUT_PSSENSE_SHARE_CLICK, 0, false},
    {"/input/left_ps/click", XRT_INPUT_PSSENSE_PS_CLICK, 0, false},
};
const InputMap kSenseRight[] = {
    {"/input/r2/value", XRT_INPUT_PSSENSE_TRIGGER_VALUE, 0, false},
    {"/input/r2/touch", XRT_INPUT_PSSENSE_TRIGGER_TOUCH, 0, false},
    {"/input/r2_sensor/value", XRT_INPUT_PSSENSE_TRIGGER_PROXIMITY_FLOAT, 0, false},
    {"/input/r1/value", XRT_INPUT_PSSENSE_SQUEEZE_CLICK, 0, true},
    {"/input/r1/touch", XRT_INPUT_PSSENSE_SQUEEZE_TOUCH, 0, false},
    {"/input/r1_sensor/value", XRT_INPUT_PSSENSE_SQUEEZE_PROXIMITY_FLOAT, 0, false},
    {"/input/right_stick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},
    {"/input/right_stick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},
    {"/input/right_stick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false},
    {"/input/right_stick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false},
    {"/input/cross/click", XRT_INPUT_PSSENSE_CROSS_CLICK, 0, false},
    {"/input/cross/touch", XRT_INPUT_PSSENSE_CROSS_TOUCH, 0, false},
    {"/input/circle/click", XRT_INPUT_PSSENSE_CIRCLE_CLICK, 0, false},
    {"/input/circle/touch", XRT_INPUT_PSSENSE_CIRCLE_TOUCH, 0, false},
    {"/input/options/click", XRT_INPUT_PSSENSE_OPTIONS_CLICK, 0, false},
    {"/input/right_ps/click", XRT_INPUT_PSSENSE_PS_CLICK, 0, false},
};
constexpr size_t kSenseInputs = sizeof(kSenseLeft) / sizeof(kSenseLeft[0]);

class MonadoBackend : public Backend
{
public:
	~MonadoBackend() override
	{
		stop();
	}

	bool
	start(std::string *why) override
	{
		/*
		 * PS VR2 head position aided by the accelerometer under SteamVR, as the previous plugin (replays of the
		 * 2026-11-18 recordings: position jitter while turning p90 0.13-0.15 -> 0.08-0.10 mm at SteamVR's
		 * prediction). The driver's own default too since 2026-12-22; PSVR2_ACCEL_FUSION=0 turns it off here.
		 */
		setenv("PSVR2_ACCEL_FUSION", "1", 0);
		ovrd_log_init(vr::VRDriverLog());
#ifdef _WIN32
		if (xrt::auxiliary::os::env_path_lost("LOCALAPPDATA")) {
			ovrd_log("ovrn: your user folder has letters that Windows' code page %u doesn't have: settings, calibrations and "
			         "the saved playspace in it can't be found or saved\n",
			         GetACP());
		}
		logLibusb();
		ovrd_log("ovrn: SteamVR's unpublished interfaces: %s\n",
		         steamvr_internal_wanted()
		             ? "used if this SteamVR's are as known (checked once per session, see the check's line)"
		             : "off (STEAMVR_INTERNAL=0 in DriverKit's settings or OVRN_STEAMVR_INTERNAL=0): Room View may stay "
		               "without a picture, and a playspace drawn in SteamVR isn't saved");
#endif
		/*
		 * The room, before any device is added: playspace mode (see OvrdRoom::init), the playspace handed to SteamVR as
		 * JSON as the Steam Frame's PC driver does, SteamVR's own chaperone file left alone. Before that (until
		 * 2026-12-02) the driver kept rooms in SteamVR's file in universes of its own (kSessionUniverse for this
		 * session, kRoomUniverse once a floor capture anchored the room); and until 2026-11-19 in a file of its own
		 * (<config>/monado_psvr2/chaperone_info.vrchap), which SteamVR couldn't save Room Setup's result into ("Failed
		 * to presiste chaperone data"). A room left in that old file is still copied into SteamVR's once, below.
		 */
		const std::string global = ovrd_room_chaperone_path();
		if (!global.empty()) {
			const std::string old_file = global.substr(0, global.rfind('/')) + "/monado_psvr2/chaperone_info.vrchap";
			struct stat st;
			if (stat(old_file.c_str(), &st) == 0) {
				std::string note;
				const std::string room_id = std::to_string(kRoomUniverse);
				ovrd_room_migrate_universe(old_file, global, room_id.c_str(), &note);
				const std::string done = old_file + ".moved-to-steamvr";
				const bool renamed = XRT_RENAME(old_file.c_str(), done.c_str()) == 0;
				ovrd_log("Room: the driver's old chaperone file: %s; %s\n", note.c_str(),
				         renamed ? ("renamed to " + done).c_str() : "could not rename it");
			}
		}
		const float play_area = debug_get_float_option_ovrn_play_area_size();
		// Empty path: the room code uses SteamVR's own file (openvrpaths.vrpath's config folder).
		// Playspace mode: the playspace handed to SteamVR as the Steam Frame's PC driver does (see OvrdRoom::init).
		m_room.init(play_area, play_area, std::string(), kRoomUniverse, kSessionUniverse, true);
		m_handTrackingWanted = driverkitSetting("HAND_TRACKING") == "1";
		/*
		 * Recalibrate cameras (DriverKit's setting): the controller tracker measures this headset's camera
		 * calibration again (head_rig_calibration.hpp; a headset without one is measured by itself anyway). Read by
		 * the tracker when the headset's calibration block arrives, after this; a launch's own
		 * T_CONSTELLATION_HEAD_CALIB_RECALIBRATE wins.
		 */
		if (getenv("T_CONSTELLATION_HEAD_CALIB_RECALIBRATE") == nullptr &&
		    driverkitSetting("CAMERA_RECALIBRATE") == "1") {
			setenv("T_CONSTELLATION_HEAD_CALIB_RECALIBRATE", "1", 1);
		}
		ovrd_log("ovrn: recalibrate cameras %s\n",
		         getenv("T_CONSTELLATION_HEAD_CALIB_RECALIBRATE") != nullptr &&
		                 std::string(getenv("T_CONSTELLATION_HEAD_CALIB_RECALIBRATE")) == "1"
		             ? "on: the controller tracker measures the headset cameras' calibration again while you play"
		             : "off (the saved camera calibration is used; a headset without one is measured once by itself)");
#ifdef XRT_FEATURE_RECOLOR_CAMERA
		/*
		 * Recolor (DriverKit's setting, experimental): colour for the camera picture in mixed reality games, drawn
		 * by Monado's compositor, so only in direct mode (in SteamVR's own mode its compositor draws Room View from
		 * the pictures, which recolor doesn't reach). A launch's own RECOLOR_CAMERA wins.
		 */
		if (getenv("RECOLOR_CAMERA") == nullptr && driverkitSetting("RECOLOR") == "1") {
			setenv("RECOLOR_CAMERA", "1", 1);
		}
		ovrd_log("ovrn: recolor %s\n",
		         getenv("RECOLOR_CAMERA") != nullptr && std::string(getenv("RECOLOR_CAMERA")) == "1"
		             ? "on: the camera picture in colour (SteamVR's camera views; in direct mode mixed reality games too)"
		             : "off");
#endif
#ifdef XRT_BUILD_DRIVER_PSVR2
		psvr2_hand_tracking_want(m_handTrackingWanted);
#endif
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
		ovrd_log("ovrn: hand tracking (experimental) %s (DriverKit's setting, %s)\n",
		         m_handTrackingWanted ? "on: the cameras track bare hands while a controller is off" : "off",
		         driverkitSettingsPath().c_str());
#else
		// A DriverKit build without OpenCV and onnxruntime has no Mercury: say so instead of "on".
		ovrd_log("ovrn: hand tracking (experimental) %s (DriverKit's setting, %s)\n",
		         m_handTrackingWanted ? "is on in DriverKit, but this driver was built without hand tracking (Compile "
		                                "Driver with Compile hand tracking ticked)"
		                              : "off (and not in this build)",
		         driverkitSettingsPath().c_str());
#endif
		if (xrt_instance_create(NULL, &m_xinst) != XRT_SUCCESS) {
			*why = "xrt_instance_create failed";
			return false;
		}
		// Devices only (SteamVR owns the display), except in driver direct mode: then with Monado's compositor too.
		std::string direct_source;
		const bool direct = direct_mode_wanted(&direct_source);
#ifdef XRT_BUILD_DRIVER_PSVR2
		// The cameras for that compositor (DirectRoom), without WayVR's sky.
		std::string camera_source, camera_invalid;
		const bool room = direct && camera_mode(&camera_source, &camera_invalid) == CameraMode::On;
		t_builder_psvr2_set_passthrough(room);
		if (room) {
			setenv("PSVR2_SKYBOX", "none", 1);
		}
#endif
		xrt_result_t xret = xrt_instance_create_system(m_xinst, &m_xsys, &m_xsysd, &m_xso, direct ? &m_xsysc : NULL);
		if (direct && (xret < 0 || m_xsysc == NULL)) {
			ovrd_log("ovrn: direct mode (%s): Monado's compositor didn't start (%d), SteamVR drives the display as "
			         "usual\n",
			         direct_source.c_str(), (int)xret);
			destroySystem();
#ifdef XRT_BUILD_DRIVER_PSVR2
			t_builder_psvr2_set_passthrough(false);
#endif
			xret = xrt_instance_create_system(m_xinst, &m_xsys, &m_xsysd, &m_xso, NULL);
		}
		if (xret < 0 || m_xsysd == NULL || m_xsysd->static_roles.head == NULL || m_xsysd->static_roles.head->hmd == NULL) {
			*why = "no headset found by Monado";
			stop();
			return false;
		}
		/*
		 * Only the PS VR2. With none found, Monado's general fallback (its auto probers, the simulated headset last)
		 * offers a "Simulated HMD", and SteamVR then ran games on that fake 1280x720 headset (2026-11-22 11:34: a
		 * game's Proton, its OpenXR "wineopenxr test instance", started SteamVR while the headset wasn't found).
		 * Failing here makes SteamVR report no headset instead. SIMULATED_ENABLE, Monado's own switch for its
		 * simulated system (set by the driver harness), still allows the simulated headset.
		 */
		if (m_xsysd->static_roles.head->name != XRT_DEVICE_PSVR2 && !debug_get_bool_option_ovrn_simulated_enable()) {
			ovrd_log("ovrn: no PS VR2 headset found (Monado offered \"%s\" instead): reporting no headset to SteamVR\n",
			         m_xsysd->static_roles.head->str);
			*why = "no PS VR2 headset found";
			stop();
			return false;
		}
		m_head = m_xsysd->static_roles.head;
		struct xrt_system_roles roles = XRT_SYSTEM_ROLES_INIT;
		xrt_system_devices_get_roles(m_xsysd, &roles);
		if (roles.left >= 0 && roles.left < XRT_SYSTEM_MAX_DEVICES) {
			m_hand[0] = m_xsysd->static_xdevs[roles.left];
		}
		if (roles.right >= 0 && roles.right < XRT_SYSTEM_MAX_DEVICES) {
			m_hand[1] = m_xsysd->static_xdevs[roles.right];
		}
		// SteamVR's room setup places the devices: no offset of Monado's own.
		struct xrt_vec3 offset = {0, 0, 0};
		u_builder_setup_tracking_origins(m_head, NULL, m_hand[0], m_hand[1], NULL, &offset);
		m_room.set_hmd(m_head);
		startRoomRecognition();
		for (int i = 0; i < 2; i++) {
			struct xrt_device *h = m_hand[i];
			if (h != NULL && h->name != XRT_DEVICE_PSSENSE) {
				ovrd_log("ovrn: %s controller '%s' is not a PS VR2 Sense controller, not exposed\n",
				         i == 0 ? "left" : "right", h->str);
				m_hand[i] = NULL;
			}
		}
		readEyes(m_eyes);
		if (m_xsysc != NULL) {
			startDirectMode(direct_source);
		} else {
			ovrd_log("ovrn: direct mode off (%s): SteamVR drives the headset's display\n", direct_source.c_str());
			startRecolorHost();
		}
		startEyeTracking();
#ifdef OVRN_CONTROLLER_HOTPLUG
		startHotplug();
#endif
		return true;
	}

	/*!
	 * Recolor in SteamVR's own mode (direct mode off): Monado's compositor doesn't run, so recolor runs on its own
	 * Vulkan device (comp_recolor_host) on the headset's camera pictures, and their colour goes to the pictures SteamVR
	 * gets (ovrn_camera.hpp colourChroma), for SteamVR's own camera views (Room View).
	 */
	void
	startRecolorHost()
	{
#ifdef XRT_FEATURE_RECOLOR_CAMERA
		const char *on = getenv("RECOLOR_CAMERA");
		if (on == nullptr || strcmp(on, "1") != 0 || m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return;
		}
		if (comp_recolor_host_create == nullptr) {
			return;
		}
		if (!psvr2_hmd_enable_passthrough(m_head) || m_head->hmd == NULL || m_head->hmd->passthrough == NULL) {
			ovrd_log("ovrn: recolor: the headset's camera pictures for recolor couldn't be set up: SteamVR's camera "
			         "views stay grey\n");
			return;
		}
		m_recolorHost = comp_recolor_host_create(m_head->hmd->passthrough);
		ovrd_log("ovrn: recolor in SteamVR's own mode: %s\n",
		         m_recolorHost != NULL ? "running on its own GPU device; SteamVR's camera views get colour"
		                               : "couldn't start (see Monado's lines): SteamVR's camera views stay grey");
#endif
	}

	OvrnDirectMode *
	directMode() override
	{
		return m_direct.get();
	}

	void
	stop() override
	{
#ifdef OVRN_CONTROLLER_HOTPLUG
		stopHotplug();
#endif
		if (m_eyeTracking && m_head != NULL) {
			xrt_device_end_feature(m_head, XRT_DEVICE_FEATURE_EYE_TRACKING);
		}
		m_eyeTracking = false;
		// The Sense controllers' Bluetooth addresses (their serials), to disconnect them once their devices are gone.
		std::vector<std::string> sense;
		for (int i = 0; i < 2; i++) {
			struct xrt_device *x = m_hand[i] != NULL ? m_hand[i].load() : NULL;
#ifdef OVRN_CONTROLLER_HOTPLUG
			if (x == NULL) {
				x = m_late[i].load();
			}
#endif
			if (x != NULL && x->name == XRT_DEVICE_PSSENSE && is_bluetooth_address(x->serial)) {
				sense.push_back(x->serial);
			}
		}
		stopRoomRecognition(); // before the headset goes: it saves this session's map
#ifdef XRT_FEATURE_RECOLOR_CAMERA
		// Before the headset: it takes the headset's camera pictures.
		if (m_recolorHost != NULL && comp_recolor_host_destroy != nullptr) {
			comp_recolor_host_destroy(&m_recolorHost);
		}
#endif
		// Direct mode's threads and images, then Monado's compositor, before the devices it shows the head of.
		m_direct.reset();
		stopDirectModeCompositor();
		m_head = NULL;
		m_hand[0] = m_hand[1] = NULL;
		if (m_xso != NULL) {
			xrt_space_overseer_destroy(&m_xso);
		}
		if (m_xsysd != NULL) {
			xrt_system_devices_destroy(&m_xsysd);
		}
#ifdef OVRN_CONTROLLER_HOTPLUG
		// Late controllers: their devices went with the system's (appended to it, after the headset, as the
		// builder's), then their frame nodes, as the system frees its own after its devices.
		xrt_frame_context_destroy_nodes(&m_lateFctx);
#endif
		if (m_xsys != NULL) {
			xrt_system_destroy(&m_xsys);
		}
		if (m_xinst != NULL) {
			xrt_instance_destroy(&m_xinst);
		}
		/*
		 * SteamVR closed: disconnect the Sense controllers so they don't stay on (as Sony's driver does). DriverKit's
		 * launcher did this with bluetoothctl only for a SteamVR it started; this covers SteamVR started from Steam.
		 */
		for (const std::string &address : sense) {
			std::string why;
			if (bluetooth_disconnect(address, &why)) {
				ovrd_log("ovrn: Sense controller %s disconnected (SteamVR closed)\n", address.c_str());
			} else {
				ovrd_log("ovrn: Sense controller %s not disconnected: %s\n", address.c_str(), why.c_str());
			}
		}
	}

	const char *
	name() const override
	{
		return "monado";
	}

	DeviceInfo
	headInfo() override
	{
		DeviceInfo d;
		if (m_head->name == XRT_DEVICE_PSVR2) {
			d.manufacturer = "Sony Interactive Entertainment";
			d.model = "PlayStation VR2";
		} else {
			d.manufacturer = "Monado";
			d.model = m_head->str;
		}
		d.serial = m_head->serial[0] != '\0' ? m_head->serial : m_head->str;
		if (m_head->name == XRT_DEVICE_PSVR2) {
			// As Sony's driver presents it, so SteamVR recognises the headset as a PS VR2.
			d.controller_type = "playstation_vr2_hmd";
			d.input_profile = "{monado_psvr2}/input/playstation_vr2_profile.json";
			if (use_sony_icons()) {
				const char *dir = "{monado_psvr2}/icons/playstation_vr2/headset_status_";
				d.string_props = {
				    {vr::Prop_NamedIconPathDeviceOff_String, std::string(dir) + "off@2x.png"},
				    {vr::Prop_NamedIconPathDeviceSearching_String, std::string(dir) + "searching@2x.gif"},
				    {vr::Prop_NamedIconPathDeviceSearchingAlert_String, std::string(dir) + "searching@2x.gif"},
				    {vr::Prop_NamedIconPathDeviceReady_String, std::string(dir) + "ready@2x.png"},
				    {vr::Prop_NamedIconPathDeviceReadyAlert_String, std::string(dir) + "ready@2x.png"},
				    {vr::Prop_NamedIconPathDeviceNotReady_String, std::string(dir) + "error@2x.png"},
				    {vr::Prop_NamedIconPathDeviceStandby_String, std::string(dir) + "standby@2x.png"},
				};
			}
			// What Sony's driver reports for this display and we don't by default (tools/vrdisplaydump of a SteamVR
			// session with Sony's driver and the test game, 2026-11-18 16:30, logs/display-sony-20261118-163024.txt).
			// Not copied: the proximity sensor (1025) and eye gaze (6009), which this driver doesn't provide.
			const std::string groups = std::string(",") + debug_get_option_ovrn_sony_props() + ",";
			auto want = [&](const char *g) {
				return groups.find(",all,") != std::string::npos ||
				       groups.find(std::string(",") + g + ",") != std::string::npos;
			};
			if (want("throttle")) {
				d.bool_props.push_back({vr::Prop_Hmd_SupportsAppThrottling_Bool, true});
			}
			if (want("framerate")) {
				d.bool_props.push_back({vr::Prop_DisplaySupportsRuntimeFramerateChange_Bool, true});
			}
			if (want("syslayer")) {
				d.bool_props.push_back({vr::Prop_ForceSystemLayerUseAppPoses_Bool, true});
			}
			if (want("texindex")) {
				d.bool_props.push_back({2116 /* Prop_Hmd_AllowsClientToControlTextureIndex */, true});
			}
			if (want("supersample")) {
				d.bool_props.push_back({2115 /* Prop_Hmd_AllowSupersampleFiltering_Bool */, true});
			}
			if (want("dsc")) {
				// Reserved in this header; newer ones: display stream compression version, slice count, bits per pixel
				// x 16.
				d.int_props.push_back({2110, 17});
				d.int_props.push_back({2111, 4});
				d.int_props.push_back({2112, 160});
			}
#ifdef _WIN32
			// Whatever OVRN_SONY_PROPS says: SteamVR on Windows finds the headset's display by these.
			static const edid::Ids ids = [] {
				std::string source;
				const edid::Ids i = edid::headset(&source);
				ovrd_log("ovrn: the headset's display is Vid=0x%04X Pid=0x%04X (%s)\n", i.vendor, i.product,
				         source.c_str());
				return i;
			}();
			d.int_props.push_back({vr::Prop_EdidVendorID_Int32, ids.vendor});
			d.int_props.push_back({vr::Prop_EdidProductID_Int32, ids.product});
#else
			if (want("edid")) {
				d.int_props.push_back({vr::Prop_EdidVendorID_Int32, 55629});
				d.int_props.push_back({vr::Prop_EdidProductID_Int32, 49671});
			}
#endif
			if (want("display")) {
				d.bool_props.push_back({vr::Prop_DisplayAllowNightMode_Bool, true});
				d.bool_props.push_back({vr::Prop_DisplaySupportsAnalogGain_Bool, true});
				d.float_props = {
				    {vr::Prop_DisplayMinAnalogGain_Float, kAnalogGainMin},
				    {vr::Prop_DisplayMaxAnalogGain_Float, kAnalogGainMax},
				    {vr::Prop_DashboardScale_Float, 0.9f},
				    {vr::Prop_IpdUIRangeMinMeters_Float, 0.059f},
				    {vr::Prop_IpdUIRangeMaxMeters_Float, 0.072f},
				};
			}
			if (want("mask")) {
				// Sony's hidden-area mask (22.3% of each eye's render target), saved from that dump.
				const char *env = debug_get_option_ovrn_hidden_area_file();
#ifdef _WIN32
				const char *xdg = getenv("LOCALAPPDATA"); // its counterpart, as u_file.cpp
#else
				const char *xdg = getenv("XDG_CONFIG_HOME");
#endif
				const char *home = getenv("HOME");
				if (env != NULL && env[0] != '\0') {
					d.hidden_area_file = strcmp(env, "none") == 0 ? "" : env;
				} else if (xdg != NULL && xdg[0] != '\0') {
					d.hidden_area_file = std::string(xdg) + "/monado/psvr2-hidden-area.txt";
				} else if (home != NULL) {
					d.hidden_area_file = std::string(home) + "/.config/monado/psvr2-hidden-area.txt";
				}
			}
			if (groups != ",," && groups != ",none,") {
				ovrd_log("ovrn: Sony display properties (OVRN_SONY_PROPS): %s, %zu set\n", debug_get_option_ovrn_sony_props(),
				         d.bool_props.size() + d.int_props.size() + d.float_props.size() +
				             (d.hidden_area_file.empty() ? 0 : 1));
			}
		}
		return d;
	}

	DisplayInfo
	display() override
	{
		const struct xrt_hmd_parts *hmd = m_head->hmd;
		const bool psvr2 = m_head->name == XRT_DEVICE_PSVR2;
		DisplayInfo d;
		d.width = hmd->screens[0].w_pixels;
		d.height = hmd->screens[0].h_pixels;
		const double hz = 1e9 / (double)hmd->screens[0].nominal_frame_interval_ns;
		d.refresh_hz = (std::isfinite(hz) && hz > 1.0 && hz < 1000.0) ? hz : 60.0;
		float v2p = debug_get_float_option_ovrn_vsync_to_photons_s();
		d.vsync_to_photons_s = v2p >= 0.0f ? v2p : (psvr2 ? 0.00136 : 0.011);
		/*
		 * Sony's 10.3 ms is from a 90 Hz session (89.91 Hz, an 11.12 ms frame); at 119.88 Hz a frame is only 8.34 ms,
		 * so it's scaled with the frame time (7.7 ms there) rather than reported longer than a frame.
		 */
		float p2v = debug_get_float_option_ovrn_photons_to_vblank_s();
		d.photons_to_vblank_s = p2v >= 0.0f ? p2v : (psvr2 ? 0.0103 * (89.91 / d.refresh_hz) : -1.0);
		if (psvr2) {
			// The panel's two VR modes (EDID: 4000x2040 at 89.91 and 119.88 Hz). Sent with
			// Prop_DisplaySupportsRuntimeFramerateChange_Bool: without the list, SteamVR set the frame rate to 90
			// while the panel ran at 119.88 Hz (2026-11-26 21:35, "Updated HMD Prop_DisplayFrequency_Float to
			// 90.000000"), so frames were paced for 90 Hz on a 120 Hz panel: judder and 16% dropped frames.
			d.available_rates = {89.91f, 119.88f};
		}
		d.distortion_mesh_resolution = (int)debug_get_num_option_ovrn_distortion_mesh_res();
		int scale = (int)debug_get_num_option_ovrn_scale_percentage();
		if (scale <= 0) {
			// 140%, as Monado's own compositor renders for OpenXR apps (comp_settings.c): 2800x2856 per eye on the
			// PS VR2. OpenXR looked sharper at "the same" size until 2026-11-18 showed it wasn't (2800 vs 2000).
			scale = 140;
		}
		Pose eyes[2];
		{
			std::lock_guard<std::mutex> lock(m_eyeMutex);
			eyes[0] = m_eyes[0];
			eyes[1] = m_eyes[1];
		}
		for (int e = 0; e < 2; e++) {
			EyeInfo &eye = d.eye[e];
			eye.viewport_x = hmd->views[e].viewport.x_pixels;
			eye.viewport_y = hmd->views[e].viewport.y_pixels;
			eye.viewport_w = hmd->views[e].viewport.w_pixels;
			eye.viewport_h = hmd->views[e].viewport.h_pixels;
			eye.render_w = (uint32_t)(hmd->views[0].display.w_pixels * (scale / 100.0f));
			eye.render_h = (uint32_t)(hmd->views[0].display.h_pixels * (scale / 100.0f));
			const struct xrt_fov &f = hmd->distortion.fov[e];
			eye.fov = {f.angle_left, f.angle_right, f.angle_up, f.angle_down};
			eye.eye_in_head = eyes[e];
		}
		return d;
	}

	bool
	eyePoses(Pose out[2]) override
	{
		Pose now[2];
		readEyes(now);
		std::lock_guard<std::mutex> lock(m_eyeMutex);
		const bool changed = fabs(now[0].position.x - m_eyes[0].position.x) > 1e-5 ||
		                     fabs(now[1].position.x - m_eyes[1].position.x) > 1e-5;
		if (changed) {
			m_eyes[0] = now[0];
			m_eyes[1] = now[1];
			out[0] = now[0];
			out[1] = now[1];
		}
		return changed;
	}

	bool
	headPose(int64_t at_ns, TrackedPose *out) override
	{
		if (!devicePose(m_head, XRT_INPUT_GENERIC_HEAD_POSE, at_ns, out)) {
			return false;
		}
		if (out->position_valid) {
			// The room watches the head for its tracking world being replaced, and for the capture's checks.
			struct xrt_vec3 p = {(float)out->pose.position.x, (float)out->pose.position.y,
			                     (float)out->pose.position.z};
			m_room.note_head(p, now_ns());
		}
		return true;
	}

	bool
	distortion(int eye, float u, float v, DistortionUv *out) override
	{
		// The view's 2x2 rotation, on u, v scaled to [-1, 1].
		const struct xrt_vec2 *rot = m_head->hmd->views[eye].rot.vecs;
		float ru = rot[0].x * (u * 2 - 1) + rot[0].y * (v * 2 - 1);
		float rv = rot[1].x * (u * 2 - 1) + rot[1].y * (v * 2 - 1);
		ru = (ru + 1) / 2;
		rv = (rv + 1) / 2;
		struct xrt_uv_triplet d;
		if (m_head->compute_distortion == NULL ||
		    m_head->compute_distortion(m_head, (uint32_t)eye, ru, rv, &d) != XRT_SUCCESS) {
			*out = {{ru, rv}, {ru, rv}, {ru, rv}};
			return true;
		}
		*out = {{d.r.x, d.r.y}, {d.g.x, d.g.y}, {d.b.x, d.b.y}};
		return true;
	}

	bool
	hasController(Hand hand) override
	{
		return m_hand[(int)hand] != NULL;
	}

	//! A Sense controller that was there but whose connection ended (turned off, out of range) isn't connected.
	bool
	controllerConnected(Hand hand) override
	{
		struct xrt_device *xdev = m_hand[(int)hand];
		if (xdev == NULL) {
			return false;
		}
#ifdef XRT_BUILD_DRIVER_PSSENSE
		if (xdev->name == XRT_DEVICE_PSSENSE && pssense_is_disconnected(xdev)) {
			return false;
		}
#endif
		return true;
	}

	/*!
	 * The Sense controllers as Sony's driver presents them, so SteamVR and apps recognise them: controller type
	 * playstation_vr2_sense, Sony's input names, and a remapping in the profile that lets apps with only Touch, Index,
	 * Vive or simple controller bindings use them.
	 */
	DeviceInfo
	controllerInfo(Hand hand) override
	{
		struct xrt_device *xdev = m_hand[(int)hand];
		const bool left = hand == Hand::Left;
		DeviceInfo d;
		d.manufacturer = "Sony Interactive Entertainment";
		d.model = left ? "PlayStation VR2 Sense Left" : "PlayStation VR2 Sense Right";
		d.serial = xdev->serial[0] != '\0' ? xdev->serial : xdev->str;
		if (d.serial == headInfo().serial || d.serial == std::string(m_hand[left ? 1 : 0] ? m_hand[left ? 1 : 0].load()->serial : "")) {
			d.serial += left ? "-left" : "-right";
		}
		d.controller_type = "playstation_vr2_sense";
		// The controller type stays the Sense's own; only the profile's legacy binding (what legacy games are
		// shown) differs per mode. A game's own binding in SteamVR still takes priority over this default.
		legacyMode(&d.legacy_mode, &d.legacy_mode_source);
		const std::string profile = "{monado_psvr2}/input/playstation_vr2_sense_controller_profile";
		d.input_profile = d.legacy_mode == "touch" ? profile + ".json" : profile + "_" + d.legacy_mode + ".json";
		d.grip_in_root = gripInRoot(hand);
		if (use_sense_render_models()) {
			d.render_model = left ? "{monado_psvr2}playstation_vr2_sense_left" : "{monado_psvr2}playstation_vr2_sense_right";
		} else {
			d.render_model = left ? "oculus_cv1_controller_left" : "oculus_cv1_controller_right";
		}
		if (use_sony_icons()) {
			const std::string dir =
			    std::string("{monado_psvr2}/icons/playstation_vr2/") + (left ? "left" : "right") + "_controller_status_";
			d.string_props = {
			    {vr::Prop_NamedIconPathDeviceOff_String, dir + "off@2x.png"},
			    {vr::Prop_NamedIconPathDeviceSearching_String, dir + "searching@2x.gif"},
			    {vr::Prop_NamedIconPathDeviceSearchingAlert_String, dir + "searching@2x.gif"},
			    {vr::Prop_NamedIconPathDeviceReady_String, dir + "ready@2x.png"},
			    {vr::Prop_NamedIconPathDeviceReadyAlert_String, dir + "ready@2x.png"},
			    {vr::Prop_NamedIconPathDeviceNotReady_String, dir + "error@2x.png"},
			    {vr::Prop_NamedIconPathDeviceStandby_String, dir + "standby@2x.png"},
			    {vr::Prop_NamedIconPathDeviceAlertLow_String, dir + "ready_low@2x.png"},
			};
		}
		return d;
	}

	/*!
	 * The controller's SteamVR root, as Sony's driver reports it: SteamVR places Sony's render model and the input
	 * profile's poses (handgrip, tip, aim) relative to it. Monado gives the OpenXR grip, 10 cm further along the
	 * controller and tilted 20.6 deg; reported as the root, the drawn controller sat ~11 cm off its real LEDs (LED
	 * model vs Sony's mesh: 82 mm median off as the grip, 1.3 mm as the root).
	 */
	bool
	controllerPose(Hand hand, int64_t at_ns, TrackedPose *out) override
	{
		struct xrt_device *xdev = m_hand[(int)hand];
		TrackedPose grip;
		if (xdev == NULL || !devicePose(xdev, XRT_INPUT_PSSENSE_GRIP_POSE, at_ns, &grip)) {
			return false;
		}
		*out = root_from_grip(grip, gripInRoot(hand));
		return true;
	}

	//! DriverKit's settings file (ovrn_settings.hpp).
	static std::string
	driverkitSettingsPath()
	{
		return driverkit_settings_path();
	}

	/*!
	 * What legacy games are shown on the Sense controllers: OVRN_LEGACY_CONTROLLER (DriverKit's launch), else
	 * LEGACY_CONTROLLER in DriverKit's settings file (SteamVR started from Steam), else touch. touch, vive, knuckles
	 * or native; anything else is logged and treated as touch.
	 */
	static void
	legacyMode(std::string *out_mode, std::string *out_source)
	{
		const char *env = getenv("OVRN_LEGACY_CONTROLLER");
		std::string mode = env != nullptr ? env : "";
		std::string source = "OVRN_LEGACY_CONTROLLER";
		if (mode.empty()) {
			mode = driverkitSetting("LEGACY_CONTROLLER");
			source = "DriverKit's setting";
		}
		if (mode.empty()) {
			mode = "touch";
			source = "default";
		}
		if (mode != "touch" && mode != "vive" && mode != "knuckles" && mode != "native") {
			ovrd_log("ovrn: legacy controller mode '%s' (%s) is not touch, vive, knuckles or native: using "
			         "touch\n",
			         mode.c_str(), source.c_str());
			mode = "touch";
			source = "default, the setting wasn't valid";
		}
		*out_mode = mode;
		*out_source = source;
	}

	static std::string
	driverkitSetting(const char *key)
	{
		return driverkit_setting(key);
	}

	/*!
	 * Hands are tracked while a controller is off (never connected, turned off, out of range), so the cameras and
	 * Mercury only work when hands can be used; both controllers on switches it off again (RunFrame thread).
	 */
	void
	switchHandTracking()
	{
		// Only with the hand tracker built in (onnxruntime, OpenCV): DriverKit's minimal build has neither.
#if defined(XRT_BUILD_DRIVER_PSVR2) && defined(XRT_BUILD_DRIVER_HANDTRACKING)
		if (!m_handTrackingWanted || m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return;
		}
		struct xrt_device *ht = psvr2_hmd_get_hand_tracker(m_head);
		if (ht == NULL) {
			return;
		}
		const bool on = !controllerConnected(Hand::Left) || !controllerConnected(Hand::Right);
		if (on != m_handTrackingOn) {
			m_handTrackingOn = on;
			psvr2_hand_tracking_set_active(ht, on);
			ovrd_log("ovrn: hand tracking %s\n", on ? "on (a controller is off)" : "off (both controllers are on)");
		}
#endif
	}

	bool
	handTrackingOn() override
	{
		return m_handTrackingOn;
	}

	//! The hand tracking device for a hand (optical hand tracking from the headset's cameras), or NULL.
	struct xrt_device *
	handTracker(Hand hand) const
	{
		if (m_xsysd == NULL) {
			return NULL;
		}
		return hand == Hand::Left ? m_xsysd->static_roles.hand_tracking.unobstructed.left
		                          : m_xsysd->static_roles.hand_tracking.unobstructed.right;
	}

	bool
	hasHandTracking() override
	{
		return handTracker(Hand::Left) != NULL || handTracker(Hand::Right) != NULL;
	}

	/*!
	 * The tracked hand from Monado's hand tracking (xrt_hand_joint_set: the hand pose in the tracker's space, the
	 * joints relative to it), in the backend's tracking space like the device poses (the tracking origin's offset
	 * applied). The tracker answers from its latest result without waiting for a camera frame.
	 */
	std::string
	handTrackingProfile() override
	{
#if defined(XRT_BUILD_DRIVER_PSVR2) && defined(XRT_BUILD_DRIVER_HANDTRACKING)
		if (m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return {};
		}
		const char *p = psvr2_hand_tracking_get_profile(psvr2_hmd_get_hand_tracker(m_head));
		return p != NULL ? p : "";
#else
		return {};
#endif
	}

	bool
	handGestures(Hand hand, gest::Sample *out) override
	{
		*out = gest::Sample{};
#if defined(XRT_BUILD_DRIVER_PSVR2) && defined(XRT_BUILD_DRIVER_HANDTRACKING)
		if (m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return false;
		}
		struct xrt_device *ht = psvr2_hmd_get_hand_tracker(m_head);
		struct t_hand_gestures g = {};
		if (ht == NULL || !psvr2_hand_tracking_get_gestures(ht, hand == Hand::Left ? 0 : 1, &g)) {
			return false;
		}
		out->valid = g.valid;
		out->timestamp_ns = g.timestamp_ns;
		out->confidence = g.confidence;
		out->pinch_distance_normalized = g.pinch_distance_normalized;
		out->extended_mask = g.extended_mask;
		out->category = (int)g.category;
		out->category_score = g.category_score;
		out->pinch_image_valid = g.pinch_image_valid;
		out->pinch_image = g.pinch_image;
		out->features_valid = g.joint_features_valid;
		for (int f = 0; f < 22; f++) {
			out->features[f] = g.joint_features[f];
		}
		out->tips_valid = g.tips_valid;
		out->tips_cameras = g.tips_cameras;
		out->tips_fit_valid = g.tips_fit_valid;
		out->tips_fit_led = g.tips_fit_led;
		for (int f = 0; f < 4; f++) {
			out->tip_distance[f] = g.tip_distance[f];
			out->tip_spread[f] = g.tip_spread[f];
			out->tip_reach[f] = g.tip_reach[f];
			out->tip_fit[f] = g.tip_fit[f];
		}
		out->fit_palm_m = g.fit_palm_m;
		out->fit_features_valid = g.fit_features_valid;
		out->bridged = g.bridged;
		for (int f = 0; f < 22; f++) {
			out->fit_features[f] = g.fit_features[f];
		}
		out->custom_valid = g.custom_valid;
		out->custom = (int)g.custom;
		for (int c = 0; c < gest::CustomCount && c < T_HAND_CUSTOM_COUNT; c++) {
			out->custom_scores[c] = g.custom_scores[c];
		}
		return true;
#else
		(void)hand;
		return false;
#endif
	}

	bool
	handJoints(Hand hand, int64_t at_ns, HandJoints *out) override
	{
		struct xrt_device *xdev = handTracker(hand);
		if (xdev == NULL) {
			return false;
		}
		*out = HandJoints();
		struct xrt_hand_joint_set set = {};
		int64_t ts = 0;
		const enum xrt_input_name name =
		    hand == Hand::Left ? XRT_INPUT_HT_UNOBSTRUCTED_LEFT : XRT_INPUT_HT_UNOBSTRUCTED_RIGHT;
		if (xrt_device_get_hand_tracking(xdev, name, at_ns, &set, &ts) != XRT_SUCCESS) {
			return true; // a tracker, but no hand now
		}
		const int need = XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT;
		if (!set.is_active || (set.hand_pose.relation_flags & need) != need) {
			return true;
		}
		struct xrt_pose hand_pose = set.hand_pose.pose;
		if (xdev->tracking_origin != NULL) {
			struct xrt_pose world;
			math_pose_transform(&xdev->tracking_origin->initial_offset, &hand_pose, &world);
			hand_pose = world;
		}
		out->active = true;
		out->timestamp_ns = ts;
		for (int i = 0; i < HandJoints::kCount; i++) {
			const struct xrt_hand_joint_value &v = set.values.hand_joint_set_default[i];
			struct xrt_pose p;
			math_pose_transform(&hand_pose, &v.relation.pose, &p);
			out->joint[i].orientation = {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
			out->joint[i].position = {p.position.x, p.position.y, p.position.z};
			out->joint_valid[i] = (v.relation.relation_flags & need) == need;
			out->radius[i] = v.radius;
		}
		return true;
	}

	//! Where the grip is in the controller's SteamVR root (identity without the Sense driver).
	Pose
	gripInRoot(Hand hand)
	{
		Pose p;
#ifdef XRT_BUILD_DRIVER_PSSENSE
		struct xrt_device *xdev = m_hand[(int)hand];
		if (xdev != NULL && xdev->name == XRT_DEVICE_PSSENSE) {
			struct xrt_pose g;
			pssense_get_grip_in_steamvr_root(xdev, &g);
			p.orientation = {g.orientation.x, g.orientation.y, g.orientation.z, g.orientation.w};
			p.position = {g.position.x, g.position.y, g.position.z};
		}
#else
		(void)hand;
#endif
		return p;
	}

	std::vector<InputDesc>
	controllerInputDescs(Hand hand, std::string *out_haptic_path) override
	{
		const InputMap *map = hand == Hand::Left ? kSenseLeft : kSenseRight;
		std::vector<InputDesc> out;
		for (size_t i = 0; i < kSenseInputs; i++) {
			InputKind kind = InputKind::Boolean;
			if (map[i].bool_as_scalar) {
				kind = InputKind::ScalarOneSided;
			} else {
				switch (XRT_GET_INPUT_TYPE(map[i].name)) {
				case XRT_INPUT_TYPE_BOOLEAN: kind = InputKind::Boolean; break;
				case XRT_INPUT_TYPE_VEC1_ZERO_TO_ONE: kind = InputKind::ScalarOneSided; break;
				default: kind = InputKind::ScalarTwoSided; break;
				}
			}
			out.push_back({map[i].path, kind});
		}
		*out_haptic_path = "/output/haptic";
		return out;
	}

	BatteryState
	battery(Hand hand) override
	{
		struct xrt_device *xdev = m_hand[(int)hand];
		BatteryState b;
		if (xdev == NULL || !xdev->supported.battery_status || !controllerConnected(hand)) {
			return b;
		}
		bool present = false, charging = false;
		float charge = 0.0f;
		if (xrt_device_get_battery_status(xdev, &present, &charging, &charge) == XRT_SUCCESS && present) {
			b = {true, charging, charge};
		}
		return b;
	}

	//! The values read by the last runFrame (update_inputs runs there, once per SteamVR frame).
	size_t
	controllerInputs(Hand hand, float *out, size_t max) override
	{
		struct xrt_device *xdev = m_hand[(int)hand];
		if (xdev == NULL || max < kSenseInputs) {
			return 0;
		}
		const InputMap *map = hand == Hand::Left ? kSenseLeft : kSenseRight;
		for (size_t i = 0; i < kSenseInputs; i++) {
			out[i] = 0.0f;
			for (uint32_t k = 0; k < xdev->input_count; k++) {
				if (xdev->inputs[k].name != map[i].name) {
					continue;
				}
				const union xrt_input_value &v = xdev->inputs[k].value;
				if (XRT_GET_INPUT_TYPE(map[i].name) == XRT_INPUT_TYPE_BOOLEAN) {
					out[i] = v.boolean ? 1.0f : 0.0f;
				} else if (map[i].component == 1) {
					out[i] = v.vec2.x;
				} else if (map[i].component == 2) {
					out[i] = v.vec2.y;
				} else {
					out[i] = v.vec1.x;
				}
				break;
			}
		}
		return kSenseInputs;
	}

	void
	haptic(Hand hand, float duration_s, float frequency_hz, float amplitude) override
	{
		struct xrt_device *xdev = m_hand[(int)hand];
		if (xdev == NULL || xdev->set_output == NULL) {
			return;
		}
		struct xrt_output_value out = {};
		out.type = XRT_OUTPUT_VALUE_TYPE_VIBRATION;
		out.vibration.amplitude = amplitude;
		out.vibration.frequency = frequency_hz;
		out.vibration.duration_ns =
		    duration_s > 0.00001f ? (time_duration_ns)(duration_s * 1e9f) : XRT_MIN_HAPTIC_DURATION;
		xdev->set_output(xdev, XRT_OUTPUT_NAME_PSSENSE_VIBRATION, &out);
	}

	WorldTransform
	worldFromDriver() override
	{
		const ovrd_room_transform t = m_room.transform();
		WorldTransform w;
		w.rotation = {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w};
		w.translation = {t.translation.x, t.translation.y, t.translation.z};
		return w;
	}

	bool
	measuredFloor(double *out_y) override
	{
		const double y = m_floorMeasured.load();
		if (std::isnan(y)) {
			return false;
		}
		// The room only turns and shifts the tracking space.
		*out_y = y + m_room.transform().translation.y;
		return true;
	}

	/*!
	 * The measured floor to SteamVR's own floor detection (steamvr::kCompositorMailbox), four times a second while its
	 * room setup is open: the setup's frame is set as it opens, and SteamVR takes the newest until the user moves the
	 * floor by hand.
	 */
	void
	floorToSteamVR(int64_t now) override
	{
		double y = 0;
		if (now - m_floorSentNs < U_TIME_1S_IN_NS / 4 || !measuredFloor(&y)) {
			return;
		}
		m_floorSentNs = now;
#ifdef _WIN32
		if (!steamvr_internal_usable()) {
			return;
		}
#endif
		vr::EVRInitError e = vr::VRInitError_None;
		if (m_paths == nullptr) {
			m_paths = static_cast<steamvr::Paths *>(
			    vr::VRDriverContext()->GetGenericInterface(steamvr::kPathsVersion, &e));
		}
		if (m_mailbox == nullptr && !m_mailboxTried) {
			m_mailboxTried = true;
			m_mailbox = static_cast<steamvr::Mailbox *>(
			    vr::VRDriverContext()->GetGenericInterface(steamvr::kMailboxVersion, &e));
			char name[128] = {};
			const int32_t r = m_mailbox == nullptr
			                      ? -1
			                      : m_mailbox->Register("psvr2_driverkit_floor", &m_mailboxHandle, name, sizeof(name));
			if (r != 0) {
				m_mailbox = nullptr;
				ovrd_log("Floor: SteamVR has no way to take it (%d): set it by hand\n", (int)r);
			}
		}
		vr::HmdMatrix34_t frame = {};
		if (m_mailbox == nullptr || !roomSetupFrame(&frame)) {
			return;
		}
		const int mm = (int)std::lround((y + frame.m[1][3]) * 1000);
		char json[96];
		snprintf(json, sizeof(json), "{\"type\":\"floor_detection_result\",\"pos\":%s%d.%03d}", mm < 0 ? "-" : "",
		         std::abs(mm) / 1000, std::abs(mm) % 1000); // not %f: a comma in some languages
		const int32_t r = m_mailbox->Send(m_mailboxHandle, steamvr::kCompositorMailbox, json);
		if (r != m_mailboxResult || mm != m_floorSentMm) {
			m_mailboxResult = r;
			m_floorSentMm = mm;
			ovrd_log("Floor: to SteamVR's room setup: %.3f m in its frame (result %d)\n", mm / 1000.0, (int)r);
		}
	}

	/*!
	 * Adjust Floor Height starts at 0 in SteamVR's setup frame, which SteamVR puts 1.6 m under our floor (see
	 * steamvr::kRoomSetupTransform): the frame's height is set to the floor Room Setup starts at, so it starts there: the
	 * measured one, else the current playspace's (vrcompositor 0x406470: Room Setup's default is height 0 of
	 * /chaperone/standing) while the head is 0.5-2 m above it, as Room Setup asks (0x23fdd4), else the driver's own. SteamVR shows, moves and saves the height through this same frame, so the user's own adjustment stays exact.
	 */
	void
	adjustHeightFromFloor(double head_y) override
	{
#ifdef _WIN32
		if (!steamvr_internal_usable()) {
			return;
		}
#endif
		if (m_paths == nullptr) {
			vr::EVRInitError e = vr::VRInitError_None;
			m_paths = static_cast<steamvr::Paths *>(
			    vr::VRDriverContext()->GetGenericInterface(steamvr::kPathsVersion, &e));
		}
		vr::HmdMatrix34_t before = {}, after = {};
		if (!roomSetupFrame(&before)) {
			ovrd_log("Floor: Adjust Floor Height: SteamVR's setup frame can't be read, its own start is kept\n");
			return;
		}
		double y = 0;
		const char *which = "the measured floor";
		if (!measuredFloor(&y)) {
			float st[12] = {};
			vr::PropertyTypeTag_t tag = 0;
			uint32_t need = 0;
			const bool have = steamvr::read_path(m_paths, steamvr::kChaperonePathContainer,
			                                     "/chaperone/standing/transform", st, sizeof(st), &tag,
			                                     &need) == vr::TrackedProp_Success &&
			                  tag == vr::k_unHmdMatrix34PropertyTag;
			y = -(double)st[7]; // the matrix takes tracking to the playspace, whose floor is 0
			which = "the playspace's floor";
			if (!have || !(head_y - y >= 0.5 && head_y - y <= 2.0)) {
				y = m_room.transform().translation.y;
				which = "the driver's floor";
			}
		}
		vr::HmdMatrix34_t m = before;
		m.m[1][3] = (float)-y;
		steamvr::set_path(m_paths, steamvr::kChaperonePathContainer, steamvr::kRoomSetupTransform, m);
		const bool read = roomSetupFrame(&after);
		ovrd_log("Floor: Adjust Floor Height starts at %.3f m (%s), SteamVR's own start was %.3f m%s\n", y,
		         which, -(double)before.m[1][3],
		         read && std::fabs(after.m[1][3] - m.m[1][3]) < 0.0005f ? "" : ": NOT taken by SteamVR");
	}

	//! SteamVR's room setup frame now (steamvr::kRoomSetupTransform).
	bool
	roomSetupFrame(vr::HmdMatrix34_t *out)
	{
		vr::PropertyTypeTag_t tag = 0;
		uint32_t need = 0;
		return steamvr::read_path(m_paths, steamvr::kChaperonePathContainer, steamvr::kRoomSetupTransform, out,
		                          sizeof(*out), &tag, &need) == vr::TrackedProp_Success &&
		       tag == vr::k_unHmdMatrix34PropertyTag;
	}

	uint64_t
	universe() override
	{
		return m_room.universe();
	}

	//! With the room calibration off: a square play area in universe 2, so SteamVR skips its room setup.
	bool
	headButton() override
	{
		return m_headButton;
	}

	bool
	hasEyeTracking() override
	{
		return m_eyeTracking;
	}

	bool
	eyeGaze(EyeGaze *out) override
	{
#ifdef XRT_BUILD_DRIVER_PSVR2
		if (!m_eyeTracking) {
			return false;
		}
		struct xrt_vec3 d;
		bool valid = false;
		int64_t sample_ns = 0, packet_ns = 0;
		if (!psvr2_get_combined_gaze(m_head, &d, &valid, &sample_ns, &packet_ns)) {
			return false;
		}
		out->dir = {d.x, d.y, d.z};
		out->valid = valid;
		out->sample_ns = sample_ns;
		out->packet_age_ns = (int64_t)os_monotonic_get_ns() - packet_ns;
		return true;
#else
		(void)out;
		return false;
#endif
	}

	bool
	hasProximity() override
	{
		return m_head != NULL && m_head->name == XRT_DEVICE_PSVR2;
	}

	bool
	headWorn() override
	{
		return m_headWorn;
	}

	std::string
	chaperoneJson() override
	{
		if (m_room.playspace()) {
			return m_room.playspace_json();
		}
		const float size = debug_get_float_option_ovrn_play_area_size();
		if (m_room.enabled() || size <= 0.0f) {
			return std::string();
		}
		const float h = size / 2.0f;
		char json[2048];
		snprintf(json, sizeof(json),
		         "{\"jsonid\":\"chaperone_info\",\"version\":5,\"universes\":[{\"universeID\":\"2\","
		         "\"play_area\":[%.3f,%.3f],"
		         "\"collision_bounds\":["
		         "[[-%.3f,0,-%.3f],[-%.3f,2.43,-%.3f],[-%.3f,2.43,%.3f],[-%.3f,0,%.3f]],"
		         "[[-%.3f,0,%.3f],[-%.3f,2.43,%.3f],[%.3f,2.43,%.3f],[%.3f,0,%.3f]],"
		         "[[%.3f,0,%.3f],[%.3f,2.43,%.3f],[%.3f,2.43,-%.3f],[%.3f,0,-%.3f]],"
		         "[[%.3f,0,-%.3f],[%.3f,2.43,-%.3f],[-%.3f,2.43,-%.3f],[-%.3f,0,-%.3f]]],"
		         "\"seated\":{\"translation\":[0,0,0],\"yaw\":0},"
		         "\"standing\":{\"translation\":[0,0,0],\"yaw\":0}}]}",
		         size, size, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h, h,
		         h, h);
		return json;
	}

	//! RunFrame thread: read the controllers, the room capture gesture (left Sense on the floor, Create held), the room.
	void
	runFrame(int64_t now) override
	{
#ifdef OVRN_CONTROLLER_HOTPLUG
		for (int i = 0; i < 2; i++) {
			if (m_hand[i] == NULL && m_late[i] != NULL) {
				m_hand[i] = m_late[i].load(); // the provider adds it to SteamVR after this runFrame
			}
		}
#endif
		for (int i = 0; i < 2; i++) {
			if (m_hand[i] != NULL) {
				xrt_device_update_inputs(m_hand[i]);
			}
		}
		switchHandTracking();
		const bool was_down = m_headButton;
		m_headButton = false;
		if (m_head != NULL && m_head->name == XRT_DEVICE_PSVR2 && xrt_device_update_inputs(m_head) == XRT_SUCCESS) {
			for (uint32_t k = 0; k < m_head->input_count; k++) {
				if (m_head->inputs[k].name == XRT_INPUT_PSVR2_SYSTEM_CLICK) {
					m_headButton = m_head->inputs[k].value.boolean;
				} else if (m_head->inputs[k].name == XRT_INPUT_GENERIC_HEAD_DETECT) {
					m_headWorn = m_head->inputs[k].value.boolean;
				}
			}
		}
		m_headPresses += (m_headButton && !was_down) ? 1 : 0;
		roomCaptureFrame(now);
		playspaceTrace(now);
		m_room.run_frame(now);
		promptFrame(now);
		if (now - m_lastDeviceLogNs > 30 * U_TIME_1S_IN_NS) {
			m_lastDeviceLogNs = now;
			logDevices(now);
		}
	}

	uint64_t
	chaperoneVersion() override
	{
		return m_room.playspace() ? m_room.playspace_version() : 0;
	}

	//! None: SteamVR keeps the rooms in its own file (see start()).
	std::string
	chaperonePath() override
	{
		return std::string();
	}

#ifdef XRT_BUILD_DRIVER_PSVR2
	bool
	hasCameras() override
	{
		return m_head != NULL && m_head->name == XRT_DEVICE_PSVR2;
	}

	bool
	cameraInfo(CameraInfo *out) override
	{
		if (m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return false;
		}
		struct t_camera_calibration cams[2];
		struct xrt_pose poses[2];
		// OVRN_CAMERA_POSES=tracker: the controller tracker's camera poses for the picture, to compare (2026-11-19);
		// default: the cameras' measured placement. Either way the controller tracker itself is untouched.
		const char *which = getenv("OVRN_CAMERA_POSES");
		const bool tracker = which != nullptr && strcmp(which, "tracker") == 0;
		if (!psvr2_get_bottom_cameras(m_head, cams, poses, tracker)) {
			return false;
		}
		CameraInfo info;
		info.tracker_poses = tracker;
		info.width = cams[0].image_size_pixels.w;
		info.height = cams[0].image_size_pixels.h;
		for (int c = 0; c < 2; c++) {
			info.fx[c] = cams[c].intrinsics[0][0];
			info.fy[c] = cams[c].intrinsics[1][1];
			info.cx[c] = cams[c].intrinsics[0][2];
			info.cy[c] = cams[c].intrinsics[1][2];
			info.cam_in_head[c] = toPose(poses[c]);
			info.fit_rms_px[c] = fit_ftheta(cams[c], info.ftheta[c]);
		}
#ifdef _WIN32
		const bool placed = place_cameras_in_head(info.cam_in_head);
		log("ovrn: passthrough cameras' place in the headset: %s, camera 0 at %.1f %.1f %.1f cm (right, up, back)\n",
		    placed ? "front of the visor" : "as the controller tracker has it", info.cam_in_head[0].position.x * 100.0,
		    info.cam_in_head[0].position.y * 100.0, info.cam_in_head[0].position.z * 100.0);
#endif
		// Half-size picture for slower PCs: OVRN_CAMERA_HALF (DriverKit's launch), else DriverKit's settings file.
		const char *half = getenv("OVRN_CAMERA_HALF");
		if (half != nullptr && *half != '\0') {
			info.half = strcmp(half, "1") == 0;
			info.half_source = "OVRN_CAMERA_HALF";
		} else {
			const std::string s = driverkitSetting("CAMERA_HALF");
			if (!s.empty()) {
				info.half = s == "1";
				info.half_source = "DriverKit's setting";
			}
		}
		*out = info;
		return info.width > 0 && info.height > 0;
	}

	bool
	cameraStart(CameraImageFn fn) override
	{
		if (m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return false;
		}
		{
			std::lock_guard<std::mutex> lock(m_cameraMutex);
			m_cameraFn = std::move(fn);
		}
		psvr2_set_camera_image_callback(m_head, &MonadoBackend::cameraImage, this);
		std::lock_guard<std::mutex> lock(m_cameraWantMutex);
		m_cameraStarted = true;
		wantCamera();
		return true;
	}

	void
	cameraStop() override
	{
		if (m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return;
		}
		{
			std::lock_guard<std::mutex> lock(m_cameraWantMutex);
			m_cameraStarted = false;
			wantCamera();
		}
		psvr2_set_camera_image_callback(m_head, NULL, NULL);
		std::lock_guard<std::mutex> lock(m_cameraMutex);
		m_cameraFn = nullptr;
	}

	void
	cameraShown(bool shown) override
	{
		if (m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return;
		}
		std::lock_guard<std::mutex> lock(m_cameraWantMutex);
		m_cameraShown = shown;
		wantCamera();
	}

	//! SteamVR's word to the headset's cameras (m_cameraWantMutex held): the camera watcher and RunFrame both change it.
	void
	wantCamera()
	{
		psvr2_camera_want(m_head, PSVR2_CAMERA_STEAMVR,
		                  !m_cameraStarted ? PSVR2_CAMERA_WANT_NONE
		                  : m_cameraShown  ? PSVR2_CAMERA_WANT_BOTTOM
		                                   : PSVR2_CAMERA_WANT_BOTTOM_IF_FREE);
	}
#endif

	bool
	setDisplayBrightness(float brightness) override
	{
		if (m_head == NULL || m_head->set_brightness == NULL) {
			return false;
		}
		return xrt_device_set_brightness(m_head, brightness, false) == XRT_SUCCESS;
	}

	void
	roomSetupEvent(uint32_t event_type) override
	{
		if (event_type == vr::VREvent_ChaperoneRoomSetupStarting) {
			if (m_room.room_setup_started()) {
				m_promptPulses = 3; // three short buzzes on the left controller: anchor the room first
				m_promptNextNs = 0;
			}
		} else if (event_type == vr::VREvent_ChaperoneRoomSetupCommitted) {
			m_room.room_setup_committed();
			/*
			 * Only on a commit: SteamVR also resets the standing origin (808) whenever it reloads a playspace we hand
			 * it, mid-way through moving it; reading on 808 saved those in-between states and handed them back, 1160
			 * times in 20 s (2026-12-02 14:01:44, the dashboard flickered). A floor height change commits too.
			 */
			readPlayspacePaths("Playspace Setup committed");
		}
	}

	//! OVRN_PLAYSPACE_TRACE: see the option. RunFrame thread.
	void
	playspaceTrace(int64_t now)
	{
		if (!debug_get_bool_option_ovrn_playspace_trace() || now - m_traceNs < 33 * U_TIME_1MS_IN_NS) {
			return;
		}
		m_traceNs = now;
		auto pose = [&](struct xrt_device *d, enum xrt_input_name name, char *out, size_t n) {
			struct xrt_space_relation r = XRT_SPACE_RELATION_ZERO;
			if (d == NULL || xrt_device_get_tracked_pose(d, name, now, &r) != XRT_SUCCESS) {
				snprintf(out, n, "-");
				return;
			}
			struct xrt_relation_chain chain = {};
			m_relation_chain_push_relation(&chain, &r);
			m_relation_chain_push_pose_if_not_identity(&chain, &d->tracking_origin->initial_offset);
			m_relation_chain_resolve(&chain, &r);
			const struct xrt_pose &p = r.pose;
			snprintf(out, n, "%.4f %.4f %.4f %.5f %.5f %.5f %.5f%s", p.position.x, p.position.y, p.position.z,
			         p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
			         (r.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT) ? "" : " u");
		};
		char head[160], g[2][160] = {}, a[2][160] = {};
		float trig[2] = {-1, -1};
		pose(m_head, XRT_INPUT_GENERIC_HEAD_POSE, head, sizeof(head));
		for (int i = 0; i < 2; i++) {
#ifdef XRT_BUILD_DRIVER_PSSENSE
			struct xrt_device *hand = m_hand[i];
			pose(hand, XRT_INPUT_PSSENSE_GRIP_POSE, g[i], sizeof(g[i]));
			pose(hand, XRT_INPUT_PSSENSE_AIM_POSE, a[i], sizeof(a[i]));
			for (uint32_t k = 0; hand != NULL && k < hand->input_count; k++) {
				if (hand->inputs[k].name == XRT_INPUT_PSSENSE_TRIGGER_VALUE) {
					trig[i] = hand->inputs[k].value.vec1.x;
				}
			}
#endif
		}
		// The pose SteamVR gets for each controller (its root; SteamVR's laser is it plus the model's "tip").
		char root[2][160] = {};
		for (int i = 0; i < 2; i++) {
			TrackedPose t;
			if (!controllerPose((Hand)i, now, &t) || !t.orientation_valid) {
				snprintf(root[i], sizeof(root[i]), "-");
				continue;
			}
			snprintf(root[i], sizeof(root[i]), "%.4f %.4f %.4f %.5f %.5f %.5f %.5f%s", t.pose.position.x,
			         t.pose.position.y, t.pose.position.z, t.pose.orientation.x, t.pose.orientation.y,
			         t.pose.orientation.z, t.pose.orientation.w, t.position_tracked ? "" : " u");
		}
		ovrd_log("Room: trace %.3f head %s | L grip %s aim %s trig %.2f | R grip %s aim %s trig %.2f | root L %s R %s\n",
		         now / 1e9, head, g[0], a[0], trig[0], g[1], a[1], trig[1], root[0], root[1]);
		if (now - m_traceOriginsNs > U_TIME_1S_IN_NS && m_room.playspace()) {
			m_traceOriginsNs = now;
#ifdef _WIN32
			if (!steamvr_internal_usable()) {
				return;
			}
#endif
			if (m_paths == nullptr) {
				vr::EVRInitError e = vr::VRInitError_None;
				m_paths = static_cast<steamvr::Paths *>(
				    vr::VRDriverContext()->GetGenericInterface(steamvr::kPathsVersion, &e));
			}
			float st[12] = {}, su[12] = {};
			vr::PropertyTypeTag_t tag = 0;
			uint32_t need = 0;
			const auto e1 = steamvr::read_path(m_paths, steamvr::kChaperonePathContainer,
			                                   "/chaperone/standing/transform", st, sizeof(st), &tag, &need);
			const auto e2 = steamvr::read_path(m_paths, steamvr::kChaperonePathContainer,
			                                   "/chaperone/setup_standing/transform", su, sizeof(su), &tag, &need);
			// SteamVR's path matrices as they are: translation R_y(-a) t and atan2(m02, m00) = -a for a universe origin
			// {t, a} (see ovrd_room_universe_from_paths), not the origins' positions.
			ovrd_log("Room: trace path matrices standing %d [%.3f %.3f %.3f angle %.1f] setup_standing %d [%.3f %.3f %.3f angle "
			         "%.1f]\n",
			         (int)e1, st[3], st[7], st[11], atan2f(st[2], st[0]) * 57.29578f, (int)e2, su[3], su[7], su[11],
			         atan2f(su[2], su[0]) * 57.29578f);
		}
	}

	/*!
	 * Playspace mode: what SteamVR holds after a commit, from its playspace paths (with a driver-provided chaperone it
	 * keeps a committed playspace only there, see steamvr::kChaperonePathContainer), to the room code. Nothing is
	 * passed on unless the standing and setup-standing origins and the walls were all read: the walls are relative to
	 * the setup-standing origin (2026-12-02), and a playspace without them would replace the user's boundary.
	 */
	void
	readPlayspacePaths(const char *why)
	{
		if (!m_room.playspace()) {
			return;
		}
#ifdef _WIN32
		if (!steamvr_internal_usable()) {
			ovrd_log("Room: %s: can't read the playspace without SteamVR's unpublished interfaces "
			         "(off, or not as known: see the check's line): not saved, SteamVR keeps its own\n",
			         why);
			return;
		}
#endif
		if (m_paths == nullptr) {
			vr::EVRInitError e = vr::VRInitError_None;
			m_paths = static_cast<steamvr::Paths *>(
			    vr::VRDriverContext()->GetGenericInterface(steamvr::kPathsVersion, &e));
			if (m_paths == nullptr) {
				ovrd_log("Room: %s: SteamVR has no %s, can't read the playspace (%d); SteamVR keeps its own\n", why,
				         steamvr::kPathsVersion, (int)e);
				return;
			}
		}
		const vr::PropertyContainerHandle_t c = steamvr::kChaperonePathContainer;
		auto matrix = [&](const char *path, float m[12]) {
			vr::PropertyTypeTag_t tag = 0;
			uint32_t need = 0;
			const auto e = steamvr::read_path(m_paths, c, path, m, 12 * sizeof(float), &tag, &need);
			return e == vr::TrackedProp_Success && tag == vr::k_unHmdMatrix34PropertyTag;
		};
		float standing[12] = {}, seated[12] = {}, setup[12] = {}, area[2] = {};
		const bool have_standing = matrix("/chaperone/standing/transform", standing);
		const bool have_seated = matrix("/chaperone/seated/transform", seated);
		const bool have_setup = matrix("/chaperone/setup_standing/transform", setup);
		vr::PropertyTypeTag_t tag_pa = 0;
		uint32_t need_pa = 0;
		const bool have_area =
		    steamvr::read_path(m_paths, c, "/chaperone/play_area", area, sizeof(area), &tag_pa, &need_pa) ==
		        vr::TrackedProp_Success &&
		    tag_pa == vr::k_unHmdVector2PropertyTag;
		/*
		 * The walls: SteamVR 2.19 gives /chaperone/perimeter as HmdQuad_t (tag 25, four corners x y z each), the
		 * universe's collision_bounds as they are. Read again with the size SteamVR asks for if they don't fit.
		 */
		std::vector<float> per(8192);
		vr::PropertyTypeTag_t tag_pe = 0;
		uint32_t need_pe = 0;
		auto e_pe = steamvr::read_path(m_paths, c, "/chaperone/perimeter", per.data(),
		                               (uint32_t)(per.size() * sizeof(float)), &tag_pe, &need_pe);
		if (e_pe == vr::TrackedProp_BufferTooSmall && need_pe > per.size() * sizeof(float)) {
			per.resize(need_pe / sizeof(float) + 1);
			e_pe = steamvr::read_path(m_paths, c, "/chaperone/perimeter", per.data(),
			                          (uint32_t)(per.size() * sizeof(float)), &tag_pe, &need_pe);
		}
		std::vector<float> quads;
		if (e_pe == vr::TrackedProp_Success && tag_pe == vr::k_unHmdQuadPropertyTag) {
			const size_t floats = std::min(need_pe / sizeof(float), per.size());
			quads.assign(per.begin(), per.begin() + floats / 12 * 12);
		}
		ovrd_log("Room: %s: SteamVR's playspace paths: standing %s, setup-standing %s, seated %s, play area %s "
		         "(%.2f x %.2f m), walls %zu (error %d, type %u)\n",
		         why, have_standing ? "read" : "MISSING", have_setup ? "read" : "MISSING", have_seated ? "read" : "missing",
		         have_area ? "read" : "missing", area[0], area[1], quads.size() / 12, (int)e_pe, tag_pe);
		if (debug_get_bool_option_ovrn_playspace_trace()) {
			writeCommitDump(why, standing, seated, setup, area, quads);
		}
		if (!have_standing || !have_setup || quads.empty()) {
			ovrd_log("Room: %s: not everything could be read: nothing saved or handed back, SteamVR keeps its own\n",
			         why);
			return;
		}
		const std::string id = std::to_string(kRoomUniverse);
		const std::string u = ovrd_room_universe_from_paths(id.c_str(), standing, have_seated ? seated : nullptr,
		                                                    have_area ? area : nullptr, std::vector<float>(), quads, setup);
		m_room.playspace_from_steamvr(u, "SteamVR's playspace paths");
#ifdef OVRN_HAVE_ROOM_RECOGNITION
		ovrd_room_transform rfs;
		if (m_room.take_map_save(&rfs)) {
#ifdef XRT_BUILD_DRIVER_PSVR2
			if (m_head != NULL && m_head->name == XRT_DEVICE_PSVR2) {
				// The map is in the headset's own position, with its slide (startRoomRecognition).
				const struct xrt_vec3 added = psvr2_get_room_correction(m_head);
				rfs.translation.x -= added.x;
				rfs.translation.y -= added.y;
				rfs.translation.z -= added.z;
			}
#endif
			std::lock_guard<std::mutex> lock(m_recogMutex);
			if (m_recog) {
				m_recog->save(rfs);
			}
		}
#endif
	}

	/*!
	 * Room recognition in playspace mode on a PS VR2 (ovrn_reloc.hpp): the headset's RelocPre packets build this
	 * session's room map and locate the room in the one saved with the playspace; the room code places the playspace.
	 */
	void
	startRoomRecognition()
	{
#if defined(OVRN_HAVE_ROOM_RECOGNITION) && defined(XRT_BUILD_DRIVER_PSVR2)
		if (!m_room.playspace() || m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return;
		}
		if (!debug_get_bool_option_ovrn_room_recognition()) {
			ovrd_log("Room recognition: off (OVRN_ROOM_RECOGNITION=0): a saved playspace isn't placed in later sessions\n");
			return;
		}
		char path[1024];
		u_file_get_path_in_config_dir("ovrd_room_map.bin", path, sizeof(path));
		auto head = [this](int64_t ns, struct xrt_pose *out) {
			struct xrt_device *d = m_head;
			struct xrt_space_relation r = XRT_SPACE_RELATION_ZERO;
			if (d == NULL || xrt_device_get_tracked_pose(d, XRT_INPUT_GENERIC_HEAD_POSE, ns, &r) != XRT_SUCCESS ||
			    (r.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT) == 0) {
				return false;
			}
			// SteamVR's frame, as the playspace trace logs it (the head pose the 2026-12-02 fits used).
			struct xrt_relation_chain chain = {};
			m_relation_chain_push_relation(&chain, &r);
			m_relation_chain_push_pose_if_not_identity(&chain, &d->tracking_origin->initial_offset);
			m_relation_chain_resolve(&chain, &r);
			*out = r.pose;
			// The packets' pose is the headset's own, with its slide: compared with the head pose as it was with it.
			const struct xrt_vec3 added = psvr2_get_room_correction(d);
			out->position.x -= added.x;
			out->position.y -= added.y;
			out->position.z -= added.z;
			return true;
		};
		auto done = [this](const ovrd_room_transform &T, const std::string &summary) {
			// And the room goes to the head pose as everything else has it, without the slide.
			ovrd_room_transform placed = T;
			const struct xrt_vec3 added = psvr2_get_room_correction(m_head);
			placed.translation.x += added.x;
			placed.translation.y += added.y;
			placed.translation.z += added.z;
			m_room.playspace_recognised(placed, summary);
		};
		{
			std::lock_guard<std::mutex> lock(m_recogMutex);
			m_recog = RoomRecognition::create(
			    path, head, done, [this] { return psvr2_get_slam_reset_count(m_head); },
			    [this](double y, const std::string &summary) {
				    y += psvr2_get_room_correction(m_head).y; // as `done`
				    m_floorMeasured.store(y);
				    ovrd_log("Floor: measured at %.3f m in tracking space (%s)\n", y, summary.c_str());
			    });
		}
		psvr2_set_reloc_callback(m_head, &MonadoBackend::relocPacket, this);
#endif
	}

	void
	stopRoomRecognition()
	{
#if defined(OVRN_HAVE_ROOM_RECOGNITION) && defined(XRT_BUILD_DRIVER_PSVR2)
		if (m_head != NULL && m_head->name == XRT_DEVICE_PSVR2) {
			psvr2_set_reloc_callback(m_head, NULL, NULL);
		}
		std::unique_ptr<RoomRecognition> r;
		{
			std::lock_guard<std::mutex> lock(m_recogMutex);
			r = std::move(m_recog);
		}
		r.reset(); // joins its thread, saving the map if a playspace was saved this session
#endif
	}

#if defined(OVRN_HAVE_ROOM_RECOGNITION) && defined(XRT_BUILD_DRIVER_PSVR2)
	//! USB thread: a RelocPre packet.
	static void
	relocPacket(void *user, const uint8_t *packet, size_t size, int64_t host_ns)
	{
		MonadoBackend *self = static_cast<MonadoBackend *>(user);
		std::lock_guard<std::mutex> lock(self->m_recogMutex);
		if (self->m_recog) {
			self->m_recog->push(packet, size, host_ns);
		}
	}
#endif

	//! OVRN_PLAYSPACE_TRACE: a commit in full (SteamVR's raw path matrices and wall quads) for offline comparison.
	void
	writeCommitDump(const char *why,
	                const float standing[12],
	                const float seated[12],
	                const float setup[12],
	                const float area[2],
	                const std::vector<float> &quads)
	{
		char dir[1024];
		u_file_get_path_in_config_dir("ovrd_playspace_commits", dir, sizeof(dir));
		mkdir(dir, 0755);
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		struct tm tm_now;
		localtime_r(&ts.tv_sec, &tm_now);
		char name[1100];
		snprintf(name, sizeof(name), "%s/commit-%04d%02d%02d-%02d%02d%02d-%03ld.json", dir, tm_now.tm_year + 1900,
		         tm_now.tm_mon + 1, tm_now.tm_mday, tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec, ts.tv_nsec / 1000000);
		FILE *f = fopen(name, "w");
		if (f == nullptr) {
			return;
		}
		auto mat = [&](const char *key, const float *m) {
			fprintf(f, "\"%s\": {\"m\": [", key);
			for (int i = 0; i < 12; i++) {
				fprintf(f, "%s%.7g", i ? ", " : "", m[i]);
			}
			fprintf(f, "]},\n");
		};
		fprintf(f, "{\"why\": \"%s\", \"monotonic_s\": %.3f,\n", why, os_monotonic_get_ns() / 1e9);
		mat("standing", standing);
		mat("seated", seated);
		mat("setup_standing", setup);
		fprintf(f, "\"play_area\": {\"v\": [%.7g, %.7g]},\n\"perimeter\": {\"floats\": [", area[0], area[1]);
		for (size_t i = 0; i < quads.size(); i++) {
			fprintf(f, "%s%.7g", i ? ", " : "", quads[i]);
		}
		fprintf(f, "]}}\n");
		fclose(f);
		ovrd_log("Room: %s: SteamVR's commit written to %s\n", why, name);
	}

private:
	// The universes in the driver's own chaperone file (any id but 0 and 1, DOC "Driver_API_Documentation": 1 is
	// reserved for Oculus). Distinct from the old plugin's 2 and 3 in SteamVR's own file.
	static constexpr uint64_t kRoomUniverse = 5022;
	static constexpr uint64_t kSessionUniverse = 5023;

	//! The "anchor the room first" prompt: short buzzes 0.35 s apart on the left controller.
	void
	promptFrame(int64_t now)
	{
		if (m_promptPulses <= 0 || now < m_promptNextNs) {
			return;
		}
		haptic(Hand::Left, 0.12f, 160.0f, 1.0f);
		m_promptPulses--;
		m_promptNextNs = now + 350 * U_TIME_1MS_IN_NS;
	}

	//! Every 30 s: the headset and both controllers in SteamVR's world (the room transform applied), one frame.
#ifdef OVRN_CONTROLLER_HOTPLUG
	/*
	 * Sense controllers that connect after the start (2026-11-18 20:37 and 20:38: the left one connected 7 s and
	 * 0.9 s after the driver had looked once, and SteamVR got only the right one). Every 2 s while a side is
	 * missing: probe, create it as the builder does, add it to the headset's LED tracking, and hand it to runFrame.
	 * OVRN_CONTROLLER_HOTPLUG=0 turns it off.
	 */
	void
	startHotplug()
	{
		const char *e = getenv("OVRN_CONTROLLER_HOTPLUG");
		if ((e != nullptr && strcmp(e, "0") == 0) || m_head == NULL || m_head->name != XRT_DEVICE_PSVR2) {
			return;
		}
		m_hpQuit = false;
		m_hotplug = std::thread(&MonadoBackend::hotplugLoop, this);
	}

	void
	stopHotplug()
	{
		{
			std::lock_guard<std::mutex> l(m_hpMutex);
			m_hpQuit = true;
			m_hpCv.notify_all();
		}
		if (m_hotplug.joinable()) {
			m_hotplug.join();
		}
	}

	void
	hotplugLoop()
	{
		pthread_setname_np(pthread_self(), "OVRN hotplug");
		std::unique_lock<std::mutex> l(m_hpMutex);
		while (!m_hpQuit) {
			m_hpCv.wait_for(l, std::chrono::seconds(2), [&] { return m_hpQuit; });
			if (m_hpQuit) {
				break;
			}
			const bool missing = (m_hand[0] == NULL && m_late[0] == NULL) || (m_hand[1] == NULL && m_late[1] == NULL);
			if (!missing && !anyDisconnected()) {
				continue;
			}
			l.unlock();
			hotplugScan();
			l.lock();
		}
	}

	//! A controller whose connection ended (Bluetooth dropped, turned off) and that should be reconnected.
	struct xrt_device *
	disconnectedHand(int i)
	{
		struct xrt_device *xdev = m_hand[i] != NULL ? m_hand[i].load() : m_late[i].load();
		return xdev != NULL && xdev->name == XRT_DEVICE_PSSENSE && pssense_is_disconnected(xdev) ? xdev : NULL;
	}

	bool
	anyDisconnected()
	{
		return disconnectedHand(0) != NULL || disconnectedHand(1) != NULL;
	}

	void
	hotplugScan()
	{
		struct xrt_prober *xp = NULL;
		if (xrt_instance_get_prober(m_xinst, &xp) != XRT_SUCCESS || xp == NULL || xrt_prober_probe(xp) != XRT_SUCCESS) {
			return;
		}
		struct xrt_prober_device **devs = NULL;
		size_t count = 0;
		if (xrt_prober_lock_list(xp, &devs, &count) != XRT_SUCCESS) {
			return;
		}
		struct xrt_device *made[2] = {NULL, NULL};
		struct t_timing_event_sink *sinks[2] = {NULL, NULL};
		for (int i = 0; i < 2; i++) {
			/*
			 * A controller that dropped off Bluetooth and came back is a new HID device for the same controller
			 * (2026-11-19 23:12: the left one reconnected as hidraw11 and stayed dead in SteamVR until restart).
			 * Hand it the new connection; the device, its SteamVR controller and its LED tracking stay.
			 */
			struct xrt_device *gone = disconnectedHand(i);
			if (gone != NULL) {
				struct xrt_prober_device *xpdev = u_builder_find_prober_device(
				    devs, count, PSSENSE_VID, i == 0 ? PSSENSE_PID_LEFT : PSSENSE_PID_RIGHT, XRT_BUS_TYPE_ANY);
				if (xpdev != NULL && pssense_reconnect(gone, xp, xpdev) > 0) {
					ovrd_log("ovrn: %s controller reconnected after dropping out: %s (%s)\n", i == 0 ? "left" : "right",
					         gone->str, gone->serial);
				}
				continue;
			}
			if (m_hand[i] != NULL || m_late[i] != NULL) {
				continue;
			}
			struct xrt_prober_device *xpdev = u_builder_find_prober_device(
			    devs, count, PSSENSE_VID, i == 0 ? PSSENSE_PID_LEFT : PSSENSE_PID_RIGHT, XRT_BUS_TYPE_ANY);
			if (xpdev != NULL) {
				made[i] = pssense_create(xp, xpdev, &m_lateFctx, &sinks[i]);
			}
		}
		xrt_prober_unlock_list(xp, &devs);

		for (int i = 0; i < 2; i++) {
			if (made[i] == NULL) {
				continue;
			}
			struct t_timing_event_source *source = psvr2_hmd_get_timing_event_source((struct psvr2_hmd *)m_head);
			if (source != NULL && sinks[i] != NULL) {
				t_timing_event_source_add_sink(source, sinks[i]);
			}
			psvr2_hmd_add_late_controller(m_head, made[i], i == 0);
			// Destroyed with the system's devices, after the headset (as the builder's controllers are).
			if (m_xsysd->static_xdev_count < XRT_SYSTEM_MAX_DEVICES) {
				m_xsysd->static_xdevs[m_xsysd->static_xdev_count++] = made[i];
			}
			ovrd_log("ovrn: %s controller connected after the start: %s (%s), added\n", i == 0 ? "left" : "right",
			         made[i]->str, made[i]->serial);
			m_late[i] = made[i];
		}
	}
#endif

	void
	logDevices(int64_t now)
	{
		const ovrd_room_transform T = m_room.transform();
		char line[512];
		int n = snprintf(line, sizeof(line), "Room: devices in the world frame (universe %llu):",
		                 (unsigned long long)m_room.universe());
		struct
		{
			const char *name;
			struct xrt_device *xdev;
			enum xrt_input_name input;
		} devs[3] = {{"head", m_head, XRT_INPUT_GENERIC_HEAD_POSE},
		             {"left", m_hand[0], XRT_INPUT_PSSENSE_GRIP_POSE},
		             {"right", m_hand[1], XRT_INPUT_PSSENSE_GRIP_POSE}};
		for (const auto &d : devs) {
			TrackedPose t;
			if (d.xdev == NULL || n >= (int)sizeof(line) || !devicePose(d.xdev, d.input, now, &t) || !t.position_valid) {
				n += snprintf(line + n, sizeof(line) - n, " %s -", d.name);
				continue;
			}
			const struct xrt_vec3 p = ovrd_room_apply(
			    T, xrt_vec3{(float)t.pose.position.x, (float)t.pose.position.y, (float)t.pose.position.z});
			n += snprintf(line + n, sizeof(line) - n, " %s %.3f %.3f %.3f%s", d.name, p.x, p.y, p.z,
			              t.position_tracked ? "" : " (not tracked)");
		}
		ovrd_log("%s; headset button presses %u\n", line, m_headPresses);
	}

	static Pose
	toPose(const struct xrt_pose &p)
	{
		Pose out;
		out.orientation = {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
		out.position = {p.position.x, p.position.y, p.position.z};
		return out;
	}

#ifdef XRT_BUILD_DRIVER_PSVR2
	//! The headset driver's camera callback (USB thread): hand the image pair on, exposure on now_ns()'s clock.
	static void
	cameraImage(void *user, const uint8_t *bc4_pair, size_t size, int64_t exposure_mono_ns)
	{
		MonadoBackend *self = static_cast<MonadoBackend *>(user);
		std::lock_guard<std::mutex> lock(self->m_cameraMutex);
		if (self->m_cameraFn) {
			self->m_cameraFn(bc4_pair, size, exposure_mono_ns);
		}
	}

#endif

	std::mutex m_cameraMutex;
#ifdef OVRN_HAVE_ROOM_RECOGNITION
	std::mutex m_recogMutex; //!< m_recog against the USB thread's packets
	std::unique_ptr<RoomRecognition> m_recog;
#endif
	CameraImageFn m_cameraFn;
	std::mutex m_cameraWantMutex;
	bool m_cameraStarted = false; //!< m_cameraWantMutex
	bool m_cameraShown = true;    //!< m_cameraWantMutex

	int m_promptPulses = 0;
	int64_t m_promptNextNs = 0;
	bool m_headButton = false; //!< RunFrame thread
	bool m_headWorn = false;   //!< RunFrame thread: the headset's wear sensor
	bool m_eyeTracking = false; //!< the headset's eye tracking was turned on (startEyeTracking)

	/*!
	 * Turn the PS VR2's eye tracking on for SteamVR (its /eyetracking input, see ovrn_hmd.hpp): the headset then
	 * streams gaze. OVRN_EYE_TRACKING=0 leaves it off (the eye cameras stay dark, no eye-gaze capability reported).
	 */
	void
	startEyeTracking()
	{
		const char *e = getenv("OVRN_EYE_TRACKING");
		if ((e != NULL && strcmp(e, "0") == 0) || m_head == NULL || m_head->name != XRT_DEVICE_PSVR2 ||
		    !m_head->supported.eye_gaze) {
			return;
		}
		m_eyeTracking = xrt_device_begin_feature(m_head, XRT_DEVICE_FEATURE_EYE_TRACKING) == XRT_SUCCESS;
		ovrd_log("ovrn: eye tracking %s (OVRN_EYE_TRACKING=0 off)\n", m_eyeTracking ? "on" : "could not be turned on");
	}
	uint32_t m_headPresses = 0; //!< headset button presses (in the 30 s device line)
	int64_t m_lastDeviceLogNs = 0;
	steamvr::Paths *m_paths = nullptr; //!< SteamVR's internal path properties (the playspace paths), RunFrame thread
	std::atomic<double> m_floorMeasured{NAN}; //!< in tracking space (floorToSteamVR)
	steamvr::Mailbox *m_mailbox = nullptr;    //!< (RunFrame thread, as the rest)
	bool m_mailboxTried = false;
	uint64_t m_mailboxHandle = 0;
	int32_t m_mailboxResult = -1;
	int m_floorSentMm = 0;
	int64_t m_floorSentNs = 0;
	int64_t m_traceNs = 0, m_traceOriginsNs = 0; //!< OVRN_PLAYSPACE_TRACE, RunFrame thread

	/*!
	 * Room capture (left Sense controller): Create held with the controller lying still on the floor. A short buzz
	 * (0.25 s) says it worked, a long one (0.9 s) that it didn't (the reason is in the log).
	 */
	void
	roomCaptureFrame(int64_t now)
	{
#ifdef XRT_BUILD_DRIVER_PSSENSE
		struct xrt_device *xdev = m_hand[0];
		if (!m_room.enabled() || xdev == NULL) {
			return;
		}
		if (m_outlineCount == 0) {
			m_outlineCount = pssense_get_grip_outline(xdev, m_outline, ARRAY_SIZE(m_outline), &m_outlineRadius);
		}
		bool create = false;
		for (uint32_t i = 0; i < xdev->input_count; i++) {
			if (xdev->inputs[i].name == XRT_INPUT_PSSENSE_SHARE_CLICK) {
				create = xdev->inputs[i].value.boolean;
				break;
			}
		}
		struct xrt_space_relation rel = XRT_SPACE_RELATION_ZERO;
		if (create) {
			xrt_device_get_tracked_pose(xdev, XRT_INPUT_PSSENSE_GRIP_POSE, now, &rel);
			struct xrt_relation_chain chain = {};
			m_relation_chain_push_relation(&chain, &rel);
			m_relation_chain_push_pose_if_not_identity(&chain, &xdev->tracking_origin->initial_offset);
			m_relation_chain_resolve(&chain, &rel);
		}
		OvrdRoom::CaptureResult result =
		    m_room.controller_frame(create, rel, m_outline, m_outlineCount, m_outlineRadius, now);
		if (result != OvrdRoom::CaptureResult::NONE) {
			haptic(Hand::Left, result == OvrdRoom::CaptureResult::REJECTED ? 0.9f : 0.25f, 0.0f, 0.6f);
		}
#else
		(void)now;
#endif
	}

	//! Everything xrt_instance_create_system made, in reverse (to make the system again without a compositor).
	void
	destroySystem()
	{
		xrt_syscomp_destroy(&m_xsysc);
		if (m_xso != NULL) {
			xrt_space_overseer_destroy(&m_xso);
		}
		if (m_xsysd != NULL) {
			xrt_system_devices_destroy(&m_xsysd);
		}
		if (m_xsys != NULL) {
			xrt_system_destroy(&m_xsys);
		}
	}

	/*!
	 * Driver direct mode: a session on Monado's compositor, as an in-process OpenXR session makes one
	 * (oxr_session_create_native_compositor + xrBeginSession), and the component SteamVR hands its frames to. On any
	 * failure the compositor goes and SteamVR drives the display as usual (never a dark headset).
	 */
	void
	startDirectMode(const std::string &source)
	{
		struct xrt_session_info xsi = {};
		xrt_result_t xret = xrt_system_create_session(m_xsys, &xsi, &m_xs, &m_xcn);
		if (xret != XRT_SUCCESS || m_xcn == NULL) {
			ovrd_log("ovrn: direct mode (%s): no session on Monado's compositor (%d), SteamVR drives the display\n",
			         source.c_str(), (int)xret);
			stopDirectModeCompositor();
			return;
		}
		if (m_xsysc->xmcc != NULL) {
			xrt_syscomp_set_state(m_xsysc, &m_xcn->base, true, true, os_monotonic_get_ns());
			xrt_syscomp_set_z_order(m_xsysc, &m_xcn->base, 0);
		}
		struct xrt_begin_session_info begin = {};
		begin.view_type = XRT_VIEW_TYPE_STEREO;
		xret = xrt_comp_begin_session(&m_xcn->base, &begin);
		if (xret != XRT_SUCCESS) {
			ovrd_log("ovrn: direct mode (%s): Monado's compositor won't begin the session (%d), SteamVR drives the "
			         "display\n",
			         source.c_str(), (int)xret);
			xrt_comp_native_destroy(&m_xcn);
			stopDirectModeCompositor();
			return;
		}
		m_xcnBegun = true;

		m_direct.reset(new OvrnDirectMode());
		OvrnDirectMode &dm = *m_direct;
		// SteamVR's world -> the head device's own space: undo the room, then the tracking origin's offset (the
		// reverse of devicePose plus the driver's world transform).
		struct xrt_device *head = m_head;
		OvrdRoom *room = &m_room;
		dm.world_to_device = [head, room](const struct xrt_pose &world) {
			const ovrd_room_transform T = room->transform();
			struct xrt_pose r = {T.rotation, T.translation};
			struct xrt_pose r_inv, offset_inv, driver, device;
			math_pose_invert(&r, &r_inv);
			math_pose_transform(&r_inv, &world, &driver);
			math_pose_invert(&head->tracking_origin->initial_offset, &offset_inv);
			math_pose_transform(&offset_inv, &driver, &device);
			return device;
		};
		dm.check_head = m_head;
		dm.gpu_sync = debug_get_bool_option_ovrn_direct_mode_gpu_sync();
		dm.copy_mode = debug_get_bool_option_ovrn_direct_mode_copy();
		dm.vsync_lead_ns = (int64_t)(debug_get_float_option_ovrn_direct_mode_vsync_lead_ms() * 1e6);
		// Learned from SteamVR's arrivals unless set (a fixed value for tests).
		dm.learn_lead = getenv("OVRN_DIRECT_MODE_VSYNC_LEAD_MS") == nullptr;
		dm.hold = debug_get_bool_option_ovrn_direct_mode_hold();
		dm.max_layers = std::max(1, (int)debug_get_num_option_ovrn_direct_mode_layers());
		dm.capture_after_s = debug_get_float_option_ovrn_direct_mode_capture_s();
		OvrnDirectMode::Output out;
		out.xcn = m_xcn;
		out.head = m_head;
		// SteamVR renders each eye with GetProjectionRaw's frustum (the device's fov) and our eye-to-head poses.
		out.fov[0] = m_head->hmd->distortion.fov[0];
		out.fov[1] = m_head->hmd->distortion.fov[1];
		for (int e = 0; e < 2; e++) {
			out.eye_in_head[e] = toXrt(m_eyes[e]);
		}
		dm.setOutput(out);
		dm.room.setSource(m_head->hmd->passthrough);
		ovrd_log("ovrn: headset cameras in direct mode: %s\n",
		         dm.room.available() ? "shown by Monado's compositor (the headset's button)" : "none");
		ovrd_log("ovrn: direct mode on (%s): Monado's compositor shows SteamVR's frames on the headset\n",
		         source.c_str());
	}

	void
	stopDirectModeCompositor()
	{
		if (m_xcn != NULL) {
			if (m_xcnBegun) {
				xrt_comp_end_session(&m_xcn->base);
			}
			xrt_comp_native_destroy(&m_xcn);
		}
		m_xcnBegun = false;
		xrt_session_destroy(&m_xs);
		xrt_syscomp_destroy(&m_xsysc);
	}

	static struct xrt_pose
	toXrt(const Pose &p)
	{
		struct xrt_pose x;
		x.orientation = {(float)p.orientation.x, (float)p.orientation.y, (float)p.orientation.z,
		                 (float)p.orientation.w};
		x.position = {(float)p.position.x, (float)p.position.y, (float)p.position.z};
		return x;
	}

	void
	readEyes(Pose out[2])
	{
		struct xrt_vec3 ipd = {0.063f, 0, 0};
		struct xrt_space_relation head;
		struct xrt_fov fovs[2];
		struct xrt_pose poses[2];
		xrt_device_get_view_poses(m_head, &ipd, now_ns(), XRT_VIEW_TYPE_STEREO, 2, &head, fovs, poses);
		for (int e = 0; e < 2; e++) {
			out[e].orientation = {poses[e].orientation.x, poses[e].orientation.y, poses[e].orientation.z,
			                      poses[e].orientation.w};
			out[e].position = {poses[e].position.x, poses[e].position.y, poses[e].position.z};
		}
	}

	static bool
	devicePose(struct xrt_device *xdev, enum xrt_input_name input, int64_t at_ns, TrackedPose *out)
	{
		struct xrt_space_relation rel = {};
		if (xrt_device_get_tracked_pose(xdev, input, at_ns, &rel) != XRT_SUCCESS) {
			return false;
		}
		struct xrt_relation_chain chain = {};
		m_relation_chain_push_relation(&chain, &rel);
		m_relation_chain_push_pose_if_not_identity(&chain, &xdev->tracking_origin->initial_offset);
		m_relation_chain_resolve(&chain, &rel);

		*out = TrackedPose();
		const int f = rel.relation_flags;
		out->orientation_valid = (f & XRT_SPACE_RELATION_ORIENTATION_VALID_BIT) != 0;
		out->orientation_tracked = (f & XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT) != 0;
		out->position_valid = (f & XRT_SPACE_RELATION_POSITION_VALID_BIT) != 0;
		out->position_tracked = (f & XRT_SPACE_RELATION_POSITION_TRACKED_BIT) != 0;
		if (out->orientation_valid) {
			out->pose.orientation = {rel.pose.orientation.x, rel.pose.orientation.y, rel.pose.orientation.z,
			                         rel.pose.orientation.w};
		}
		if (out->position_valid) {
			out->pose.position = {rel.pose.position.x, rel.pose.position.y, rel.pose.position.z};
		}
		if ((f & XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT) != 0) {
			out->linear_velocity = {rel.linear_velocity.x, rel.linear_velocity.y, rel.linear_velocity.z};
		}
		if ((f & XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT) != 0) {
			out->angular_velocity = {rel.angular_velocity.x, rel.angular_velocity.y, rel.angular_velocity.z};
		}
		return true;
	}

	struct xrt_instance *m_xinst = NULL;
	struct xrt_system *m_xsys = NULL;
	//! Driver direct mode only: Monado's system compositor, the session on it and its native compositor.
	struct xrt_system_compositor *m_xsysc = NULL;
	struct xrt_session *m_xs = NULL;
	struct xrt_compositor_native *m_xcn = NULL;
	std::unique_ptr<OvrnDirectMode> m_direct;
	bool m_xcnBegun = false;
	struct xrt_system_devices *m_xsysd = NULL;
	struct xrt_space_overseer *m_xso = NULL;
	struct xrt_device *m_head = NULL;
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	struct comp_recolor_host *m_recolorHost = NULL; //!< recolor in SteamVR's own mode (startRecolorHost)
#endif
	//! RunFrame and pose threads read them; set at start, or by runFrame when a late controller is ready.
	std::atomic<struct xrt_device *> m_hand[2] = {{NULL}, {NULL}};
	bool m_handTrackingWanted = false; //!< DriverKit's setting
	bool m_handTrackingOn = false;     //!< RunFrame thread
#ifdef OVRN_CONTROLLER_HOTPLUG
	std::atomic<struct xrt_device *> m_late[2] = {{NULL}, {NULL}}; //!< made by the hotplug thread
	struct xrt_frame_context m_lateFctx = {};
	std::thread m_hotplug;
	std::mutex m_hpMutex;
	std::condition_variable m_hpCv;
	bool m_hpQuit = false;
#endif
	std::mutex m_eyeMutex;
	Pose m_eyes[2];
	OvrdRoom m_room;
	struct xrt_vec3 m_outline[64] = {}; //!< the left controller's outline in its grip frame (room capture)
	size_t m_outlineCount = 0;
	float m_outlineRadius = 0;
};

} // namespace

std::unique_ptr<Backend>
make_monado_backend()
{
	return std::unique_ptr<Backend>(new MonadoBackend());
}

} // namespace ovrn
