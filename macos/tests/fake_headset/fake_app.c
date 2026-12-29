// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * A small OpenXR app without a window or a picture (XR_MND_headless), for the cases that need no compositor: it starts the
 * runtime, asks for the views 60 times a second, and stops everything in order. Then it says which threads are left.
 *
 *   fake_app <libopenxr_monado.dylib> <seconds>
 *
 * With FAKE_APP_HANDS naming a file it also asks for both hands as an app for Touch controllers does, and writes a line for
 * each answer: "<host's clock> <time asked for> <L|R> <validity flags> <position> <orientation> <trigger>". 5 s in it lets both vibrate.
 *
 * Exit code: 0 ran and stopped, 3 the runtime gave no system (the headset couldn't be opened), 128 + n it crashed with signal
 * n (it says where, and macOS files no crash report), 1 anything else.
 */
#define XR_USE_TIMESPEC
#include "view_log.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <mach/mach.h>
#include <openxr/openxr_loader_negotiation.h>
#include <openxr/openxr_platform.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>

static PFN_xrGetInstanceProcAddr get;

#define CALL(instance, name, ...)                                                                                              \
	do {                                                                                                                   \
		PFN_##name fn = NULL;                                                                                          \
		get(instance, #name, (PFN_xrVoidFunction *)&fn);                                                               \
		const XrResult r = fn != NULL ? fn(__VA_ARGS__) : XR_ERROR_FUNCTION_UNSUPPORTED;                               \
		if (XR_FAILED(r)) {                                                                                            \
			printf("app: %s failed: %d\n", #name, r);                                                              \
			return 1;                                                                                              \
		}                                                                                                              \
	} while (0)

static void
threads_left(void)
{
	thread_act_array_t threads;
	mach_msg_type_number_t n = 0;
	if (task_threads(mach_task_self(), &threads, &n) != KERN_SUCCESS) {
		return;
	}
	printf("app: %u threads left:", n);
	for (mach_msg_type_number_t i = 0; i < n; i++) {
		char name[64] = "";
		pthread_t t = pthread_from_mach_thread_np(threads[i]);
		if (t != NULL) {
			pthread_getname_np(t, name, sizeof(name));
		}
		printf(" [%s]", t != NULL && pthread_equal(t, pthread_self()) ? "main" : name);
	}
	printf("\n");
}

static struct
{
	FILE *out;
	XrActionSet set;
	XrAction grip, trigger, haptic;
	XrPath side[2];
	XrSpace space[2];
	bool shaken;
} hands;

#define NAMED(info, id) (strcpy((info).actionName, id), strcpy((info).localizedActionName, id))

static int
hands_begin(XrInstance instance, XrSession session)
{
	const char *path = getenv("FAKE_APP_HANDS");
	if (path == NULL || (hands.out = fopen(path, "w")) == NULL) {
		return 0;
	}
	XrActionSetCreateInfo set = {.type = XR_TYPE_ACTION_SET_CREATE_INFO, .actionSetName = "hands", .localizedActionSetName = "hands"};
	CALL(instance, xrCreateActionSet, instance, &set, &hands.set);
	CALL(instance, xrStringToPath, instance, "/user/hand/left", &hands.side[0]);
	CALL(instance, xrStringToPath, instance, "/user/hand/right", &hands.side[1]);
	XrActionCreateInfo a = {.type = XR_TYPE_ACTION_CREATE_INFO, .countSubactionPaths = 2, .subactionPaths = hands.side};
	a.actionType = XR_ACTION_TYPE_POSE_INPUT, NAMED(a, "grip");
	CALL(instance, xrCreateAction, hands.set, &a, &hands.grip);
	a.actionType = XR_ACTION_TYPE_FLOAT_INPUT, NAMED(a, "trigger");
	CALL(instance, xrCreateAction, hands.set, &a, &hands.trigger);
	a.actionType = XR_ACTION_TYPE_VIBRATION_OUTPUT, NAMED(a, "haptic");
	CALL(instance, xrCreateAction, hands.set, &a, &hands.haptic);
	XrActionSuggestedBinding all[6];
	for (int i = 0; i < 6; i++) {
		static const char *names[3] = {"input/grip/pose", "input/trigger/value", "output/haptic"};
		char name[64];
		snprintf(name, sizeof(name), "/user/hand/%s/%s", i % 2 == 0 ? "left" : "right", names[i / 2]);
		all[i].action = i / 2 == 0 ? hands.grip : i / 2 == 1 ? hands.trigger : hands.haptic;
		CALL(instance, xrStringToPath, instance, name, &all[i].binding);
	}
	XrInteractionProfileSuggestedBinding bind = {
	    .type = XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, .countSuggestedBindings = 6, .suggestedBindings = all};
	CALL(instance, xrStringToPath, instance, "/interaction_profiles/oculus/touch_controller", &bind.interactionProfile);
	CALL(instance, xrSuggestInteractionProfileBindings, instance, &bind);
	const XrSessionActionSetsAttachInfo attach = {
	    .type = XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, .countActionSets = 1, .actionSets = &hands.set};
	CALL(instance, xrAttachSessionActionSets, session, &attach);
	for (int i = 0; i < 2; i++) {
		const XrActionSpaceCreateInfo space = {.type = XR_TYPE_ACTION_SPACE_CREATE_INFO,
		                                       .action = hands.grip,
		                                       .subactionPath = hands.side[i],
		                                       .poseInActionSpace.orientation.w = 1.0f};
		CALL(instance, xrCreateActionSpace, session, &space, &hands.space[i]);
	}
	return 0;
}

static int
hands_frame(XrInstance instance, XrSession session, XrSpace base, XrTime at, bool shake)
{
	if (hands.out == NULL) {
		return 0;
	}
	const XrActiveActionSet active = {.actionSet = hands.set};
	const XrActionsSyncInfo sync = {.type = XR_TYPE_ACTIONS_SYNC_INFO, .countActiveActionSets = 1, .activeActionSets = &active};
	CALL(instance, xrSyncActions, session, &sync);
	for (int i = 0; i < 2; i++) {
		XrSpaceLocation where = {.type = XR_TYPE_SPACE_LOCATION};
		CALL(instance, xrLocateSpace, hands.space[i], base, at, &where);
		const XrActionStateGetInfo get_info = {
		    .type = XR_TYPE_ACTION_STATE_GET_INFO, .action = hands.trigger, .subactionPath = hands.side[i]};
		XrActionStateFloat trigger = {.type = XR_TYPE_ACTION_STATE_FLOAT};
		CALL(instance, xrGetActionStateFloat, session, &get_info, &trigger);
		const XrPosef *p = &where.pose;
		fprintf(hands.out, "%llu %lld %c %llu %.6f %.6f %.6f %.7f %.7f %.7f %.7f %.3f\n",
		        (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW), (long long)at, "LR"[i],
		        (unsigned long long)where.locationFlags, p->position.x, p->position.y, p->position.z, p->orientation.x,
		        p->orientation.y, p->orientation.z, p->orientation.w, trigger.isActive ? trigger.currentState : -1.0f);
		if (shake && !hands.shaken) {
			const XrHapticActionInfo on = {
			    .type = XR_TYPE_HAPTIC_ACTION_INFO, .action = hands.haptic, .subactionPath = hands.side[i]};
			const XrHapticVibration v = {.type = XR_TYPE_HAPTIC_VIBRATION, .duration = 300000000, .amplitude = 1.0f};
			CALL(instance, xrApplyHapticFeedback, session, &on, (const XrHapticBaseHeader *)&v);
		}
	}
	hands.shaken = hands.shaken || shake;
	fflush(hands.out);
	return 0;
}

static int
run(XrInstance instance, XrSystemId system, double seconds)
{
	const XrSessionCreateInfo session_info = {.type = XR_TYPE_SESSION_CREATE_INFO, .systemId = system};
	XrSession session = XR_NULL_HANDLE;
	CALL(instance, xrCreateSession, instance, &session_info, &session);
	const XrReferenceSpaceCreateInfo space_info = {.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO,
	                                               .referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL,
	                                               .poseInReferenceSpace.orientation.w = 1.0f};
	XrSpace space = XR_NULL_HANDLE;
	CALL(instance, xrCreateReferenceSpace, session, &space_info, &space);

	if (hands_begin(instance, session) != 0) {
		return 1;
	}

	PFN_xrLocateViews locate = NULL;
	PFN_xrPollEvent poll = NULL;
	get(instance, "xrLocateViews", (PFN_xrVoidFunction *)&locate);
	get(instance, "xrPollEvent", (PFN_xrVoidFunction *)&poll);

	PFN_xrConvertTimespecTimeToTimeKHR to_time = NULL;
	get(instance, "xrConvertTimespecTimeToTimeKHR", (PFN_xrVoidFunction *)&to_time);
	if (locate == NULL || poll == NULL || to_time == NULL) {
		printf("app: a function is missing\n");
		return 1;
	}

	bool running = false;
	const uint64_t begin = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
	while ((double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - begin) * 1e-9 < seconds) {
		XrEventDataBuffer event = {.type = XR_TYPE_EVENT_DATA_BUFFER};
		while (poll(instance, &event) == XR_SUCCESS) {
			const XrEventDataSessionStateChanged *state = (const XrEventDataSessionStateChanged *)&event;
			if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
				printf("app: session state %d\n", state->state);
				if (state->state == XR_SESSION_STATE_READY) {
					const XrSessionBeginInfo begin_info = {
					    .type = XR_TYPE_SESSION_BEGIN_INFO,
					    .primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
					CALL(instance, xrBeginSession, session, &begin_info);
					running = true;
				}
			}
			event = (XrEventDataBuffer){.type = XR_TYPE_EVENT_DATA_BUFFER};
		}
		if (!running) {
			usleep(5000);
			continue;
		}
		// Without a compositor there are no frames to wait for: ask for the head 15 ms from now, 60 times a second.
		const uint64_t shown = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) + 15000000;
		const struct timespec ts = {(time_t)(shown / 1000000000), (long)(shown % 1000000000)};
		XrTime at = 0;
		to_time(instance, &ts, &at);
		const XrViewLocateInfo info = {.type = XR_TYPE_VIEW_LOCATE_INFO,
		                               .viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
		                               .displayTime = at,
		                               .space = space};
		XrViewState state = {.type = XR_TYPE_VIEW_STATE};
		XrView views[2] = {{.type = XR_TYPE_VIEW}, {.type = XR_TYPE_VIEW}};
		uint32_t count = 0;
		const XrResult res = locate(session, &info, &state, 2, &count, views);
		if (XR_FAILED(res)) {
			printf("app: xrLocateViews failed: %d\n", res);
			return 1;
		}
		view_log(&info, &state, count, views);
		if (hands_frame(instance, session, space, at, clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - begin > 5000000000) != 0) {
			return 1;
		}
		usleep(16000);
	}
	CALL(instance, xrDestroySession, session);
	return 0;
}

static void
crashed(int sig)
{
	void *at[32];
	backtrace_symbols_fd(at, backtrace(at, 32), STDOUT_FILENO);
	_exit(128 + sig);
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGSEGV, crashed);
	signal(SIGBUS, crashed);
	signal(SIGABRT, crashed);
	if (argc != 3) {
		return 2;
	}
	void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
	PFN_xrNegotiateLoaderRuntimeInterface negotiate =
	    lib != NULL ? (PFN_xrNegotiateLoaderRuntimeInterface)dlsym(lib, "xrNegotiateLoaderRuntimeInterface") : NULL;
	if (negotiate == NULL) {
		printf("app: can't load the runtime: %s\n", dlerror());
		return 1;
	}
	const XrNegotiateLoaderInfo loader = {
	    .structType = XR_LOADER_INTERFACE_STRUCT_LOADER_INFO,
	    .structVersion = XR_LOADER_INFO_STRUCT_VERSION,
	    .structSize = sizeof(loader),
	    .minInterfaceVersion = 1,
	    .maxInterfaceVersion = XR_CURRENT_LOADER_RUNTIME_VERSION,
	    .minApiVersion = XR_MAKE_VERSION(1, 0, 0),
	    .maxApiVersion = XR_MAKE_VERSION(1, 0x3ff, 0xfff),
	};
	XrNegotiateRuntimeRequest request = {
	    .structType = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST,
	    .structVersion = XR_RUNTIME_INFO_STRUCT_VERSION,
	    .structSize = sizeof(request),
	};
	if (XR_FAILED(negotiate(&loader, &request))) {
		printf("app: the runtime doesn't take this interface\n");
		return 1;
	}
	get = request.getInstanceProcAddr;

	const char *extensions[] = {"XR_MND_headless", "XR_KHR_convert_timespec_time"};
	const XrInstanceCreateInfo info = {
	    .type = XR_TYPE_INSTANCE_CREATE_INFO,
	    .applicationInfo = {.applicationName = "fake_app", .engineName = "", .apiVersion = XR_MAKE_VERSION(1, 0, 0)},
	    .enabledExtensionCount = 2,
	    .enabledExtensionNames = extensions,
	};
	PFN_xrCreateInstance create = NULL;
	get(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction *)&create);
	XrInstance instance = XR_NULL_HANDLE;
	XrResult res = create(&info, &instance);
	if (XR_FAILED(res)) {
		printf("app: xrCreateInstance: %d\n", res);
		return 3;
	}
	PFN_xrGetSystem get_system = NULL;
	get(instance, "xrGetSystem", (PFN_xrVoidFunction *)&get_system);
	const XrSystemGetInfo system_info = {.type = XR_TYPE_SYSTEM_GET_INFO,
	                                     .formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
	XrSystemId system = XR_NULL_SYSTEM_ID;
	res = get_system(instance, &system_info, &system);
	int code = 3;
	if (XR_FAILED(res)) {
		printf("app: xrGetSystem: %d\n", res);
	} else {
		XrSystemProperties properties = {.type = XR_TYPE_SYSTEM_PROPERTIES};
		CALL(instance, xrGetSystemProperties, instance, system, &properties);
		printf("app: system \"%s\"\n", properties.systemName);
		code = run(instance, system, atof(argv[2]));
	}
	CALL(instance, xrDestroyInstance, instance);
	threads_left();
	printf("app: stopped\n");
	return code;
}
