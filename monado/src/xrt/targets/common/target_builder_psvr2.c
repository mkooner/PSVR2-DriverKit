// Copyright 2025, Beyley Cardellio
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2 prober code.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @ingroup xrt_iface
 */

#include "psvr2/psvr2.h"
#include "xrt/xrt_config_drivers.h"
#include "xrt/xrt_passthrough.h"
#include "xrt/xrt_prober.h"
#include "xrt/xrt_system.h"

#include "util/u_debug.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef XRT_OS_LINUX
#include <dirent.h>
#endif
#include "os/os_threading.h"
#include "util/u_misc.h"
#include "util/u_logging.h"
#include "util/u_trace_marker.h"
#include "util/u_builder_search.h"

#include "target_builder_helpers.h"
#include "target_builder_psvr2.h"
#ifdef XRT_OS_OSX
#include "macos_test_hands.h"
#endif

#include "psvr2/psvr2_interface.h"

#ifdef XRT_BUILD_DRIVER_HANDTRACKING
#include "psvr2/psvr2_hand_tracking.h"
#include "psvr2/psvr2_hand_interaction.h"
#include "ht_ctrl_emu/ht_ctrl_emu_interface.h"
#endif

#ifdef XRT_BUILD_DRIVER_PSSENSE
#include "pssense/pssense_interface.h"
#endif

/*
 *
 * Internal structures
 *
 */

struct psvr2_builder
{
	struct t_builder base;

#ifdef XRT_BUILD_DRIVER_PSSENSE
	struct xrt_device *pssense_left;
	struct xrt_device *pssense_right;

	struct t_timing_event_source *timing_event_source;

	struct t_constellation_tracker *constellation_tracker;
#endif
	enum u_logging_level log_level;
	//! Sense controllers were connected at the start (Monado's clients then get no hands).
	bool have_sense;
	//! Hands and controllers take turns (hand tracking on monado-service): the hand tracker and both hands, or NULL.
	struct xrt_device *ht, *swap_hand[2];
};

static struct psvr2_builder *
psvr2_builder(struct xrt_builder *xb)
{
	return (struct psvr2_builder *)xb;
}

/*
 *
 * Misc stuff.
 *
 */

DEBUG_GET_ONCE_LOG_OPTION(psvr2_log, "PSVR2_LOG", U_LOGGING_WARN)
#ifdef XRT_OS_OSX
//! Not set: true. Set to 0: the real headset or nothing, see simulated_prober.c.
DEBUG_GET_ONCE_BOOL_OPTION(simulated_not_forbidden, "SIMULATED_ENABLE", true)
#endif
//! monado-service: the headset's cameras as OpenXR apps' background. Off: nothing of it is made, no alpha blending.
#if defined(XRT_OS_WINDOWS) || defined(XRT_OS_OSX)
#define PASSTHROUGH_DEFAULT true
#else
#define PASSTHROUGH_DEFAULT false
#endif
DEBUG_GET_ONCE_BOOL_OPTION(psvr2_passthrough, "PSVR2_PASSTHROUGH", PASSTHROUGH_DEFAULT)

#undef PSVR2_ERROR
#undef PSVR2_DEBUG
#define PSVR2_ERROR(p, ...) U_LOG_IFL_E(p->log_level, __VA_ARGS__)
#define PSVR2_DEBUG(p, ...) U_LOG_IFL_D(p->log_level, __VA_ARGS__)

//! Set by monado-service; the SteamVR plugin picks late controllers up itself.
static bool service_hotplug = false;

void
t_builder_psvr2_set_service_hotplug(bool enable)
{
	service_hotplug = enable;
}

//! Set by the SteamVR plugin in direct mode.
static bool force_passthrough = false;

void
t_builder_psvr2_set_passthrough(bool enable)
{
	force_passthrough = enable;
}

//! See t_builder_psvr2_set_room.
static struct
{
	void (*start)(struct xrt_device *head, struct xrt_space_overseer *xso);
	void (*stop)(void);
	void (*destroy)(struct xrt_space_overseer *xso);
} room;

void
t_builder_psvr2_set_room(void (*start)(struct xrt_device *head, struct xrt_space_overseer *xso), void (*stop)(void))
{
	room.start = start;
	room.stop = stop;
}

static void
room_spaces_destroy(struct xrt_space_overseer *xso)
{
	room.stop();
	room.destroy(xso);
}

//! See t_builder_psvr2_get_sense_addresses. Written by the builder, then by the hotplug thread.
static char sense_addresses[2][18];

void
t_builder_psvr2_get_sense_addresses(char out_addresses[2][18])
{
	memcpy(out_addresses, sense_addresses, sizeof(sense_addresses));
}

#ifdef XRT_BUILD_DRIVER_PSSENSE
static void
remember_sense_address(int side, struct xrt_prober *xp, struct xrt_prober_device *xpdev)
{
	unsigned char serial[XRT_DEVICE_NAME_LEN] = {0};
	if (xrt_prober_get_string_descriptor(xp, xpdev, XRT_PROBER_STRING_SERIAL_NUMBER, serial, sizeof(serial) - 1) > 0) {
		snprintf(sense_addresses[side], sizeof(sense_addresses[side]), "%s", (const char *)serial);
	}
}
#endif

static const char *driver_list[] = {
    "psvr2",
    "pssense",
};


/*
 *
 * Member functions.
 *
 */

static xrt_result_t
psvr2_estimate_system(struct xrt_builder *xb,
                      cJSON *config,
                      struct xrt_prober *xp,
                      struct xrt_builder_estimate *estimate)
{
	struct psvr2_builder *pb = psvr2_builder(xb);

	struct xrt_prober_device **xpdevs = NULL;
	size_t xpdev_count = 0;
	xrt_result_t xret = XRT_SUCCESS;

	U_ZERO(estimate);

	xret = xrt_prober_lock_list(xp, &xpdevs, &xpdev_count);
	U_LOG_CHK_AND_RET(pb->log_level, xret, "xrt_prober_lock_list");

	struct xrt_prober_device *dev =
	    u_builder_find_prober_device(xpdevs, xpdev_count, PSVR2_VID, PSVR2_PID, XRT_BUS_TYPE_USB);
	if (dev != NULL) {
		estimate->certain.head = true;
		estimate->certain.dof6 = true;
	}
#ifdef XRT_OS_OSX
	// Without a headset the start then fails here and says why. The legacy builder would go on without any head and crash.
	estimate->maybe.head = !debug_get_bool_option_simulated_not_forbidden();
#endif

#ifdef XRT_BUILD_DRIVER_PSSENSE
	struct xrt_prober_device *dev_controller_left =
	    u_builder_find_prober_device(xpdevs, xpdev_count, PSSENSE_VID, PSSENSE_PID_LEFT, XRT_BUS_TYPE_ANY);
	if (dev_controller_left != NULL) {
		estimate->certain.left = true;
	}

	struct xrt_prober_device *dev_controller_right =
	    u_builder_find_prober_device(xpdevs, xpdev_count, PSSENSE_VID, PSSENSE_PID_RIGHT, XRT_BUS_TYPE_ANY);
	if (dev_controller_right != NULL) {
		estimate->certain.right = true;
	}
#endif

	PSVR2_DEBUG(pb, "PSVR2 builder estimate: head %d, left %d, right %d", estimate->certain.head,
	            estimate->certain.left, estimate->certain.right);

	xret = xrt_prober_unlock_list(xp, &xpdevs);
	U_LOG_CHK_AND_RET(pb->log_level, xret, "xrt_prober_unlock_list");

	return xret;
}

static xrt_result_t
psvr2_open_system_impl(struct xrt_builder *xb,
                       cJSON *config,
                       struct xrt_prober *xp,
                       struct xrt_tracking_origin *origin,
                       struct xrt_system_devices *xsysd,
                       struct xrt_frame_context *xfctx,
                       struct t_builder_options *tbo)
{
	struct psvr2_builder *pb = psvr2_builder(xb);
	struct xrt_prober_device **xpdevs = NULL;
	size_t xpdev_count = 0;
	xrt_result_t xret = XRT_SUCCESS;

	DRV_TRACE_MARKER();

	xret = xrt_prober_lock_list(xp, &xpdevs, &xpdev_count);
	if (xret != XRT_SUCCESS) {
		goto unlock_and_fail;
	}

	/*
	 * Every Sony device the scan found, with its bus: a user's 2026-11-23 runs had both Sense controllers connected
	 * over Bluetooth, yet none here and no error, so nothing said whether Linux had made an HID device for them.
	 */
	{
		char sony[256] = "";
		size_t n = 0, count = 0;
		bool left = false, right = false;
		for (size_t i = 0; i < xpdev_count; i++) {
			const struct xrt_prober_device *d = xpdevs[i];
			if (d == NULL || d->vendor_id != 0x054c) {
				continue;
			}
			count++;
			left = left || d->product_id == 0x0e45;
			right = right || d->product_id == 0x0e46;
			const char *what = d->product_id == 0x0cde   ? "PS VR2 headset"
			                   : d->product_id == 0x0e45 ? "Sense left"
			                   : d->product_id == 0x0e46 ? "Sense right"
			                                             : "other";
			const char *bus = d->bus == XRT_BUS_TYPE_USB         ? "USB"
			                  : d->bus == XRT_BUS_TYPE_BLUETOOTH ? "Bluetooth"
			                                                     : "unknown bus";
			if (n < sizeof(sony)) {
				int w = snprintf(sony + n, sizeof(sony) - n, "%s%04x %s (%s)", count > 1 ? ", " : "",
				                 d->product_id, what, bus);
				n += w > 0 ? (size_t)w : 0;
			}
		}
		U_LOG_I("Device scan: %zu devices, Sony: %s", xpdev_count, count > 0 ? sony : "none");
		if (!left || !right) {
			U_LOG_I("Device scan: no %s%s%s: Linux has no HID device (/dev/hidraw*) for it, so it isn't connected "
			        "over Bluetooth, or Bluetooth connected it without its input (HID) profile; %s",
			        !left ? "Sense left (054c:0e45)" : "", !left && !right ? " or " : "",
			        !right ? "Sense right (054c:0e46)" : "",
			        !service_hotplug || !psvr2_hand_tracking_enabled()
			            ? "one connected later is picked up"
			            : "until one connects, the bare hand is used on its side");
		}
	}

	struct xrt_device *head_xdev = NULL;
	struct xrt_prober_device *head_xpdev =
	    u_builder_find_prober_device(xpdevs, xpdev_count, PSVR2_VID, PSVR2_PID, XRT_BUS_TYPE_USB);
#ifdef XRT_OS_OSX
	if (head_xpdev == NULL) {
		U_LOG_E("No PS VR2 headset on USB, and SIMULATED_ENABLE=0 rules out the simulated one");
		goto unlock_and_fail;
	}
#endif
	if (head_xpdev != NULL) {
		// No hand tracking while Sense controllers are connected (switched off, they aren't, and hands are used).
		bool have_sense = false;
#ifdef XRT_BUILD_DRIVER_PSSENSE
		have_sense = u_builder_find_prober_device(xpdevs, xpdev_count, PSSENSE_VID, PSSENSE_PID_LEFT,
		                                          XRT_BUS_TYPE_ANY) != NULL ||
		             u_builder_find_prober_device(xpdevs, xpdev_count, PSSENSE_VID, PSSENSE_PID_RIGHT,
		                                          XRT_BUS_TYPE_ANY) != NULL;
#endif
		/*
		 * The hand tracker is made whenever hand tracking is asked for; it only tracks while switched on. Here
		 * (Monado's own clients) that's when no Sense controller is connected at the start, as before; the SteamVR
		 * driver switches it itself as controllers go off and on.
		 */
		psvr2_hand_tracking_set_allowed(true);
		pb->have_sense = have_sense;
		head_xdev = psvr2_hmd_create(head_xpdev);
		if (head_xdev == NULL) {
			PSVR2_ERROR(psvr2_builder(xb), "PSVR2 HMD device creation failed");
			goto unlock_and_fail;
		}
#ifdef XRT_OS_OSX
#ifdef XRT_BUILD_DRIVER_PSSENSE
		// WP-28: PS Sense is built on macOS now, so the HMD's timing source gets the controllers' timing sinks
		// like elsewhere. Without PS Sense the member is not there and the source has no sink (WP-07's gap,
		// the PSVR2-without-PSSENSE config, still reported not fixed where it applies).
		pb->timing_event_source = psvr2_hmd_get_timing_event_source((struct psvr2_hmd *)head_xdev);
#endif
#else
		pb->timing_event_source = psvr2_hmd_get_timing_event_source((struct psvr2_hmd *)head_xdev);
#endif
		xsysd->static_xdevs[xsysd->static_xdev_count++] = head_xdev;

		// The SteamVR plugin has its own camera path, except in direct mode.
		if ((force_passthrough || (service_hotplug && debug_get_bool_option_psvr2_passthrough())) &&
		    !psvr2_hmd_enable_passthrough(head_xdev)) {
			PSVR2_ERROR(pb, "PS VR2 passthrough couldn't be set up, OpenXR apps get none");
		}
#ifdef XRT_OS_WINDOWS
		// No WayVR on Windows: monado-service shows the sky and takes the button by itself.
		if (service_hotplug && head_xdev->hmd->passthrough != NULL) {
			head_xdev->hmd->passthrough->without_wayvr = true;
		}
#endif
#ifdef XRT_OS_OSX
		// WP-27, as Windows: the service shows the sky while no app runs and takes the headset's button by itself.
		if (service_hotplug && head_xdev->hmd->passthrough != NULL) {
			head_xdev->hmd->passthrough->without_wayvr = true;
		}
#endif
	}

	tbo->head = head_xdev;
	tbo->eyes = head_xdev;
	tbo->face = head_xdev;

	// Hand tracking: emulated hand controllers from the bottom cameras (PSVR2_HAND_TRACKING). Added after the
	// head: devices are destroyed in order, so the headset's USB thread (which feeds the hand tracker) has stopped
	// before the hand tracker goes.
	struct xrt_device *left_ht = NULL, *right_ht = NULL;
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
	if (head_xdev != NULL && psvr2_hand_tracking_enabled()) {
		struct xrt_device *ht = psvr2_hand_tracking_create(head_xdev);
		struct xrt_device *two_hands[2] = {NULL, NULL};
		if (ht != NULL && cemu_devices_create(head_xdev, ht, two_hands) == 2) {
			psvr2_hmd_attach_hand_tracking(head_xdev, ht);
			psvr2_hand_tracking_set_active(ht, !pb->have_sense);
			// OpenXR apps on monado-service get the hands as hand interaction devices (the SteamVR driver has its own
			// hand devices and only reads the joints).
			struct xrt_device *oxr_hands[2] = {NULL, NULL};
			if (service_hotplug && psvr2_hand_interaction_create(head_xdev, ht, two_hands,
			                                                     psvr2_hand_tracking_get_gestures, oxr_hands)) {
				two_hands[0] = oxr_hands[0];
				two_hands[1] = oxr_hands[1];
				// The Sense controllers are what is expected: one that connects later takes its hand's place.
				pb->ht = ht;
				pb->swap_hand[0] = oxr_hands[0];
				pb->swap_hand[1] = oxr_hands[1];
			}
			left_ht = two_hands[0];
			right_ht = two_hands[1];
			xsysd->static_xdevs[xsysd->static_xdev_count++] = left_ht;
			xsysd->static_xdevs[xsysd->static_xdev_count++] = right_ht;
		} else {
			PSVR2_ERROR(pb, "PS VR2 hand tracking device creation failed");
			if (ht != NULL) {
				xrt_device_destroy(&ht);
			}
		}
	}
#endif
	tbo->hand_tracking.unobstructed.left = left_ht;
	tbo->hand_tracking.unobstructed.right = right_ht;
	// Hands take the controller roles while no Sense controller is there (swap_get_roles).
	tbo->left = left_ht;
	tbo->right = right_ht;

#ifdef XRT_BUILD_DRIVER_PSSENSE

	struct xrt_device *left_xdev = NULL;
	struct xrt_prober_device *left_xpdev =
	    u_builder_find_prober_device(xpdevs, xpdev_count, PSSENSE_VID, PSSENSE_PID_LEFT, XRT_BUS_TYPE_ANY);
	if (left_xpdev != NULL) {
		struct t_timing_event_sink *timing_sink;
		left_xdev = pssense_create(xp, left_xpdev, xfctx, &timing_sink);
		if (left_xdev == NULL) {
			PSVR2_ERROR(psvr2_builder(xb), "PS Sense left controller device creation failed");
		} else {
			xsysd->static_xdevs[xsysd->static_xdev_count++] = left_xdev;
			remember_sense_address(0, xp, left_xpdev);
			t_timing_event_source_add_sink(pb->timing_event_source, timing_sink);
			// pssense_add_to_constellation_tracker(left_xdev, pb->constellation_tracker);
		}
	}

	struct xrt_device *right_xdev = NULL;
	struct xrt_prober_device *right_xpdev =
	    u_builder_find_prober_device(xpdevs, xpdev_count, PSSENSE_VID, PSSENSE_PID_RIGHT, XRT_BUS_TYPE_ANY);
	if (right_xpdev != NULL) {
		struct t_timing_event_sink *timing_sink;
		right_xdev = pssense_create(xp, right_xpdev, xfctx, &timing_sink);
		if (right_xdev == NULL) {
			PSVR2_ERROR(psvr2_builder(xb), "PS Sense right controller device creation failed");
		} else {
			xsysd->static_xdevs[xsysd->static_xdev_count++] = right_xdev;
			remember_sense_address(1, xp, right_xpdev);
			t_timing_event_source_add_sink(pb->timing_event_source, timing_sink);
			// pssense_add_to_constellation_tracker(right_xdev, pb->constellation_tracker);
		}
	}

	/*
	 * monado-service: a side that isn't connected yet is created without a connection, and psvr2_hotplug_run gives it
	 * one when it turns up (a user's 2026-11-28 run: WayVR with no controllers at all, as both came after the start).
	 * With hand tracking, the hands have the controller roles until then.
	 */
	const bool hotplug = service_hotplug && head_xdev != NULL;
	for (int i = 0; hotplug && (left_ht == NULL || pb->ht != NULL) && i < 2; i++) {
		struct xrt_device **side = i == 0 ? &left_xdev : &right_xdev;
		struct t_timing_event_sink *timing_sink = NULL;
		if (*side != NULL || (*side = pssense_create_unconnected(i == 0, xfctx, &timing_sink)) == NULL) {
			continue;
		}
		xsysd->static_xdevs[xsysd->static_xdev_count++] = *side;
		t_timing_event_source_add_sink(pb->timing_event_source, timing_sink);
	}
	pb->pssense_left = left_xdev;
	pb->pssense_right = right_xdev;

	if (left_xdev != NULL) {
		tbo->left = left_xdev;
	}
	if (right_xdev != NULL) {
		tbo->right = right_xdev;
	}
#ifdef XRT_OS_OSX
	/*
	 * The controllers get the LED tracker's origin when it is created, which waits for the headset's calibration block. The
	 * first time a headset is used no copy of that is saved, and the spaces are set up before it arrives, from the
	 * controllers' own origins: both hands were 20 cm to the side, 30 cm down and 50 cm forward of where they are until the
	 * next start. The head's origin has the offset that the tracker's gets.
	 */
	for (int i = 0; i < 2; i++) {
		struct xrt_device *side = i == 0 ? left_xdev : right_xdev;
		if (side != NULL) {
			side->tracking_origin = head_xdev->tracking_origin;
		}
	}
#endif
	((struct psvr2_hmd *)head_xdev)->pssense_left = left_xdev;
	((struct psvr2_hmd *)head_xdev)->pssense_right = right_xdev;
	if (left_xdev != NULL || right_xdev != NULL) {
		psvr2_hmd_controllers_attached(head_xdev);
	}
#endif

#ifdef XRT_OS_OSX
	// Tests: something for psvr2-xr-models to show without controllers and hand tracking.
	struct xrt_device *test_hands[2];
	if (macos_test_hands_create(head_xdev->tracking_origin, test_hands)) {
		for (int i = 0; i < 2; i++) {
			xsysd->static_xdevs[xsysd->static_xdev_count++] = test_hands[i];
		}
		tbo->left = tbo->hand_tracking.unobstructed.left = test_hands[0];
		tbo->right = tbo->hand_tracking.unobstructed.right = test_hands[1];
	}
#endif

	xret = xrt_prober_unlock_list(xp, &xpdevs);
	if (xret != XRT_SUCCESS) {
		goto fail;
	}

	return XRT_SUCCESS;


unlock_and_fail:
	xret = xrt_prober_unlock_list(xp, &xpdevs);
	if (xret != XRT_SUCCESS) {
		return xret;
	}

	/* Fallthrough */
fail:
	return XRT_ERROR_DEVICE_CREATION_FAILED;
}

/*
 *
 * Controllers that connect (again) while monado-service runs.
 *
 */

#ifdef XRT_BUILD_DRIVER_PSSENSE
static struct
{
	struct os_thread_helper oth;
	struct xrt_prober *xp;
	struct xrt_device *hand[2];
	void (*destroy)(struct xrt_system_devices *xsysd);
	//! Hands and controllers taking turns, NULL if they don't.
	struct xrt_device *ht, *swap_hand[2];
	xrt_result_t (*get_roles)(struct xrt_system_devices *xsysd, struct xrt_system_roles *out_roles);
	struct os_mutex roles_lock;
	uint64_t generation;
	bool is_controller[2]; //!< as of that generation
} hp;

#ifdef XRT_BUILD_DRIVER_HANDTRACKING
static int32_t
role_index(struct xrt_system_devices *xsysd, struct xrt_device *xdev)
{
	for (uint32_t i = 0; i < xsysd->static_xdev_count; i++) {
		if (xsysd->static_xdevs[i] == xdev) {
			return (int32_t)i;
		}
	}
	return -1;
}

//! Each side is the controller's while it's connected, else the hand's. With roles_lock.
static void
swap_update_locked(void)
{
	bool changed = hp.generation == 0;
	for (int i = 0; i < 2; i++) {
		const bool controller = !pssense_is_disconnected(hp.hand[i]);
		if (controller != hp.is_controller[i] || hp.generation == 0) {
			U_LOG_I("%s side: %s", i == 0 ? "Left" : "Right", controller ? "Sense controller" : "bare hand");
			psvr2_hand_interaction_set_replaced(hp.swap_hand[i], controller);
			hp.is_controller[i] = controller;
			changed = true;
		}
	}
	// The static roles' generation is 1: a client has to see a newer one.
	hp.generation = changed ? (hp.generation == 0 ? 2 : hp.generation + 1) : hp.generation;
}

static xrt_result_t
swap_get_roles(struct xrt_system_devices *xsysd, struct xrt_system_roles *out_roles)
{
	xrt_result_t xret = hp.get_roles(xsysd, out_roles);
	if (xret != XRT_SUCCESS) {
		return xret;
	}
	os_mutex_lock(&hp.roles_lock);
	swap_update_locked();
	out_roles->generation_id = hp.generation;
	out_roles->left = role_index(xsysd, hp.is_controller[0] ? hp.hand[0] : hp.swap_hand[0]);
	out_roles->right = role_index(xsysd, hp.is_controller[1] ? hp.hand[1] : hp.swap_hand[1]);
	os_mutex_unlock(&hp.roles_lock);
	return XRT_SUCCESS;
}
#endif

//! Linux has an input device for this side (cheap: the full probe only runs once there is something to find).
static bool
hotplug_hid_present(uint16_t pid)
{
#ifdef XRT_OS_LINUX
	char want[32];
	snprintf(want, sizeof(want), ":%08X:%08X", PSSENSE_VID, pid);
	bool found = false;
	DIR *dir = opendir("/sys/class/hidraw");
	if (dir == NULL) {
		return true;
	}
	for (struct dirent *de; !found && (de = readdir(dir)) != NULL;) {
		char path[320], line[256];
		snprintf(path, sizeof(path), "/sys/class/hidraw/%s/device/uevent", de->d_name);
		FILE *f = fopen(path, "r");
		while (f != NULL && !found && fgets(line, sizeof(line), f) != NULL) {
			found = strncmp(line, "HID_ID=", 7) == 0 && strstr(line, want) != NULL;
		}
		if (f != NULL) {
			fclose(f);
		}
	}
	closedir(dir);
	return found;
#else
	return true;
#endif
}

static void
hotplug_scan(void)
{
	static const uint16_t pids[2] = {PSSENSE_PID_LEFT, PSSENSE_PID_RIGHT};
	bool want[2] = {false, false};
	for (int i = 0; i < 2; i++) {
		want[i] = hp.hand[i] != NULL && pssense_is_disconnected(hp.hand[i]) && hotplug_hid_present(pids[i]);
	}
	if ((!want[0] && !want[1]) || xrt_prober_probe(hp.xp) != XRT_SUCCESS) {
		return;
	}
	struct xrt_prober_device **devs = NULL;
	size_t count = 0;
	if (xrt_prober_lock_list(hp.xp, &devs, &count) != XRT_SUCCESS) {
		return;
	}
	for (int i = 0; i < 2; i++) {
		struct xrt_prober_device *dev =
		    want[i] ? u_builder_find_prober_device(devs, count, PSSENSE_VID, pids[i], XRT_BUS_TYPE_ANY) : NULL;
		if (dev != NULL && pssense_reconnect(hp.hand[i], hp.xp, dev) > 0) {
			remember_sense_address(i, hp.xp, dev);
			U_LOG_I("%s Sense controller connected while running", i == 0 ? "Left" : "Right");
		}
	}
	xrt_prober_unlock_list(hp.xp, &devs);
}

static void *
hotplug_run(void *ptr)
{
	(void)ptr;
	os_thread_helper_lock(&hp.oth);
	while (os_thread_helper_is_running_locked(&hp.oth)) {
		struct timespec until;
#ifdef _MSC_VER
		timespec_get(&until, TIME_UTC); // the same clock
#else
		clock_gettime(CLOCK_REALTIME, &until);
#endif
		until.tv_sec += 2;
		pthread_cond_timedwait(&hp.oth.cond, &hp.oth.mutex, &until);
		if (!os_thread_helper_is_running_locked(&hp.oth)) {
			break;
		}
		os_thread_helper_unlock(&hp.oth);
		hotplug_scan();
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
		if (hp.ht != NULL) {
			// Also when no app asks for input: one that only reads the joints.
			os_mutex_lock(&hp.roles_lock);
			swap_update_locked();
			os_mutex_unlock(&hp.roles_lock);
			psvr2_hand_tracking_set_active(hp.ht, pssense_is_disconnected(hp.hand[0]) ||
			                                          pssense_is_disconnected(hp.hand[1]));
		}
#endif
		os_thread_helper_lock(&hp.oth);
	}
	os_thread_helper_unlock(&hp.oth);
	return NULL;
}

static void
hotplug_devices_destroy(struct xrt_system_devices *xsysd)
{
	// Before the devices go.
	os_thread_helper_destroy(&hp.oth);
	hp.destroy(xsysd);
	if (hp.ht != NULL) {
		os_mutex_destroy(&hp.roles_lock);
		hp.ht = NULL;
	}
}
#endif

static xrt_result_t
psvr2_open_system(struct xrt_builder *xb,
                  cJSON *config,
                  struct xrt_prober *xp,
                  struct xrt_session_event_sink *broadcast,
                  struct xrt_system_devices **out_xsysd,
                  struct xrt_space_overseer **out_xso)
{
	xrt_result_t xret = t_builder_open_system_static_roles(xb, config, xp, broadcast, out_xsysd, out_xso);
	if (xret == XRT_SUCCESS && room.start != NULL) {
		room.destroy = (*out_xso)->destroy;
		(*out_xso)->destroy = room_spaces_destroy;
		room.start((*out_xsysd)->static_roles.head, *out_xso);
	}
#ifdef XRT_BUILD_DRIVER_PSSENSE
	struct psvr2_builder *pb = psvr2_builder(xb);
	if (xret != XRT_SUCCESS || !service_hotplug || (pb->pssense_left == NULL && pb->pssense_right == NULL)) {
		return xret;
	}
	hp.xp = xp;
	hp.hand[0] = pb->pssense_left;
	hp.hand[1] = pb->pssense_right;
#ifdef XRT_BUILD_DRIVER_HANDTRACKING
	if (pb->ht != NULL && hp.hand[0] != NULL && hp.hand[1] != NULL && os_mutex_init(&hp.roles_lock) == 0) {
		hp.ht = pb->ht;
		hp.swap_hand[0] = pb->swap_hand[0];
		hp.swap_hand[1] = pb->swap_hand[1];
		hp.get_roles = (*out_xsysd)->get_roles;
		(*out_xsysd)->get_roles = swap_get_roles;
	}
#endif
	if (os_thread_helper_init(&hp.oth) != 0) {
		return xret;
	}
	if (os_thread_helper_start(&hp.oth, hotplug_run, NULL) != 0) {
		os_thread_helper_destroy(&hp.oth);
		return xret;
	}
	hp.destroy = (*out_xsysd)->destroy;
	(*out_xsysd)->destroy = hotplug_devices_destroy;
#endif
	return xret;
}

static void
psvr2_destroy(struct xrt_builder *xb)
{
	free(xb);
}


/*
 *
 * 'Exported' functions.
 *
 */

struct xrt_builder *
t_builder_psvr2_create(void)
{
	struct psvr2_builder *pb = U_TYPED_CALLOC(struct psvr2_builder);

	pb->log_level = debug_get_log_option_psvr2_log();

	// xrt_builder fields.
	pb->base.base.estimate_system = psvr2_estimate_system;
	pb->base.base.open_system = psvr2_open_system;
	pb->base.base.destroy = psvr2_destroy;
	pb->base.base.identifier = "psvr2";
	pb->base.base.name = "PlayStation VR 2";
	pb->base.base.driver_identifiers = driver_list;
	pb->base.base.driver_identifier_count = ARRAY_SIZE(driver_list);

	// t_builder fields.
	pb->base.open_system_static_roles = psvr2_open_system_impl;

	return &pb->base.base;
}
