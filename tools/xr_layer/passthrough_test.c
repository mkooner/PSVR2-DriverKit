// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// Offline check of XR_APILAYER_psvr2's passthrough on SteamVR, against a fake runtime: ALPHA_BLEND is added only while
// the driver offers it (and the runtime lacks it), the two-call idiom holds, and ALPHA_BLEND frames reach the runtime
// as OPAQUE with the driver told.
#define PSVR2_XR_LINK_NAME "/psvr2-xr-link-test"
#include "xr_layer.c"
#include <assert.h>

static XrEnvironmentBlendMode runtime_modes[4] = {XR_ENVIRONMENT_BLEND_MODE_OPAQUE};
static uint32_t runtime_n = 1;
static XrEnvironmentBlendMode ended_with;
static XRAPI_ATTR XrResult XRAPI_CALL
fake_modes(XrInstance i, XrSystemId s, XrViewConfigurationType v, uint32_t cap, uint32_t *n, XrEnvironmentBlendMode *m)
{
	(void)i; (void)s; (void)v;
	*n = runtime_n;
	if (cap == 0) return XR_SUCCESS;
	if (cap < runtime_n) return XR_ERROR_SIZE_INSUFFICIENT;
	memcpy(m, runtime_modes, runtime_n * sizeof(*m));
	return XR_SUCCESS;
}
static XRAPI_ATTR XrResult XRAPI_CALL
fake_end(XrSession s, const XrFrameEndInfo *ei) { (void)s; ended_with = ei->environmentBlendMode; return XR_SUCCESS; }

static uint32_t
modes(XrEnvironmentBlendMode *out)
{
	uint32_t n = 0;
	assert(layer_blend_modes(XR_NULL_HANDLE, 1, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &n, NULL) == XR_SUCCESS);
	if (n > 1) {
		uint32_t m = 0;
		assert(layer_blend_modes(XR_NULL_HANDLE, 1, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, n - 1, &m, out) ==
		       XR_ERROR_SIZE_INSUFFICIENT && m == n);
	}
	assert(layer_blend_modes(XR_NULL_HANDLE, 1, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, n, &n, out) == XR_SUCCESS);
	return n;
}

static void
end_frame(XrEnvironmentBlendMode mode)
{
	XrCompositionLayerProjection proj = {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
	proj.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
	const XrCompositionLayerBaseHeader *layers[1] = {(const XrCompositionLayerBaseHeader *)&proj};
	XrFrameEndInfo ei = {XR_TYPE_FRAME_END_INFO};
	ei.environmentBlendMode = mode;
	ei.layerCount = 1;
	ei.layers = layers;
	assert(layer_end(XR_NULL_HANDLE, &ei) == XR_SUCCESS);
}

int
main(void)
{
	next_blend_modes = fake_modes;
	next_end = fake_end;
	passthrough = 1;
	shm_unlink(PSVR2_XR_LINK_NAME);
	XrEnvironmentBlendMode m[8];

	// 1. No driver: the runtime's list as is, frames untouched.
	assert(modes(m) == 1 && m[0] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE && !added);
	end_frame(XR_ENVIRONMENT_BLEND_MODE_OPAQUE);
	assert(ended_with == XR_ENVIRONMENT_BLEND_MODE_OPAQUE);

	// 2. The driver's memory, its offer stale: still nothing added.
	const int fd = shm_open(PSVR2_XR_LINK_NAME, O_RDWR | O_CREAT, 0600);
	assert(fd >= 0 && ftruncate(fd, sizeof(struct psvr2_xr_link)) == 0);
	struct psvr2_xr_link *drv = mmap(NULL, sizeof(*drv), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	assert(drv != MAP_FAILED);
	drv->magic = PSVR2_XR_LINK_MAGIC;
	drv->version = PSVR2_XR_LINK_VERSION;
	drv->offer_ns = mono_ns() - 3 * PSVR2_XR_LINK_OFFER_NS;
	assert(modes(m) == 1 && !added);

	// 3. Offered: ALPHA_BLEND after OPAQUE (two-call idiom checked in modes()).
	drv->offer_ns = mono_ns();
	assert(modes(m) == 2 && m[0] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE && m[1] == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND && added);

	// 4. An ALPHA_BLEND frame: OPAQUE to the runtime, the driver told (time, pid, the layer's flags, count).
	end_frame(XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND);
	assert(ended_with == XR_ENVIRONMENT_BLEND_MODE_OPAQUE);
	assert(mono_ns() - drv->wants_ns < PSVR2_XR_LINK_WANTS_NS && drv->pid == getpid() && drv->frames == 1 &&
	       drv->flags == XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT);
	// An OPAQUE frame from the same game: not counted as wanting the room.
	end_frame(XR_ENVIRONMENT_BLEND_MODE_OPAQUE);
	assert(drv->frames == 1);

	// 5. A runtime that lists ALPHA_BLEND itself: its list as is, its ALPHA_BLEND frames go through unchanged.
	added = 0;
	runtime_modes[1] = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
	runtime_n = 2;
	assert(modes(m) == 2 && !added);
	end_frame(XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND);
	assert(ended_with == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND && drv->frames == 1);

	shm_unlink(PSVR2_XR_LINK_NAME);
	printf("PASS: ALPHA_BLEND added only while offered, two-call idiom, frames OPAQUE to the runtime with the driver told, "
	       "runtimes with ALPHA_BLEND untouched\n");
	return 0;
}
