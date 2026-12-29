// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-xr-models: the Sense controllers and the tracked hands as 3D models over WayVR, on monado-service.
 *
 * An OpenXR overlay of its own, started by monado-service (PSVR2_CONTROLLER_MODELS=1), connected while WayVR runs and idle
 * while an app does. monado-service shows its layers only with WayVR and no app or room (comp_multi_models_shown). It talks
 * to the runtime next to it, without a loader: no other runtime and no API layers come into it.
 *
 * On Windows, which has no WayVR, it's connected while monado-service runs, and shown over the sky.
 *
 *   psvr2-xr-models                    until monado-service ends
 *   psvr2-xr-models --snapshot F.ppm   no headset: both controllers, both eyes
 */

#include "hv_config.hpp"
#include "hv_gpu.hpp"
#include "hv_model_file.hpp"
#include "hv_place.hpp"
#include "hv_rest.hpp"
#include "hv_track.hpp"
#include "xr_side.hpp"

#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>
#include <openxr/XR_MNDX_psvr2_interaction.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#ifdef _WIN32
#include "os/os_path_windows.hpp"
#include "util/u_file.h"

#include <timeapi.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h> // WP-29: _NSGetExecutablePath, macOS has no /proc
#include <poll.h>
#endif
#include <dlfcn.h>
#include <limits.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>

using namespace hv;

namespace {

std::atomic<bool> g_stop{false};
#ifdef _WIN32
constexpr const char *kShown = "no app runs: shown over the sky";
#elif defined(__APPLE__)
constexpr const char *kShown = "no app runs: shown over the sky";
#else
constexpr const char *kShown = "no app runs: shown over WayVR";
#endif

#define LOG(...) (std::fprintf(stderr, "xr models: " __VA_ARGS__), std::fputc('\n', stderr))

std::string
env(const char *name)
{
	const char *v = std::getenv(name);
	return v != nullptr ? v : "";
}

#ifdef _WIN32
using xrt::auxiliary::os::path_from_utf8;

std::string
utf8(const wchar_t *w)
{
	char s[MAX_PATH * 3] = {};
	WideCharToMultiByte(CP_UTF8, 0, w, -1, s, sizeof(s), nullptr, nullptr);
	return s;
}

std::string
exeDir()
{
	wchar_t p[MAX_PATH] = {};
	const DWORD n = GetModuleFileNameW(nullptr, p, MAX_PATH);
	const std::string s = n > 0 && n < MAX_PATH ? path_from_utf8(utf8(p)) : "";
	const size_t cut = s.find_last_of("/\\");
	return cut == std::string::npos ? "." : s.substr(0, cut);
}

//! Where Steam says it is, empty: nowhere.
std::string
steamRoot()
{
	wchar_t p[MAX_PATH] = {};
	DWORD size = sizeof(p);
	const LSTATUS r = RegGetValueW(HKEY_CURRENT_USER, L"SOFTWARE\\Valve\\Steam", L"SteamPath", RRF_RT_REG_SZ, nullptr, p, &size);
	return r == ERROR_SUCCESS ? path_from_utf8(utf8(p)) : "";
}

//! There's no WayVR to wait for: whether monado-service takes programs yet. Its pipe is looked at, not opened.
bool
serviceRuns()
{
	char name[MAX_PATH + 16] = "\\\\.\\pipe\\";
	const size_t n = std::strlen(name);
	if (u_file_get_path_in_runtime_dir(XR_MODELS_SERVICE, name + n, sizeof(name) - n) <= 0) {
		return false;
	}
	// The folder's name ends in '\' and '/' follows: CreateFile takes them as one, WaitNamedPipe doesn't and finds nothing.
	char full[sizeof(name)] = {};
	const DWORD got = GetFullPathNameA(name, sizeof(full), full, nullptr);
	if (got == 0 || got >= sizeof(full)) {
		return false;
	}
	return WaitNamedPipeA(full, 1) || GetLastError() == ERROR_SEM_TIMEOUT; // that: it's there, and busy
}

//! monado-service holds the other end of our stdin: it closes when we're to end, and when the service is gone.
void
endWithStdin()
{
	const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
	if (in == nullptr || in == INVALID_HANDLE_VALUE || GetFileType(in) != FILE_TYPE_PIPE) {
		return; // started by hand: Ctrl+C
	}
	// Looked at, not read: a read that waits holds up every library that looks at stdin as it's loaded.
	std::thread([in] {
		while (PeekNamedPipe(in, nullptr, 0, nullptr, nullptr, nullptr)) {
			Sleep(100);
		}
		g_stop = true;
	}).detach();
}
#elif defined(__APPLE__)
std::string
exeDir()
{
	// WP-29: macOS has no /proc; the kernel names the executable through dyld.
	char p[PATH_MAX];
	uint32_t size = sizeof(p);
	const std::string s = _NSGetExecutablePath(p, &size) == 0 ? std::string(p) : std::string();
	const size_t cut = s.find_last_of('/');
	return cut == std::string::npos ? "." : s.substr(0, cut);
}

/*!
 * There's no WayVR to wait for. monado-service starts us before it takes programs; connecting then waits until it does
 * (ipc_macos_wake_and_connect), so there's nothing to look at here.
 */
bool
serviceRuns()
{
	return true;
}

//! monado-service holds the other end of our stdin: it closes when we're to end, and when the service is gone.
void
endWithStdin()
{
	struct stat st = {};
	if (fstat(STDIN_FILENO, &st) != 0 || !S_ISFIFO(st.st_mode)) {
		return; // started by hand: Ctrl+C
	}
	std::thread([] {
		while (true) {
			// Looked at, not read. Nothing is ever written to it; macOS only says that it closed when asked for data too.
			pollfd p = {STDIN_FILENO, POLLIN, 0};
			if (poll(&p, 1, 1000) > 0) {
				break;
			}
		}
		g_stop = true;
		// Connecting may be waiting for the service that has just gone (15 s); it ends us by force after 2 s.
		std::this_thread::sleep_for(std::chrono::seconds(1));
		_exit(0);
	}).detach();
}
#else
std::string
exeDir()
{
	char p[PATH_MAX];
	const ssize_t n = readlink("/proc/self/exe", p, sizeof(p) - 1);
	const std::string s(p, n > 0 ? (size_t)n : 0);
	return s.substr(0, s.find_last_of('/'));
}

//! WayVR's own note of its process.
bool
wayvrRuns()
{
	const std::string dir = env("XDG_RUNTIME_DIR");
	const std::string text = fileText((dir.empty() ? "/tmp" : dir) + "/wayvr.pid");
	const long pid = std::strtol(text.c_str(), nullptr, 10);
	return pid > 0 && kill((pid_t)pid, 0) == 0;
}
#endif

void
nap(int ms)
{
	for (; ms > 0 && !g_stop; ms -= 50) {
		std::this_thread::sleep_for(std::chrono::milliseconds(std::min(ms, 50)));
	}
}

struct Picture
{
	std::vector<uint8_t> rgba;
	uint32_t w = 1, h = 1;
};

//! Grey if there's none.
Picture
readPicture(const std::string &path)
{
	Picture p;
	const std::string file = fileText(path);
	int w = 0, h = 0, n = 0;
	stbi_uc *px = file.empty() ? nullptr
	                           : stbi_load_from_memory((const stbi_uc *)file.data(), (int)file.size(), &w, &h, &n, 4);
	if (px == nullptr) {
		p.rgba = {150, 150, 155, 255};
		return p;
	}
	p.w = (uint32_t)w, p.h = (uint32_t)h;
	p.rgba.assign(px, px + (size_t)w * h * 4);
	stbi_image_free(px);
	return p;
}

struct Controller
{
	ModelMesh mesh;
	Picture picture;
	bool found = false;
};

//! Both controllers' models, Sony's, else SteamVR's Touch ones, else none.
void
findControllers(Controller out[2])
{
	std::vector<std::string> roots;
#ifdef _WIN32
	const std::string ours = exeDir() + "/../steamvr-monado-psvr2/resources";
	roots.push_back(steamRoot());
#elif defined(__APPLE__)
	// WP-29: the Sense models this tree ships, beside us (macos/service.sh) or in the tree; PSVR2_MODELS_DIR overrides.
	std::string ours = env("PSVR2_MODELS_DIR");
	if (ours.empty()) {
		ours = exeDir() + "/resources";
		ours = access(ours.c_str(), R_OK) == 0 ? ours : std::string(XR_MODELS_RESOURCES);
	}
#else
	const std::string ours = exeDir() + "/../../../../steamvr-monado-psvr2/resources";
	if (!env("STEAM_ROOT").empty()) {
		roots.push_back(env("STEAM_ROOT"));
	}
	roots.push_back(env("HOME") + "/.local/share/Steam");
	roots.push_back(env("HOME") + "/.steam/steam");
#endif
	std::vector<std::string> libraries = roots;
	for (const std::string &r : roots) {
		for (const std::string &l : steamLibraries(fileText(r + "/steamapps/libraryfolders.vdf"))) {
#ifdef _WIN32
			libraries.push_back(path_from_utf8(l));
#else
			libraries.push_back(l);
#endif
		}
	}
	for (int h = 0; h < 2; h++) {
		const char *side = h == 0 ? "left" : "right";
		for (const std::string &dir : modelFolders(h == 0, ours, libraries)) {
			if (loadModel(dir, out[h].mesh)) {
				out[h].found = true;
				out[h].picture = readPicture(out[h].mesh.texture);
				LOG("%s controller: %s (%zu triangles)", side, dir.c_str(), out[h].mesh.indices.size() / 3);
				break;
			}
		}
		if (!out[h].found) {
			LOG("%s controller: no model, neither the PlayStation VR2 App nor SteamVR is installed", side);
		}
	}
}

bool
giveModels(Gpu &gpu, const Controller c[2])
{
	for (int h = 0; h < 2; h++) {
		if (c[h].found &&
		    !gpu.setModel(h, c[h].mesh, c[h].picture.rgba.data(), c[h].picture.w, c[h].picture.h)) {
			return false;
		}
	}
	return true;
}

//! The square around the points and both eyes' views through it.
bool
viewOf(const V *points, int count, float margin, const V eye[2], V up, Square &sq, float clip[2][16])
{
	if (!place(points, count, eye, up, margin, sq)) {
		return false;
	}
	for (int e = 0; e < 2; e++) {
		throughSquare(sq, eye[e], 0.03f, len(eye[e] - sq.centre) + 1.0f, clip[e]);
	}
	return true;
}

bool
viewHand(const Pose &p, const V eye[2], V up, Square &sq, float clip[2][16])
{
	V pts[kJoints + 1];
	std::copy(p.p, p.p + kJoints, pts);
	pts[kJoints] = p.p[1] + unit(p.p[1] - p.p[12]) * 0.09f * (palmSize(p) / palmSize(restPose(false)));
	return viewOf(pts, kJoints + 1, 0.032f, eye, up, sq, clip);
}

bool
viewController(const ModelMesh &m, const M3 &root, V pos, const V eye[2], V up, Square &sq, float clip[2][16])
{
	V pts[8];
	for (int i = 0; i < 8; i++) {
		pts[i] = pos + root * V{i & 1 ? m.hi.x : m.lo.x, i & 2 ? m.hi.y : m.lo.y, i & 4 ? m.hi.z : m.lo.z};
	}
	return viewOf(pts, 8, 0.004f, eye, up, sq, clip);
}

int
snapshot(const char *path)
{
	Controller controllers[2];
	findControllers(controllers);
	const int px = 768;
	Gpu gpu;
	if (!gpu.init({}) || !giveModels(gpu, controllers) || !gpu.setQuality(px, 4)) {
		LOG("%s", gpu.error.c_str());
		return 1;
	}
	// Held in front, the tips ahead and a little up, as a grip pose says it.
	const V eye[2] = {{-0.032f, 1.6f, 0}, {0.032f, 1.6f, 0}};
	std::vector<uint8_t> out((size_t)px * 2 * px * 4 * 3), rgba;
	for (int row = 0; row < 4; row++) {
		const int h = row % 2;
		if (!controllers[h].found) {
			continue;
		}
		M3 root;
		V pos;
		rootOfGrip(h == 0, turn({0, 1, 0}, row < 2 ? 0 : 2.4f) * turn({1, 0, 0}, 0.2f), {h == 0 ? -0.12f : 0.12f, 1.35f, -0.4f},
		           root, pos);
		Square sq;
		float clip[2][16];
		Gpu::Image image;
		if (!viewController(controllers[h].mesh, root, pos, eye, {0, 1, 0}, sq, clip) ||
		    !gpu.drawModel(h, root, pos, clip, eye, {0, 1, 0}, 1, image) || !gpu.read(h, rgba)) {
			LOG("not drawn: %s", gpu.error.c_str());
			return 1;
		}
		for (int i = 0; i < px * 2 * px; i++) {
			for (int k = 0; k < 3; k++) {
				out[((size_t)row * px * 2 * px + i) * 3 + k] =
				    (uint8_t)std::min(255, rgba[(size_t)i * 4 + k] + 110 * (255 - rgba[(size_t)i * 4 + 3]) / 255);
			}
		}
	}
	if (FILE *f = std::fopen(path, "wb")) {
		std::fprintf(f, "P6\n%d %d\n255\n", px * 2, px * 4);
		std::fwrite(out.data(), 1, out.size(), f);
		std::fclose(f);
	}
	// The cost: both controllers, as each refresh would.
	double ms = 0;
	constexpr int kRounds = 90;
	for (int i = 0; i < kRounds * 2 && controllers[0].found && controllers[1].found; i++) {
		M3 root;
		V pos;
		Square sq;
		float clip[2][16];
		Gpu::Image image;
		rootOfGrip(i % 2 == 0, turn({1, 0, 0}, 0.2f), {i % 2 == 0 ? -0.12f : 0.12f, 1.35f, -0.4f}, root, pos);
		if (!viewController(controllers[i % 2].mesh, root, pos, eye, {0, 1, 0}, sq, clip) ||
		    !gpu.drawModel(i % 2, root, pos, clip, eye, {0, 1, 0}, 1, image)) {
			return 1;
		}
		ms += std::max(0.0f, gpu.gpuMs());
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	LOG("%s, both controllers: GPU %.3f ms a refresh", gpu.name.c_str(), ms / kRounds);
	return 0;
}

#define XR_FUNCTIONS(X)                                                                                                \
	X(DestroyInstance) X(GetSystem) X(CreateSession) X(DestroySession) X(BeginSession) X(EndSession) X(PollEvent)      \
	X(RequestExitSession) X(WaitFrame) X(BeginFrame) X(EndFrame) X(LocateViews) X(CreateReferenceSpace)               \
	X(CreateActionSpace) X(LocateSpace) X(CreateSwapchain) X(EnumerateSwapchainImages) X(AcquireSwapchainImage)       \
	X(WaitSwapchainImage) X(ReleaseSwapchainImage) X(StringToPath) X(CreateActionSet) X(CreateAction)                 \
	X(SuggestInteractionProfileBindings) X(AttachSessionActionSets) X(SyncActions) X(GetActionStatePose)              \
	X(GetActionStateFloat) X(GetVulkanInstanceExtensionsKHR) X(GetVulkanDeviceExtensionsKHR)                          \
	X(GetVulkanGraphicsDeviceKHR) X(GetVulkanGraphicsRequirementsKHR) X(EnumerateInstanceExtensionProperties)         \
	X(EnumerateSwapchainFormats)
#define XR_HAND_FUNCTIONS(X) X(CreateHandTrackerEXT) X(LocateHandJointsEXT)

std::vector<std::string>
words(const std::string &s)
{
	std::stringstream in(s);
	std::vector<std::string> out;
	for (std::string w; in >> w;) {
		out.push_back(w);
	}
	return out;
}

XrPosef
identity()
{
	XrPosef p = {};
	p.orientation.w = 1;
	return p;
}

V
vec(const XrVector3f &v)
{
	return {v.x, v.y, v.z};
}

M3
mat(const XrQuaternionf &q)
{
	return turned(q.x, q.y, q.z, q.w);
}

XrPosef
poseOf(const Square &s)
{
	const M3 &m = s.frame;
	XrPosef p = {};
	const float t = m.x.x + m.y.y + m.z.z;
	float x, y, z, w;
	if (t > 0) {
		w = 1 + t, x = m.y.z - m.z.y, y = m.z.x - m.x.z, z = m.x.y - m.y.x;
	} else if (m.x.x > m.y.y && m.x.x > m.z.z) {
		x = 1 + m.x.x - m.y.y - m.z.z, w = m.y.z - m.z.y, y = m.y.x + m.x.y, z = m.z.x + m.x.z;
	} else if (m.y.y > m.z.z) {
		y = 1 + m.y.y - m.x.x - m.z.z, w = m.z.x - m.x.z, x = m.y.x + m.x.y, z = m.z.y + m.y.z;
	} else {
		z = 1 + m.z.z - m.x.x - m.y.y, w = m.x.y - m.y.x, x = m.z.x + m.x.z, y = m.z.y + m.y.z;
	}
	const float l = std::sqrt(x * x + y * y + z * z + w * w);
	p.orientation = {x / l, y / l, z / l, w / l};
	p.position = {s.centre.x, s.centre.y, s.centre.z};
	return p;
}

/*!
 * One connection to monado-service, from WayVR's start to its end.
 */
class App
{
public:
	App(PFN_xrGetInstanceProcAddr get, const Config &config, const Controller *controllers)
	    : m_get(get), m_config(config), m_controllers(controllers)
	{}

	~App()
	{
		if (m_gpu && m_gpu->device != VK_NULL_HANDLE) {
			vkDeviceWaitIdle(m_gpu->device);
			if (m_pool != VK_NULL_HANDLE) {
				for (auto &hand : m_copies) {
					for (Copy &c : hand) {
						vkDestroyFence(m_gpu->device, c.fence, nullptr);
					}
				}
				vkDestroyCommandPool(m_gpu->device, m_pool, nullptr);
			}
		}
		// The session goes before the device it was made with; everything else goes with it.
		if (m_session != XR_NULL_HANDLE) {
			DestroySession(m_session);
		}
		if (m_instance != XR_NULL_HANDLE) {
			DestroyInstance(m_instance);
		}
	}

	bool
	start()
	{
		return makeInstance() && makeSession() && makeActions();
	}

	//! Until WayVR or the service goes (on Windows the service: every call then fails, and our stdin closes).
	void
	run()
	{
#if !defined(_WIN32) && !defined(__APPLE__)
		int64_t next_look = 0;
#endif
		while (!g_stop && !m_done) {
			if (!events()) {
				return;
			}
#if !defined(_WIN32) && !defined(__APPLE__)
			const auto now = std::chrono::steady_clock::now().time_since_epoch() / std::chrono::nanoseconds(1);
			if (now >= next_look) {
				next_look = now + 1000000000;
				if (!wayvrRuns() && !m_leaving) {
					m_leaving = true;
					if (!m_running || RequestExitSession(m_session) != XR_SUCCESS) {
						return;
					}
				}
			}
#endif
			if (!m_running || (m_app && !m_leaving)) {
				nap(50); // an app runs: nothing is drawn, no frames
				continue;
			}
			if (!frame()) {
				return;
			}
		}
	}

private:
	bool
	ok(XrResult r, const char *what)
	{
		if (XR_FAILED(r)) {
			LOG("%s: %d", what, (int)r);
			return false;
		}
		return true;
	}
#define XR(call) ok(call, #call)

	template <typename F>
	bool
	load(const char *name, F &f)
	{
		return m_get(m_instance, name, (PFN_xrVoidFunction *)&f) == XR_SUCCESS && f != nullptr;
	}

	bool
	makeInstance()
	{
		if (!load("xrEnumerateInstanceExtensionProperties", EnumerateInstanceExtensionProperties)) {
			return false;
		}
		uint32_t n = 0;
		if (!XR(EnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr))) {
			return false;
		}
		std::vector<XrExtensionProperties> have(n, {XR_TYPE_EXTENSION_PROPERTIES, nullptr, {}, 0});
		if (!XR(EnumerateInstanceExtensionProperties(nullptr, n, &n, have.data()))) {
			return false;
		}
		const auto has = [&](const char *name) {
			for (const auto &e : have) {
				if (std::strcmp(e.extensionName, name) == 0) {
					return true;
				}
			}
			return false;
		};
		std::vector<const char *> want = {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME, XR_EXTX_OVERLAY_EXTENSION_NAME,
		                                  XR_MNDX_PSVR2_INTERACTION_EXTENSION_NAME};
		for (const char *e : want) {
			if (!has(e)) {
				LOG("the runtime has no %s", e);
				return false;
			}
		}
		m_hands = has(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
		m_pinches = has(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
		if (m_hands) {
			want.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
		}
		if (m_pinches) {
			want.push_back(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
		}
		PFN_xrCreateInstance create = nullptr;
		if (!load("xrCreateInstance", create)) {
			return false;
		}
		XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
		// The service knows us by this name (IPC_MODELS_APP_NAME).
		std::snprintf(ci.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "psvr2-xr-models");
		ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
		ci.enabledExtensionCount = (uint32_t)want.size();
		ci.enabledExtensionNames = want.data();
		if (!XR(create(&ci, &m_instance))) {
			return false;
		}
#define LOAD(F)                                                                                                        \
	if (!load("xr" #F, F)) {                                                                                           \
		LOG("no xr" #F);                                                                                               \
		return false;                                                                                                  \
	}
		XR_FUNCTIONS(LOAD)
		if (m_hands) {
			XR_HAND_FUNCTIONS(LOAD)
		}
#undef LOAD
		return true;
	}

	bool
	makeSession()
	{
		XrSystemGetInfo si = {XR_TYPE_SYSTEM_GET_INFO};
		si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
		XrGraphicsRequirementsVulkanKHR need = {XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
		if (!XR(GetSystem(m_instance, &si, &m_system)) ||
		    !XR(GetVulkanGraphicsRequirementsKHR(m_instance, m_system, &need))) {
			return false;
		}
		Gpu::Wants wants;
		char text[8192] = {};
		uint32_t n = 0;
		if (!XR(GetVulkanInstanceExtensionsKHR(m_instance, m_system, sizeof(text), &n, text))) {
			return false;
		}
		wants.instance_extensions = words(text);
		wants.device = [&](VkInstance i) {
			VkPhysicalDevice d = VK_NULL_HANDLE;
			ok(GetVulkanGraphicsDeviceKHR(m_instance, m_system, i, &d), "xrGetVulkanGraphicsDeviceKHR");
			return d;
		};
		wants.device_extensions = [&](VkPhysicalDevice) {
			char t[8192] = {};
			uint32_t c = 0;
			ok(GetVulkanDeviceExtensionsKHR(m_instance, m_system, sizeof(t), &c, t), "xrGetVulkanDeviceExtensionsKHR");
			return words(t);
		};
		m_gpu = std::make_unique<Gpu>();
		if (!m_gpu->init(wants) || !giveModels(*m_gpu, m_controllers) || !m_gpu->setQuality(kPx, m_config.samples)) {
			LOG("Vulkan: %s", m_gpu->error.c_str());
			return false;
		}
		XrSessionCreateInfoOverlayEXTX over = {XR_TYPE_SESSION_CREATE_INFO_OVERLAY_EXTX};
		over.sessionLayersPlacement = 100000; // over WayVR's panels
		XrGraphicsBindingVulkanKHR vk = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR, &over};
		vk.instance = m_gpu->instance;
		vk.physicalDevice = m_gpu->physical;
		vk.device = m_gpu->device;
		vk.queueFamilyIndex = m_gpu->family;
		XrSessionCreateInfo sc = {XR_TYPE_SESSION_CREATE_INFO, &vk};
		sc.systemId = m_system;
		if (!XR(CreateSession(m_instance, &sc, &m_session))) {
			return false;
		}
		XrReferenceSpaceCreateInfo rs = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
		rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
		rs.poseInReferenceSpace = identity();
		XrReferenceSpaceCreateInfo vs = rs;
		vs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
		if (!XR(CreateReferenceSpace(m_session, &rs, &m_space)) || !XR(CreateReferenceSpace(m_session, &vs, &m_view))) {
			return false;
		}
		uint32_t formats = 0;
		if (!XR(EnumerateSwapchainFormats(m_session, 0, &formats, nullptr))) {
			return false;
		}
		std::vector<int64_t> list(formats);
		if (!XR(EnumerateSwapchainFormats(m_session, formats, &formats, list.data())) ||
		    std::find(list.begin(), list.end(), (int64_t)VK_FORMAT_R8G8B8A8_SRGB) == list.end()) {
			LOG("the runtime has no RGBA sRGB pictures");
			return false;
		}
		VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
		pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		pc.queueFamilyIndex = m_gpu->family;
		if (vkCreateCommandPool(m_gpu->device, &pc, nullptr, &m_pool) != VK_SUCCESS) {
			return false;
		}
		for (int h = 0; h < 2; h++) {
			XrSwapchainCreateInfo ci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
			ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT |
			                XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
			ci.format = VK_FORMAT_R8G8B8A8_SRGB; // what's drawn is already sRGB, it's copied as it is
			ci.sampleCount = 1;
			ci.width = kPx * 2;
			ci.height = kPx;
			ci.faceCount = ci.arraySize = ci.mipCount = 1;
			uint32_t n_images = 0;
			if (!XR(CreateSwapchain(m_session, &ci, &m_swapchain[h])) ||
			    !XR(EnumerateSwapchainImages(m_swapchain[h], 0, &n_images, nullptr))) {
				return false;
			}
			m_images[h].assign(n_images, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, VK_NULL_HANDLE});
			if (!XR(EnumerateSwapchainImages(m_swapchain[h], n_images, &n_images,
			                                 (XrSwapchainImageBaseHeader *)m_images[h].data()))) {
				return false;
			}
			m_copies[h].resize(n_images);
			for (Copy &c : m_copies[h]) {
				VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
				ca.commandPool = m_pool;
				ca.commandBufferCount = 1;
				VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
				fc.flags = VK_FENCE_CREATE_SIGNALED_BIT;
				if (vkAllocateCommandBuffers(m_gpu->device, &ca, &c.cmd) != VK_SUCCESS ||
				    vkCreateFence(m_gpu->device, &fc, nullptr, &c.fence) != VK_SUCCESS) {
					return false;
				}
			}
			if (m_hands) {
				XrHandTrackerCreateInfoEXT hc = {XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
				hc.hand = h == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
				hc.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
				// Not an error where the headset has no hand tracking (DriverKit's toggle off).
				if (XR_FAILED(CreateHandTrackerEXT(m_session, &hc, &m_tracker[h]))) {
					m_tracker[h] = XR_NULL_HANDLE;
				}
			}
		}
		LOG("connected, drawing on %s%s", m_gpu->name.c_str(), m_tracker[0] != XR_NULL_HANDLE ? "" : ", no hands");
		return true;
	}

	XrPath
	path(const std::string &s)
	{
		XrPath p = XR_NULL_PATH;
		ok(StringToPath(m_instance, s.c_str(), &p), s.c_str());
		return p;
	}

	bool
	makeActions()
	{
		const std::string user[2] = {"/user/hand/left", "/user/hand/right"};
		XrActionSetCreateInfo as = {XR_TYPE_ACTION_SET_CREATE_INFO};
		std::snprintf(as.actionSetName, sizeof(as.actionSetName), "models");
		std::snprintf(as.localizedActionSetName, sizeof(as.localizedActionSetName), "Models");
		if (!XR(CreateActionSet(m_instance, &as, &m_set))) {
			return false;
		}
		for (int h = 0; h < 2; h++) {
			m_side_path[h] = path(user[h]);
		}
		const auto action = [&](const char *name, const char *shown, XrActionType type, XrAction &a) {
			XrActionCreateInfo ac = {XR_TYPE_ACTION_CREATE_INFO};
			std::snprintf(ac.actionName, sizeof(ac.actionName), "%s", name);
			std::snprintf(ac.localizedActionName, sizeof(ac.localizedActionName), "%s", shown);
			ac.actionType = type;
			ac.countSubactionPaths = 2;
			ac.subactionPaths = m_side_path;
			return XR(CreateAction(m_set, &ac, &a));
		};
		const auto suggest = [&](const char *profile, XrAction a, const char *input) {
			XrActionSuggestedBinding b[2] = {{a, path(user[0] + input)}, {a, path(user[1] + input)}};
			XrInteractionProfileSuggestedBinding s = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
			s.interactionProfile = path(profile);
			s.countSuggestedBindings = 2;
			s.suggestedBindings = b;
			return XR(SuggestInteractionProfileBindings(m_instance, &s));
		};
		// Only the Sense controllers' grip: it's active where one is connected, and never a hand's.
		if (!action("grip", "Grip", XR_ACTION_TYPE_POSE_INPUT, m_grip) ||
		    !action("pinch", "Pinch", XR_ACTION_TYPE_FLOAT_INPUT, m_pinch) ||
		    !suggest("/interaction_profiles/mndx/pssense_controller_mndx", m_grip, "/input/grip/pose")) {
			return false;
		}
		m_pinches = m_pinches &&
		            suggest("/interaction_profiles/ext/hand_interaction_ext", m_pinch, "/input/pinch_ext/value");
		for (int h = 0; h < 2; h++) {
			XrActionSpaceCreateInfo sc = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
			sc.action = m_grip;
			sc.subactionPath = m_side_path[h];
			sc.poseInActionSpace = identity();
			if (!XR(CreateActionSpace(m_session, &sc, &m_grip_space[h]))) {
				return false;
			}
		}
		XrSessionActionSetsAttachInfo at = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
		at.countActionSets = 1;
		at.actionSets = &m_set;
		return XR(AttachSessionActionSets(m_session, &at));
	}

	bool
	events()
	{
		while (true) {
			XrEventDataBuffer e = {XR_TYPE_EVENT_DATA_BUFFER};
			const XrResult r = PollEvent(m_instance, &e);
			if (r == XR_EVENT_UNAVAILABLE) {
				return true;
			}
			if (!ok(r, "xrPollEvent")) {
				return false;
			}
			if (e.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
				return false;
			} else if (e.type == XR_TYPE_EVENT_DATA_MAIN_SESSION_VISIBILITY_CHANGED_EXTX) {
				m_app = ((const XrEventDataMainSessionVisibilityChangedEXTX *)&e)->visible == XR_TRUE;
				LOG("%s", m_app ? "an app runs: waiting" : kShown);
			} else if (e.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
				switch (((const XrEventDataSessionStateChanged *)&e)->state) {
				case XR_SESSION_STATE_READY: {
					XrSessionBeginInfo bi = {XR_TYPE_SESSION_BEGIN_INFO};
					bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
					if (!XR(BeginSession(m_session, &bi))) {
						return false;
					}
					m_running = true;
					break;
				}
				case XR_SESSION_STATE_STOPPING:
					EndSession(m_session);
					m_running = false;
					break;
				case XR_SESSION_STATE_EXITING:
				case XR_SESSION_STATE_LOSS_PENDING: m_done = true; break;
				default: break;
				}
			}
		}
	}

	//! One refresh. False: the connection is of no more use.
	bool
	frame()
	{
		XrFrameState fs = {XR_TYPE_FRAME_STATE};
		if (!XR(WaitFrame(m_session, nullptr, &fs)) || !XR(BeginFrame(m_session, nullptr))) {
			return false;
		}
		XrCompositionLayerQuad quads[4];
		const XrCompositionLayerBaseHeader *layers[4];
		uint32_t count = 0;
		if (fs.shouldRender && !m_leaving && !scene(fs.predictedDisplayTime, quads, count)) {
			return false;
		}
		for (uint32_t i = 0; i < count; i++) {
			layers[i] = (const XrCompositionLayerBaseHeader *)&quads[i];
		}
		XrFrameEndInfo fe = {XR_TYPE_FRAME_END_INFO};
		fe.displayTime = fs.predictedDisplayTime;
		fe.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		fe.layerCount = count;
		fe.layers = layers;
		return XR(EndFrame(m_session, &fe));
	}

	bool
	scene(XrTime t, XrCompositionLayerQuad quads[4], uint32_t &count)
	{
		XrActiveActionSet active = {m_set, XR_NULL_PATH};
		XrActionsSyncInfo si = {XR_TYPE_ACTIONS_SYNC_INFO};
		si.countActiveActionSets = 1;
		si.activeActionSets = &active;
		const XrResult synced = SyncActions(m_session, &si);
		if (!ok(synced, "xrSyncActions")) {
			return false;
		}
		if (synced != XR_SUCCESS) {
			return true; // not focused: which side is whose isn't known
		}
		XrViewLocateInfo vi = {XR_TYPE_VIEW_LOCATE_INFO};
		vi.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
		vi.displayTime = t;
		vi.space = m_space;
		XrViewState vs = {XR_TYPE_VIEW_STATE};
		XrView views[2] = {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
		uint32_t n = 0;
		if (!XR(LocateViews(m_session, &vi, &vs, 2, &n, views))) {
			return false;
		}
		constexpr XrViewStateFlags both = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
		const bool head = (vs.viewStateFlags & both) == both;
		const V eye[2] = {vec(views[0].pose.position), vec(views[1].pose.position)};
		const V up = mat(views[0].pose.orientation) * V{0, 1, 0};
		for (int h = 0; h < 2; h++) {
			if (!side(h, t, head, eye, up, quads, count)) {
				return false;
			}
		}
		return true;
	}

	bool
	side(int h, XrTime t, bool head, const V eye[2], V up, XrCompositionLayerQuad quads[4], uint32_t &count)
	{
		// The controller
		XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO};
		gi.action = m_grip;
		gi.subactionPath = m_side_path[h];
		XrActionStatePose grip = {XR_TYPE_ACTION_STATE_POSE};
		XrSpaceLocation at = {XR_TYPE_SPACE_LOCATION};
		if (!XR(GetActionStatePose(m_session, &gi, &grip))) {
			return false;
		}
		if (grip.isActive && !XR(LocateSpace(m_grip_space[h], m_space, t, &at))) {
			return false;
		}
		constexpr XrSpaceLocationFlags both =
		    XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
		const bool located = grip.isActive && (at.locationFlags & both) == both;

		// The hand
		V joints[kJoints];
		uint32_t valid = 0;
		bool tracked = false;
		if (!grip.isActive && m_tracker[h] != XR_NULL_HANDLE) {
			XrHandJointsLocateInfoEXT li = {XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
			li.baseSpace = m_space;
			li.time = t;
			XrHandJointLocationEXT loc[XR_HAND_JOINT_COUNT_EXT] = {};
			XrHandJointLocationsEXT out = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
			out.jointCount = XR_HAND_JOINT_COUNT_EXT;
			out.jointLocations = loc;
			if (!XR(LocateHandJointsEXT(m_tracker[h], &li, &out))) {
				return false;
			}
			static_assert(kJoints == XR_HAND_JOINT_COUNT_EXT);
			tracked = out.isActive && m_config.show[h];
			for (int i = 0; i < kJoints; i++) {
				joints[i] = vec(loc[i].pose.position);
				valid |= (loc[i].locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 ? 1u << i : 0;
			}
		}
		Track &track = m_track[h];
		const bool hand = track.update(t, tracked, false, valid, joints, m_config.track);
		if (grip.isActive) {
			track.opacity = 0; // no hand fading out around the controller
		}
		const Side::Show show = m_side[h].update(t, grip.isActive, located, m_gpu->hasModel(h), hand);
		if (show != m_was[h]) {
			m_was[h] = show;
			static const char *const names[] = {"nothing", "the hand", "the controller"};
			LOG("%s side: %s", h == 0 ? "left" : "right", names[(int)show]);
		}
		if (!head || show == Side::Show::Nothing) {
			return true;
		}

		Square sq;
		float clip[2][16];
		Gpu::Image image;
		bool drawn;
		if (show == Side::Show::Controller) {
			M3 root;
			V pos;
			rootOfGrip(h == 0, mat(at.pose.orientation), vec(at.pose.position), root, pos);
			if (!viewController(m_controllers[h].mesh, root, pos, eye, up, sq, clip)) {
				return true; // too near the eyes
			}
			drawn = m_gpu->drawModel(h, root, pos, clip, eye, {0, 1, 0}, m_side[h].opacity, image);
		} else {
			Bone b[kBones];
			if (!bones(m_rest[h], track.shown, b) || !viewHand(track.shown, eye, up, sq, clip)) {
				return true;
			}
			Look look = {{m_config.rgb[0], m_config.rgb[1], m_config.rgb[2]}, m_config.opacity, track.opacity,
			             m_config.tips, m_config.wrist, {}, m_config.style};
			if (m_pinches && m_config.feedback) {
				XrActionStateFloat pinch = {XR_TYPE_ACTION_STATE_FLOAT};
				gi.action = m_pinch;
				if (!XR(GetActionStateFloat(m_session, &gi, &pinch))) {
					return false;
				}
				glowColor(pinch.isActive && pinch.currentState > 0.5f ? Glow::Pinch : Glow::None, look.glow);
			}
			drawn = m_gpu->draw(h, b, clip, eye, look, image);
		}
		if (!drawn) {
			LOG("Vulkan: %s", m_gpu->error.c_str());
			return false;
		}
		if (!give(h, image)) {
			return false;
		}
		for (int e = 0; e < 2; e++) {
			XrCompositionLayerQuad &q = quads[count++];
			q = {XR_TYPE_COMPOSITION_LAYER_QUAD};
			q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			q.space = m_space;
			q.eyeVisibility = e == 0 ? XR_EYE_VISIBILITY_LEFT : XR_EYE_VISIBILITY_RIGHT;
			q.subImage.swapchain = m_swapchain[h];
			q.subImage.imageRect = {{e * kPx, 0}, {kPx, kPx}};
			q.pose = poseOf(sq);
			q.size = {sq.size, sq.size};
		}
		return true;
	}

	//! Copies what was drawn into the swapchain.
	bool
	give(int h, const Gpu::Image &image)
	{
		uint32_t i = 0;
		if (!XR(AcquireSwapchainImage(m_swapchain[h], nullptr, &i))) {
			return false;
		}
		XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
		wi.timeout = XR_INFINITE_DURATION;
		if (!XR(WaitSwapchainImage(m_swapchain[h], &wi))) {
			return false;
		}
		Copy &c = m_copies[h][i];
		VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		if (vkWaitForFences(m_gpu->device, 1, &c.fence, VK_TRUE, 1000000000ull) != VK_SUCCESS ||
		    vkResetFences(m_gpu->device, 1, &c.fence) != VK_SUCCESS || vkBeginCommandBuffer(c.cmd, &begin) != VK_SUCCESS) {
			LOG("Vulkan: the copy");
			return false;
		}
		VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; // all of it is written
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = m_images[h][i].image;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		vkCmdPipelineBarrier(c.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
		                     nullptr, 1, &b);
		VkImageCopy copy = {};
		copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		copy.extent = {image.width, image.height, 1};
		vkCmdCopyImage(c.cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.image,
		               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
		b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; // as OpenXR wants it back
		vkCmdPipelineBarrier(c.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
		                     nullptr, 1, &b);
		VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
		s.commandBufferCount = 1;
		s.pCommandBuffers = &c.cmd;
		if (vkEndCommandBuffer(c.cmd) != VK_SUCCESS || vkQueueSubmit(m_gpu->queue, 1, &s, c.fence) != VK_SUCCESS) {
			LOG("Vulkan: the copy");
			return false;
		}
		return XR(ReleaseSwapchainImage(m_swapchain[h], nullptr));
	}

	struct Copy
	{
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
	};
	static constexpr int kPx = 768; //!< an eye's; a controller has finer detail than a hand

	PFN_xrGetInstanceProcAddr m_get;
	const Config &m_config;
	const Controller *m_controllers;
	std::unique_ptr<Gpu> m_gpu;
	XrInstance m_instance = XR_NULL_HANDLE;
	XrSystemId m_system = XR_NULL_SYSTEM_ID;
	XrSession m_session = XR_NULL_HANDLE;
	XrSpace m_space = XR_NULL_HANDLE, m_view = XR_NULL_HANDLE, m_grip_space[2] = {};
	XrActionSet m_set = XR_NULL_HANDLE;
	XrAction m_grip = XR_NULL_HANDLE, m_pinch = XR_NULL_HANDLE;
	XrPath m_side_path[2] = {};
	XrHandTrackerEXT m_tracker[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
	XrSwapchain m_swapchain[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};
	std::vector<XrSwapchainImageVulkanKHR> m_images[2];
	std::vector<Copy> m_copies[2];
	VkCommandPool m_pool = VK_NULL_HANDLE;
	Track m_track[2] = {Track(true), Track(false)};
	Side m_side[2];
	Side::Show m_was[2] = {Side::Show::Nothing, Side::Show::Nothing};
	const Pose m_rest[2] = {bindPose(true), bindPose(false)};
	bool m_hands = false, m_pinches = false, m_running = false, m_app = false, m_leaving = false, m_done = false;
#define MEMBER(F) PFN_xr##F F = nullptr;
	XR_FUNCTIONS(MEMBER)
	XR_HAND_FUNCTIONS(MEMBER)
#undef MEMBER
};

PFN_xrGetInstanceProcAddr
runtime()
{
#ifdef _WIN32
	std::string lib = exeDir() + "/openxr_monado.dll"; // installed, else where the build has it
	if (GetFileAttributesA(lib.c_str()) == INVALID_FILE_ATTRIBUTES) {
		lib = exeDir() + "/../openxr/openxr_monado.dll";
	}
#elif defined(__APPLE__)
	// WP-29: beside us (macos/service.sh), else the build's, next door as on Linux (build/src/xrt/targets/openxr/).
	std::string lib = exeDir() + "/libopenxr_monado.dylib";
	if (access(lib.c_str(), R_OK) != 0) {
		lib = exeDir() + "/../openxr/libopenxr_monado.dylib";
	}
#else
	const std::string lib = exeDir() + "/../openxr/libopenxr_monado.so";
#endif
	void *so = dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
	auto negotiate =
	    so != nullptr ? (PFN_xrNegotiateLoaderRuntimeInterface)dlsym(so, "xrNegotiateLoaderRuntimeInterface") : nullptr;
	if (negotiate == nullptr) {
		const char *why = dlerror();
		LOG("%s", why != nullptr ? why : "the runtime can't be loaded");
		return nullptr;
	}
	XrNegotiateLoaderInfo info = {XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(info),
	                              1, XR_CURRENT_LOADER_RUNTIME_VERSION, XR_MAKE_VERSION(1, 0, 0),
	                              XR_MAKE_VERSION(1, 0x3ff, 0xfff)};
	XrNegotiateRuntimeRequest request = {};
	request.structType = XR_LOADER_INTERFACE_STRUCT_RUNTIME_REQUEST;
	request.structVersion = XR_RUNTIME_INFO_STRUCT_VERSION;
	request.structSize = sizeof(request);
	if (XR_FAILED(negotiate(&info, &request))) {
		LOG("the runtime refused");
		return nullptr;
	}
	return request.getInstanceProcAddr;
}

} // namespace

int
main(int argc, char **argv)
{
#ifndef _WIN32
	std::setvbuf(stderr, nullptr, _IOLBF, 0);
#endif
	if (argc == 3 && std::strcmp(argv[1], "--snapshot") == 0) {
		return snapshot(argv[2]);
	}
	if (argc != 1) {
		std::fprintf(stderr, "psvr2-xr-models [--snapshot F.ppm]\n");
		return 2;
	}
	for (int s : {SIGINT, SIGTERM}) {
		signal(s, [](int) { g_stop = true; });
	}
#ifdef _WIN32
	timeBeginPeriod(1); // sleeps of a few ms (until the process ends)
	endWithStdin();
	const auto wanted = serviceRuns;
	LOG("waiting for monado-service");
#elif defined(__APPLE__)
	endWithStdin();
	const auto wanted = serviceRuns;
	LOG("waiting for monado-service");
#else
	// Nothing is loaded or opened until WayVR runs.
	const auto wanted = wayvrRuns;
	LOG("waiting for WayVR");
#endif
	PFN_xrGetInstanceProcAddr get = nullptr;
	Controller controllers[2];
	while (!g_stop) {
		if (!wanted()) {
			nap(1000);
			continue;
		}
		if (get == nullptr) {
			get = runtime();
			if (get == nullptr) {
				return 1;
			}
			findControllers(controllers);
		}
		// The hands look as in SteamVR's dashboard.
#ifdef _WIN32
		const std::string dir = env("LOCALAPPDATA"); // its counterpart there
#else
		const std::string dir = env("XDG_CONFIG_HOME").empty() ? env("HOME") + "/.config" : env("XDG_CONFIG_HOME");
#endif
		const Config config = Config::parse(fileText(dir + "/PSVR2-DriverKit/hand-view.conf"));
		{
			App app(get, config, controllers);
			if (app.start()) {
				app.run();
			}
		}
		nap(2000);
	}
	return 0;
}
