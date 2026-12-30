// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief TEST ONLY: a small Windows SteamVR (OpenVR) program: loads xrizer, connects, and shows one colour per eye.
 *
 * Left eye red, right eye blue. Built on the Mac without Windows tools: clang, then link_exe.py. Usage under Wine:
 * xrizer_check.exe; the xrizer folder comes from VR_OVERRIDE, as Valve's own loader does it.
 */
#define OPENVR_NO_STL
#include <openvr.h>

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

struct TextureDesc // D3D11_TEXTURE2D_DESC
{
	unsigned width, height, mips, layers, format, samples, quality, usage, bind, cpu, misc;
};
struct Data // D3D11_SUBRESOURCE_DATA
{
	const void *mem;
	unsigned pitch, slice;
};

static unsigned pixels[2][256 * 256];

extern "C" void
start(void)
{
	char path[600];
	unsigned n = GetEnvironmentVariableA("VR_OVERRIDE", path, 500);
	need(n > 0 && n < 500, "VR_OVERRIDE length", n);
	const char *tail = "\\bin\\vrclient_x64.dll";
	for (int i = 0; i < 23; i++) {
		path[n + i] = tail[i];
		if (!tail[i]) {
			break;
		}
	}
	void *xrizer = LoadLibraryA(path);
	need(xrizer != 0, "xrizer loaded; error", xrizer ? 0 : GetLastError());

	auto init = (uint32_t(*)(vr::EVRInitError *, vr::EVRApplicationType, const char *))GetProcAddress(xrizer, "VR_InitInternal2");
	auto get = (void *(*)(const char *, vr::EVRInitError *))GetProcAddress(xrizer, "VR_GetGenericInterface");
	auto shutdown = (void (*)())GetProcAddress(xrizer, "VR_ShutdownInternal");
	need(init && get && shutdown, "entry points found", 1);

	vr::EVRInitError e = vr::VRInitError_None;
	init(&e, vr::VRApplication_Scene, 0);
	need(e == vr::VRInitError_None, "OpenVR started; error", e);
	auto *system = (vr::IVRSystem *)get(vr::IVRSystem_Version, &e);
	need(system != 0, "IVRSystem; error", e);
	auto *compositor = (vr::IVRCompositor *)get(vr::IVRCompositor_Version, &e);
	need(compositor != 0, "IVRCompositor; error", e);
	uint32_t w = 0, h = 0;
	system->GetRecommendedRenderTargetSize(&w, &h);
	need(w > 0 && h > 0, "eye width", w);
	say("eye height", h);

	void *d3d = LoadLibraryA("d3d11.dll");
	auto create = (long (*)(void *, int, void *, unsigned, const void *, unsigned, unsigned, void ***, int *, void ***))
	    GetProcAddress(d3d, "D3D11CreateDevice");
	need(create != 0, "D3D11CreateDevice found", 1);
	void **device = 0, **context = 0;
	int level = 0;
	long r = create(0, 1 /* hardware */, 0, 0, 0, 0, 7, &device, &level, &context);
	need(r >= 0, "D3D11 device", r);

	vr::Texture_t eyes[2];
	for (int eye = 0; eye < 2; eye++) {
		for (int i = 0; i < 256 * 256; i++) {
			pixels[eye][i] = eye == 0 ? 0xff0000ffu : 0xffff0000u; // RGBA bytes: red, blue
		}
		TextureDesc desc = {256, 256, 1, 1, 28 /* R8G8B8A8_UNORM */, 1, 0, 0, 0x28 /* shader, target */, 0, 0};
		Data data = {pixels[eye], 256 * 4, 0};
		void *texture = 0;
		auto make = (long (*)(void *, const TextureDesc *, const Data *, void **))((void **)*device)[5];
		r = make(device, &desc, &data, &texture);
		need(r >= 0, "texture", r);
		eyes[eye] = {texture, vr::TextureType_DirectX, vr::ColorSpace_Gamma};
	}

	int good = 0;
	for (int frame = 0; frame < 1500; frame++) {
		vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount];
		auto we = compositor->WaitGetPoses(poses, vr::k_unMaxTrackedDeviceCount, 0, 0);
		auto le = compositor->Submit(vr::Eye_Left, &eyes[0]);
		auto re = compositor->Submit(vr::Eye_Right, &eyes[1]);
		good += we == 0 && le == 0 && re == 0;
		if (frame == 0 || frame == 300) {
			say("frame", frame);
			say("  wait", we);
			say("  left", le);
			say("  right", re);
			say("  head tracked", poses[0].bPoseIsValid);
		}
	}
	say("good frames of 1500", good);
	shutdown();
	say(good > 1400 ? "PASS" : "FAIL", 0);
	ExitProcess(good > 1400 ? 0 : 1);
}
