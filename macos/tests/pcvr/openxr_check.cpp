// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief TEST ONLY: a small Windows OpenXR program with Direct3D 11: one colour per eye. Built like xrizer_check.cpp;
 * needs an openxr_loader.dll next to it.
 */
#define XR_NO_PROTOTYPES
#include <openxr/openxr.h>
extern "C" void *memcpy(void *d, const void *s, size_t n) { volatile char *a = (volatile char *)d; for (const char *b = (const char *)s; n--;) *a++ = *b++; return d; }
extern "C" {
__declspec(dllimport) void *LoadLibraryA(const char *);
__declspec(dllimport) void *GetProcAddress(void *, const char *);
__declspec(dllimport) unsigned GetEnvironmentVariableA(const char *, char *, unsigned);
__declspec(dllimport) void *GetStdHandle(unsigned);
__declspec(dllimport) int WriteFile(void *, const void *, unsigned, unsigned *, void *);
__declspec(dllimport) unsigned GetLastError(void);
__declspec(dllimport) void ExitProcess(unsigned);
int _fltused = 0;
void *
memset(void *p, int c, size_t n)
{
	for (volatile char *b = (volatile char *)p; n--; b++) {
		*b = (char)c;
	}
	return p;
}
}

static void
say(const char *what, long long value)
{
	char line[300];
	int n = 0;
	for (; what[n] && n < 250; n++) {
		line[n] = what[n];
	}
	line[n++] = ' ';
	char digits[24];
	int d = 0;
	unsigned long long u = value < 0 ? -(unsigned long long)value : (unsigned long long)value;
	do {
		digits[d++] = (char)('0' + u % 10);
	} while (u /= 10);
	if (value < 0) {
		line[n++] = '-';
	}
	while (d) {
		line[n++] = digits[--d];
	}
	line[n++] = '\n';
	unsigned written;
	WriteFile(GetStdHandle((unsigned)-11), line, (unsigned)n, &written, 0);
}

static void
need(bool ok, const char *what, long long value)
{
	say(what, value);
	if (!ok) {
		say("FAIL", 1);
		ExitProcess(1);
	}
}


struct Binding { XrStructureType type; const void *next; void *device; };
struct Need { XrStructureType type; void *next; unsigned long long luid; int level; };
struct Image { XrStructureType type; void *next; void *texture; };
#define OK2(call) do { if ((r = call) < 0) need(false, #call, r); } while (0)
#define F(n) PFN_##n n = 0; gipa(xr, #n, (PFN_xrVoidFunction *)&n); need(n != 0, #n, 1)
#define OK(call, what) do { r = call; need(r >= 0, what, r); } while (0)
extern "C" void start(void)
{
	void *l = LoadLibraryA("openxr_loader.dll"); need(l != 0, "loader", 1);
	auto gipa = (PFN_xrGetInstanceProcAddr)GetProcAddress(l, "xrGetInstanceProcAddr");
	auto make = (PFN_xrCreateInstance)GetProcAddress(l, "xrCreateInstance"); need(gipa && make, "entry", 1);
	XrInstance xr = 0; XrResult r; const char *ext[] = {"XR_KHR_D3D11_enable"};
	XrInstanceCreateInfo ici = {XR_TYPE_INSTANCE_CREATE_INFO}; ici.applicationInfo = {"openxr-check", 1, "", 0, XR_MAKE_VERSION(1, 0, 0)}; ici.enabledExtensionCount = 1; ici.enabledExtensionNames = ext;
	void *d3d = LoadLibraryA("d3d11.dll");
	auto create = (long (*)(void *, int, void *, unsigned, const void *, unsigned, unsigned, void ***, int *, void ***))GetProcAddress(d3d, "D3D11CreateDevice");
	void **device = 0, **context = 0; int level = 0;
	long hr = create(0, 1, 0, 0, 0, 0, 7, &device, &level, &context); need(hr >= 0, "D3D11 device", hr);
	OK(make(&ici, &xr), "xrCreateInstance");
	F(xrGetSystem); F(xrCreateSession); F(xrBeginSession); F(xrPollEvent); F(xrCreateReferenceSpace); F(xrCreateSwapchain); F(xrEnumerateSwapchainImages);
	F(xrAcquireSwapchainImage); F(xrWaitSwapchainImage); F(xrReleaseSwapchainImage); F(xrWaitFrame); F(xrBeginFrame); F(xrEndFrame); F(xrLocateViews);
	XrResult (*req)(XrInstance, XrSystemId, Need *) = 0; gipa(xr, "xrGetD3D11GraphicsRequirementsKHR", (PFN_xrVoidFunction *)&req); need(req != 0, "requirements", 1);
	XrSystemGetInfo si = {XR_TYPE_SYSTEM_GET_INFO}; si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY; XrSystemId sys = 0; OK(xrGetSystem(xr, &si, &sys), "xrGetSystem");
	Need q = {(XrStructureType)1000027002}; OK(req(xr, sys, &q), "xrGetD3D11GraphicsRequirements");
	Binding b = {(XrStructureType)1000027000, 0, device}; XrSessionCreateInfo sci = {XR_TYPE_SESSION_CREATE_INFO}; sci.next = &b; sci.systemId = sys; XrSession s = 0; OK(xrCreateSession(xr, &sci, &s), "xrCreateSession");
	XrReferenceSpaceCreateInfo rs = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO}; rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; rs.poseInReferenceSpace.orientation.w = 1; XrSpace space = 0; OK(xrCreateReferenceSpace(s, &rs, &space), "space");
	XrSwapchain sc[2]; static Image im[2][8]; unsigned cnt = 0;
	auto view = (long (*)(void *, void *, const void *, void **))((void **)*device)[9]; auto clear = (void (*)(void *, void *, const float *))((void **)*context)[50];
	for (int e = 0; e < 2; e++) {
		XrSwapchainCreateInfo c = {XR_TYPE_SWAPCHAIN_CREATE_INFO}; c.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT; c.format = 29; c.sampleCount = c.faceCount = c.arraySize = c.mipCount = 1; c.width = c.height = 1024;
		OK(xrCreateSwapchain(s, &c, &sc[e]), "swapchain"); for (int i = 0; i < 8; i++) im[e][i].type = (XrStructureType)1000027001;
		OK(xrEnumerateSwapchainImages(sc[e], 8, &cnt, (XrSwapchainImageBaseHeader *)im[e]), "images");
	}
	bool on = false; int shown = 0;
	for (int f = 0; f < 200000 && shown < 900; f++) {
		static XrEventDataBuffer ev; ev.type = XR_TYPE_EVENT_DATA_BUFFER; ev.next = 0;
		if (xrPollEvent(xr, &ev) == XR_SUCCESS && ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) { int st = ((XrEventDataSessionStateChanged *)&ev)->state; say("state", st); if (st == XR_SESSION_STATE_READY) { XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO}; bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; OK(xrBeginSession(s, &bi), "begin"); on = true; } }
		if (!on) continue;
		XrFrameWaitInfo wi = {XR_TYPE_FRAME_WAIT_INFO}; XrFrameState fs = {XR_TYPE_FRAME_STATE}; XrFrameBeginInfo fb = {XR_TYPE_FRAME_BEGIN_INFO};
		if (xrWaitFrame(s, &wi, &fs) < 0 || xrBeginFrame(s, &fb) < 0) need(false, "frame", f);
		XrView v[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}}; XrViewState vs = {XR_TYPE_VIEW_STATE}; XrViewLocateInfo vl = {XR_TYPE_VIEW_LOCATE_INFO}; vl.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO; vl.displayTime = fs.predictedDisplayTime; vl.space = space; unsigned vn = 0; xrLocateViews(s, &vl, &vs, 2, &vn, v);
		XrCompositionLayerProjectionView pv[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}, {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
		for (int e = 0; e < 2; e++) {
			unsigned i = 0; XrSwapchainImageAcquireInfo a = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO}; XrSwapchainImageWaitInfo w = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO}; w.timeout = 1000000000; XrSwapchainImageReleaseInfo rl = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
			OK2(xrAcquireSwapchainImage(sc[e], &a, &i)); OK2(xrWaitSwapchainImage(sc[e], &w));
			void *rt = 0; struct { unsigned format, dim, mip, pad; } d = {29, 4, 0, 0}; hr = view(device, im[e][i].texture, &d, &rt); if (hr < 0) need(false, "target", hr);
			float red[4] = {1, 0, 0, 1}, blue[4] = {0, 0, 1, 1}; clear(context, rt, e ? blue : red); ((unsigned (*)(void *))(*(void ***)rt)[2])(rt);
			OK2(xrReleaseSwapchainImage(sc[e], &rl));
			pv[e].pose = v[e].pose; pv[e].fov = v[e].fov; pv[e].subImage.swapchain = sc[e]; pv[e].subImage.imageRect.extent.width = pv[e].subImage.imageRect.extent.height = 1024;
		}
		XrCompositionLayerProjection p = {XR_TYPE_COMPOSITION_LAYER_PROJECTION}; p.space = space; p.viewCount = 2; p.views = pv; const XrCompositionLayerBaseHeader *ls[] = {(XrCompositionLayerBaseHeader *)&p};
		XrFrameEndInfo fe = {XR_TYPE_FRAME_END_INFO}; fe.displayTime = fs.predictedDisplayTime; fe.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE; fe.layerCount = fs.shouldRender ? 1 : 0; fe.layers = ls; OK2(xrEndFrame(s, &fe));
		shown += fs.shouldRender != 0; if (shown == 1 || shown == 600) say("shown", shown);
	}
	say(shown >= 900 ? "PASS" : "FAIL", shown); ExitProcess(shown >= 900 ? 0 : 1);
}
