// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * What the test apps share: loads the runtime without the OpenXR loader and makes the instance. Include it after openxr.h and
 * openxr_platform.h.
 */
#pragma once

#include <openxr/openxr_loader_negotiation.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

static PFN_xrGetInstanceProcAddr get;
static XrInstance instance = XR_NULL_HANDLE;

#define CALL(name, ...)                                                                                                \
	do {                                                                                                           \
		PFN_##name fn_ = NULL;                                                                                 \
		get(instance, #name, (PFN_xrVoidFunction *)&fn_);                                                      \
		const XrResult r_ = fn_ != NULL ? fn_(__VA_ARGS__) : XR_ERROR_FUNCTION_UNSUPPORTED;                    \
		if (XR_FAILED(r_)) {                                                                                   \
			printf("FAIL: line %d: %s: %d\n", __LINE__, #name, (int)r_);                                   \
			exit(1);                                                                                       \
		}                                                                                                      \
	} while (false)

#define NEED(cond, ...)                                                                                                \
	do {                                                                                                           \
		if (!(cond)) {                                                                                         \
			printf("FAIL: ");                                                                              \
			printf(__VA_ARGS__);                                                                           \
			printf("\n");                                                                                  \
			exit(1);                                                                                       \
		}                                                                                                      \
	} while (false)

static XrSystemId
make_instance(const char *path, const char *name, const char *graphics_extension)
{
	void *lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	PFN_xrNegotiateLoaderRuntimeInterface negotiate =
	    lib != NULL ? (PFN_xrNegotiateLoaderRuntimeInterface)dlsym(lib, "xrNegotiateLoaderRuntimeInterface") : NULL;
	NEED(negotiate != NULL, "can't load the runtime: %s", dlerror());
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
	NEED(XR_SUCCEEDED(negotiate(&loader, &request)), "the runtime doesn't take this interface");
	get = request.getInstanceProcAddr;

	const char *const extensions[] = {graphics_extension, XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME,
	                                  "XR_KHR_convert_timespec_time"};
	XrInstanceCreateInfo info = {
	    .type = XR_TYPE_INSTANCE_CREATE_INFO,
	    .applicationInfo = {.apiVersion = XR_MAKE_VERSION(1, 0, 0)},
	    .enabledExtensionCount = 3,
	    .enabledExtensionNames = extensions,
	};
	snprintf(info.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "%s", name);
	CALL(xrCreateInstance, &info, &instance);
	const XrSystemGetInfo wanted = {.type = XR_TYPE_SYSTEM_GET_INFO, .formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
	XrSystemId system = XR_NULL_SYSTEM_ID;
	CALL(xrGetSystem, instance, &wanted, &system);
	return system;
}
