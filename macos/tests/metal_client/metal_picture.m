// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * WP-17 and WP-18: an app that draws with Metal, four known colours in each eye, different for each eye (compare.c has the list).
 *
 *   metal_picture RUNTIME two|array|depth|quad [FORMAT] [swapped|flipped]
 *   metal_picture RUNTIME sessions COUNT [keep]
 *   metal_picture RUNTIME late
 *   metal_picture RUNTIME slow COUNT LOOPS [nowait]
 *
 * two: a swapchain for each eye. array: one with two layers, both drawn in a single pass. depth: as two, with a depth
 * picture. quad: a quad layer for each eye that fills its view exactly. FORMAT is an MTLPixelFormat (default 71,
 * RGBA8Unorm_sRGB). swapped and flipped draw it wrong on purpose. The layers hang on the head, so the driver has nothing
 * to correct for its movement. Ends when the driver has saved XRT_MACOS_PICTURE_DIR/picture.rgba, or fails after 15 s.
 *
 * sessions: COUNT sessions one after another, each with colour and depth pictures and three frames. A small object tied to
 * every texture says when the texture is gone; all have to be. keep holds on to one, to show that this is noticed. The same
 * for the shared events that say when a frame is finished (WP-18).
 *
 * late: the app reserves places in its queue, ends its frame, and commits the drawing only then. The app isn't held up, the
 * driver waits; at last the session and the instance end while the driver still waits for a frame.
 *
 * slow: COUNT frames, each drawn slowly: first LOOPS rounds of heavy work in a wrong colour, and the right colour last. At the
 * moment the driver is told that a frame is finished, the GPU counts the wrong pixels in the whole of both pictures. Writes
 * XRT_MACOS_PICTURE_DIR/app.csv for handover.py. nowait takes the driver's wait out, to show that this is noticed. With
 * XRT_MACOS_METAL_CPU_WAIT=1 there is no such moment to look at; only app.csv is written.
 *
 * Exit code: 0 done, 1 something failed.
 */
#define XR_USE_GRAPHICS_API_METAL
#define XR_USE_TIMESPEC
#include <time.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "xr_app.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static atomic_int textures_seen, textures_gone, events_seen, events_gone;

@interface GoesWithTexture : NSObject
@end
@implementation GoesWithTexture
- (void)dealloc
{
	atomic_fetch_add(&textures_gone, 1);
}
@end

@interface GoesWithEvent : NSObject
@end
@implementation GoesWithEvent
- (void)dealloc
{
	atomic_fetch_add(&events_gone, 1);
}
@end

#define SLOW_MAX 20000

// What the app knows of a slow frame. The GPU's times are on the clock of the driver's log.
struct slow_frame
{
	int64_t shown_at; // Its display time on the driver's clock: what the driver's log knows it by.
	uint32_t image[2];
	double begin, end; // Seconds, the GPU's first and last work on it.
	__unsafe_unretained id<MTLTexture> textures[2];
};

static struct
{
	struct slow_frame frames[SLOW_MAX + 100];
	atomic_int count, checked, unfinished, wrong_frames;
	bool on, nowait;
	uint32_t loops;
	id<MTLSharedEvent> done; // The app's own: the last thing the GPU does for a frame.
	id<MTLCommandQueue> look_queue;
	id<MTLRenderPipelineState> work, mark;
	id<MTLComputePipelineState> look;
	id<MTLBuffer> wrong;
} slow;

static double
now_ms(void)
{
	return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}

static double longest_call; // ms, of releasing a picture and ending the frame

static __strong id<MTLSharedEvent> kept_event;
static bool keep_event;

// The colour of frame n; blue is for unfinished.
static void
slow_colour(uint32_t n, float out[4])
{
	out[0] = (float)(n & 255) / 255;
	out[1] = (float)(n >> 8 & 255) / 255;
	out[2] = 0;
	out[3] = 1;
}

// On the driver's wait thread, when it is told that a frame is finished.
static void
look_at_frame(uint32_t n)
{
	const struct slow_frame *f = &slow.frames[n];
	if (slow.done.signaledValue < n) {
		atomic_fetch_add(&slow.unfinished, 1);
	}
	float colour[4];
	slow_colour(n, colour);
	memset(slow.wrong.contents, 0, 4);
	id<MTLCommandBuffer> commands = [slow.look_queue commandBuffer];
	id<MTLComputeCommandEncoder> look = [commands computeCommandEncoder];
	[look setComputePipelineState:slow.look];
	[look setBytes:colour length:sizeof(colour) atIndex:0];
	[look setBuffer:slow.wrong offset:0 atIndex:1];
	for (int i = 0; i < 2; i++) {
		[look setTexture:f->textures[i] atIndex:0];
		[look dispatchThreads:MTLSizeMake(f->textures[i].width, f->textures[i].height, 1)
		    threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
	}
	[look endEncoding];
	[commands commit];
	[commands waitUntilCompleted];
	NEED(commands.status == MTLCommandBufferStatusCompleted, "couldn't look at frame %u", n);
	atomic_fetch_add(&slow.wrong_frames, *(const uint32_t *)slow.wrong.contents != 0);
	atomic_fetch_add(&slow.checked, 1);
}

static bool
is_drivers(id event)
{
	return [[event label] hasPrefix:@"Monado: app frames"];
}

// Every shared event of this process goes through here, the driver's too: they are told apart by their label.
static void
watch_events(id<MTLDevice> device)
{
	const Class c = object_getClass([device newSharedEvent]);
	const Method label = class_getInstanceMethod(c, @selector(setLabel:));
	void (*set_label)(id, SEL, NSString *) = (void (*)(id, SEL, NSString *))method_getImplementation(label);
	method_setImplementation(label, imp_implementationWithBlock(^(id event, NSString *text) {
		                         set_label(event, @selector(setLabel:), text);
		                         if (is_drivers(event)) {
			                         atomic_fetch_add(&events_seen, 1);
			                         objc_setAssociatedObject(event, &events_seen, [GoesWithEvent new],
			                                                  OBJC_ASSOCIATION_RETAIN);
			                         if (keep_event) {
				                         kept_event = event;
			                         }
		                         }
	                         }));
	const SEL name = @selector(waitUntilSignaledValue:timeoutMS:);
	const Method wait = class_getInstanceMethod(c, name);
	BOOL (*really_wait)(id, SEL, uint64_t, uint64_t) =
	    (BOOL (*)(id, SEL, uint64_t, uint64_t))method_getImplementation(wait);
	method_setImplementation(wait, imp_implementationWithBlock(^BOOL(id event, uint64_t value, uint64_t ms) {
		                         if (!slow.on || !is_drivers(event)) {
			                         return really_wait(event, name, value, ms);
		                         }
		                         const BOOL ok = slow.nowait || really_wait(event, name, value, ms);
		                         if (ok && value <= SLOW_MAX) {
			                         look_at_frame((uint32_t)value);
		                         }
		                         return ok;
	                         }));
}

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
                                 "}\n"
                                 "fragment float4 work(V v [[stage_in]], constant uint &loops [[buffer(0)]]) {\n"
                                 "  float x = v.uv.x + v.uv.y;\n"
                                 "  for (uint i = 0; i < loops; i++) x = fract(sin(x * 12.9898) * 43758.5453);\n"
                                 "  return float4(x * 0.5, x * 0.5, 1, 1);\n"
                                 "}\n"
                                 "fragment float4 mark(constant float4 &c [[buffer(0)]]) { return c; }\n"
                                 "kernel void look(texture2d<float> t [[texture(0)]], constant float4 &c [[buffer(0)]],\n"
                                 "                 device atomic_uint &wrong [[buffer(1)]], uint2 at [[thread_position_in_grid]]) {\n"
                                 "  if (any(abs(t.read(at) - c) > 0.001)) atomic_fetch_add_explicit(&wrong, 1, memory_order_relaxed);\n"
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
take_index(struct chain *c, uint32_t *out_index)
{
	uint32_t index = 0;
	CALL(xrAcquireSwapchainImage, c->xr, NULL, &index);
	const XrSwapchainImageWaitInfo wait = {.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION};
	CALL(xrWaitSwapchainImage, c->xr, &wait);
	*out_index = index;
	return (__bridge id<MTLTexture>)c->images[index].texture;
}

static id<MTLTexture>
take(struct chain *c)
{
	uint32_t index = 0;
	return take_index(c, &index);
}

struct scene
{
	bool array, depth, quad, swapped, flipped, late;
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

// The work in a wrong colour and the right colour last, each in a command buffer of its own.
static void
draw_slowly(struct app *a, id<MTLCommandQueue> queue, XrTime shown_at)
{
	const uint32_t n = (uint32_t)atomic_fetch_add(&slow.count, 1) + 1;
	struct slow_frame *f = &slow.frames[n];
	struct timespec at;
	CALL(xrConvertTimeToTimespecTimeKHR, instance, shown_at, &at);
	f->shown_at = at.tv_sec * 1000000000LL + at.tv_nsec;
	const uint32_t settings[2] = {0, 0};
	float colour[4];
	slow_colour(n, colour);
	for (uint32_t i = 0; i < 2; i++) {
		f->textures[i] = take_index(&a->colour[i], &f->image[i]);
	}
	for (uint32_t part = 0; part < 4; part++) {
		const uint32_t i = part % 2;
		const bool last = part >= 2;
		id<MTLCommandBuffer> commands = [queue commandBuffer];
		MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = f->textures[i];
		pass.colorAttachments[0].loadAction = last ? MTLLoadActionLoad : MTLLoadActionClear;
		pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 1, 1);
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		pass.renderTargetArrayLength = 1; // the vertex shader names a layer
		id<MTLRenderCommandEncoder> draw = [commands renderCommandEncoderWithDescriptor:pass];
		[draw setRenderPipelineState:last ? slow.mark : slow.work];
		[draw setVertexBytes:settings length:sizeof(settings) atIndex:0];
		if (last) {
			[draw setFragmentBytes:colour length:sizeof(colour) atIndex:0];
		} else {
			[draw setFragmentBytes:&slow.loops length:sizeof(slow.loops) atIndex:0];
		}
		[draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
		[draw endEncoding];
		if (part == 0) {
			[commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
				f->begin = done.GPUStartTime;
			}];
		} else if (part == 3) {
			[commands encodeSignalEvent:slow.done value:n];
			[commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
				f->end = done.GPUEndTime;
			}];
		}
		[commands commit];
	}
	CALL(xrReleaseSwapchainImage, a->colour[0].xr, NULL);
	CALL(xrReleaseSwapchainImage, a->colour[1].xr, NULL);
}

static NSMutableArray<id<MTLCommandBuffer>> *held; // late: reserved in the queue, not committed yet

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
		if (slow.on) {
			draw_slowly(a, queue, state.predictedDisplayTime);
		}
		for (uint32_t i = 0; !slow.on && i < a->chains; i++) {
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
			pass.renderTargetArrayLength = c->layers;
			id<MTLRenderCommandEncoder> draw = [commands renderCommandEncoderWithDescriptor:pass];
			const uint32_t settings[2] = {s->swapped ? 1 - i : i, s->flipped};
			[draw setRenderPipelineState:pipeline];
			[draw setVertexBytes:settings length:sizeof(settings) atIndex:0];
			[draw drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3 instanceCount:c->layers];
			[draw endEncoding];
			if (s->late) {
				[commands enqueue];
				[held addObject:commands];
			} else {
				[commands commit];
			}
			const double t = now_ms();
			CALL(xrReleaseSwapchainImage, c->xr, NULL);
			longest_call = fmax(longest_call, now_ms() - t);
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
	const double t = now_ms();
	CALL(xrEndFrame, a->session, &end);
	longest_call = fmax(longest_call, now_ms() - t);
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
make_pipeline(id<MTLDevice> device, const struct scene *s, NSString *fragment)
{
	NSError *error = nil;
	id<MTLLibrary> library = [device newLibraryWithSource:shader options:nil error:&error];
	NEED(library != nil, "%s", error.localizedDescription.UTF8String);
	MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
	d.vertexFunction = [library newFunctionWithName:@"vs"];
	d.fragmentFunction = [library newFunctionWithName:fragment];
	d.colorAttachments[0].pixelFormat = s->format;
	d.depthAttachmentPixelFormat = s->depth ? MTLPixelFormatDepth32Float : MTLPixelFormatInvalid;
	d.inputPrimitiveTopology = MTLPrimitiveTopologyClassTriangle;
	id<MTLRenderPipelineState> pipeline = [device newRenderPipelineStateWithDescriptor:d error:&error];
	NEED(pipeline != nil, "%s", error.localizedDescription.UTF8String);
	return pipeline;
}

static void
begin_frames(struct app *a)
{
	while (!a->running) {
		poll_events(a);
		usleep(1000);
	}
}

static void
commit_held(void)
{
	for (id<MTLCommandBuffer> commands in held) {
		[commands commit];
	}
	[held removeAllObjects];
}

// Gives the instance back too: the driver waits for the last frame until then.
static void
run_late(XrSystemId system, id<MTLCommandQueue> queue, id<MTLRenderPipelineState> pipeline, struct scene *s)
{
	struct app a = {0};
	start(&a, system, queue, s);
	begin_frames(&a);
	held = [NSMutableArray array];
	longest_call = 0;
	int drawn = 0;
	for (int i = 0; i < 2000 && drawn < 20; i++) {
		@autoreleasepool {
			poll_events(&a);
			// Every other frame: the one after it needs the driver to be done with it.
			s->late = drawn % 2 == 0;
			const bool one = frame(&a, queue, pipeline, s);
			if (one && s->late) {
				usleep(150000); // Longer than the 100 ms after which the driver looks again.
				commit_held();
			}
			drawn += one;
		}
	}
	NEED(drawn == 20, "only %d frames drawn", drawn);
	printf("drawing not committed yet: xrReleaseSwapchainImage and xrEndFrame take %.1f ms at most\n", longest_call);
	NEED(longest_call < 50, "the app was held up");

	s->late = true;
	@autoreleasepool {
		while (!frame(&a, queue, pipeline, s)) {
		}
	}
	const double t = now_ms();
	CALL(xrDestroySession, a.session);
	const double session = now_ms() - t;
	CALL(xrDestroyInstance, instance);
	printf("the session ended in %.0f ms, session and instance in %.0f ms, with the driver waiting for a frame\n", session,
	       now_ms() - t);
	NEED(session < 1000, "the session hung");
	// The driver's completion handler runs now, long after the session.
	id<MTLCommandBuffer> last = held.lastObject;
	commit_held();
	[last waitUntilCompleted];
	id<MTLCommandBuffer> after = [queue commandBuffer];
	[after commit];
	[after waitUntilCompleted];
	usleep(200000);
	held = nil;
}

static void
run_slow(XrSystemId system, id<MTLCommandQueue> queue, const struct scene *s, int count, uint32_t loops)
{
	id<MTLDevice> device = queue.device;
	NSError *error = nil;
	id<MTLLibrary> library = [device newLibraryWithSource:shader options:nil error:&error];
	slow.look = [device newComputePipelineStateWithFunction:[library newFunctionWithName:@"look"] error:&error];
	NEED(slow.look != nil, "%s", error.localizedDescription.UTF8String);
	slow.work = make_pipeline(device, s, @"work");
	slow.mark = make_pipeline(device, s, @"mark");
	slow.done = [device newSharedEvent];
	slow.look_queue = [device newCommandQueue];
	slow.wrong = [device newBufferWithLength:4 options:MTLResourceStorageModeShared];
	slow.loops = loops;
	slow.on = true;

	struct app a = {0};
	start(&a, system, queue, s);
	begin_frames(&a);
	const double t = now_ms();
	while (slow.count < count) {
		@autoreleasepool {
			poll_events(&a);
			frame(&a, queue, nil, s);
		}
	}
	const double seconds = (now_ms() - t) / 1e3;
	stop(&a, queue, nil, s);
	id<MTLCommandBuffer> last = [queue commandBuffer];
	[last commit];
	[last waitUntilCompleted];
	usleep(100000);
	slow.on = false;

	FILE *f = fopen([NSString stringWithFormat:@"%s/app.csv", getenv("XRT_MACOS_PICTURE_DIR")].UTF8String, "w");
	NEED(f != NULL, "can't write app.csv");
	double gpu = 0;
	for (int n = 1; n <= slow.count; n++) {
		const struct slow_frame *one = &slow.frames[n];
		fprintf(f, "%lld,%u,%u,%.0f,%.0f\n", (long long)one->shown_at, one->image[0], one->image[1], one->begin * 1e9,
		        one->end * 1e9);
		gpu += one->end - one->begin;
	}
	fclose(f);
	printf("%d frames in %.1f s, %.1f a second, %.1f ms on the GPU each\n", slow.count, seconds, count / seconds,
	       gpu * 1e3 / slow.count);
	if (events_seen > 0) {
		printf("handed over: %d frames, all pixels looked at; %d not finished, %d with a wrong pixel\n", slow.checked,
		       slow.unfinished, slow.wrong_frames);
		// The last one may be cut short by the end of the session.
		NEED(slow.checked >= slow.count - 1, "%d frames were never handed over", slow.count - slow.checked);
		NEED(slow.unfinished == 0 && slow.wrong_frames == 0, "the driver was given unfinished pictures");
	}
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	NEED(argc >= 3, "usage: see the top of metal_picture.m");
	const char *mode = argv[2];
	const bool sessions = strcmp(mode, "sessions") == 0;
	const bool late = strcmp(mode, "late") == 0, slowly = strcmp(mode, "slow") == 0;
	struct scene s = {.array = strcmp(mode, "array") == 0,
	                  .depth = strcmp(mode, "depth") == 0 || sessions,
	                  .quad = strcmp(mode, "quad") == 0,
	                  .format = slowly ? MTLPixelFormatRGBA8Unorm : MTLPixelFormatRGBA8Unorm_sRGB};
	NEED(s.array || s.depth || s.quad || late || slowly || strcmp(mode, "two") == 0, "unknown: %s", mode);
	NEED(!sessions || argc >= 4, "how many sessions?");
	NEED(!slowly || (argc >= 5 && atoi(argv[3]) <= SLOW_MAX), "how many frames (at most %d) and loops?", SLOW_MAX);
	bool keep = false;
	for (int i = 3; i < argc; i++) {
		s.swapped |= strcmp(argv[i], "swapped") == 0;
		s.flipped |= strcmp(argv[i], "flipped") == 0;
		keep |= strcmp(argv[i], "keep") == 0;
		slow.nowait |= strcmp(argv[i], "nowait") == 0;
		if (!sessions && !slowly && atoi(argv[i]) > 0) {
			s.format = (MTLPixelFormat)atoi(argv[i]);
		}
	}

	__strong id<MTLTexture> kept = nil;
	@autoreleasepool {
		const XrSystemId system = make_instance(argv[1], "metal_picture", XR_KHR_METAL_ENABLE_EXTENSION_NAME);
		XrGraphicsRequirementsMetalKHR gpu = {.type = XR_TYPE_GRAPHICS_REQUIREMENTS_METAL_KHR};
		CALL(xrGetMetalGraphicsRequirementsKHR, instance, system, &gpu);
		id<MTLDevice> device = (__bridge id<MTLDevice>)gpu.metalDevice;
		id<MTLRenderPipelineState> pipeline = make_pipeline(device, &s, @"fs");
		watch_events(device);

		if (late) {
			run_late(system, [device newCommandQueue], pipeline, &s);
		} else if (slowly) {
			run_slow(system, [device newCommandQueue], &s, atoi(argv[3]), (uint32_t)atoi(argv[4]));
		} else if (sessions) {
			const int count = atoi(argv[3]);
			for (int i = 0; i < count; i++) {
				@autoreleasepool {
					id<MTLCommandQueue> queue = [device newCommandQueue];
					struct app a = {0};
					keep_event = keep && i == count / 2;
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
		if (!late) {
			CALL(xrDestroyInstance, instance);
		}
	}
	printf("at the end: %d textures were given to the app, %d are gone\n", textures_seen, textures_gone);
	printf("at the end: %d events told the driver about finished frames, %d are gone\n", events_seen, events_gone);
	NEED(events_seen == events_gone || kept_event != nil, "%d events left behind", events_seen - events_gone);
	NEED(kept_event == nil || events_seen == events_gone + 1, "the event kept on purpose wasn't noticed");
	NEED(textures_seen > 0 && textures_seen == textures_gone, "%d textures left behind%s", textures_seen - textures_gone,
	     kept != nil ? " (one kept on purpose)" : "");
	return 0;
}
