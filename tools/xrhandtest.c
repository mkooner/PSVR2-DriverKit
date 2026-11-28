// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//
// Hand tracking test on Monado: a headless OpenXR client (XR_MND_headless, no window) that asks for hand joints
// (XR_EXT_hand_tracking) and prints, twice a second and per hand, whether it's tracked, where the palm is relative to
// the head (cm: right, up, forward) and the thumb to index fingertip distance; then how often each hand was tracked.
// It also binds the gestures (XR_EXT_hand_interaction, XR_MNDX_system_buttons), as WayVR does, and prints each PINCH,
// FIST and SYSTEM (left hand) as it starts, with a count of each at the end.
//
//   XR_RUNTIME_JSON=<build>/openxr_monado-dev.json ./xrhandtest [seconds]
//
// Build: gcc -O2 -o xrhandtest xrhandtest.c -lopenxr_loader -lm
#define XR_USE_TIMESPEC
#include <time.h>
#include <unistd.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CK(x)                                                                                                          \
	do {                                                                                                           \
		XrResult r_ = (x);                                                                                     \
		if (XR_FAILED(r_)) {                                                                                   \
			printf("%s failed: %d\n", #x, r_);                                                             \
			return 1;                                                                                      \
		}                                                                                                      \
	} while (0)
#define FN(name)                                                                                                       \
	PFN_##name p_##name = NULL;                                                                                    \
	CK(xrGetInstanceProcAddr(inst, #name, (PFN_xrVoidFunction *)&p_##name))

int
main(int argc, char **argv)
{
	const double seconds = argc > 1 ? atof(argv[1]) : 60;
	const char *exts[] = {XR_MND_HEADLESS_EXTENSION_NAME, XR_EXT_HAND_TRACKING_EXTENSION_NAME,
	                      XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME, "XR_EXT_hand_interaction",
	                      "XR_MNDX_system_buttons"};
	XrInstanceCreateInfo ici = {XR_TYPE_INSTANCE_CREATE_INFO};
	strcpy(ici.applicationInfo.applicationName, "xrhandtest");
	ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
	ici.enabledExtensionCount = 5;
	ici.enabledExtensionNames = exts;
	XrInstance inst;
	CK(xrCreateInstance(&ici, &inst));
	XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO, NULL, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
	XrSystemId sys;
	CK(xrGetSystem(inst, &sgi, &sys));
	XrSystemHandTrackingPropertiesEXT hp = {XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
	XrSystemProperties sp = {XR_TYPE_SYSTEM_PROPERTIES, &hp};
	CK(xrGetSystemProperties(inst, sys, &sp));
	printf("%s, hand tracking %s\n", sp.systemName, hp.supportsHandTracking ? "available" : "NOT available");
	if (!hp.supportsHandTracking) {
		return 1;
	}
	FN(xrCreateHandTrackerEXT);
	FN(xrLocateHandJointsEXT);
	FN(xrDestroyHandTrackerEXT);
	FN(xrConvertTimespecTimeToTimeKHR);
	XrSessionCreateInfo sci = {XR_TYPE_SESSION_CREATE_INFO, NULL, 0, sys};
	XrSession ses;
	CK(xrCreateSession(inst, &sci, &ses));
	// Gestures: pinch and fist per hand, the left hand's system gesture; and where each hand points.
	enum { GESTURES = 5 };
	static const char *const gname[GESTURES] = {"left PINCH", "right PINCH", "left FIST", "right FIST", "left SYSTEM"};
	static const char *const gpath[GESTURES + 2] = {
	    "/user/hand/left/input/pinch_ext/value", "/user/hand/right/input/pinch_ext/value",
	    "/user/hand/left/input/grasp_ext/value", "/user/hand/right/input/grasp_ext/value",
	    "/user/hand/left/input/system/click",    "/user/hand/left/input/aim/pose",
	    "/user/hand/right/input/aim/pose"};
	XrActionSetCreateInfo asi = {XR_TYPE_ACTION_SET_CREATE_INFO, NULL, "hands", "Hands", 0};
	XrActionSet set;
	CK(xrCreateActionSet(inst, &asi, &set));
	XrAction act[GESTURES + 2];
	XrActionSuggestedBinding binds[GESTURES + 2];
	for (int i = 0; i < GESTURES + 2; i++) {
		XrActionCreateInfo ci = {XR_TYPE_ACTION_CREATE_INFO};
		snprintf(ci.actionName, sizeof(ci.actionName), "a%d", i);
		snprintf(ci.localizedActionName, sizeof(ci.localizedActionName), "A%d", i);
		ci.actionType = i >= GESTURES ? XR_ACTION_TYPE_POSE_INPUT
		                              : (i == 4 ? XR_ACTION_TYPE_BOOLEAN_INPUT : XR_ACTION_TYPE_FLOAT_INPUT);
		CK(xrCreateAction(set, &ci, &act[i]));
		binds[i].action = act[i];
		CK(xrStringToPath(inst, gpath[i], &binds[i].binding));
	}
	XrInteractionProfileSuggestedBinding sb = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, NULL, XR_NULL_PATH,
	                                           GESTURES + 2, binds};
	CK(xrStringToPath(inst, "/interaction_profiles/ext/hand_interaction_ext", &sb.interactionProfile));
	CK(xrSuggestInteractionProfileBindings(inst, &sb)); // fails on a driver from before the hand gestures
	XrSessionActionSetsAttachInfo sai = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, NULL, 1, &set};
	CK(xrAttachSessionActionSets(ses, &sai));
	XrSpace aim[2];
	for (int i = 0; i < 2; i++) {
		XrActionSpaceCreateInfo ci = {XR_TYPE_ACTION_SPACE_CREATE_INFO, NULL, act[GESTURES + i], XR_NULL_PATH,
		                              {{0, 0, 0, 1}, {0, 0, 0}}};
		CK(xrCreateActionSpace(ses, &ci, &aim[i]));
	}
	int gon[GESTURES] = {0}, gcount[GESTURES] = {0}, gactive = 0, aimed[2] = {0, 0};
	XrReferenceSpaceCreateInfo rci = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO, NULL, XR_REFERENCE_SPACE_TYPE_VIEW,
	                                  {{0, 0, 0, 1}, {0, 0, 0}}};
	XrSpace view;
	CK(xrCreateReferenceSpace(ses, &rci, &view));
	XrHandTrackerEXT ht[2];
	for (int i = 0; i < 2; i++) {
		XrHandTrackerCreateInfoEXT ci = {XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, NULL,
		                                 i ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT, XR_HAND_JOINT_SET_DEFAULT_EXT};
		CK(p_xrCreateHandTrackerEXT(ses, &ci, &ht[i]));
	}
	int total = 0, got[2] = {0, 0}, begun = 0;
	for (int n = 0; n < (int)(seconds * 60); n++) {
		XrEventDataBuffer ev = {XR_TYPE_EVENT_DATA_BUFFER};
		while (xrPollEvent(inst, &ev) == XR_SUCCESS) {
			XrEventDataSessionStateChanged *s = (XrEventDataSessionStateChanged *)&ev;
			if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED && s->state == XR_SESSION_STATE_READY) {
				XrSessionBeginInfo b = {XR_TYPE_SESSION_BEGIN_INFO, NULL,
				                        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
				CK(xrBeginSession(ses, &b));
				begun = 1;
			}
			ev = (XrEventDataBuffer){XR_TYPE_EVENT_DATA_BUFFER};
		}
		usleep(16667);
		if (!begun) {
			continue;
		}
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		XrTime now;
		CK(p_xrConvertTimespecTimeToTimeKHR(inst, &ts, &now));
		total++;
		XrActiveActionSet as = {set, XR_NULL_PATH};
		XrActionsSyncInfo si = {XR_TYPE_ACTIONS_SYNC_INFO, NULL, 1, &as};
		CK(xrSyncActions(ses, &si));
		for (int i = 0; i < GESTURES; i++) {
			XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO, NULL, act[i], XR_NULL_PATH};
			XrActionStateFloat f = {XR_TYPE_ACTION_STATE_FLOAT};
			XrActionStateBoolean b = {XR_TYPE_ACTION_STATE_BOOLEAN};
			if (i == 4) {
				CK(xrGetActionStateBoolean(ses, &gi, &b));
			} else {
				CK(xrGetActionStateFloat(ses, &gi, &f));
			}
			const int on = i == 4 ? b.currentState : f.currentState > 0.5f;
			gactive |= i == 4 ? b.isActive : f.isActive;
			if (on && !gon[i]) {
				gcount[i]++;
				printf("  %s\n", gname[i]);
				fflush(stdout);
			}
			gon[i] = on;
		}
		for (int i = 0; i < 2; i++) {
			XrSpaceLocation sl = {XR_TYPE_SPACE_LOCATION};
			CK(xrLocateSpace(aim[i], view, now, &sl));
			aimed[i] += (sl.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) != 0;
		}
		char line[256] = "";
		for (int i = 0; i < 2; i++) {
			XrHandJointLocationEXT j[XR_HAND_JOINT_COUNT_EXT];
			XrHandJointLocationsEXT l = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT, NULL, XR_FALSE, XR_HAND_JOINT_COUNT_EXT, j};
			XrHandJointsLocateInfoEXT li = {XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, NULL, view, now};
			CK(p_xrLocateHandJointsEXT(ht[i], &li, &l));
			size_t at = strlen(line);
			if (!l.isActive) {
				snprintf(line + at, sizeof(line) - at, "%s: -%36s", i ? "right" : "left", "");
				continue;
			}
			got[i]++;
			XrVector3f p = j[XR_HAND_JOINT_PALM_EXT].pose.position, a = j[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position,
			           b = j[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position;
			const double d = sqrt(pow(a.x - b.x, 2) + pow(a.y - b.y, 2) + pow(a.z - b.z, 2)) * 1000;
			snprintf(line + at, sizeof(line) - at, "%s: %+5.0f %+5.0f %+5.0f cm, pinch %3.0f mm   ",
			         i ? "right" : "left", p.x * 100, p.y * 100, -p.z * 100, d);
		}
		if (total % 30 == 0) {
			printf("%s\n", line);
			fflush(stdout);
		}
	}
	printf("tracked: left %d%%, right %d%% of %d samples\n", total ? 100 * got[0] / total : 0,
	       total ? 100 * got[1] / total : 0, total);
	printf("pointing: left %d%%, right %d%%\n", total ? 100 * aimed[0] / total : 0, total ? 100 * aimed[1] / total : 0);
	for (int i = 0; i < GESTURES; i++) {
		printf("%s: %d\n", gname[i], gcount[i]);
	}
	if (!gactive) {
		printf("The gestures were never available: are both Sense controllers off, and PSVR2_HAND_TRACKING=1 set?\n");
	}
	return 0;
}
