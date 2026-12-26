// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * An OpenXR API layer between an unchanged app and the runtime that writes down the views the app gets (view_log.h).
 * run_tests.py makes its manifest and turns it on for one process (XR_API_LAYER_PATH, XR_ENABLE_API_LAYERS).
 */
#include "view_log.h"

#include <openxr/openxr_loader_negotiation.h>
#include <string.h>

#define NAME "XR_APILAYER_PSVR2_TEST_view_log"

static PFN_xrGetInstanceProcAddr next_get;
static PFN_xrLocateViews next_locate_views;

static XRAPI_ATTR XrResult XRAPI_CALL
locate_views(XrSession session, const XrViewLocateInfo *info, XrViewState *state, uint32_t cap, uint32_t *count, XrView *views)
{
	const XrResult res = next_locate_views(session, info, state, cap, count, views);
	if (XR_SUCCEEDED(res) && cap > 0) {
		view_log(info, state, *count, views);
	}
	return res;
}

static XRAPI_ATTR XrResult XRAPI_CALL
get_instance_proc_addr(XrInstance instance, const char *name, PFN_xrVoidFunction *out)
{
	const XrResult res = next_get(instance, name, out);
	if (XR_SUCCEEDED(res) && strcmp(name, "xrLocateViews") == 0) {
		next_locate_views = (PFN_xrLocateViews)*out;
		*out = (PFN_xrVoidFunction)locate_views;
	}
	return res;
}

static XRAPI_ATTR XrResult XRAPI_CALL
create_api_layer_instance(const XrInstanceCreateInfo *info, const XrApiLayerCreateInfo *layer, XrInstance *instance)
{
	next_get = layer->nextInfo->nextGetInstanceProcAddr;
	XrApiLayerCreateInfo next = *layer;
	next.nextInfo = layer->nextInfo->next;
	return layer->nextInfo->nextCreateApiLayerInstance(info, &next, instance);
}

__attribute__((visibility("default"))) XRAPI_ATTR XrResult XRAPI_CALL
xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo *loader, const char *name, XrNegotiateApiLayerRequest *request)
{
	(void)loader;
	(void)name;
	request->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
	request->layerApiVersion = XR_CURRENT_API_VERSION;
	request->getInstanceProcAddr = get_instance_proc_addr;
	request->createApiLayerInstance = create_api_layer_instance;
	return XR_SUCCESS;
}
