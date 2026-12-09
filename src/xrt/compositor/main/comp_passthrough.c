// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A frame's background: the headset's cameras, or a sky with a terrace underfoot.
 *
 * Everything is an ordinary layer below the frame's own ones, so the late head pose applies. A camera picture is an
 * equirect2 layer per eye, of a radius that is the assumed distance of the room, around where the camera was at the
 * exposure: a head that moved since then sees the room where it was.
 *
 * Pictures come on the source's thread, which also copies them to the GPU: the render thread never waits for one, it
 * takes the newest that's ready.
 * @ingroup comp_main
 */

#include "xrt/xrt_device.h"
#include "xrt/xrt_space.h"

#include "os/os_threading.h"
#include "os/os_time.h"
#include "math/m_api.h"
#include "util/u_debug.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "vk/vk_helpers.h"
#include "vk/vk_cmd_pool.h"

#include "util/comp_layer_accum.h"
#include "util/comp_swapchain.h"

#include "comp_passthrough.h"
#include "comp_sky.h"
#include "comp_sky_image.h"
#ifdef XRT_FEATURE_RECOLOR_CAMERA
#include "comp_recolor.h"
#include "comp_recolor_chroma.h"
#endif

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

//! Which sky, see comp_sky_image.c.
DEBUG_GET_ONCE_OPTION(skybox, "PSVR2_SKYBOX", NULL)

//! One shown, one ready, one the previous frame may still be reading, one to write.
#define SLOTS 4
#define ROOM_DISTANCE_M 2.0f
//! An older picture means the cameras stopped.
#define MAX_AGE_NS (500 * (int64_t)U_TIME_1MS_IN_NS)

//! An image in the form the layer code takes (a swapchain with one image), none of its other functions set.
struct pt_image
{
	struct comp_swapchain sc;
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	bool written;
};

struct pt_slot
{
	struct pt_image img;
	struct xrt_pose poses[2];
	float horizontal_angle, vertical_angle;
	int64_t exposure_ns;
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	struct comp_recolor_image colour;
	//! @ref colour in the form the layer code takes.
	struct pt_image coloured;
	bool use_colour;
#endif
};

struct comp_passthrough
{
	struct vk_bundle *vk;
	struct xrt_device *xdev;
	struct xrt_passthrough_source *source;
	struct vk_cmd_pool pool;
	bool pool_ok;

	//! Staging for camera pictures, the source's thread only.
	VkBuffer staging;
	VkDeviceMemory staging_memory;
	void *mapped;

	uint32_t width, height; //!< One eye's. Set by the first picture.
	bool failed;            //!< No more tries.
	struct pt_slot slots[SLOTS];

	//! Protects the indices (-1: none).
	struct os_mutex lock;
	int ready;    //!< Newest picture.
	int shown;    //!< What the last frame used.
	int previous; //!< And the one before that.

	struct pt_image sky, terrace;
	bool sky_ok;
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	struct comp_recolor *recolor;
#endif
};


/*
 *
 * Images.
 *
 */

static const VkImageSubresourceRange whole = {
    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
    .levelCount = 1,
    .layerCount = 1,
};

static bool
image_create(struct comp_passthrough *cp, struct pt_image *img, uint32_t w, uint32_t h, VkFormat format, bool grey)
{
	struct vk_bundle *vk = cp->vk;
	const VkExtent2D extent = {w, h};
	VkResult ret = vk_create_image_simple(vk, extent, format,
	                                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
	                                      &img->memory, &img->image);
	if (ret != VK_SUCCESS) {
		return false;
	}
	const VkComponentMapping grey_mapping = {
	    VK_COMPONENT_SWIZZLE_R,
	    VK_COMPONENT_SWIZZLE_R,
	    VK_COMPONENT_SWIZZLE_R,
	    VK_COMPONENT_SWIZZLE_ONE,
	};
	const VkComponentMapping same = {
	    VK_COMPONENT_SWIZZLE_R,
	    VK_COMPONENT_SWIZZLE_G,
	    VK_COMPONENT_SWIZZLE_B,
	    VK_COMPONENT_SWIZZLE_A,
	};
	ret = vk_create_view_swizzle(vk, img->image, VK_IMAGE_VIEW_TYPE_2D, format, whole, grey ? grey_mapping : same,
	                             &img->view);
	if (ret != VK_SUCCESS) {
		return false;
	}
	img->sc.images[0].views.alpha = &img->view;
	img->sc.images[0].views.no_alpha = &img->view;
	img->sc.images[0].array_size = 1;
	return true;
}

static void
image_destroy(struct comp_passthrough *cp, struct pt_image *img)
{
	struct vk_bundle *vk = cp->vk;
	if (img->view != VK_NULL_HANDLE) {
		vk->vkDestroyImageView(vk->device, img->view, NULL);
	}
	if (img->image != VK_NULL_HANDLE) {
		vk->vkDestroyImage(vk->device, img->image, NULL);
	}
	if (img->memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, img->memory, NULL);
	}
	U_ZERO(img);
}

//! Copies @p buffer to the image and waits for it. The image isn't in use.
static bool
image_upload(struct comp_passthrough *cp, struct pt_image *img, VkBuffer buffer, uint32_t w, uint32_t h)
{
	struct vk_bundle *vk = cp->vk;
	VkCommandBuffer cmd = VK_NULL_HANDLE;

	vk_cmd_pool_lock(&cp->pool);
	VkResult ret = vk_cmd_pool_create_and_begin_cmd_buffer_locked(vk, &cp->pool,
	                                                              VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, &cmd);
	if (ret != VK_SUCCESS) {
		vk_cmd_pool_unlock(&cp->pool);
		return false;
	}
	vk_cmd_image_barrier_locked(vk, cmd, img->image, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
	                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, whole);
	const VkBufferImageCopy region = {
	    .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
	    .imageExtent = {w, h, 1},
	};
	vk->vkCmdCopyBufferToImage(cmd, buffer, img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	// All commands: the queue may be compute only, which has no fragment stage.
	vk_cmd_image_barrier_locked(vk, cmd, img->image, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
	                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, whole);
	ret = vk_cmd_pool_end_submit_wait_and_free_cmd_buffer_locked(vk, &cp->pool, cmd);
	vk_cmd_pool_unlock(&cp->pool);
	img->written = ret == VK_SUCCESS;
	return img->written;
}

static bool
buffer_create(struct comp_passthrough *cp, VkDeviceSize size, VkBuffer *buffer, VkDeviceMemory *memory, void **mapped)
{
	struct vk_bundle *vk = cp->vk;
	return vk_buffer_init(vk, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
	                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, buffer,
	                      memory) == VK_SUCCESS &&
	       vk->vkMapMemory(vk->device, *memory, 0, VK_WHOLE_SIZE, 0, mapped) == VK_SUCCESS;
}

static void
buffer_destroy(struct comp_passthrough *cp, VkBuffer *buffer, VkDeviceMemory *memory)
{
	struct vk_bundle *vk = cp->vk;
	if (*buffer != VK_NULL_HANDLE) {
		vk->vkDestroyBuffer(vk->device, *buffer, NULL);
	}
	if (*memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, *memory, NULL); // unmaps
	}
	*buffer = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;
}

//! An RGBA, sRGB image. @p rgba may be NULL (nothing is made then).
static bool
make_image(struct comp_passthrough *cp, struct pt_image *img, uint32_t w, uint32_t h, const uint8_t *rgba)
{
	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	void *mapped = NULL;
	bool ok = false;
	if (rgba != NULL && buffer_create(cp, (VkDeviceSize)w * h * 4, &buffer, &memory, &mapped) &&
	    image_create(cp, img, w, h, VK_FORMAT_R8G8B8A8_SRGB, false)) {
		memcpy(mapped, rgba, (size_t)w * h * 4);
		ok = image_upload(cp, img, buffer, w, h);
	}
	buffer_destroy(cp, &buffer, &memory);
	return ok;
}

//! The chosen sky, or the plain one if its picture can't be read, and the terrace in its colours.
static bool
make_sky(struct comp_passthrough *cp)
{
	const struct comp_sky_choice *choice = comp_sky_find(debug_get_option_skybox());
	uint32_t w = 0, h = 0;
	uint8_t *sky = comp_sky_load(choice, &w, &h);
	const bool plain = sky == NULL;
	if (plain) {
		w = COMP_SKY_WIDTH;
		h = COMP_SKY_HEIGHT;
		sky = malloc((size_t)w * h * 4);
		if (sky != NULL) {
			comp_sky_draw(sky);
		}
	}
	bool ok = make_image(cp, &cp->sky, w, h, sky);
	free(sky);

	uint8_t *terrace = ok ? malloc((size_t)COMP_SKY_TERRACE_SIZE * COMP_SKY_TERRACE_SIZE * 4) : NULL;
	if (terrace != NULL) {
		comp_sky_draw_terrace(terrace, choice->stone, choice->rim);
	}
	ok = make_image(cp, &cp->terrace, COMP_SKY_TERRACE_SIZE, COMP_SKY_TERRACE_SIZE, terrace);
	free(terrace);
	if (ok) {
		U_LOG_I("Passthrough: sky '%s' (%ux%u)", plain ? "plain" : choice->name, w, h);
	}
	return ok;
}


/*
 *
 * Camera pictures.
 *
 */

//! The source's thread.
static void
on_picture(void *user, const struct xrt_passthrough_frame *frame)
{
	struct comp_passthrough *cp = user;
	if (cp->failed) {
		return;
	}
	const size_t size = (size_t)frame->width * 2 * frame->height * sizeof(uint16_t);
	if (cp->width == 0) {
		bool ok = buffer_create(cp, size, &cp->staging, &cp->staging_memory, &cp->mapped);
		for (int i = 0; ok && i < SLOTS; i++) {
			ok = image_create(cp, &cp->slots[i].img, frame->width * 2, frame->height, VK_FORMAT_R16_UNORM, true);
		}
		cp->width = frame->width;
		cp->height = frame->height;
		if (!ok) {
			U_LOG_E("Passthrough: the GPU's images couldn't be made, no camera picture");
			cp->failed = true;
			return;
		}
	}
	if (frame->width != cp->width || frame->height != cp->height) {
		return;
	}

	os_mutex_lock(&cp->lock);
	int free_slot = -1;
	for (int i = 0; i < SLOTS; i++) {
		if (i != cp->ready && i != cp->shown && i != cp->previous) {
			free_slot = i;
		}
	}
	os_mutex_unlock(&cp->lock);
	assert(free_slot >= 0); // one more than can be in use

	struct pt_slot *slot = &cp->slots[free_slot];
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	if (frame->pixels != NULL) { // NULL: recolor makes its own and said it doesn't need this one
#endif
	memcpy(cp->mapped, frame->pixels, size);
	if (!image_upload(cp, &slot->img, cp->staging, frame->width * 2, frame->height)) {
		return;
	}
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	}
	slot->use_colour = comp_recolor_run(cp->recolor, &cp->pool, frame, slot->img.view, &slot->colour);
	__atomic_store_n(&cp->source->raw_only, comp_recolor_raw_next(cp->recolor), __ATOMIC_RELAXED);
	if (!slot->use_colour && frame->pixels == NULL) {
		return; // colour just stopped: this one has no grey picture, the next one has
	}
	if (slot->use_colour) {
		slot->coloured.view = slot->colour.view;
		slot->coloured.sc.images[0].views.alpha = &slot->coloured.view;
		slot->coloured.sc.images[0].views.no_alpha = &slot->coloured.view;
		slot->coloured.sc.images[0].array_size = 1;
	}
#endif
	slot->poses[0] = frame->poses[0];
	slot->poses[1] = frame->poses[1];
	slot->horizontal_angle = frame->horizontal_angle;
	slot->vertical_angle = frame->vertical_angle;
	slot->exposure_ns = frame->exposure_ns;

	os_mutex_lock(&cp->lock);
	cp->ready = free_slot;
	os_mutex_unlock(&cp->lock);
	__atomic_store_n(&cp->source->shown_exposure_ns, slot->exposure_ns, __ATOMIC_RELAXED);
}

//! The newest picture for this frame, NULL if there's none or it's old.
static struct pt_slot *
take_picture(struct comp_passthrough *cp, bool wanted)
{
	const int64_t now = os_monotonic_get_ns();
	os_mutex_lock(&cp->lock);
	cp->previous = cp->shown;
	cp->shown = wanted ? cp->ready : -1;
	const int index = cp->shown;
	os_mutex_unlock(&cp->lock);
	if (index < 0 || now - cp->slots[index].exposure_ns > MAX_AGE_NS) {
		return NULL;
	}
	return &cp->slots[index];
}


/*
 *
 * Layers.
 *
 */

static struct comp_layer *
put_layer(struct comp_layer *layers, uint32_t *count, struct pt_image *img, enum xrt_layer_type type)
{
	struct comp_layer *l = &layers[(*count)++];
	U_ZERO(l);
	l->sc_array[0] = &img->sc.base.base;
	l->data.type = type;
	l->data.name = XRT_INPUT_GENERIC_HEAD_POSE;
	l->data.view_count = 2;
	return l;
}

static void
put_equirect(struct comp_layer *layers,
             uint32_t *count,
             struct pt_image *img,
             enum xrt_layer_eye_visibility eyes,
             const struct xrt_normalized_rect *rect,
             const struct xrt_pose *pose,
             float radius,
             float horizontal_angle,
             float vertical_angle)
{
	struct xrt_layer_equirect2_data *eq = &put_layer(layers, count, img, XRT_LAYER_EQUIRECT2)->data.equirect2;
	eq->visibility = eyes;
	eq->sub.norm_rect = *rect;
	eq->pose = *pose;
	eq->radius = radius;
	eq->central_horizontal_angle = horizontal_angle;
	eq->upper_vertical_angle = vertical_angle / 2;
	eq->lower_vertical_angle = -vertical_angle / 2;
}

/*!
 * The stage (its floor) in the headset's tracking origin, where layers are placed: the same wherever the head is. What
 * the space overseer locates for a device is its tracking origin, not the device.
 */
static bool
get_stage(struct comp_passthrough *cp, int64_t at_ns, struct xrt_pose *out_stage)
{
	struct xrt_space_overseer *xso = cp->source->xso;
	if (xso == NULL || xso->semantic.stage == NULL) {
		return false;
	}
	const struct xrt_pose identity = XRT_POSE_IDENTITY;
	struct xrt_space_relation origin_in_stage = XRT_SPACE_RELATION_ZERO;
	const enum xrt_space_relation_flags need =
	    (enum xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	                                    XRT_SPACE_RELATION_POSITION_VALID_BIT);
	if (xrt_space_overseer_locate_device(xso, xso->semantic.stage, &identity, at_ns, cp->xdev, &origin_in_stage) !=
	        XRT_SUCCESS ||
	    (origin_in_stage.relation_flags & need) != need) {
		return false;
	}
	math_pose_invert(&origin_in_stage.pose, out_stage);
	return true;
}

static void
put_sky(struct comp_passthrough *cp, struct comp_layer *layers, uint32_t *count, int64_t display_time_ns)
{
	if (!cp->sky_ok) {
		return;
	}
	const struct xrt_normalized_rect all = {0, 0, 1, 1};
	struct xrt_pose stage = XRT_POSE_IDENTITY;
	const bool have_stage = get_stage(cp, display_time_ns, &stage);
	put_equirect(layers, count, &cp->sky, XRT_LAYER_EYE_VISIBILITY_BOTH, &all, &stage, INFINITY, (float)(2 * M_PI),
	             (float)M_PI);
	if (!have_stage) {
		return; // where the floor is isn't known
	}
	struct comp_layer *l = put_layer(layers, count, &cp->terrace, XRT_LAYER_QUAD);
	l->data.flags = XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
	l->data.quad.visibility = XRT_LAYER_EYE_VISIBILITY_BOTH;
	l->data.quad.sub.norm_rect = all;
	l->data.quad.size = (struct xrt_vec2){COMP_SKY_TERRACE_METRES, COMP_SKY_TERRACE_METRES};
	// Lying on the floor, facing up.
	const struct xrt_pose flat = {.orientation = {-0.70710678f, 0, 0, 0.70710678f}, .position = {0, 0, 0}};
	math_pose_transform(&stage, &flat, &l->data.quad.pose);
}

void
comp_passthrough_add_layers(struct comp_passthrough *cp,
                            struct comp_layer_accum *cla,
                            enum xrt_background background,
                            int64_t display_time_ns)
{
	if (cp == NULL) {
		return;
	}
	bool camera = background == XRT_BACKGROUND_CAMERA || background == XRT_BACKGROUND_CAMERA_OR_SKY;
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	const bool mixed = background == XRT_BACKGROUND_CAMERA_MIXED;
	comp_recolor_want(cp->recolor, mixed, camera);
	/*
	 * The SteamVR driver asks for colour for the pictures SteamVR draws itself (while a game runs, comp_recolor_chroma.h):
	 * the cameras keep coming and recolor runs as for a mixed reality app, without our own camera layer.
	 */
	if (cp->recolor != NULL && comp_recolor_chroma_wanted()) {
		cp->source->keep_alive(cp->source);
		comp_recolor_want(cp->recolor, true, false);
	}
	camera |= mixed;
	background = mixed ? XRT_BACKGROUND_CAMERA : background;
#endif
	if (camera) {
		cp->source->keep_alive(cp->source);
	}
	struct pt_slot *slot = take_picture(cp, camera);
	if (background == XRT_BACKGROUND_NONE) {
		return;
	}

	struct comp_layer added[2];
	uint32_t count = 0;
	if (slot != NULL) {
		struct pt_image *img = &slot->img;
#ifdef XRT_FEATURE_RECOLOR_CAMERA
		img = slot->use_colour ? &slot->coloured : img;
#endif
		for (int eye = 0; eye < 2; eye++) {
			const struct xrt_normalized_rect half = {0.5f * eye, 0, 0.5f, 1};
			put_equirect(added, &count, img,
			             eye == 0 ? XRT_LAYER_EYE_VISIBILITY_LEFT_BIT : XRT_LAYER_EYE_VISIBILITY_RIGHT_BIT, &half,
			             &slot->poses[eye], ROOM_DISTANCE_M, slot->horizontal_angle, slot->vertical_angle);
		}
	} else if (background != XRT_BACKGROUND_CAMERA) {
		put_sky(cp, added, &count, display_time_ns);
	}
	if (count == 0 || cla->layer_count + count > ARRAY_SIZE(cla->layers)) {
		return;
	}
	memmove(&cla->layers[count], &cla->layers[0], cla->layer_count * sizeof(cla->layers[0]));
	memcpy(&cla->layers[0], added, count * sizeof(cla->layers[0]));
	cla->layer_count += count;
}


/*
 *
 * Create and destroy.
 *
 */

struct comp_passthrough *
comp_passthrough_create(struct vk_bundle *vk, struct xrt_device *xdev)
{
	if (xdev->hmd == NULL || xdev->hmd->passthrough == NULL) {
		return NULL;
	}
	struct comp_passthrough *cp = U_TYPED_CALLOC(struct comp_passthrough);
	cp->vk = vk;
	cp->xdev = xdev;
	cp->source = xdev->hmd->passthrough;
	cp->ready = cp->shown = cp->previous = -1;
	os_mutex_init(&cp->lock);

	cp->pool_ok = vk_cmd_pool_init(vk, &cp->pool, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT) == VK_SUCCESS;
	if (!cp->pool_ok) {
		U_LOG_E("Passthrough: no command pool, no background");
		comp_passthrough_destroy(&cp);
		return NULL;
	}
	if (comp_sky_is_none(debug_get_option_skybox())) {
		U_LOG_I("Passthrough: no sky");
	} else if (!(cp->sky_ok = make_sky(cp))) {
		U_LOG_W("Passthrough: the sky couldn't be made, black instead");
	}
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	cp->recolor = comp_recolor_create(vk);
#endif
	cp->source->set_sink(cp->source, on_picture, cp);
	U_LOG_I("Passthrough: ready (alpha blend shows the headset's cameras)");
	return cp;
}

void
comp_passthrough_destroy(struct comp_passthrough **cp_ptr)
{
	struct comp_passthrough *cp = *cp_ptr;
	if (cp == NULL) {
		return;
	}
	*cp_ptr = NULL;
	cp->source->set_sink(cp->source, NULL, NULL); // no picture comes after this
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	__atomic_store_n(&cp->source->raw_only, false, __ATOMIC_RELAXED);
#endif
	__atomic_store_n(&cp->source->shown_exposure_ns, 0, __ATOMIC_RELAXED);
	for (int i = 0; i < SLOTS; i++) {
		image_destroy(cp, &cp->slots[i].img);
#ifdef XRT_FEATURE_RECOLOR_CAMERA
		comp_recolor_image_destroy(cp->recolor, &cp->slots[i].colour);
#endif
	}
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	comp_recolor_destroy(&cp->recolor);
#endif
	image_destroy(cp, &cp->sky);
	image_destroy(cp, &cp->terrace);
	buffer_destroy(cp, &cp->staging, &cp->staging_memory);
	if (cp->pool_ok) {
		vk_cmd_pool_destroy(cp->vk, &cp->pool);
	}
	os_mutex_destroy(&cp->lock);
	free(cp);
}
