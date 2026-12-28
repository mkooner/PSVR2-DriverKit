// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  See comp_multi_image_use_macos.h.
 * @ingroup comp_multi
 */

#include "xrt/xrt_session.h"

#include "util/u_logging.h"
#include "util/u_misc.h"

#include "multi/comp_multi_image_use_macos.h"
#include "multi/comp_multi_private.h"

#include <stdlib.h>

//! Which image of its swapchain number @p k the layer shows. False: that one isn't used, or its images aren't counted.
static bool
get_image(const struct multi_layer_entry *layer, uint32_t k, uint32_t *out_index)
{
	const struct xrt_layer_data *data = &layer->data;
	const struct xrt_swapchain *xsc = layer->xscs[k];
	const uint32_t view_count = data->view_count;
	const struct xrt_sub_image *sub = NULL;

	if (xsc == NULL || xsc->inc_image_use == NULL || xsc->dec_image_use == NULL) {
		return false;
	}

	switch (data->type) {
	case XRT_LAYER_PROJECTION: sub = k < view_count ? &data->proj.v[k].sub : NULL; break;
	case XRT_LAYER_PROJECTION_DEPTH:
		if (k < view_count) {
			sub = &data->depth.v[k].sub;
		} else if (k < 2 * view_count) {
			sub = &data->depth.d[k - view_count].sub;
		}
		break;
	case XRT_LAYER_QUAD: sub = k == 0 ? &data->quad.sub : NULL; break;
	case XRT_LAYER_CUBE: sub = k == 0 ? &data->cube.sub : NULL; break;
	case XRT_LAYER_CYLINDER: sub = k == 0 ? &data->cylinder.sub : NULL; break;
	case XRT_LAYER_EQUIRECT1: sub = k == 0 ? &data->equirect1.sub : NULL; break;
	case XRT_LAYER_EQUIRECT2: sub = k == 0 ? &data->equirect2.sub : NULL; break;
	default: break;
	}

	// The index comes from the app's process.
	if (sub == NULL || sub->image_index >= xsc->image_count) {
		return false;
	}

	*out_index = sub->image_index;

	return true;
}

void
comp_multi_image_use_take(struct multi_layer_slot *slot)
{
	uint32_t index = 0;

	for (uint32_t i = 0; i < slot->layer_count; i++) {
		for (uint32_t k = 0; k < ARRAY_SIZE(slot->layers[i].xscs); k++) {
			if (get_image(&slot->layers[i], k, &index)) {
				xrt_swapchain_inc_image_use(slot->layers[i].xscs[k], index);
			}
		}
	}

	slot->images_in_use = true;
}

void
comp_multi_image_use_drop(struct multi_layer_slot *slot)
{
	uint32_t index = 0;

	if (!slot->images_in_use) {
		return;
	}

	for (uint32_t i = 0; i < slot->layer_count; i++) {
		for (uint32_t k = 0; k < ARRAY_SIZE(slot->layers[i].xscs); k++) {
			if (get_image(&slot->layers[i], k, &index)) {
				xrt_swapchain_dec_image_use(slot->layers[i].xscs[k], index);
			}
		}
	}

	slot->images_in_use = false;
}

void
comp_multi_image_reads_add(struct comp_multi_image_reads *cmir, const struct multi_layer_entry *layer)
{
	uint32_t index = 0;

	if (cmir->count + ARRAY_SIZE(layer->xscs) > cmir->capacity) {
		const uint32_t capacity = 2 * cmir->capacity + 2 * ARRAY_SIZE(layer->xscs);
		struct comp_multi_image_read *reads = realloc(cmir->reads, capacity * sizeof(*reads));
		if (reads == NULL) {
			U_LOG_E("Out of memory, an app may draw in an image that is being shown!");
			return;
		}
		cmir->reads = reads;
		cmir->capacity = capacity;
	}

	for (uint32_t k = 0; k < ARRAY_SIZE(layer->xscs); k++) {
		if (!get_image(layer, k, &index)) {
			continue;
		}

		struct comp_multi_image_read *read = &cmir->reads[cmir->count++];
		read->xsc = NULL;
		read->index = index;
		xrt_swapchain_reference(&read->xsc, layer->xscs[k]);
		xrt_swapchain_inc_image_use(read->xsc, index);
	}
}

void
comp_multi_image_reads_done(struct comp_multi_image_reads *cmir)
{
	for (uint32_t i = 0; i < cmir->count; i++) {
		xrt_swapchain_dec_image_use(cmir->reads[i].xsc, cmir->reads[i].index);
		xrt_swapchain_reference(&cmir->reads[i].xsc, NULL);
	}

	cmir->count = 0;
}

void
comp_multi_image_reads_fini(struct comp_multi_image_reads *cmir)
{
	comp_multi_image_reads_done(cmir);
	free(cmir->reads);
	cmir->reads = NULL;
	cmir->capacity = 0;
}
