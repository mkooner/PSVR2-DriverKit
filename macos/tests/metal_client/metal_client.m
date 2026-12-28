// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * WP-16 Metal sign-in test: an app asks for Metal and gets clear answers. No pictures
 * are drawn (that is WP-17); nothing here touches USB or the display.
 *
 *   metal_client <libopenxr_monado.dylib>
 *
 * Needs a Monado build with -DXRT_MACOS_METAL_HANDLES=ON. The runtime is loaded the
 * same way macos/tests/fake_headset/fake_app.c loads it (loader negotiation over
 * dlopen), so no manifest and no loader are needed. The headset is the simulated one
 * (the default when no PS VR2 is on USB).
 *
 * Checks, in order:
 *  1. the extension list contains XR_KHR_metal_enable;
 *  2. xrGetMetalGraphicsRequirementsKHR returns this Mac's GPU (the same device
 *     object MTLCreateSystemDefaultDevice returns);
 *  3. a session with a NULL command queue gets XR_ERROR_GRAPHICS_DEVICE_INVALID;
 *  4. a session with a queue whose device is another object (stands in for "another
 *     GPU"; this Mac has one GPU, see the README) gets XR_ERROR_GRAPHICS_DEVICE_INVALID;
 *  5. a session created before xrGetMetalGraphicsRequirementsKHR was called gets
 *     XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING;
 *  6. a session with everything right gets XR_ERROR_INITIALIZATION_FAILED in WP-16,
 *     because the provider is still the stub (WP-17 brings the real one);
 *  7. a session with the binding but without the extension enabled at instance
 *     creation gets XR_ERROR_FUNCTION_UNSUPPORTED, the answer this runtime gives
 *     for every graphics binding whose extension is not enabled.
 *
 * Exit code: 0 all checks passed, 1 a check failed, 2 usage or the runtime could not
 * be loaded, 3 the runtime gave no system.
 */
#define XR_USE_TIMESPEC
#define XR_USE_GRAPHICS_API_METAL
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PFN_xrGetInstanceProcAddr get;
static int failures = 0;

#define CHECK(cond, ...)                                                                                                   \
	do {                                                                                                                 \
		bool _ok = (cond);                                                                                               \
		printf("%s: ", _ok ? "ok" : "FAIL");                                                                             \
		printf(__VA_ARGS__);                                                                                             \
		printf("\n");                                                                                                    \
		if (!_ok) {                                                                                                      \
			failures++;                                                                                                  \
		}                                                                                                                \
	} while (false)

/*
 * Stands in for "a command queue on another GPU". This Mac has exactly one Metal
 * device, so a real second-device queue cannot be made; the runtime's check is a
 * pointer comparison, and this object answers -device with a different, stable,
 * non-Metal object, which proves the check fires. See the README.
 */
@interface MetalClientFakeQueue : NSObject
@end
@implementation MetalClientFakeQueue
- (id)device
{
	static id sentinel = nil;
	if (sentinel == nil) {
		// Kept for the whole process on purpose: the pointer must stay unique and stable.
		sentinel = [[NSObject alloc] init];
	}
	return sentinel;
}
@end

// A fresh instance + system per case: gotten_requirements and the cached device live
// in the system, so a case must not see what an earlier case asked for.
static bool
new_instance_system(const char *const *extensions, uint32_t extension_count, XrInstance *out_instance,
                    XrSystemId *out_system)
{
	const XrInstanceCreateInfo info = {
	    .type = XR_TYPE_INSTANCE_CREATE_INFO,
	    .applicationInfo = {
	        .applicationName = "metal_client", .engineName = "", .apiVersion = XR_MAKE_VERSION(1, 0, 0)},
	    .enabledExtensionCount = extension_count,
	    .enabledExtensionNames = extensions,
	};
	PFN_xrCreateInstance create = NULL;
	get(XR_NULL_HANDLE, "xrCreateInstance", (PFN_xrVoidFunction *)&create);
	XrInstance instance = XR_NULL_HANDLE;
	XrResult res = create(&info, &instance);
	if (XR_FAILED(res)) {
		printf("FAIL: xrCreateInstance: %d\n", (int)res);
		failures++;
		return false;
	}
	PFN_xrGetSystem get_system = NULL;
	get(instance, "xrGetSystem", (PFN_xrVoidFunction *)&get_system);
	const XrSystemGetInfo system_info = {
	    .type = XR_TYPE_SYSTEM_GET_INFO, .formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
	XrSystemId system = XR_NULL_SYSTEM_ID;
	res = get_system(instance, &system_info, &system);
	if (XR_FAILED(res)) {
		printf("FAIL: xrGetSystem: %d\n", (int)res);
		failures++;
		PFN_xrDestroyInstance destroy = NULL;
		get(instance, "xrDestroyInstance", (PFN_xrVoidFunction *)&destroy);
		destroy(instance);
		return false;
	}
	*out_instance = instance;
	*out_system = system;
	return true;
}

static void
destroy_instance(XrInstance instance)
{
	PFN_xrDestroyInstance destroy = NULL;
	get(instance, "xrDestroyInstance", (PFN_xrVoidFunction *)&destroy);
	destroy(instance);
}

// Asks the runtime for xrGetMetalGraphicsRequirementsKHR and fills the struct.
static bool
ask_requirements(XrInstance instance, XrSystemId system, XrGraphicsRequirementsMetalKHR *out)
{
	PFN_xrGetMetalGraphicsRequirementsKHR ask = NULL;
	get(instance, "xrGetMetalGraphicsRequirementsKHR", (PFN_xrVoidFunction *)&ask);
	if (ask == NULL) {
		printf("FAIL: xrGetMetalGraphicsRequirementsKHR is not in the instance's function list\n");
		failures++;
		return false;
	}
	out->type = XR_TYPE_GRAPHICS_REQUIREMENTS_METAL_KHR;
	out->next = NULL;
	out->metalDevice = NULL;
	XrResult res = ask(instance, system, out);
	if (XR_FAILED(res)) {
		printf("FAIL: xrGetMetalGraphicsRequirementsKHR: %d\n", (int)res);
		failures++;
		return false;
	}
	return true;
}

static XrResult
create_session_with_queue(XrInstance instance, XrSystemId system, void *command_queue)
{
	XrGraphicsBindingMetalKHR binding = {
	    .type = XR_TYPE_GRAPHICS_BINDING_METAL_KHR, .next = NULL, .commandQueue = command_queue};
	const XrSessionCreateInfo info = {
	    .type = XR_TYPE_SESSION_CREATE_INFO, .next = &binding, .systemId = system, .createFlags = 0};
	PFN_xrCreateSession create = NULL;
	get(instance, "xrCreateSession", (PFN_xrVoidFunction *)&create);
	XrSession session = XR_NULL_HANDLE;
	return create(instance, &info, &session);
}

static id<MTLCommandQueue> real_queue(void)
{
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	return device != nil ? [device newCommandQueue] : nil;
}

// The runtime's own name table is for the runtime; the test names the codes it checks.
static const char *
result_name(XrResult r)
{
	switch (r) {
	case XR_SUCCESS:
		return "XR_SUCCESS";
	case XR_ERROR_VALIDATION_FAILURE:
		return "XR_ERROR_VALIDATION_FAILURE";
	case XR_ERROR_FUNCTION_UNSUPPORTED:
		return "XR_ERROR_FUNCTION_UNSUPPORTED";
	case XR_ERROR_FEATURE_UNSUPPORTED:
		return "XR_ERROR_FEATURE_UNSUPPORTED";
	case XR_ERROR_EXTENSION_NOT_PRESENT:
		return "XR_ERROR_EXTENSION_NOT_PRESENT";
	case XR_ERROR_INITIALIZATION_FAILED:
		return "XR_ERROR_INITIALIZATION_FAILED";
	case XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING:
		return "XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING";
	case XR_ERROR_GRAPHICS_DEVICE_INVALID:
		return "XR_ERROR_GRAPHICS_DEVICE_INVALID";
	case XR_ERROR_RUNTIME_FAILURE:
		return "XR_ERROR_RUNTIME_FAILURE";
	default:
		return "other error";
	}
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	if (argc != 2) {
		fprintf(stderr, "usage: metal_client <libopenxr_monado.dylib>\n");
		return 2;
	}

	@autoreleasepool {
		void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
		PFN_xrNegotiateLoaderRuntimeInterface negotiate =
		    lib != NULL ? (PFN_xrNegotiateLoaderRuntimeInterface)dlsym(lib, "xrNegotiateLoaderRuntimeInterface") : NULL;
		if (negotiate == NULL) {
			printf("FAIL: can't load the runtime: %s\n", dlerror());
			return 2;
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
			printf("FAIL: the runtime doesn't take this interface\n");
			return 2;
		}
		get = request.getInstanceProcAddr;

		// 1. The extension list, and an instance that may enable it.
		const char *const metal_ext[] = {"XR_KHR_metal_enable"};
		XrInstance instance = XR_NULL_HANDLE;
		XrSystemId system = XR_NULL_SYSTEM_ID;
		if (!new_instance_system(metal_ext, 1, &instance, &system)) {
			printf("metal_client: no instance or system; stopping\n");
			return 3;
		}
		PFN_xrEnumerateInstanceExtensionProperties enumerate = NULL;
		get(instance, "xrEnumerateInstanceExtensionProperties", (PFN_xrVoidFunction *)&enumerate);
		uint32_t count = 0;
		// The one instance-level function whose PFN has no instance parameter (spec quirk).
		XrResult res = enumerate(NULL, 0, &count, NULL);
		if (XR_FAILED(res)) {
			printf("FAIL: xrEnumerateInstanceExtensionProperties: %d\n", (int)res);
			failures++;
		} else {
			XrExtensionProperties *props = calloc(count, sizeof(*props));
			uint32_t got = count;
			for (uint32_t i = 0; i < count; i++) {
				props[i].type = XR_TYPE_EXTENSION_PROPERTIES;
			}
			res = enumerate(NULL, count, &got, props);
			bool listed = false;
			for (uint32_t i = 0; i < got; i++) {
				listed = listed || strcmp(props[i].extensionName, XR_KHR_METAL_ENABLE_EXTENSION_NAME) == 0;
			}
			CHECK(XR_SUCCEEDED(res) && listed, "the extension list contains %s (%u extensions)",
			      XR_KHR_METAL_ENABLE_EXTENSION_NAME, got);
			free(props);
		}

		// 2. The requirements call returns this Mac's GPU.
		XrGraphicsRequirementsMetalKHR requirements = {0};
		if (ask_requirements(instance, system, &requirements)) {
			id<MTLDevice> reported = (__bridge id<MTLDevice>)requirements.metalDevice;
			id<MTLDevice> system_default = MTLCreateSystemDefaultDevice();
			CHECK(reported != NULL && reported == system_default,
			      "xrGetMetalGraphicsRequirementsKHR returned this Mac's GPU (%s)",
			      reported != NULL ? [[reported name] UTF8String] : "nil");
		}
		destroy_instance(instance);

		// 3. Missing command queue.
		if (new_instance_system(metal_ext, 1, &instance, &system)) {
			XrGraphicsRequirementsMetalKHR requirements = {0};
			if (ask_requirements(instance, system, &requirements)) {
				XrResult r = create_session_with_queue(instance, system, NULL);
				CHECK(r == XR_ERROR_GRAPHICS_DEVICE_INVALID,
				      "missing command queue -> %s (%d), wanted %s (%d)", result_name(r), (int)r,
				      "XR_ERROR_GRAPHICS_DEVICE_INVALID", (int)XR_ERROR_GRAPHICS_DEVICE_INVALID);
			}
			destroy_instance(instance);
		}

		// 4. A queue on another device (the stand-in above).
		if (new_instance_system(metal_ext, 1, &instance, &system)) {
			XrGraphicsRequirementsMetalKHR requirements = {0};
			if (ask_requirements(instance, system, &requirements)) {
				MetalClientFakeQueue *fake = [[MetalClientFakeQueue alloc] init];
				XrResult r = create_session_with_queue(instance, system, (__bridge void *)fake);
				CHECK(r == XR_ERROR_GRAPHICS_DEVICE_INVALID,
				      "queue on another device -> %s (%d), wanted %s (%d)", result_name(r), (int)r,
				      "XR_ERROR_GRAPHICS_DEVICE_INVALID", (int)XR_ERROR_GRAPHICS_DEVICE_INVALID);
			}
			destroy_instance(instance);
		}

		// 5. Requirements never asked for.
		if (new_instance_system(metal_ext, 1, &instance, &system)) {
			id<MTLCommandQueue> queue = real_queue();
			if (queue == nil) {
				printf("FAIL: no Metal command queue on this Mac\n");
				failures++;
			} else {
				XrResult r = create_session_with_queue(instance, system, (__bridge void *)queue);
				CHECK(r == XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING,
				      "requirements never asked -> %s (%d), wanted %s (%d)", result_name(r), (int)r,
				      "XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING",
				      (int)XR_ERROR_GRAPHICS_REQUIREMENTS_CALL_MISSING);
			}
			destroy_instance(instance);
		}

		// 6. Everything right: WP-16's stub provider answers, so the session fails
		// with a clear message instead of drawing anything. WP-17 turns this case
		// into a session that works.
		if (new_instance_system(metal_ext, 1, &instance, &system)) {
			XrGraphicsRequirementsMetalKHR requirements = {0};
			if (ask_requirements(instance, system, &requirements)) {
				id<MTLCommandQueue> queue = real_queue();
				if (queue == nil) {
					printf("FAIL: no Metal command queue on this Mac\n");
					failures++;
				} else {
					XrResult r = create_session_with_queue(instance, system, (__bridge void *)queue);
					CHECK(r == XR_ERROR_INITIALIZATION_FAILED,
					      "valid queue, WP-16 stub -> %s (%d), wanted %s (%d)", result_name(r), (int)r,
					      "XR_ERROR_INITIALIZATION_FAILED", (int)XR_ERROR_INITIALIZATION_FAILED);
				}
			}
			destroy_instance(instance);
		}

		// 7. The binding without the extension enabled at instance creation. The
		// runtime's OXR_VERIFY_EXTENSION answers XR_ERROR_FUNCTION_UNSUPPORTED for
		// every graphics binding whose extension is not enabled (Vulkan and D3D
		// included); this case checks the Metal binding follows the same convention.
		if (new_instance_system(NULL, 0, &instance, &system)) {
			XrResult r = create_session_with_queue(instance, system, NULL);
			CHECK(r == XR_ERROR_FUNCTION_UNSUPPORTED,
			      "binding without the extension enabled -> %s (%d), wanted %s (%d)", result_name(r),
			      (int)r, "XR_ERROR_FUNCTION_UNSUPPORTED", (int)XR_ERROR_FUNCTION_UNSUPPORTED);
			destroy_instance(instance);
		}
	}

	printf("metal_client: %s (%d failed)\n", failures == 0 ? "all checks passed" : "FAILURES", failures);
	return failures == 0 ? 0 : 1;
}