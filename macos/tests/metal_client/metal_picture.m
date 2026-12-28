// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * WP-17: an app that draws with Metal, four known colours in each eye, different for each eye (compare.c has the list).
 *
 *   metal_picture RUNTIME two|array|depth|quad [FORMAT] [swapped|flipped]
 *   metal_picture RUNTIME sessions COUNT [keep]
 *
 * two: a swapchain for each eye. array: one with two layers, both drawn in a single pass. depth: as two, with a depth
 * picture. quad: a quad layer for each eye that fills its view exactly. FORMAT is an MTLPixelFormat (default 71,
 * RGBA8Unorm_sRGB). swapped and flipped draw it wrong on purpose. The layers hang on the head, so the driver has nothing
 * to correct for its movement. Ends when the driver has saved XRT_MACOS_PICTURE_DIR/picture.rgba, or fails after 15 s.
 *
 * sessions: COUNT sessions one after another, each with colour and depth pictures and three frames. A small object tied to
 * every texture says when the texture is gone; all have to be. keep holds on to one, to show that this is noticed.
 *
 * Exit code: 0 done, 1 something failed.
 */
#define XR_USE_GRAPHICS_API_METAL
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include <dlfcn.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

static atomic_int textures_seen, textures_gone;

@interface GoesWithTexture : NSObject
@end
@implementation GoesWithTexture
- (void)dealloc
{
	atomic_fetch_add(&textures_gone, 1);
}
@end

// Linear light; the driver's picture is sRGB, where 0.2158605 is 128. A quad's or eye's v goes down, as Metal's.
static NSString *const shader = @"#include <metal_stdlib>\n"
                                 "using namespace metal;\n"
                                 "struct V { float4 at [[position]]; float2 uv; uint eye [[flat]]; uint layer [[render_target_array_index]]; };\n"
                                 "struct S { uint first_eye; uint flipped; };\n"
                                 "vertex V vs(uint v [[vertex_id]], uint i [[instance_id]], constant S &s [[buffer(0)]]) {\n"
                                 "  float2 p = float2((v << 1) & 2, v & 2);\n"
                                 "  return {float4(p * float2(2, -2) + float2(-1, 1), 0.5, 1), s.flipped ? float2(p.x, 1 - p.y) : p, s.first_eye ^ i, i};\n"
                                 "}\n"
                                 "constant float h = 0.2158605;\n"
                                 "constant float3 c[2][4] = {{{1,0,0},{0,1,0},{0,0,1},{h,h,h}}, {{0,1,1},{1,0,1},{1,1,0},{1,h,0}}};\n"
                                 "fragment float4 fs(V v [[stage_in]]) {\n"
                                 "  return float4(c[v.eye][(v.uv.x >= 0.5 ? 1 : 0) + (v.uv.y >= 0.5 ? 2 : 0)], 1);\n"
                                 "}\n";

struct chain
{
	XrSwapchain xr;
	uint32_t width, height, layers, count;
	XrSwapchainImageMetalKHR images[8];
};

static struct chain
make_chain(XrSession session, MTLPixelFormat format, bool depth, uint32_t width, uint32_t height, uint32_t layers)
{
	struct chain c = {.width = width, .height = height, .layers = layers};
	const XrSwapchainCreateInfo info = {
	    .type = XR_TYPE_SWAPCHAIN_CREATE_INFO,
	    .usageFlags = (depth ? XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT) |
	                  XR_SWAPCHAIN_USAGE_SAMPLED_BIT,
	    .format = (int64_t)format,
	    .sampleCount = 1,
	    .width = width,
	    .height = height,
	    .faceCount = 1,
	    .arraySize = layers,
	    .mipCount = 1,
	};
	CALL(xrCreateSwapchain, session, &info, &c.xr);
	CALL(xrEnumerateSwapchainImages, c.xr, 0, &c.count, NULL);
	NEED(c.count > 0 && c.count <= 8, "%u images", c.count);
	for (uint32_t i = 0; i < c.count; i++) {
		c.images[i] = (XrSwapchainImageMetalKHR){.type = XR_TYPE_SWAPCHAIN_IMAGE_METAL_KHR};
	}
	CALL(xrEnumerateSwapchainImages, c.xr, c.count, &c.count, (XrSwapchainImageBaseHeader *)c.images);
	for (uint32_t i = 0; i < c.count; i++) {
		id<MTLTexture> t = (__bridge id<MTLTexture>)c.images[i].texture;
		const MTLTextureUsage usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
		NEED(t.pixelFormat == format && t.textureType == (layers > 1 ? MTLTextureType2DArray : MTLTextureType2D) &&
		         t.width == width && t.height == height && t.arrayLength == layers &&
		         (t.usage == MTLTextureUsageUnknown || (t.usage & usage) == usage),
		     "the texture isn't what was asked for: %s", t.description.UTF8String);
		objc_setAssociatedObject(t, &textures_seen, [GoesWithTexture new], OBJC_ASSOCIATION_RETAIN);
		atomic_fetch_add(&textures_seen, 1);
	}
	return c;
}

static id<MTLTexture>
take(struct chain *c)
{
	uint32_t index = 0;
	CALL(xrAcquireSwapchainImage, c->xr, NULL, &index);
	const XrSwapchainImageWaitInfo wait = {.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION};
	CALL(xrWaitSwapchainImage, c->xr, &wait);
	return (__bridge id<MTLTexture>)c->images[index].texture;
}

struct scene
{
	bool array, depth, quad, swapped, flipped;
	MTLPixelFormat format;
};

struct app
{
	XrSession session;
	XrSpace space;
	struct chain colour[2], z[2];
	uint32_t chains;
	bool running;
};

static void
start(struct app *a, XrSystemId system, id<MTLCommandQueue> queue, const struct scene *s)
{
	const XrGraphicsBindingMetalKHR binding = {.type = XR_TYPE_GRAPHICS_BINDING_METAL_KHR,
	                                           .commandQueue = (__bridge void *)queue};
	const XrSessionCreateInfo info = {.type = XR_TYPE_SESSION_CREATE_INFO, .next = &binding, .systemId = system};
	CALL(xrCreateSession, instance, &info, &a->session);
	const XrReferenceSpaceCreateInfo space = {.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO,
	                                          .referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW,
	                                          .poseInReferenceSpace.orientation.w = 1};
	CALL(xrCreateReferenceSpace, a->session, &space, &a->space);

	int64_t formats[64];
	uint32_t n = 0;
	CALL(xrEnumerateSwapchainFormats, a->session, 64, &n, formats);
	bool offered = false;
	printf("formats offered (MTLPixelFormat):");
	for (uint32_t i = 0; i < n; i++) {
		printf(" %lld", (long long)formats[i]);
		offered |= formats[i] == (int64_t)s->format;
	}
	printf("\n");
	NEED(offered, "format %lu isn't offered", (unsigned long)s->format);

	XrViewConfigurationView views[2] = {{.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}, {.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}};
	CALL(xrEnumerateViewConfigurationViews, instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, views);
	a->chains = s->array ? 1 : 2;
	for (uint32_t i = 0; i < a->chains; i++) {
		const uint32_t w = views[i].recommendedImageRectWidth, h = views[i].recommendedImageRectHeight;
		a->colour[i] = make_chain(a->session, s->format, false, w, h, s->array ? 2 : 1);
		if (s->depth) {
			a->z[i] = make_chain(a->session, MTLPixelFormatDepth32Float, true, w, h, s->array ? 2 : 1);
		}
	}
}

static void
poll_events(struct app *a)
{
	PFN_xrPollEvent poll = NULL;
	get(instance, "xrPollEvent", (PFN_xrVoidFunction *)&poll);
	for (;;) {
		XrEventDataBuffer e = {.type = XR_TYPE_EVENT_DATA_BUFFER};
		if (poll(instance, &e) != XR_SUCCESS) {
			return;
		}
		if (e.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
			continue;
		}
		const XrSessionState state = ((const XrEventDataSessionStateChanged *)&e)->state;
		if (state == XR_SESSION_STATE_READY) {
			const XrSessionBeginInfo info = {.type = XR_TYPE_SESSION_BEGIN_INFO,
			                                 .primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
			CALL(xrBeginSession, a->session, &info);
			a->running = true;
		} else if (state == XR_SESSION_STATE_STOPPING) {
			CALL(xrEndSession, a->session);
			a->running = false;
		}
	}
}

// One frame; false when the driver didn't want a picture.
static bool
frame(struct app *a, id<MTLCommandQueue> queue, id<MTLRenderPipelineState> pipeline, const struct scene *s)
{
	XrFrameState state = {.type = XR_TYPE_FRAME_STATE};
	CALL(xrWaitFrame, a->session, NULL, &state);
	CALL(xrBeginFrame, a->session, NULL);
	const XrViewLocateInfo locate = {.type = XR_TYPE_VIEW_LOCATE_INFO,
	                                 .viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
	                                 .displayTime = state.predictedDisplayTime,
	                                 .space = a->space};
	XrViewState view_state = {.type = XR_TYPE_VIEW_STATE};
	XrView views[2] = {{.type = XR_TYPE_VIEW}, {.type = XR_TYPE_VIEW}};
	uint32_t n = 0;
	CALL(xrLocateViews, a->session, &locate, &view_state, 2, &n, views);

	XrCompositionLayerProjectionView projected[2];
	XrCompositionLayerDepthInfoKHR z[2];
	XrCompositionLayerQuad quads[2];
	if (state.shouldRender) {
		for (uint32_t i = 0; i < a->chains; i++) {
			struct chain *c = &a->colour[i];
			id<MTLCommandBuffer> commands = [queue commandBuffer];
			MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
			pass.colorAttachments[0].texture = take(c);
			pass.colorAttachments[0].loadAction = MTLLoadActionClear;
			pass.colorAttachments[0].storeAction = MTLStoreActionStore;
			if (s->depth) {
				pass.depthAttachment.texture = take(&a->z[i]);
				pass.depthAttachment.loadAction = MTLLoadActionClear;
				pass.depthAttachment.storeAction = MTLStoreActionStore;
				pass.depthAttachment.clearDepth = 1;
			}
			// The array: one pass, a triangle for each layer.
			pass.renderTargetArrayLength = c->layers > 1 ? c->layers : 0;
			id<MTLRenderCommandEncoder> draw = [commands renderCommandEncoderWithDescriptor:pass];
			const uint32_t settings[2] = {s->swapped ? 1 - i : i, s->flipped};
			[draw setRenderPipelineState:pipeline];
			[draw setVertexBytes:settings length:sizeof(settings) atIndex:0];
			[draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3 instanceCount:c->layers];
			[draw endEncoding];
			[commands commit];
			CALL(xrReleaseSwapchainImage, c->xr, NULL);
			if (s->depth) {
				CALL(xrReleaseSwapchainImage, a->z[i].xr, NULL);
			}
		}
		for (uint32_t eye = 0; eye < 2; eye++) {
			const uint32_t i = s->array ? 0 : eye;
			const XrSwapchainSubImage part = {.swapchain = a->colour[i].xr,
			                                  .imageRect.extent = {(int32_t)a->colour[i].width, (int32_t)a->colour[i].height},
			                                  .imageArrayIndex = s->array ? eye : 0};
			z[eye] = (XrCompositionLayerDepthInfoKHR){
			    .type = XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR, .subImage = part, .maxDepth = 1, .nearZ = 0.1f, .farZ = 100};
			z[eye].subImage.swapchain = a->z[i].xr;
			projected[eye] = (XrCompositionLayerProjectionView){.type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW,
			                                                    .next = s->depth ? &z[eye] : NULL,
			                                                    .pose = views[eye].pose,
			                                                    .fov = views[eye].fov,
			                                                    .subImage = part};
			// 1 m in front of the eye (which must look straight ahead), as large as its whole view.
			const float l = tanf(views[eye].fov.angleLeft), r = tanf(views[eye].fov.angleRight);
			const float u = tanf(views[eye].fov.angleUp), d = tanf(views[eye].fov.angleDown);
			NEED(!s->quad || fabsf(views[eye].pose.orientation.w) > 0.99999f, "the eyes don't look straight ahead");
			XrPosef pose = views[eye].pose;
			pose.position.x += (l + r) / 2;
			pose.position.y += (u + d) / 2;
			pose.position.z -= 1;
			quads[eye] = (XrCompositionLayerQuad){.type = XR_TYPE_COMPOSITION_LAYER_QUAD,
			                                      .space = a->space,
			                                      .eyeVisibility = eye == 0 ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT,
			                                      .subImage = part,
			                                      .pose = pose,
			                                      .size = {r - l, u - d}};
		}
	}
	const XrCompositionLayerProjection projection = {
	    .type = XR_TYPE_COMPOSITION_LAYER_PROJECTION, .space = a->space, .viewCount = 2, .views = projected};
	const XrCompositionLayerBaseHeader *one[] = {(const XrCompositionLayerBaseHeader *)&projection};
	const XrCompositionLayerBaseHeader *both[] = {(const XrCompositionLayerBaseHeader *)&quads[0],
	                                              (const XrCompositionLayerBaseHeader *)&quads[1]};
	const XrFrameEndInfo end = {.type = XR_TYPE_FRAME_END_INFO,
	                            .displayTime = state.predictedDisplayTime,
	                            .environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE,
	                            .layerCount = !state.shouldRender ? 0 : s->quad ? 2 : 1,
	                            .layers = s->quad ? both : one};
	CALL(xrEndFrame, a->session, &end);
	return state.shouldRender;
}

static void
stop(struct app *a, id<MTLCommandQueue> queue, id<MTLRenderPipelineState> pipeline, const struct scene *s)
{
	CALL(xrRequestExitSession, a->session);
	while (a->running) {
		@autoreleasepool {
			poll_events(a);
			if (a->running) {
				frame(a, queue, pipeline, s);
			}
		}
	}
	// The swapchains go with it.
	CALL(xrDestroySession, a->session);
}

static id<MTLRenderPipelineState>
make_pipeline(id<MTLDevice> device, const struct scene *s)
{
	NSError *error = nil;
	id<MTLLibrary> library = [device newLibraryWithSource:shader options:nil error:&error];
	NEED(library != nil, "%s", error.localizedDescription.UTF8String);
	MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
	d.vertexFunction = [library newFunctionWithName:@"vs"];
	d.fragmentFunction = [library newFunctionWithName:@"fs"];
	d.colorAttachments[0].pixelFormat = s->format;
	d.depthAttachmentPixelFormat = s->depth ? MTLPixelFormatDepth32Float : MTLPixelFormatInvalid;
	d.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
	id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:d error:&error];
	NEED(pipeline != nil, "%s", error.localizedDescription.UTF8String);
	return pipeline;
}

static XrSystemId
make_instance(const char *path)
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

	const char *const extensions[] = {XR_KHR_METAL_ENABLE_EXTENSION_NAME, XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME};
	const XrInstanceCreateInfo info = {
	    .type = XR_TYPE_INSTANCE_CREATE_INFO,
	    .applicationInfo = {.applicationName = "metal_picture", .apiVersion = XR_MAKE_VERSION(1, 0, 0)},
	    .enabledExtensionCount = 2,
	    .enabledExtensionNames = extensions,
	};
	CALL(xrCreateInstance, &info, &instance);
	const XrSystemGetInfo wanted = {.type = XR_TYPE_SYSTEM_GET_INFO, .formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
	XrSystemId system = XR_NULL_SYSTEM_ID;
	CALL(xrGetSystem, instance, &wanted, &system);
	return system;
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	NEED(argc >= 3, "usage: see the top of metal_picture.m");
	const char *mode = argv[2];
	const bool sessions = strcmp(mode, "sessions") == 0;
	struct scene s = {.array = strcmp(mode, "array") == 0,
	                  .depth = strcmp(mode, "depth") == 0 || sessions,
	                  .quad = strcmp(mode, "quad") == 0,
	                  .format = MTLPixelFormatRGBA8Unorm_sRGB};
	NEED(s.array || s.depth || s.quad || strcmp(mode, "two") == 0, "unknown: %s", mode);
	NEED(!sessions || argc >= 4, "how many sessions?");
	bool keep = false;
	for (int i = 3; i < argc; i++) {
		s.swapped |= strcmp(argv[i], "swapped") == 0;
		s.flipped |= strcmp(argv[i], "flipped") == 0;
		keep |= strcmp(argv[i], "keep") == 0;
		if (!sessions && atoi(argv[i]) > 0) {
			s.format = (MTLPixelFormat)atoi(argv[i]);
		}
	}

	__strong id<MTLTexture> kept = nil;
	@autoreleasepool {
		const XrSystemId system = make_instance(argv[1]);
		XrGraphicsRequirementsMetalKHR gpu = {.type = XR_TYPE_GRAPHICS_REQUIREMENTS_METAL_KHR};
		CALL(xrGetMetalGraphicsRequirementsKHR, instance, system, &gpu);
		id<MTLDevice> device = (__bridge id<MTLDevice>)gpu.metalDevice;
		id<MTLRenderPipelineState> pipeline = make_pipeline(device, &s);

		if (sessions) {
			const int count = atoi(argv[3]);
			for (int i = 0; i < count; i++) {
				@autoreleasepool {
					id<MTLCommandQueue> queue = [device newCommandQueue];
					struct app a = {0};
					start(&a, system, queue, &s);
					if (keep && i == count / 2) {
						kept = (__bridge id<MTLTexture>)a.colour[0].images[0].texture;
					}
					for (int drawn = 0; drawn < 3;) {
						@autoreleasepool {
							poll_events(&a);
							if (a.running) {
								drawn += frame(&a, queue, pipeline, &s);
							} else {
								usleep(1000);
							}
						}
					}
					stop(&a, queue, pipeline, &s);
				}
				if (i == 0 || i == count - 1) {
					printf("after session %d: %d textures of %d not gone yet, %.1f MB on the GPU\n", i + 1,
					       textures_seen - textures_gone, textures_seen, device.currentAllocatedSize / 1e6);
				}
			}
		} else {
			const char *dir = getenv("XRT_MACOS_PICTURE_DIR");
			NEED(dir != NULL, "XRT_MACOS_PICTURE_DIR isn't set");
			NSString *file = [NSString stringWithFormat:@"%s/picture.rgba", dir];
			id<MTLCommandQueue> queue = [device newCommandQueue];
			struct app a = {0};
			start(&a, system, queue, &s);
			NSDate *begin = [NSDate date];
			int frames = 0;
			while (access(file.UTF8String, R_OK) != 0) {
				NEED(-begin.timeIntervalSinceNow < 15, "no picture after 15 s and %d frames", frames);
				@autoreleasepool {
					poll_events(&a);
					if (a.running) {
						frames += frame(&a, queue, pipeline, &s);
					} else {
						usleep(1000);
					}
				}
			}
			stop(&a, queue, pipeline, &s);
			printf("%d frames\n", frames);
		}
		CALL(xrDestroyInstance, instance);
	}
	printf("at the end: %d textures were given to the app, %d are gone\n", textures_seen, textures_gone);
	NEED(textures_seen > 0 && textures_seen == textures_gone, "%d textures left behind%s", textures_seen - textures_gone,
	     kept != nil ? " (one kept on purpose)" : "");
	return 0;
}
