// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2026, Collabora, Ltd.
// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Metal client side glue to compositor implementation, macOS only (WP-17, WP-18).
 *
 * See comp_metal_client_macos.h for where this comes from and for who owns which reference.
 *
 * @ingroup comp_client
 */

#import <Metal/Metal.h>

#include "comp_metal_client_macos.h"
#include "comp_metal_sync_macos.h"

#include "xrt/xrt_vulkan_includes.h"

#include "util/u_debug.h"
#include "util/u_logging.h"
#include "util/u_misc.h"

#include <assert.h>
#include <stdlib.h>

#if __has_feature(objc_arc)
#error "This file counts its references by hand, build it without ARC"
#endif

#ifndef XRT_GRAPHICS_BUFFER_HANDLE_IS_METAL_TEXTURE
#error "Needs XRT_MACOS_METAL_HANDLES: the native images have to be Metal textures"
#endif

// On unless set to 0: without it a heavy app draws more pictures, but the driver misses display turns, and with them the
// correction for the head's movement (docs/macos-port/reports/WP-18.md). To be decided again with a headset.
DEBUG_GET_ONCE_BOOL_OPTION(macos_metal_cpu_wait, "XRT_MACOS_METAL_CPU_WAIT", true)


/*
 *
 * Helpers.
 *
 */

static inline struct client_metal_swapchain *
client_metal_swapchain(struct xrt_swapchain *xsc)
{
	return (struct client_metal_swapchain *)xsc;
}

static inline struct xrt_swapchain *
to_native_swapchain(struct xrt_swapchain *xsc)
{
	return &client_metal_swapchain(xsc)->xscn->base;
}

static inline struct client_metal_compositor *
client_metal_compositor(struct xrt_compositor *xc)
{
	return (struct client_metal_compositor *)xc;
}

static inline struct xrt_compositor *
to_native_compositor(struct xrt_compositor *xc)
{
	return &client_metal_compositor(xc)->xcn->base;
}

#ifndef XRT_HAVE_VULKAN
// The client-only build (PLAN_PCVR §3.4 Route A2) compiles this file without Vulkan: the format
// codes on the wire are the Vulkan spec's fixed enum values — the service at the other end of the
// IPC always has Vulkan, and the spec never renumbers an enum. The few this file uses, verified
// against <vulkan/vulkan_core.h> (the headers on this Mac) on 2026-12-28. With Vulkan on — every
// build before this one — the real header provides them and this block is not compiled.
#define VK_FORMAT_UNDEFINED            0
#define VK_FORMAT_R8G8B8A8_UNORM       37
#define VK_FORMAT_R8G8B8A8_SRGB        43
#define VK_FORMAT_B8G8R8A8_UNORM       44
#define VK_FORMAT_B8G8R8A8_SRGB        50
#define VK_FORMAT_R16G16B16A16_SFLOAT  97
#define VK_FORMAT_D32_SFLOAT           126
#endif

static const struct
{
	uint32_t vk; // The format code as it crosses the wire; the VkFormat enum values are fixed.
	MTLPixelFormat metal;
} formats[] = {
    {VK_FORMAT_R8G8B8A8_UNORM, MTLPixelFormatRGBA8Unorm},       //
    {VK_FORMAT_R8G8B8A8_SRGB, MTLPixelFormatRGBA8Unorm_sRGB},   //
    {VK_FORMAT_B8G8R8A8_UNORM, MTLPixelFormatBGRA8Unorm},       //
    {VK_FORMAT_B8G8R8A8_SRGB, MTLPixelFormatBGRA8Unorm_sRGB},   //
    {VK_FORMAT_R16G16B16A16_SFLOAT, MTLPixelFormatRGBA16Float}, //
    {VK_FORMAT_D32_SFLOAT, MTLPixelFormatDepth32Float},         //
};

//! MTLPixelFormatInvalid if we don't offer it.
static MTLPixelFormat
vk_format_to_metal(int64_t format)
{
	for (size_t i = 0; i < ARRAY_SIZE(formats); i++) {
		if ((int64_t)formats[i].vk == format) {
			return formats[i].metal;
		}
	}
	return MTLPixelFormatInvalid;
}

//! VK_FORMAT_UNDEFINED if we don't offer it. Returned as the wire's uint32_t format code.
static uint32_t
metal_format_to_vk(int64_t format)
{
	for (size_t i = 0; i < ARRAY_SIZE(formats); i++) {
		if ((int64_t)formats[i].metal == format) {
			return formats[i].vk;
		}
	}
	return VK_FORMAT_UNDEFINED;
}

//! Is the texture that the driver made what the app asked for?
static bool
texture_fits(id<MTLTexture> texture, const struct xrt_swapchain_create_info *info)
{
	MTLTextureUsage usage = 0;
	if ((info->bits & (XRT_SWAPCHAIN_USAGE_COLOR | XRT_SWAPCHAIN_USAGE_DEPTH_STENCIL)) != 0) {
		usage |= MTLTextureUsageRenderTarget;
	}
	if ((info->bits & (XRT_SWAPCHAIN_USAGE_SAMPLED | XRT_SWAPCHAIN_USAGE_INPUT_ATTACHMENT)) != 0) {
		usage |= MTLTextureUsageShaderRead;
	}
	if ((info->bits & XRT_SWAPCHAIN_USAGE_UNORDERED_ACCESS) != 0) {
		usage |= MTLTextureUsageShaderWrite;
	}
	if ((info->bits & XRT_SWAPCHAIN_USAGE_MUTABLE_FORMAT) != 0) {
		usage |= MTLTextureUsagePixelFormatView;
	}

	MTLTextureType type = MTLTextureType2D;
	if (info->face_count == 6) {
		type = info->array_size > 1 ? MTLTextureTypeCubeArray : MTLTextureTypeCube;
	} else if (info->array_size > 1) {
		type = MTLTextureType2DArray;
	}

	bool fits = [texture pixelFormat] == (MTLPixelFormat)info->format && //
	            [texture textureType] == type &&                         //
	            [texture width] == info->width &&                        //
	            [texture height] == info->height &&                      //
	            [texture arrayLength] == info->array_size &&             //
	            [texture mipmapLevelCount] == info->mip_count &&         //
	            // Unknown means that every usage is allowed.
	            ([texture usage] == MTLTextureUsageUnknown || ([texture usage] & usage) == usage);
	if (!fits) {
		U_LOG_E("The driver's texture isn't what the app asked for: format %lu (wanted %lld), type %lu (%lu), "
		        "%lux%lu (%ux%u), %lu layers (%u), %lu mips (%u), usage 0x%lx (0x%lx)",
		        (unsigned long)[texture pixelFormat], (long long)info->format,         //
		        (unsigned long)[texture textureType], (unsigned long)type,             //
		        (unsigned long)[texture width], (unsigned long)[texture height],       //
		        info->width, info->height,                                             //
		        (unsigned long)[texture arrayLength], info->array_size,                //
		        (unsigned long)[texture mipmapLevelCount], info->mip_count,            //
		        (unsigned long)[texture usage], (unsigned long)usage);
	}
	return fits;
}

/*!
 * The normal hand-over (XRT_MACOS_METAL_CPU_WAIT): returns when the GPU is done with everything the app has committed to
 * its queue. A queue runs its command buffers in order, so waiting for an empty one is enough.
 */
static xrt_result_t
finish_app_work(struct client_metal_compositor *c)
{
	@autoreleasepool {
		// Borrowed from the pool.
		id<MTLCommandBuffer> commands = [(id<MTLCommandQueue>)c->command_queue commandBuffer];
		if (commands == nil) {
			U_LOG_E("The app's Metal command queue gives no command buffer");
			return XRT_ERROR_ALLOCATION;
		}
		[commands setLabel:@"Monado: wait for the app's picture"];
		[commands commit];
		[commands waitUntilCompleted];
		if ([commands status] != MTLCommandBufferStatusCompleted) {
			// The GPU is done with the picture all the same. An error here would leave the app's swapchain image
			// waited for but never released, and with it every later frame refused.
			U_LOG_E("The app's Metal command queue failed, its picture may be wrong: %s",
			        [[[commands error] localizedDescription] UTF8String]);
		}
	}
	return XRT_SUCCESS;
}


/*
 *
 * Swapchain functions.
 *
 */

static void
client_metal_swapchain_destroy(struct xrt_swapchain *xsc)
{
	struct client_metal_swapchain *sc = client_metal_swapchain(xsc);

	// The images are borrowed, only forget them.
	U_ZERO_ARRAY(sc->base.images);

	// Drop our reference, the textures go with the native swapchain.
	xrt_swapchain_native_reference(&sc->xscn, NULL);

	free(sc);
}

static xrt_result_t
client_metal_swapchain_acquire_image(struct xrt_swapchain *xsc, uint32_t *out_index)
{
	return xrt_swapchain_acquire_image(to_native_swapchain(xsc), out_index);
}

static xrt_result_t
client_metal_swapchain_wait_image(struct xrt_swapchain *xsc, int64_t timeout_ns, uint32_t index)
{
	return xrt_swapchain_wait_image(to_native_swapchain(xsc), timeout_ns, index);
}

static xrt_result_t
client_metal_swapchain_barrier_image(struct xrt_swapchain *xsc, enum xrt_barrier_direction direction, uint32_t index)
{
	// Metal textures have no layouts and no owning queue: nothing to do for the app's side.
	if (direction != XRT_BARRIER_TO_COMP) {
		return XRT_SUCCESS;
	}

	// With XRT_MACOS_METAL_CPU_WAIT=0 the driver waits for the whole frame instead, see client_metal_compositor_layer_commit.
	struct client_metal_compositor *c = client_metal_swapchain(xsc)->c;
	return c->frames_done != NULL ? XRT_SUCCESS : finish_app_work(c);
}

static xrt_result_t
client_metal_swapchain_release_image(struct xrt_swapchain *xsc, uint32_t index)
{
	return xrt_swapchain_release_image(to_native_swapchain(xsc), index);
}


/*
 *
 * Compositor functions.
 *
 */

//! What the app asked for, as the native compositor wants it. False if we don't offer the format.
static bool
to_native_info(const struct xrt_swapchain_create_info *info, struct xrt_swapchain_create_info *out_info)
{
	*out_info = *info;
	out_info->format = metal_format_to_vk(info->format);
	return out_info->format != VK_FORMAT_UNDEFINED;
}

static xrt_result_t
client_metal_compositor_get_swapchain_create_properties(struct xrt_compositor *xc,
                                                        const struct xrt_swapchain_create_info *info,
                                                        struct xrt_swapchain_create_properties *xsccp)
{
	struct xrt_swapchain_create_info xinfo;
	if (!to_native_info(info, &xinfo)) {
		return XRT_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
	}
	return xrt_comp_get_swapchain_create_properties(to_native_compositor(xc), &xinfo, xsccp);
}

static xrt_result_t
client_metal_compositor_create_swapchain(struct xrt_compositor *xc,
                                         const struct xrt_swapchain_create_info *info,
                                         struct xrt_swapchain **out_xsc)
{
	struct client_metal_compositor *c = client_metal_compositor(xc);
	xrt_result_t xret;

	struct xrt_swapchain_create_info xinfo;
	if (!to_native_info(info, &xinfo)) {
		return XRT_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
	}
	if (info->sample_count > 1) {
		U_LOG_E("Swapchains with %u samples are not supported", info->sample_count);
		return XRT_ERROR_SWAPCHAIN_FLAG_VALID_BUT_UNSUPPORTED;
	}

	struct xrt_swapchain_create_properties xsccp = XRT_STRUCT_INIT;
	xret = xrt_comp_get_swapchain_create_properties(&c->xcn->base, &xinfo, &xsccp);
	if (xret != XRT_SUCCESS) {
		U_LOG_E("Failed to get create properties: %d", xret);
		return xret;
	}
	xinfo.bits |= xsccp.extra_bits;

	struct xrt_swapchain_native *xscn = NULL; // Has to be NULL.
	xret = xrt_comp_native_create_swapchain(c->xcn, &xinfo, &xscn);
	if (xret != XRT_SUCCESS) {
		return xret;
	}
	assert(xscn != NULL);

	struct client_metal_swapchain *sc = U_TYPED_CALLOC(struct client_metal_swapchain);
	sc->base.base.destroy = client_metal_swapchain_destroy;
	sc->base.base.acquire_image = client_metal_swapchain_acquire_image;
	sc->base.base.wait_image = client_metal_swapchain_wait_image;
	sc->base.base.barrier_image = client_metal_swapchain_barrier_image;
	sc->base.base.release_image = client_metal_swapchain_release_image;
	sc->base.base.reference.count = 1;
	sc->base.base.image_count = xscn->base.image_count;
	sc->c = c;
	sc->xscn = xscn; // The reference from creation is now ours.

	for (uint32_t i = 0; i < xscn->base.image_count; i++) {
		void *texture = xscn->images[i].handle;
		bool fits = false;
		@autoreleasepool {
			fits = texture != NULL && texture_fits((id<MTLTexture>)texture, info);
		}
		if (!fits) {
			client_metal_swapchain_destroy(&sc->base.base);
			return XRT_ERROR_SWAPCHAIN_FLAG_VALID_BUT_UNSUPPORTED;
		}
		sc->base.images[i] = texture; // Borrowed, see the header.
	}

	*out_xsc = &sc->base.base;

	return XRT_SUCCESS;
}

static xrt_result_t
client_metal_compositor_create_passthrough(struct xrt_compositor *xc, const struct xrt_passthrough_create_info *info)
{
	return xrt_comp_create_passthrough(to_native_compositor(xc), info);
}

static xrt_result_t
client_metal_compositor_create_passthrough_layer(struct xrt_compositor *xc,
                                                 const struct xrt_passthrough_layer_create_info *info)
{
	return xrt_comp_create_passthrough_layer(to_native_compositor(xc), info);
}

static xrt_result_t
client_metal_compositor_destroy_passthrough(struct xrt_compositor *xc)
{
	return xrt_comp_destroy_passthrough(to_native_compositor(xc));
}

static xrt_result_t
client_metal_compositor_begin_session(struct xrt_compositor *xc, const struct xrt_begin_session_info *info)
{
	return xrt_comp_begin_session(to_native_compositor(xc), info);
}

static xrt_result_t
client_metal_compositor_end_session(struct xrt_compositor *xc)
{
	return xrt_comp_end_session(to_native_compositor(xc));
}

static xrt_result_t
client_metal_compositor_wait_frame(struct xrt_compositor *xc,
                                   int64_t *out_frame_id,
                                   int64_t *out_predicted_display_time_ns,
                                   int64_t *out_predicted_display_period_ns)
{
	return xrt_comp_wait_frame(to_native_compositor(xc), out_frame_id, out_predicted_display_time_ns,
	                           out_predicted_display_period_ns);
}

static xrt_result_t
client_metal_compositor_begin_frame(struct xrt_compositor *xc, int64_t frame_id)
{
	return xrt_comp_begin_frame(to_native_compositor(xc), frame_id);
}

static xrt_result_t
client_metal_compositor_discard_frame(struct xrt_compositor *xc, int64_t frame_id)
{
	return xrt_comp_discard_frame(to_native_compositor(xc), frame_id);
}

static xrt_result_t
client_metal_compositor_layer_begin(struct xrt_compositor *xc, const struct xrt_layer_frame_data *data)
{
	return xrt_comp_layer_begin(to_native_compositor(xc), data);
}

static xrt_result_t
client_metal_compositor_layer_projection(struct xrt_compositor *xc,
                                         struct xrt_device *xdev,
                                         struct xrt_swapchain *xsc[XRT_MAX_VIEWS],
                                         const struct xrt_layer_data *data)
{
	struct xrt_swapchain *xscn[XRT_MAX_VIEWS];

	assert(data->type == XRT_LAYER_PROJECTION);
	for (uint32_t i = 0; i < data->view_count; ++i) {
		xscn[i] = to_native_swapchain(xsc[i]);
	}

	return xrt_comp_layer_projection(to_native_compositor(xc), xdev, xscn, data);
}

static xrt_result_t
client_metal_compositor_layer_projection_depth(struct xrt_compositor *xc,
                                               struct xrt_device *xdev,
                                               struct xrt_swapchain *xsc[XRT_MAX_VIEWS],
                                               struct xrt_swapchain *d_xsc[XRT_MAX_VIEWS],
                                               const struct xrt_layer_data *data)
{
	struct xrt_swapchain *xscn[XRT_MAX_VIEWS];
	struct xrt_swapchain *d_xscn[XRT_MAX_VIEWS];

	assert(data->type == XRT_LAYER_PROJECTION_DEPTH);
	for (uint32_t i = 0; i < data->view_count; ++i) {
		xscn[i] = to_native_swapchain(xsc[i]);
		d_xscn[i] = to_native_swapchain(d_xsc[i]);
	}

	return xrt_comp_layer_projection_depth(to_native_compositor(xc), xdev, xscn, d_xscn, data);
}

// The layers with a single swapchain differ only in their name.
#define LAYER(NAME, TYPE)                                                                                              \
	static xrt_result_t client_metal_compositor_layer_##NAME(struct xrt_compositor *xc, struct xrt_device *xdev,   \
	                                                         struct xrt_swapchain *xsc,                            \
	                                                         const struct xrt_layer_data *data)                    \
	{                                                                                                              \
		assert(data->type == TYPE);                                                                            \
		return xrt_comp_layer_##NAME(to_native_compositor(xc), xdev, to_native_swapchain(xsc), data);          \
	}

LAYER(quad, XRT_LAYER_QUAD)
LAYER(cube, XRT_LAYER_CUBE)
LAYER(cylinder, XRT_LAYER_CYLINDER)
LAYER(equirect1, XRT_LAYER_EQUIRECT1)
LAYER(equirect2, XRT_LAYER_EQUIRECT2)

#undef LAYER

static xrt_result_t
client_metal_compositor_layer_passthrough(struct xrt_compositor *xc,
                                          struct xrt_device *xdev,
                                          const struct xrt_layer_data *data)
{
	assert(data->type == XRT_LAYER_PASSTHROUGH);
	return xrt_comp_layer_passthrough(to_native_compositor(xc), xdev, data);
}

static xrt_result_t
client_metal_compositor_layer_commit(struct xrt_compositor *xc, xrt_graphics_sync_handle_t sync_handle)
{
	struct client_metal_compositor *c = client_metal_compositor(xc);

	// Nothing to wait for: every picture was finished when the app released it, see finish_app_work.
	if (c->frames_done == NULL) {
		return xrt_comp_layer_commit(&c->xcn->base, sync_handle);
	}

	// Metal apps have no handle to give, the state tracker always passes the invalid one.
	assert(!xrt_graphics_sync_handle_is_valid(sync_handle));

	// The app has committed the drawing of every picture it released, so the signal comes after it.
	uint64_t value = ++c->frames_done_value;
	xrt_result_t xret = comp_metal_sync_signal(c->frames_done, c->command_queue, value);
	if (xret != XRT_SUCCESS) {
		return xret;
	}
	return xrt_comp_layer_commit_with_semaphore(&c->xcn->base, c->frames_done, value);
}

static void
client_metal_compositor_destroy(struct xrt_compositor *xc)
{
	struct client_metal_compositor *c = client_metal_compositor(xc);

	// The driver may still wait for the last frame, with a reference of its own.
	xrt_compositor_semaphore_reference(&c->frames_done, NULL);

	// The session destroys its swapchains before this, and the native compositor after it.
	[(id<MTLCommandQueue>)c->command_queue release];
	c->command_queue = NULL;

	free(c);
}


/*
 *
 * 'Exported' functions.
 *
 */

struct xrt_compositor_metal *
xrt_gfx_metal_provider_create(struct xrt_compositor_native *xcn, void *command_queue)
{
	if (xcn == NULL || command_queue == NULL) {
		U_LOG_E("Need a native compositor and a Metal command queue");
		return NULL;
	}

	struct client_metal_compositor *c = U_TYPED_CALLOC(struct client_metal_compositor);
	struct xrt_compositor *xc = &c->base.base;

	xc->get_swapchain_create_properties = client_metal_compositor_get_swapchain_create_properties;
	xc->create_swapchain = client_metal_compositor_create_swapchain;
	xc->create_passthrough = client_metal_compositor_create_passthrough;
	xc->create_passthrough_layer = client_metal_compositor_create_passthrough_layer;
	xc->destroy_passthrough = client_metal_compositor_destroy_passthrough;
	xc->begin_session = client_metal_compositor_begin_session;
	xc->end_session = client_metal_compositor_end_session;
	xc->wait_frame = client_metal_compositor_wait_frame;
	xc->begin_frame = client_metal_compositor_begin_frame;
	xc->discard_frame = client_metal_compositor_discard_frame;
	xc->layer_begin = client_metal_compositor_layer_begin;
	xc->layer_projection = client_metal_compositor_layer_projection;
	xc->layer_projection_depth = client_metal_compositor_layer_projection_depth;
	xc->layer_quad = client_metal_compositor_layer_quad;
	xc->layer_cube = client_metal_compositor_layer_cube;
	xc->layer_cylinder = client_metal_compositor_layer_cylinder;
	xc->layer_equirect1 = client_metal_compositor_layer_equirect1;
	xc->layer_equirect2 = client_metal_compositor_layer_equirect2;
	xc->layer_passthrough = client_metal_compositor_layer_passthrough;
	xc->layer_commit = client_metal_compositor_layer_commit;
	xc->destroy = client_metal_compositor_destroy;

	// Only what the native compositor offers, in its order.
	for (uint32_t i = 0; i < xcn->base.info.format_count; i++) {
		MTLPixelFormat format = vk_format_to_metal(xcn->base.info.formats[i]);
		if (format != MTLPixelFormatInvalid) {
			xc->info.formats[xc->info.format_count++] = (int64_t)format;
		}
	}
	// The limit of every Mac GPU (Metal Feature Set Tables); Metal has no call to ask for it.
	xc->info.max_texture_size = 16384;

	c->xcn = xcn;
	c->command_queue = [(id<MTLCommandQueue>)command_queue retain];

#ifdef XRT_MACOS_SERVICE
	const bool in_service = true; // the driver can't see an event of this process
#else
	const bool in_service = false;
#endif
	if (in_service || debug_get_bool_option_macos_metal_cpu_wait() || xcn->base.layer_commit_with_semaphore == NULL ||
	    comp_metal_sync_create([(id<MTLCommandQueue>)command_queue device], &c->frames_done) != XRT_SUCCESS) {
		U_LOG_I("Metal: the app's thread waits for the GPU in xrReleaseSwapchainImage");
	} else {
		U_LOG_I("Metal: the driver waits for the GPU, the app's thread doesn't");
	}

	return &c->base;
}
