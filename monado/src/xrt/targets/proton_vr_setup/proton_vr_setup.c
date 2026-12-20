// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  An OpenVR runtime for Proton's VR setup only, while DriverKit's monado-service runs: Windows OpenXR games in
 *         any Proton then reach Monado.
 *
 * Valve's Proton turns its OpenXR bridge (wineopenxr) on only after its VR setup has asked the OpenVR runtime
 * (openvrpaths.vrpath's first "runtime", its bin/linux64/vrclient.so) these questions, in this order
 * (vrclient_x64/unixlib.cpp, vrclient_init_registry, Proton 10 and 11):
 *   1. VRClientCoreFactory("IVRClientCore_003"), then Init(VRApplication_Background)
 *   2. BIsHmdPresent()
 *   3. GetGenericInterface("IVRCompositor_028"), its GetVulkanInstanceExtensionsRequired and, for each GPU,
 *      GetVulkanDeviceExtensionsRequired
 *   4. Cleanup()
 * With all answered it marks VR as ready, and wineopenxr then asks the active OpenXR runtime (Monado, made the active
 * runtime by DriverKit) for what the game needs. With only Monado running nothing answered step 1 (SteamVR's own
 * vrclient.so needs a running SteamVR), so wineopenxr stayed off and the game found no OpenXR runtime.
 *
 * This answers exactly those questions and nothing else:
 * - Init: only VRApplication_Background, and only while monado-service is listening. A game starting OpenVR
 *   (VRApplication_Scene and the rest) gets VRInitError_Init_InvalidApplicationType: OpenVR games don't run on Monado
 *   through this.
 * - The Vulkan lists are empty: OpenVR on this runtime renders nothing, so it needs no Vulkan extensions. OpenXR's own
 *   list is what wineopenxr asks Monado for afterwards.
 *
 * C, not C++: no C++ runtime library that has to match the one in Steam's container. The two interfaces are C++
 * classes to Proton (Itanium ABI): an object is a pointer to its table of functions, in the order the methods are
 * declared, each taking the object first. The order is Proton's own (vrclient_x64/unix_private_generated.h,
 * u_IVRClientCore_IVRClientCore_003 and u_IVRCompositor_IVRCompositor_028).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE // strtok_r
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef PROTON_VR_SETUP_SOCKET
#define PROTON_VR_SETUP_SOCKET "monado_comp_ipc"
#endif

#define EXPORT __attribute__((visibility("default")))

/*
 * OpenVR's values (openvr.h).
 */

enum
{
	VR_APP_BACKGROUND = 3, // VRApplication_Background

	VR_INIT_NONE = 0,                           // VRInitError_None
	VR_INIT_INTERFACE_NOT_FOUND = 105,          // VRInitError_Init_InterfaceNotFound
	VR_INIT_NO_SERVER_FOR_BACKGROUND_APP = 121, // VRInitError_Init_NoServerForBackgroundApp
	VR_INIT_INVALID_APPLICATION_TYPE = 130,     // VRInitError_Init_InvalidApplicationType
};

static const char CLIENT_CORE_VERSION[] = "IVRClientCore_003";
static const char COMPOSITOR_VERSION[] = "IVRCompositor_028";

/*
 * Is monado-service there.
 */

/*!
 * A hexadecimal number, all of @p text (no strtoul: glibc 2.38 and newer turn that into __isoc23_strtoul, which an
 * older C library in a container wouldn't have).
 */
static bool
parse_hex(const char *text, unsigned long *out)
{
	unsigned long v = 0;
	const char *p = text;
	for (; *p != '\0'; p++) {
		const char c = *p;
		unsigned d;
		if (c >= '0' && c <= '9') {
			d = (unsigned)(c - '0');
		} else if (c >= 'a' && c <= 'f') {
			d = (unsigned)(c - 'a' + 10);
		} else if (c >= 'A' && c <= 'F') {
			d = (unsigned)(c - 'A' + 10);
		} else {
			return false;
		}
		v = v * 16 + d;
	}
	*out = v;
	return p != text;
}

/*!
 * Is monado-service listening, by its socket in /proc/net/unix (no connection made, so the service sees nothing):
 * the socket file ($XDG_RUNTIME_DIR/monado_comp_ipc) or, in a container without that folder (Proton's), the abstract
 * socket the service also listens on (@monado_comp_ipc-<uid>, ipc_abstract_socket_address).
 */
bool
proton_vr_setup_monado_listening(const char *proc_net_unix)
{
	FILE *f = fopen(proc_net_unix, "r");
	if (f == NULL) {
		return false;
	}
	char abstract_name[128];
	snprintf(abstract_name, sizeof(abstract_name), "@%s-%u", PROTON_VR_SETUP_SOCKET, (unsigned)getuid());
	const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
	char file_name[512] = "";
	if (runtime_dir != NULL && runtime_dir[0] != '\0') {
		snprintf(file_name, sizeof(file_name), "%s/%s", runtime_dir, PROTON_VR_SETUP_SOCKET);
	}

	bool found = false;
	char line[1024];
	// "Num RefCount Protocol Flags Type St Inode Path"; Flags 00010000 is a listening socket (__SO_ACCEPTCON).
	while (!found && fgets(line, sizeof(line), f) != NULL) {
		char *save = NULL;
		char *field[8] = {NULL};
		int n = 0;
		for (char *t = strtok_r(line, " \t\n", &save); t != NULL && n < 8; t = strtok_r(NULL, " \t\n", &save)) {
			field[n++] = t;
		}
		if (n < 8) {
			continue; // the heading, or a socket without a name
		}
		unsigned long flags = 0;
		if (!parse_hex(field[3], &flags) || (flags & 0x10000UL) == 0) {
			continue;
		}
		found =
		    strcmp(field[7], abstract_name) == 0 || (file_name[0] != '\0' && strcmp(field[7], file_name) == 0);
	}
	fclose(f);
	return found;
}

static bool
monado_listening(void)
{
	return proton_vr_setup_monado_listening("/proc/net/unix");
}

/*
 * The compositor: only its two Vulkan questions answer; the rest do nothing (they are only reachable after a
 * Background Init, and Proton's setup calls none of them).
 */

typedef struct
{
	float r, g, b, a;
} vr_color; // HmdColor_t, returned by value

//! A table entry: any function, called through the type Proton declares for its slot.
typedef void (*vr_fn)(void);

struct vr_object
{
	const vr_fn *table;
};

//! An empty extension list: the size of "" with its terminating zero, as OpenVR counts.
static uint32_t
empty_list(char *buffer, uint32_t size)
{
	if (buffer != NULL && size > 0) {
		buffer[0] = '\0';
	}
	return 1;
}

static uint32_t
comp_get_vulkan_instance_extensions_required(struct vr_object *self, char *buffer, uint32_t size)
{
	(void)self;
	return empty_list(buffer, size);
}

static uint32_t
comp_get_vulkan_device_extensions_required(struct vr_object *self, void *physical_device, char *buffer, uint32_t size)
{
	(void)self;
	(void)physical_device;
	return empty_list(buffer, size);
}

static void
comp_nothing(struct vr_object *self)
{
	(void)self;
}

static uint32_t
comp_zero(struct vr_object *self)
{
	(void)self;
	return 0;
}

static float
comp_zero_float(struct vr_object *self)
{
	(void)self;
	return 0.0f;
}

static vr_color
comp_no_color(struct vr_object *self, int8_t background)
{
	(void)self;
	(void)background;
	vr_color c = {0.0f, 0.0f, 0.0f, 0.0f};
	return c;
}

//! IVRCompositor_028, slot by slot (Proton's u_IVRCompositor_IVRCompositor_028).
static const vr_fn compositor_table[] = {
    (vr_fn)comp_nothing,                                 // 0  SetTrackingSpace
    (vr_fn)comp_zero,                                    // 1  GetTrackingSpace
    (vr_fn)comp_zero,                                    // 2  WaitGetPoses
    (vr_fn)comp_zero,                                    // 3  GetLastPoses
    (vr_fn)comp_zero,                                    // 4  GetLastPoseForTrackedDeviceIndex
    (vr_fn)comp_zero,                                    // 5  Submit
    (vr_fn)comp_zero,                                    // 6  SubmitWithArrayIndex
    (vr_fn)comp_nothing,                                 // 7  ClearLastSubmittedFrame
    (vr_fn)comp_nothing,                                 // 8  PostPresentHandoff
    (vr_fn)comp_zero,                                    // 9  GetFrameTiming
    (vr_fn)comp_zero,                                    // 10 GetFrameTimings
    (vr_fn)comp_zero_float,                              // 11 GetFrameTimeRemaining
    (vr_fn)comp_nothing,                                 // 12 GetCumulativeStats
    (vr_fn)comp_nothing,                                 // 13 FadeToColor
    (vr_fn)comp_no_color,                                // 14 GetCurrentFadeColor
    (vr_fn)comp_nothing,                                 // 15 FadeGrid
    (vr_fn)comp_zero_float,                              // 16 GetCurrentGridAlpha
    (vr_fn)comp_zero,                                    // 17 SetSkyboxOverride
    (vr_fn)comp_nothing,                                 // 18 ClearSkyboxOverride
    (vr_fn)comp_nothing,                                 // 19 CompositorBringToFront
    (vr_fn)comp_nothing,                                 // 20 CompositorGoToBack
    (vr_fn)comp_nothing,                                 // 21 CompositorQuit
    (vr_fn)comp_zero,                                    // 22 IsFullscreen
    (vr_fn)comp_zero,                                    // 23 GetCurrentSceneFocusProcess
    (vr_fn)comp_zero,                                    // 24 GetLastFrameRenderer
    (vr_fn)comp_zero,                                    // 25 CanRenderScene
    (vr_fn)comp_nothing,                                 // 26 ShowMirrorWindow
    (vr_fn)comp_nothing,                                 // 27 HideMirrorWindow
    (vr_fn)comp_zero,                                    // 28 IsMirrorWindowVisible
    (vr_fn)comp_nothing,                                 // 29 CompositorDumpImages
    (vr_fn)comp_zero,                                    // 30 ShouldAppRenderWithLowResources
    (vr_fn)comp_nothing,                                 // 31 ForceInterleavedReprojectionOn
    (vr_fn)comp_nothing,                                 // 32 ForceReconnectProcess
    (vr_fn)comp_nothing,                                 // 33 SuspendRendering
    (vr_fn)comp_zero,                                    // 34 GetMirrorTextureD3D11
    (vr_fn)comp_nothing,                                 // 35 ReleaseMirrorTextureD3D11
    (vr_fn)comp_zero,                                    // 36 GetMirrorTextureGL
    (vr_fn)comp_zero,                                    // 37 ReleaseSharedGLTexture
    (vr_fn)comp_nothing,                                 // 38 LockGLSharedTextureForAccess
    (vr_fn)comp_nothing,                                 // 39 UnlockGLSharedTextureForAccess
    (vr_fn)comp_get_vulkan_instance_extensions_required, // 40 GetVulkanInstanceExtensionsRequired
    (vr_fn)comp_get_vulkan_device_extensions_required,   // 41 GetVulkanDeviceExtensionsRequired
    (vr_fn)comp_nothing,                                 // 42 SetExplicitTimingMode
    (vr_fn)comp_zero,                                    // 43 SubmitExplicitTimingData
    (vr_fn)comp_zero,                                    // 44 IsMotionSmoothingEnabled
    (vr_fn)comp_zero,                                    // 45 IsMotionSmoothingSupported
    (vr_fn)comp_zero,                                    // 46 IsCurrentSceneFocusAppLoading
    (vr_fn)comp_zero,                                    // 47 SetStageOverride_Async
    (vr_fn)comp_nothing,                                 // 48 ClearStageOverride
    (vr_fn)comp_zero,                                    // 49 GetCompositorBenchmarkResults
    (vr_fn)comp_zero,                                    // 50 GetLastPosePredictionIDs
    (vr_fn)comp_zero,                                    // 51 GetPosesForFrame
};

static struct vr_object compositor = {compositor_table};

/*
 * The client core.
 */

static bool background_initialized = false;

static uint32_t
core_init(struct vr_object *self, uint32_t application_type, const char *startup_info)
{
	(void)self;
	(void)startup_info;
	if (application_type != VR_APP_BACKGROUND) {
		return VR_INIT_INVALID_APPLICATION_TYPE;
	}
	if (!monado_listening()) {
		return VR_INIT_NO_SERVER_FOR_BACKGROUND_APP; // what SteamVR's own answers without a running SteamVR
	}
	background_initialized = true;
	return VR_INIT_NONE;
}

static void
core_cleanup(struct vr_object *self)
{
	(void)self;
	background_initialized = false;
}

static uint32_t
core_is_interface_version_valid(struct vr_object *self, const char *version)
{
	(void)self;
	return (version != NULL && strcmp(version, COMPOSITOR_VERSION) == 0) ? VR_INIT_NONE
	                                                                     : VR_INIT_INTERFACE_NOT_FOUND;
}

static void *
core_get_generic_interface(struct vr_object *self, const char *name_and_version, uint32_t *error)
{
	(void)self;
	if (background_initialized && name_and_version != NULL && strcmp(name_and_version, COMPOSITOR_VERSION) == 0) {
		if (error != NULL) {
			*error = VR_INIT_NONE;
		}
		return &compositor;
	}
	if (error != NULL) {
		*error = VR_INIT_INTERFACE_NOT_FOUND;
	}
	return NULL;
}

static int8_t
core_is_hmd_present(struct vr_object *self)
{
	(void)self;
	return monado_listening() ? 1 : 0;
}

static const char *
core_error_text(struct vr_object *self, uint32_t error)
{
	(void)self;
	switch (error) {
	case VR_INIT_NONE: return "No error";
	case VR_INIT_INTERFACE_NOT_FOUND: return "Interface not found (PS VR2 DriverKit's Proton VR setup)";
	case VR_INIT_NO_SERVER_FOR_BACKGROUND_APP: return "monado-service isn't running";
	case VR_INIT_INVALID_APPLICATION_TYPE:
		return "OpenVR games don't run on Monado through PS VR2 DriverKit's Proton VR setup";
	default: return "Unknown error";
	}
}

static const char *
core_error_id(struct vr_object *self, uint32_t error)
{
	(void)self;
	switch (error) {
	case VR_INIT_NONE: return "VRInitError_None";
	case VR_INIT_INTERFACE_NOT_FOUND: return "VRInitError_Init_InterfaceNotFound";
	case VR_INIT_NO_SERVER_FOR_BACKGROUND_APP: return "VRInitError_Init_NoServerForBackgroundApp";
	case VR_INIT_INVALID_APPLICATION_TYPE: return "VRInitError_Init_InvalidApplicationType";
	default: return "VRInitError_Unknown";
	}
}

//! IVRClientCore_003, slot by slot (Proton's u_IVRClientCore_IVRClientCore_003).
static const vr_fn client_core_table[] = {
    (vr_fn)core_init,                       // 0 Init
    (vr_fn)core_cleanup,                    // 1 Cleanup
    (vr_fn)core_is_interface_version_valid, // 2 IsInterfaceVersionValid
    (vr_fn)core_get_generic_interface,      // 3 GetGenericInterface
    (vr_fn)core_is_hmd_present,             // 4 BIsHmdPresent
    (vr_fn)core_error_text,                 // 5 GetEnglishStringForHmdError
    (vr_fn)core_error_id,                   // 6 GetIDForVRInitError
};

static struct vr_object client_core = {client_core_table};

/*
 * What Proton looks up in the library (vrclient_init: both must be there).
 */

EXPORT void *
VRClientCoreFactory(const char *interface_name, int *return_code)
{
	if (interface_name != NULL && strcmp(interface_name, CLIENT_CORE_VERSION) == 0) {
		if (return_code != NULL) {
			*return_code = VR_INIT_NONE;
		}
		return &client_core;
	}
	if (return_code != NULL) {
		*return_code = VR_INIT_INTERFACE_NOT_FOUND;
	}
	return NULL;
}

//! The old way into OpenVR (games built before IVRClientCore): nothing here.
EXPORT void *
HmdSystemFactory(const char *interface_name, int *return_code)
{
	(void)interface_name;
	if (return_code != NULL) {
		*return_code = VR_INIT_INTERFACE_NOT_FOUND;
	}
	return NULL;
}
