// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*
 * XR_APILAYER_psvr2: our one OpenXR layer, with each option hooking in only while it's on (nothing else is touched;
 * with all off, every call goes straight to the runtime). Installed by build-driver.sh as an implicit layer
 * (~/.local/share/openxr/1/api_layers/implicit.d/XR_APILAYER_psvr2.json), so it's in every OpenXR app.
 * DISABLE_XR_APILAYER_PSVR2=1 leaves it out.
 *
 * Passthrough on SteamVR (on by itself, PSVR2_XR_PASSTHROUGH=0 for off): SteamVR's OpenXR runtime offers games only
 * OPAQUE, so a mixed reality game draws its scene with nothing behind it. While our SteamVR driver says it can put the
 * cameras behind a game (direct mode with the cameras, psvr2_xr_link.h), ALPHA_BLEND is added to the blend modes the
 * game is offered. Frames the game submits with ALPHA_BLEND go to SteamVR as OPAQUE (which it takes), and the driver
 * is told, so it blends the game's picture over the cameras by the picture's alpha. Other runtimes (Monado offers
 * ALPHA_BLEND itself) and runtimes that list ALPHA_BLEND are left alone.
 *
 * Frame timing log (only with XR_FRAME_LOG=/path/out.csv; run-with-frame-log.sh): records the app's frame timing as
 * the runtime gives it, per frame, without changing anything: every xrWaitFrame (predicted display time and period,
 * shouldRender), xrLocateViews (the display time asked for) and xrEndFrame (the display time submitted, layer count),
 * each with CLOCK_MONOTONIC at the call. For every projection layer submitted, a V row has the view poses the app says
 * it rendered with (to compare with the pose the runtime labels the frame with, e.g. SteamVR's SubmitLayer mHmdPose
 * in the plugin's direct mode log). On a steady 90 Hz the predicted display times are one refresh apart and the period
 * is one refresh; steps of 0 or 2 refreshes are frames the runtime slotted one refresh off. analysis/xr_frame_log.py
 * reads it (and lines it up with tools/vrframetiming). The rows are what the app submitted; a "# passthrough" line
 * says from when its ALPHA_BLEND frames were handed to the runtime as OPAQUE.
 */
#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "psvr2_xr_link.h"

static PFN_xrGetInstanceProcAddr next_gipa;
static PFN_xrWaitFrame next_wait;
static PFN_xrBeginFrame next_begin;
static PFN_xrEndFrame next_end;
static PFN_xrLocateViews next_locate;
static PFN_xrEnumerateEnvironmentBlendModes next_blend_modes;
//! The frame timing log is on (XR_FRAME_LOG).
static int logging;
//! The runtime is SteamVR's and passthrough isn't switched off: ALPHA_BLEND may be added.
static int passthrough;
//! ALPHA_BLEND was added for this app: its ALPHA_BLEND frames go to the runtime as OPAQUE.
static int added;
static int told;
static volatile struct psvr2_xr_link *link_mem;
static FILE *log_file;
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long long rows;

static long long
mono_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long long)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void
close_log(void)
{
	pthread_mutex_lock(&log_lock);
	if (log_file != NULL) {
		fclose(log_file);
		log_file = NULL;
	}
	pthread_mutex_unlock(&log_lock);
}

static void
row(char kind, long long t_call, long long t_ret, long long xr_a, long long xr_b, int n)
{
	pthread_mutex_lock(&log_lock);
	if (log_file != NULL) {
		fprintf(log_file, "%c,%lld,%lld,%lld,%lld,%d\n", kind, t_call, t_ret, xr_a, xr_b, n);
		if (++rows % 2000 == 0) {
			fflush(log_file);
		}
	}
	pthread_mutex_unlock(&log_lock);
}

/*
 *
 * Passthrough on SteamVR.
 *
 */

//! The driver's shared memory, if it made it (NULL: not there, or not ours).
static volatile struct psvr2_xr_link *
link_get(void)
{
	if (link_mem != NULL) {
		return link_mem;
	}
	const int fd = shm_open(PSVR2_XR_LINK_NAME, O_RDWR, 0);
	if (fd < 0) {
		return NULL;
	}
	struct stat st;
	void *m = MAP_FAILED;
	if (fstat(fd, &st) == 0 && st.st_size >= (off_t)sizeof(struct psvr2_xr_link)) {
		m = mmap(NULL, sizeof(struct psvr2_xr_link), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	}
	close(fd);
	if (m == MAP_FAILED) {
		return NULL;
	}
	volatile struct psvr2_xr_link *l = m;
	if (l->magic != PSVR2_XR_LINK_MAGIC || l->version != PSVR2_XR_LINK_VERSION) {
		munmap(m, sizeof(struct psvr2_xr_link));
		return NULL;
	}
	link_mem = l;
	return l;
}

//! Our driver can put the cameras behind a game now.
static int
link_offered(void)
{
	volatile struct psvr2_xr_link *l = link_get();
	return l != NULL && mono_ns() - __atomic_load_n(&l->offer_ns, __ATOMIC_ACQUIRE) < PSVR2_XR_LINK_OFFER_NS;
}

/*!
 * The runtime's blend modes, with ALPHA_BLEND after them while our driver offers it (and the runtime doesn't list it):
 * games that pick the first mode stay OPAQUE, mixed reality games find ALPHA_BLEND.
 */
static XRAPI_ATTR XrResult XRAPI_CALL
layer_blend_modes(XrInstance inst,
                  XrSystemId sys,
                  XrViewConfigurationType view,
                  uint32_t cap,
                  uint32_t *count,
                  XrEnvironmentBlendMode *modes)
{
	XrEnvironmentBlendMode own[16];
	uint32_t n = 0;
	XrResult r = next_blend_modes(inst, sys, view, 0, &n, NULL);
	if (XR_FAILED(r) || n > 15) {
		return next_blend_modes(inst, sys, view, cap, count, modes);
	}
	r = next_blend_modes(inst, sys, view, n, &n, own);
	if (XR_FAILED(r)) {
		return r;
	}
	int has_alpha = 0;
	for (uint32_t i = 0; i < n; i++) {
		has_alpha |= own[i] == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
	}
	if (!has_alpha && view == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO && link_offered()) {
		own[n++] = XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND;
		if (!added) {
			added = 1;
			fprintf(stderr, "XR_APILAYER_psvr2: the runtime offers no ALPHA_BLEND; added (the PS VR2 driver puts the "
			                "cameras behind the game)\n");
		}
	}
	if (count == NULL) {
		return XR_ERROR_VALIDATION_FAILURE;
	}
	*count = n;
	if (cap == 0) {
		return XR_SUCCESS;
	}
	if (cap < n || modes == NULL) {
		return XR_ERROR_SIZE_INSUFFICIENT;
	}
	memcpy(modes, own, n * sizeof(own[0]));
	return XR_SUCCESS;
}

//! A frame with the ALPHA_BLEND we added: the driver is told (and @p ei's mode is to be OPAQUE for the runtime).
static void
link_wants(const XrFrameEndInfo *ei)
{
	uint32_t flags = 0;
	for (uint32_t i = 0; i < ei->layerCount; i++) {
		if (ei->layers[i] != NULL && ei->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
			flags = (uint32_t)((const XrCompositionLayerProjection *)ei->layers[i])->layerFlags;
			break;
		}
	}
	volatile struct psvr2_xr_link *l = link_get();
	if (l != NULL) {
		__atomic_store_n(&l->pid, (int32_t)getpid(), __ATOMIC_RELAXED);
		__atomic_store_n(&l->flags, flags, __ATOMIC_RELAXED);
		__atomic_add_fetch(&l->frames, 1, __ATOMIC_RELAXED);
		__atomic_store_n(&l->wants_ns, mono_ns(), __ATOMIC_RELEASE);
	}
	if (!told) {
		told = 1;
		fprintf(stderr, "XR_APILAYER_psvr2: the game's ALPHA_BLEND frames go to the runtime as OPAQUE, the driver "
		                "blends them over the cameras (layer flags 0x%x)\n",
		        flags);
		pthread_mutex_lock(&log_lock);
		if (log_file != NULL) {
			fprintf(log_file, "# passthrough: from %lld ns ALPHA_BLEND frames go to the runtime as OPAQUE\n", mono_ns());
		}
		pthread_mutex_unlock(&log_lock);
	}
}


/*
 *
 * Frame timing log.
 *
 */

static XRAPI_ATTR XrResult XRAPI_CALL
layer_wait(XrSession s, const XrFrameWaitInfo *wi, XrFrameState *st)
{
	long long a = mono_ns();
	XrResult r = next_wait(s, wi, st);
	long long b = mono_ns();
	if (XR_SUCCEEDED(r) && st != NULL) {
		row('W', a, b, (long long)st->predictedDisplayTime, (long long)st->predictedDisplayPeriod, (int)st->shouldRender);
	}
	return r;
}

static XRAPI_ATTR XrResult XRAPI_CALL
layer_begin(XrSession s, const XrFrameBeginInfo *bi)
{
	long long a = mono_ns();
	XrResult r = next_begin(s, bi);
	row('B', a, mono_ns(), 0, 0, (int)r);
	return r;
}

//! V,call_mono_ns,displayTime,layer,space,swapchain,imageRect x/y/w/h,view0 px,py,pz,qx,qy,qz,qw,view1 ...
static void
log_projection_layers(long long t_call, const XrFrameEndInfo *ei)
{
	pthread_mutex_lock(&log_lock);
	for (uint32_t i = 0; log_file != NULL && i < ei->layerCount; i++) {
		const XrCompositionLayerBaseHeader *h = ei->layers[i];
		if (h == NULL || h->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
			continue;
		}
		const XrCompositionLayerProjection *p = (const XrCompositionLayerProjection *)h;
		fprintf(log_file, "V,%lld,%lld,%u,%llu,%llu", t_call, (long long)ei->displayTime, i,
		        (unsigned long long)(uintptr_t)p->space, p->viewCount > 0
		                                                     ? (unsigned long long)(uintptr_t)p->views[0].subImage.swapchain
		                                                     : 0ULL);
		if (p->viewCount > 0) {
			const XrRect2Di *r = &p->views[0].subImage.imageRect;
			fprintf(log_file, ",%d,%d,%d,%d", r->offset.x, r->offset.y, r->extent.width, r->extent.height);
		}
		for (uint32_t v = 0; v < p->viewCount && v < 2; v++) {
			const XrPosef *q = &p->views[v].pose;
			fprintf(log_file, ",%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f", q->position.x, q->position.y, q->position.z,
			        q->orientation.x, q->orientation.y, q->orientation.z, q->orientation.w);
		}
		fputc('\n', log_file);
	}
	pthread_mutex_unlock(&log_lock);
}

static XRAPI_ATTR XrResult XRAPI_CALL
layer_end(XrSession s, const XrFrameEndInfo *ei)
{
	long long a = mono_ns();
	if (ei != NULL && logging) {
		log_projection_layers(a, ei);
	}
	XrFrameEndInfo opaque;
	if (ei != NULL && added && ei->environmentBlendMode == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND) {
		link_wants(ei);
		opaque = *ei;
		opaque.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		ei = &opaque;
	}
	XrResult r = next_end(s, ei);
	row('E', a, mono_ns(), ei != NULL ? (long long)ei->displayTime : 0, (long long)r, ei != NULL ? (int)ei->layerCount : 0);
	return r;
}

static XRAPI_ATTR XrResult XRAPI_CALL
layer_locate(XrSession s, const XrViewLocateInfo *li, XrViewState *vs, uint32_t cap, uint32_t *count, XrView *views)
{
	long long a = mono_ns();
	XrResult r = next_locate(s, li, vs, cap, count, views);
	if (cap > 0 && li != NULL) {
		row('L', a, mono_ns(), (long long)li->displayTime, vs != NULL ? (long long)vs->viewStateFlags : 0, (int)cap);
	}
	return r;
}

static XRAPI_ATTR XrResult XRAPI_CALL
layer_gipa(XrInstance inst, const char *name, PFN_xrVoidFunction *fn)
{
	if (fn == NULL || name == NULL) {
		return XR_ERROR_VALIDATION_FAILURE;
	}
	if (strcmp(name, "xrGetInstanceProcAddr") == 0) { *fn = (PFN_xrVoidFunction)layer_gipa; return XR_SUCCESS; }
	if (logging) {
		if (strcmp(name, "xrWaitFrame") == 0) { *fn = (PFN_xrVoidFunction)layer_wait; return XR_SUCCESS; }
		if (strcmp(name, "xrBeginFrame") == 0) { *fn = (PFN_xrVoidFunction)layer_begin; return XR_SUCCESS; }
		if (strcmp(name, "xrLocateViews") == 0) { *fn = (PFN_xrVoidFunction)layer_locate; return XR_SUCCESS; }
	}
	if ((logging || passthrough) && strcmp(name, "xrEndFrame") == 0) { *fn = (PFN_xrVoidFunction)layer_end; return XR_SUCCESS; }
	if (passthrough && strcmp(name, "xrEnumerateEnvironmentBlendModes") == 0) {
		*fn = (PFN_xrVoidFunction)layer_blend_modes;
		return XR_SUCCESS;
	}
	if (next_gipa == NULL) {
		return XR_ERROR_HANDLE_INVALID;
	}
	return next_gipa(inst, name, fn);
}

static XRAPI_ATTR XrResult XRAPI_CALL
layer_create_instance(const XrInstanceCreateInfo *info, const XrApiLayerCreateInfo *layer_info, XrInstance *instance)
{
	if (layer_info == NULL || layer_info->nextInfo == NULL) {
		return XR_ERROR_INITIALIZATION_FAILED;
	}
	next_gipa = layer_info->nextInfo->nextGetInstanceProcAddr;
	XrApiLayerCreateInfo next = *layer_info;
	next.nextInfo = layer_info->nextInfo->next;
	XrResult r = layer_info->nextInfo->nextCreateApiLayerInstance(info, &next, instance);
	if (XR_FAILED(r)) {
		return r;
	}
	next_gipa(*instance, "xrWaitFrame", (PFN_xrVoidFunction *)&next_wait);
	next_gipa(*instance, "xrBeginFrame", (PFN_xrVoidFunction *)&next_begin);
	next_gipa(*instance, "xrEndFrame", (PFN_xrVoidFunction *)&next_end);
	next_gipa(*instance, "xrLocateViews", (PFN_xrVoidFunction *)&next_locate);
	next_gipa(*instance, "xrEnumerateEnvironmentBlendModes", (PFN_xrVoidFunction *)&next_blend_modes);

	// Passthrough: on SteamVR's runtime only.
	PFN_xrGetInstanceProperties props_fn = NULL;
	next_gipa(*instance, "xrGetInstanceProperties", (PFN_xrVoidFunction *)&props_fn);
	XrInstanceProperties props = {XR_TYPE_INSTANCE_PROPERTIES};
	const char *off = getenv("PSVR2_XR_PASSTHROUGH");
	passthrough = props_fn != NULL && XR_SUCCEEDED(props_fn(*instance, &props)) &&
	              strstr(props.runtimeName, "SteamVR") != NULL && next_blend_modes != NULL && next_end != NULL &&
	              !(off != NULL && strcmp(off, "0") == 0);

	// The frame timing log: only when asked for.
	const char *path = getenv("XR_FRAME_LOG");
	logging = path != NULL && path[0] != '\0';
	if (!logging) {
		return r;
	}
	pthread_mutex_lock(&log_lock);
	if (log_file == NULL) {
		log_file = fopen(path, "w");
		if (log_file != NULL) {
			setvbuf(log_file, NULL, _IOFBF, 1 << 20);
			fprintf(log_file, "# XR_APILAYER_psvr2 frame timing log; runtime instance created at mono %lld ns\n", mono_ns());
			fprintf(log_file, "kind,call_mono_ns,return_mono_ns,xr_a,xr_b,n\n");
			fprintf(log_file, "# W: xr_a predictedDisplayTime, xr_b predictedDisplayPeriod, n shouldRender\n");
			fprintf(log_file, "# L: xr_a displayTime asked, xr_b viewStateFlags; E: xr_a displayTime submitted, xr_b result, n layers\n");
			fprintf(log_file, "# V: projection layer at xrEndFrame: call_mono_ns, displayTime, layer, space, swapchain, imageRect x,y,w,h, view0 p,q, view1 p,q\n");
			atexit(close_log);
		}
	}
	pthread_mutex_unlock(&log_lock);
	return r;
}

XRAPI_ATTR XrResult XRAPI_CALL
xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo *li, const char *layer_name, XrNegotiateApiLayerRequest *req)
{
	if (li == NULL || req == NULL || li->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
	    req->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST) {
		return XR_ERROR_INITIALIZATION_FAILED;
	}
	req->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
	req->layerApiVersion = XR_CURRENT_API_VERSION;
	req->getInstanceProcAddr = layer_gipa;
	req->createApiLayerInstance = layer_create_instance;
	return XR_SUCCESS;
}
