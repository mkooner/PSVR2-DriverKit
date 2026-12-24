// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-eye-calibration: the optional eye tracking calibration (DriverKit: Settings, "Calibrate eyes").
 *
 * Shows dots that move with the head, one at a time, and asks the runtime where the eyes look (XR_EXT_eye_gaze_
 * interaction). From nine of them comes the calibration, four more say whether it is better; only then it is kept. The
 * driver reads the file while it runs (psvr2_eye_calib.h). Works with SteamVR and with monado-service: it talks to the
 * runtime the manifest names, without a loader, and starts neither.
 *
 *   psvr2-eye-calibration --runtime <manifest.json>
 *
 * Says what happens on stdout, a line each. Ends with 0: kept; 3: the headset's own gaze was as good, nothing changed;
 * 1: it didn't work, nothing changed.
 */
#include "ec_fit.hpp"
#include "hv_gpu.hpp"
#include "os/os_rename.h"

#define XR_USE_GRAPHICS_API_VULKAN
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <openxr/openxr_loader_negotiation.h>

#include <cjson/cJSON.h>

#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include "os/os_path_windows.hpp"

#include <timeapi.h>
#include <mutex>
#endif

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

namespace {

using ec::Angles;
using ec::Look;
using Clock = std::chrono::steady_clock;

std::atomic<bool> g_stop{false};
#ifdef _WIN32
HANDLE g_restored = nullptr; //!< an event: the calibration is where the driver reads it, whatever happens now
#endif

//! A line for DriverKit.
#ifndef _MSC_VER
__attribute__((format(printf, 1, 2)))
#endif
void
say(const char *format, ...)
{
	va_list a;
	va_start(a, format);
	std::vprintf(format, a);
	va_end(a);
	std::fputc('\n', stdout);
	std::fflush(stdout);
}

std::string
fileText(const std::string &path)
{
	std::ifstream f(path);
	std::ostringstream s;
	s << f.rdbuf();
	return s.str();
}

/*
 * The calibration file. While measuring it is put aside (".before"), so the gaze is the headset's own; whatever ends the
 * program, the next start finds and restores it.
 */
class File
{
public:
	File()
	{
#ifdef _WIN32
		const char *x = std::getenv("LOCALAPPDATA"), *h = nullptr; // where the driver reads it there
#else
		const char *x = std::getenv("XDG_CONFIG_HOME"), *h = std::getenv("HOME");
#endif
#ifdef _WIN32
		if (xrt::auxiliary::os::env_path_lost("LOCALAPPDATA")) {
			say("Your user folder has letters Windows' code page doesn't have: the calibration can't be kept there");
		}
#endif
		const std::string config = x != nullptr && *x != 0 ? x : std::string(h != nullptr ? h : ".") + "/.config";
		m_dir = config + "/monado";
		m_path = m_dir + "/" PSVR2_EYE_CALIB_FILE;
		m_before = m_path + ".before";
		mkdir(config.c_str(), 0755);
		mkdir(m_dir.c_str(), 0755);
		if (access(m_before.c_str(), F_OK) == 0) {
			(void)XRT_RENAME(m_before.c_str(), m_path.c_str()); // left by one that was killed
		}
		if (FILE *f = std::fopen(m_path.c_str(), "r")) {
			m_had = psvr2_eye_calib_read(f, &before);
			std::fclose(f);
		}
	}
	~File()
	{
		restore();
	}
	//! True: there was one, the driver needs a moment to let go of it.
	bool
	putAside()
	{
		m_aside = XRT_RENAME(m_path.c_str(), m_before.c_str()) == 0;
		return m_aside;
	}
	bool
	keep(const psvr2_eye_calib &c)
	{
		const std::string fresh = m_path + ".new";
		FILE *f = std::fopen(fresh.c_str(), "w");
		bool done = f != nullptr && psvr2_eye_calib_write(f, &c);
		done = f != nullptr && std::fclose(f) == 0 && done;
		if (!done || XRT_RENAME(fresh.c_str(), m_path.c_str()) != 0) {
			say("Couldn't write %s", m_path.c_str());
			std::remove(fresh.c_str());
			return false;
		}
		std::remove(m_before.c_str());
		m_aside = false;
		return true;
	}
	bool
	had() const
	{
		return m_had;
	}
	psvr2_eye_calib before = psvr2_eye_calib_none();

#ifdef _WIN32
	//! Any thread, once: Windows ends the program 5 s after its console was closed, wherever it is.
	void
	restore()
	{
		std::lock_guard<std::mutex> l(m_mutex);
		if (m_aside && XRT_RENAME(m_before.c_str(), m_path.c_str()) == 0) {
			m_aside = false;
		}
		SetEvent(g_restored);
	}

private:
	std::mutex m_mutex;
#else
private:
	void
	restore()
	{
		if (m_aside) {
			(void)XRT_RENAME(m_before.c_str(), m_path.c_str());
		}
	}
#endif
	std::string m_dir, m_path, m_before;
	bool m_had = false, m_aside = false;
};

#ifdef _WIN32
std::atomic<File *> g_file{nullptr};

/*!
 * Asked to stop, in a thread of Windows' own: Ctrl+C (how DriverKit asks, as it does monado-service), Ctrl+Break, the
 * console's window closed. After the last the program ends when this returns, so it waits until the calibration is back,
 * and puts it back itself if the program hangs in the runtime. Of the user logging off Windows tells no program that has
 * gdi32 or user32 loaded, as this one: the next start restores the calibration then.
 */
BOOL WINAPI
stopped(DWORD what)
{
	g_stop = true;
	if (what != CTRL_C_EVENT && what != CTRL_BREAK_EVENT) {
		File *f = g_file.load();
		if (f != nullptr && WaitForSingleObject(g_restored, 3000) != WAIT_OBJECT_0) {
			f->restore();
		}
	}
	return TRUE;
}
#endif

PFN_xrGetInstanceProcAddr
runtime(const std::string &manifest)
{
	cJSON *j = cJSON_Parse(fileText(manifest).c_str());
	const cJSON *p = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(j, "runtime"), "library_path");
	std::string lib = cJSON_IsString(p) ? p->valuestring : "";
	cJSON_Delete(j);
	if (lib.empty()) {
		say("No OpenXR runtime in %s", manifest.c_str());
		return nullptr;
	}
#ifdef _WIN32
	lib = xrt::auxiliary::os::path_from_utf8(lib);
	if (lib[0] != '/' && lib[0] != '\\' && lib.find(':') == std::string::npos &&
	    lib.find_first_of("/\\") != std::string::npos) {
		lib = manifest.substr(0, manifest.find_last_of("/\\") + 1) + lib;
	}
#else
	if (lib[0] != '/' && lib.find('/') != std::string::npos) {
		lib = manifest.substr(0, manifest.find_last_of('/') + 1) + lib;
	}
#endif
	void *so = dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
	auto negotiate =
	    so != nullptr ? (PFN_xrNegotiateLoaderRuntimeInterface)dlsym(so, "xrNegotiateLoaderRuntimeInterface") : nullptr;
	if (negotiate == nullptr) {
		const char *why = dlerror();
		say("The OpenXR runtime can't be loaded: %s", why != nullptr ? why : lib.c_str());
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
		say("The OpenXR runtime refused");
		return nullptr;
	}
	return request.getInstanceProcAddr;
}

#define XR_FUNCTIONS(_)                                                                                                \
	_(DestroyInstance)                                                                                                 \
	_(GetSystem)                                                                                                       \
	_(GetSystemProperties)                                                                                             \
	_(PollEvent)                                                                                                       \
	_(StringToPath)                                                                                                    \
	_(CreateSession)                                                                                                   \
	_(DestroySession)                                                                                                  \
	_(BeginSession)                                                                                                    \
	_(EndSession)                                                                                                      \
	_(RequestExitSession)                                                                                              \
	_(CreateReferenceSpace)                                                                                            \
	_(CreateActionSpace)                                                                                               \
	_(LocateSpace)                                                                                                     \
	_(CreateActionSet)                                                                                                 \
	_(CreateAction)                                                                                                    \
	_(SuggestInteractionProfileBindings)                                                                               \
	_(AttachSessionActionSets)                                                                                         \
	_(SyncActions)                                                                                                     \
	_(EnumerateSwapchainFormats)                                                                                       \
	_(CreateSwapchain)                                                                                                 \
	_(EnumerateSwapchainImages)                                                                                        \
	_(AcquireSwapchainImage)                                                                                           \
	_(WaitSwapchainImage)                                                                                              \
	_(ReleaseSwapchainImage)                                                                                           \
	_(WaitFrame)                                                                                                       \
	_(BeginFrame)                                                                                                      \
	_(EndFrame)                                                                                                        \
	_(GetVulkanInstanceExtensionsKHR)                                                                                  \
	_(GetVulkanDeviceExtensionsKHR)                                                                                    \
	_(GetVulkanGraphicsDeviceKHR)                                                                                      \
	_(GetVulkanGraphicsRequirementsKHR)

std::vector<std::string>
words(const char *text)
{
	std::istringstream s(text);
	std::vector<std::string> out;
	for (std::string w; s >> w;) {
		out.push_back(w);
	}
	return out;
}

XrQuaternionf
towards(Angles a)
{
	// A quad facing the eyes from there: turned about Y by -yaw, then about X by pitch.
	const float y = -a.yaw * (float)M_PI / 360.0f, p = a.pitch * (float)M_PI / 360.0f;
	return {std::cos(y) * std::sin(p), std::sin(y) * std::cos(p), -std::sin(y) * std::sin(p), std::cos(y) * std::cos(p)};
}

XrVector3f
at(Angles a, float m)
{
	const float y = a.yaw * (float)M_PI / 180.0f, p = a.pitch * (float)M_PI / 180.0f;
	return {m * std::cos(p) * std::sin(y), m * std::sin(p), -m * std::cos(p) * std::cos(y)};
}

class App
{
public:
	~App()
	{
		if (m_gpu && m_gpu->device != VK_NULL_HANDLE) {
			vkDeviceWaitIdle(m_gpu->device);
		}
		if (m_session != XR_NULL_HANDLE) {
			DestroySession(m_session);
		}
		if (m_gpu && m_gpu->device != VK_NULL_HANDLE) {
			vkDestroyCommandPool(m_gpu->device, m_pool, nullptr);
			vkDestroyBuffer(m_gpu->device, m_staging, nullptr);
			vkFreeMemory(m_gpu->device, m_staging_memory, nullptr);
		}
		m_gpu.reset();
		if (m_instance != XR_NULL_HANDLE) {
			DestroyInstance(m_instance);
		}
	}

	bool
	start(PFN_xrGetInstanceProcAddr get)
	{
		m_get = get;
		return makeInstance() && makeSession() && makePictures() && makeGaze();
	}

	/*!
	 * Frames for @p seconds with the dot at @p dot (@p size its width in degrees, from the time since the start),
	 * the gazes from @p from on added to @p gazes. False: the session ended or the person stopped it.
	 */
	enum Cell
	{
		WHITE,
		GREEN,
		AMBER,
	};
	template <typename Size>
	bool
	show(Angles dot, Cell cell, double seconds, double from, Size size, std::vector<Angles> *valid, int *asked)
	{
		const auto t0 = Clock::now();
		for (;;) {
			const double t = std::chrono::duration<double>(Clock::now() - t0).count();
			if (t >= seconds) {
				return true;
			}
			bool seen = false;
			Angles gaze{};
			if (!frame(&dot, cell, size(t), gaze, seen)) {
				return false;
			}
			if (valid != nullptr && t >= from) {
				(*asked)++;
				if (seen) {
					valid->push_back(gaze);
				}
			}
		}
	}

	//! Until the headset shows our pictures and the eyes are seen.
	bool
	ready(double seconds)
	{
		const auto t0 = Clock::now();
		int good = 0;
		while (std::chrono::duration<double>(Clock::now() - t0).count() < seconds) {
			bool seen = false;
			Angles gaze{};
			const Angles middle{0, 0};
			if (!frame(&middle, WHITE, 2.0f, gaze, seen)) {
				return false;
			}
			good = seen && m_focused ? good + 1 : 0;
			if (good > 30) {
				return true;
			}
		}
		say("%s", !m_focused ? "The headset doesn't show the dots: close the game that runs and put the headset on"
		                     : "The headset doesn't see your eyes: check how it sits, and that the lenses are clean");
		return false;
	}

	void
	leave()
	{
		if (m_running) {
			RequestExitSession(m_session);
			const auto t0 = Clock::now();
			while (m_running && Clock::now() - t0 < std::chrono::seconds(2)) {
				bool seen;
				Angles gaze;
				if (!frame(nullptr, WHITE, 0, gaze, seen, true)) {
					break;
				}
			}
		}
	}

private:
	bool
	ok(XrResult r, const char *what)
	{
		if (XR_FAILED(r)) {
			say("%s: %d", what, (int)r);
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
		PFN_xrEnumerateInstanceExtensionProperties list = nullptr;
		PFN_xrCreateInstance create = nullptr;
		if (!load("xrEnumerateInstanceExtensionProperties", list) || !load("xrCreateInstance", create)) {
			return false;
		}
		uint32_t n = 0;
		if (!XR(list(nullptr, 0, &n, nullptr))) {
			return false;
		}
		std::vector<XrExtensionProperties> have(n, {XR_TYPE_EXTENSION_PROPERTIES, nullptr, {}, 0});
		if (!XR(list(nullptr, n, &n, have.data()))) {
			return false;
		}
		const char *want[] = {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME};
		for (const char *w : want) {
			if (std::none_of(have.begin(), have.end(),
			                 [&](const auto &e) { return std::strcmp(e.extensionName, w) == 0; })) {
				say("This OpenXR runtime has no eye tracking (%s)", w);
				return false;
			}
		}
		XrInstanceCreateInfo ci = {XR_TYPE_INSTANCE_CREATE_INFO};
		std::snprintf(ci.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "PSVR2 eye calibration");
		ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
		ci.enabledExtensionCount = 2;
		ci.enabledExtensionNames = want;
		const XrResult r = create(&ci, &m_instance);
		if (XR_FAILED(r)) {
			say("No connection: start SteamVR or monado-service first (%d)", (int)r);
			m_instance = XR_NULL_HANDLE;
			return false;
		}
#define LOAD(F)                                                                                                        \
	if (!load("xr" #F, F)) {                                                                                           \
		say("The runtime has no xr" #F);                                                                               \
		return false;                                                                                                  \
	}
		XR_FUNCTIONS(LOAD)
#undef LOAD
		return true;
	}

	bool
	makeSession()
	{
		XrSystemGetInfo si = {XR_TYPE_SYSTEM_GET_INFO};
		si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
		XrSystemEyeGazeInteractionPropertiesEXT eyes = {XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
		XrSystemProperties props = {XR_TYPE_SYSTEM_PROPERTIES, &eyes};
		XrGraphicsRequirementsVulkanKHR need = {XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
		if (!XR(GetSystem(m_instance, &si, &m_system)) || !XR(GetSystemProperties(m_instance, m_system, &props)) ||
		    !XR(GetVulkanGraphicsRequirementsKHR(m_instance, m_system, &need))) {
			return false;
		}
		if (!eyes.supportsEyeGazeInteraction) {
			say("This headset's eye tracking isn't available (is our driver running?)");
			return false;
		}
		hv::Gpu::Wants wants;
		char text[8192] = {};
		uint32_t n = 0;
		if (!XR(GetVulkanInstanceExtensionsKHR(m_instance, m_system, sizeof(text), &n, text))) {
			return false;
		}
		wants.instance_extensions = words(text);
		wants.device = [&](VkInstance i) {
			VkPhysicalDevice d = VK_NULL_HANDLE;
			XR(GetVulkanGraphicsDeviceKHR(m_instance, m_system, i, &d));
			return d;
		};
		wants.device_extensions = [&](VkPhysicalDevice) {
			char t[8192] = {};
			uint32_t c = 0;
			XR(GetVulkanDeviceExtensionsKHR(m_instance, m_system, sizeof(t), &c, t));
			return words(t);
		};
		m_gpu = std::make_unique<hv::Gpu>();
		if (!m_gpu->init(wants)) {
			say("Vulkan: %s", m_gpu->error.c_str());
			return false;
		}
		XrGraphicsBindingVulkanKHR vk = {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
		vk.instance = m_gpu->instance;
		vk.physicalDevice = m_gpu->physical;
		vk.device = m_gpu->device;
		vk.queueFamilyIndex = m_gpu->family;
		XrSessionCreateInfo sc = {XR_TYPE_SESSION_CREATE_INFO, &vk};
		sc.systemId = m_system;
		XrReferenceSpaceCreateInfo rs = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
		rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
		rs.poseInReferenceSpace.orientation.w = 1.0f;
		return XR(CreateSession(m_instance, &sc, &m_session)) && XR(CreateReferenceSpace(m_session, &rs, &m_view));
	}

	//! One still picture: a white, a green and an amber dot, and black for behind them.
	bool
	makePictures()
	{
		const uint32_t W = kPx * 4, H = kPx;
		std::vector<uint8_t> px(W * H * 4, 0);
		const float colors[3][3] = {{1, 1, 1}, {0.35f, 0.9f, 0.45f}, {1, 0.75f, 0.25f}};
		for (uint32_t y = 0; y < H; y++) {
			for (uint32_t x = 0; x < W; x++) {
				uint8_t *p = &px[(y * W + x) * 4];
				const uint32_t cell = x / kPx;
				if (cell == 3) {
					p[3] = 255;
					continue;
				}
				// A ring with a point in the middle to look at.
				const float r = std::hypot((float)(x % kPx) + 0.5f - kPx / 2.0f, (float)y + 0.5f - kPx / 2.0f) / (kPx / 2.0f);
				const auto edge = [](float d) { return std::clamp(d * kPx / 2.0f + 0.5f, 0.0f, 1.0f); };
				const float a = std::max(edge(0.22f - r), edge(0.92f - r) * edge(r - 0.70f));
				for (int c = 0; c < 3; c++) {
					p[c] = (uint8_t)std::lround(255.0f * a * colors[cell][c]);
				}
				p[3] = (uint8_t)std::lround(255.0f * a);
			}
		}

		uint32_t n = 0;
		if (!XR(EnumerateSwapchainFormats(m_session, 0, &n, nullptr))) {
			return false;
		}
		std::vector<int64_t> formats(n);
		if (!XR(EnumerateSwapchainFormats(m_session, n, &n, formats.data())) ||
		    std::find(formats.begin(), formats.end(), (int64_t)VK_FORMAT_R8G8B8A8_SRGB) == formats.end()) {
			say("The runtime has no RGBA sRGB pictures");
			return false;
		}
		XrSwapchainCreateInfo ci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
		ci.createFlags = XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT;
		ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT |
		                XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
		ci.format = VK_FORMAT_R8G8B8A8_SRGB;
		ci.sampleCount = ci.faceCount = ci.arraySize = ci.mipCount = 1;
		ci.width = W;
		ci.height = H;
		uint32_t index = 0;
		XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, nullptr, XR_INFINITE_DURATION};
		if (!XR(CreateSwapchain(m_session, &ci, &m_pictures)) ||
		    !XR(EnumerateSwapchainImages(m_pictures, 0, &n, nullptr))) {
			return false;
		}
		std::vector<XrSwapchainImageVulkanKHR> images(n, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, VK_NULL_HANDLE});
		return XR(EnumerateSwapchainImages(m_pictures, n, &n, (XrSwapchainImageBaseHeader *)images.data())) &&
		       XR(AcquireSwapchainImage(m_pictures, nullptr, &index)) && XR(WaitSwapchainImage(m_pictures, &wi)) &&
		       upload(images[index].image, px, W, H) && XR(ReleaseSwapchainImage(m_pictures, nullptr));
	}

	bool
	upload(VkImage image, const std::vector<uint8_t> &px, uint32_t w, uint32_t h)
	{
		const VkDevice d = m_gpu->device;
		const auto vk = [](VkResult r, const char *what) {
			if (r != VK_SUCCESS) {
				say("%s: %d", what, (int)r);
			}
			return r == VK_SUCCESS;
		};
		VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
		bc.size = px.size();
		bc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
		if (!vk(vkCreateBuffer(d, &bc, nullptr, &m_staging), "vkCreateBuffer")) {
			return false;
		}
		VkMemoryRequirements req;
		vkGetBufferMemoryRequirements(d, m_staging, &req);
		VkPhysicalDeviceMemoryProperties mem;
		vkGetPhysicalDeviceMemoryProperties(m_gpu->physical, &mem);
		const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, UINT32_MAX};
		for (uint32_t i = 0; i < mem.memoryTypeCount && ma.memoryTypeIndex == UINT32_MAX; i++) {
			if ((req.memoryTypeBits & (1u << i)) != 0 && (mem.memoryTypes[i].propertyFlags & host) == host) {
				ma.memoryTypeIndex = i;
			}
		}
		void *map = nullptr;
		if (ma.memoryTypeIndex == UINT32_MAX ||
		    !vk(vkAllocateMemory(d, &ma, nullptr, &m_staging_memory), "vkAllocateMemory") ||
		    !vk(vkBindBufferMemory(d, m_staging, m_staging_memory, 0), "vkBindBufferMemory") ||
		    !vk(vkMapMemory(d, m_staging_memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory")) {
			return false;
		}
		std::memcpy(map, px.data(), px.size());
		vkUnmapMemory(d, m_staging_memory);

		VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
		pc.queueFamilyIndex = m_gpu->family;
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		if (!vk(vkCreateCommandPool(d, &pc, nullptr, &m_pool), "vkCreateCommandPool")) {
			return false;
		}
		VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, m_pool,
		                                  VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
		VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		if (!vk(vkAllocateCommandBuffers(d, &ca, &cmd), "vkAllocateCommandBuffers") ||
		    !vk(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer")) {
			return false;
		}
		VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		b.image = image;
		b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
		                     nullptr, 1, &b);
		VkBufferImageCopy c = {};
		c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		c.imageExtent = {w, h, 1};
		vkCmdCopyBufferToImage(cmd, m_staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
		// How the runtime wants a color attachment back.
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
		b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
		vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
		                     nullptr, 0, nullptr, 1, &b);
		VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
		si.commandBufferCount = 1;
		si.pCommandBuffers = &cmd;
		return vk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
		       vk(vkQueueSubmit(m_gpu->queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit") &&
		       vk(vkQueueWaitIdle(m_gpu->queue), "vkQueueWaitIdle");
	}

	bool
	makeGaze()
	{
		XrActionSetCreateInfo sc = {XR_TYPE_ACTION_SET_CREATE_INFO};
		std::snprintf(sc.actionSetName, sizeof(sc.actionSetName), "eyes");
		std::snprintf(sc.localizedActionSetName, sizeof(sc.localizedActionSetName), "Eyes");
		XrActionCreateInfo ac = {XR_TYPE_ACTION_CREATE_INFO};
		ac.actionType = XR_ACTION_TYPE_POSE_INPUT;
		std::snprintf(ac.actionName, sizeof(ac.actionName), "gaze");
		std::snprintf(ac.localizedActionName, sizeof(ac.localizedActionName), "Gaze");
		XrActionSuggestedBinding bind = {};
		XrInteractionProfileSuggestedBinding sb = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
		if (!XR(CreateActionSet(m_instance, &sc, &m_set)) || !XR(CreateAction(m_set, &ac, &bind.action)) ||
		    !XR(StringToPath(m_instance, "/user/eyes_ext/input/gaze_ext/pose", &bind.binding)) ||
		    !XR(StringToPath(m_instance, "/interaction_profiles/ext/eye_gaze_interaction", &sb.interactionProfile))) {
			return false;
		}
		sb.countSuggestedBindings = 1;
		sb.suggestedBindings = &bind;
		XrSessionActionSetsAttachInfo at = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
		at.countActionSets = 1;
		at.actionSets = &m_set;
		XrActionSpaceCreateInfo as = {XR_TYPE_ACTION_SPACE_CREATE_INFO};
		as.action = bind.action;
		as.poseInActionSpace.orientation.w = 1.0f;
		return XR(SuggestInteractionProfileBindings(m_instance, &sb)) && XR(AttachSessionActionSets(m_session, &at)) &&
		       XR(CreateActionSpace(m_session, &as, &m_gaze));
	}

	bool
	events()
	{
		for (;;) {
			XrEventDataBuffer e = {XR_TYPE_EVENT_DATA_BUFFER};
			const XrResult r = PollEvent(m_instance, &e);
			if (r == XR_EVENT_UNAVAILABLE) {
				return true;
			}
			if (!ok(r, "xrPollEvent") || e.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
				return false;
			}
			if (e.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
				continue;
			}
			XrEventDataSessionStateChanged c;
			std::memcpy(&c, &e, sizeof(c));
			m_focused = c.state == XR_SESSION_STATE_FOCUSED;
			if (c.state == XR_SESSION_STATE_READY) {
				XrSessionBeginInfo b = {XR_TYPE_SESSION_BEGIN_INFO};
				b.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
				if (!XR(BeginSession(m_session, &b))) {
					return false;
				}
				m_running = true;
			} else if (c.state == XR_SESSION_STATE_STOPPING) {
				m_running = false;
				EndSession(m_session);
			} else if (c.state == XR_SESSION_STATE_EXITING || c.state == XR_SESSION_STATE_LOSS_PENDING) {
				m_running = false;
				return false;
			}
		}
	}

	bool
	frame(const Angles *dot, Cell cell, float size_deg, Angles &gaze, bool &seen, bool leaving = false)
	{
		seen = false;
		if ((g_stop && !leaving) || !events()) {
			return false;
		}
		if (!m_running) {
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			return !leaving;
		}
		XrFrameState fs = {XR_TYPE_FRAME_STATE};
		if (!XR(WaitFrame(m_session, nullptr, &fs)) || !XR(BeginFrame(m_session, nullptr))) {
			return false;
		}

		if (m_focused) {
			XrActiveActionSet active = {m_set, XR_NULL_PATH};
			XrActionsSyncInfo sync = {XR_TYPE_ACTIONS_SYNC_INFO};
			sync.countActiveActionSets = 1;
			sync.activeActionSets = &active;
			XrSpaceLocation l = {XR_TYPE_SPACE_LOCATION};
			if (XR_SUCCEEDED(SyncActions(m_session, &sync)) &&
			    XR_SUCCEEDED(LocateSpace(m_gaze, m_view, fs.predictedDisplayTime, &l)) &&
			    (l.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0 &&
			    (l.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT) != 0) {
				// Along the pose's -Z.
				const XrQuaternionf q = l.pose.orientation;
				const float x = -2.0f * (q.x * q.z + q.w * q.y), y = -2.0f * (q.y * q.z - q.w * q.x);
				const float z = 1.0f - 2.0f * (q.x * q.x + q.y * q.y), deg = 180.0f / (float)M_PI;
				gaze = {std::atan2(x, z) * deg, std::asin(std::clamp(y, -1.0f, 1.0f)) * deg};
				seen = true;
			}
		}

		const auto quad = [&](int c, Angles a, float m, float width) {
			XrCompositionLayerQuad q = {XR_TYPE_COMPOSITION_LAYER_QUAD};
			q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			q.space = m_view;
			q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
			q.subImage.swapchain = m_pictures;
			q.subImage.imageRect = {{c * kPx + 1, 1}, {kPx - 2, kPx - 2}};
			q.pose.orientation = towards(a);
			q.pose.position = at(a, m);
			q.size = {width, width};
			return q;
		};
		const float m = 2.0f;
		const XrCompositionLayerQuad behind = quad(3, {0, 0}, 3.0f, 24.0f);
		const XrCompositionLayerQuad front =
		    dot != nullptr ? quad((int)cell, *dot, m, 2.0f * m * std::tan(size_deg * (float)M_PI / 360.0f)) : behind;
		const XrCompositionLayerBaseHeader *layers[] = {(const XrCompositionLayerBaseHeader *)&behind,
		                                                (const XrCompositionLayerBaseHeader *)&front};
		XrFrameEndInfo fe = {XR_TYPE_FRAME_END_INFO};
		fe.displayTime = fs.predictedDisplayTime;
		fe.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		fe.layerCount = fs.shouldRender ? (dot != nullptr ? 2 : 1) : 0;
		fe.layers = layers;
		return XR(EndFrame(m_session, &fe));
	}

	static constexpr int kPx = 256;
	PFN_xrGetInstanceProcAddr m_get = nullptr;
	XrInstance m_instance = XR_NULL_HANDLE;
	XrSystemId m_system = XR_NULL_SYSTEM_ID;
	XrSession m_session = XR_NULL_HANDLE;
	XrSpace m_view = XR_NULL_HANDLE, m_gaze = XR_NULL_HANDLE;
	XrActionSet m_set = XR_NULL_HANDLE;
	XrSwapchain m_pictures = XR_NULL_HANDLE;
	std::unique_ptr<hv::Gpu> m_gpu;
	VkBuffer m_staging = VK_NULL_HANDLE;
	VkDeviceMemory m_staging_memory = VK_NULL_HANDLE;
	VkCommandPool m_pool = VK_NULL_HANDLE;
	bool m_running = false, m_focused = false;
#define MEMBER(F) PFN_xr##F F = nullptr;
	XR_FUNCTIONS(MEMBER)
#undef MEMBER
};

int
calibrate(App &app, File &file)
{
	// The middle first. The checks lie between the dots the calibration is made from.
	const std::vector<Angles> make = {{0, 0},  {18, 0},  {-18, 0},  {0, 10},    {0, -20},
	                                  {14, 8}, {-14, 8}, {14, -16}, {-14, -16}};
	const std::vector<Angles> check = {{9, 5}, {-9, 5}, {9, -10}, {-9, -10}};
	struct Task
	{
		Angles dot;
		bool check;
		int tries;
	};
	std::vector<Task> tasks;
	for (Angles a : make) {
		tasks.push_back({a, false, 0});
	}
	for (Angles a : check) {
		tasks.push_back({a, true, 0});
	}

	if (!app.ready(60)) {
		return 1;
	}
	std::vector<Look> made, checked;
	const size_t all = tasks.size();
	for (size_t i = 0; i < tasks.size(); i++) {
		const Task t = tasks[i];
		say("Dot %zu of %zu", made.size() + checked.size() + 1, all);
		std::vector<Angles> valid;
		int asked = 0;
		// Large at first, for the eyes to find it, then small; a second to get there, 1.1 s looked at.
		const auto size = [](double s) { return (float)(1.3 + 3.0 * std::max(0.0, 1.0 - s / 0.6)); };
		if (!app.show(t.dot, App::WHITE, 2.1, 1.0, size, &valid, &asked)) {
			return 1;
		}
		Angles gaze;
		if (ec::looked(t.dot, valid, asked, gaze)) {
			(t.check ? checked : made).push_back({t.dot, gaze});
		} else if (t.tries < 2) {
			tasks.push_back({t.dot, t.check, t.tries + 1}); // again at the end
		}
	}
	const auto still = [](double) { return 2.5f; };
	if (made.size() < 8 || checked.size() < 3) {
		say("Too many dots were missed: %zu of %zu looked at. Nothing was changed, try again", made.size() + checked.size(),
		    all);
		app.show({0, 0}, App::AMBER, 1.5, 9, still, nullptr, nullptr);
		return 1;
	}

	const float own = ec::meanError(psvr2_eye_calib_none(), checked), before = ec::meanError(file.before, checked);
	psvr2_eye_calib c = psvr2_eye_calib_none();
	const bool fitted = ec::fit(made, c);
	const float now = fitted ? ec::meanError(c, checked) : own;
	if (!fitted || !ec::better(own, before, now)) {
		if (file.had() && before < own) {
			say("Your calibration is already the best: %.1f degrees off on average. Nothing was changed", before);
		} else {
			say("Your eye tracking is already good without calibration: %.1f degrees off on average (%.1f with). Nothing "
			    "was changed",
			    own, now);
		}
		app.show({0, 0}, App::GREEN, 1.5, 9, still, nullptr, nullptr);
		return 3;
	}
	if (!file.keep(c)) {
		return 1;
	}
	say("Saved: %.1f degrees off on average before, %.1f now", own, now);
	app.show({0, 0}, App::GREEN, 1.5, 9, still, nullptr, nullptr);
	return 0;
}

} // namespace

#ifdef _WIN32
//! For the tests: the calibration aside, no headset or runtime, until asked to stop; @p hang: that isn't looked at.
static int
testStop(bool hang)
{
	File file;
	g_file = &file;
	file.putAside();
	say("aside");
	while (!g_stop || hang) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	file.restore();
	say("stopped");
	return 1;
}
#endif

int
main(int argc, char **argv)
{
#ifdef _WIN32
	g_restored = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	SetConsoleCtrlHandler(nullptr, FALSE); // a program that started us may have had Ctrl+C off, which we'd inherit
	SetConsoleCtrlHandler(stopped, TRUE);
	if (argc == 2 && (std::strcmp(argv[1], "--test-stop") == 0 || std::strcmp(argv[1], "--test-hang") == 0)) {
		return testStop(std::strcmp(argv[1], "--test-hang") == 0);
	}
#endif
	if (argc != 3 || std::strcmp(argv[1], "--runtime") != 0) {
		std::fprintf(stderr, "psvr2-eye-calibration --runtime <OpenXR runtime manifest>\n");
		return 1;
	}
#ifdef _WIN32
	timeBeginPeriod(1); // sleeps of a few ms (until the process ends)
#else
	for (int s : {SIGINT, SIGTERM, SIGHUP}) {
		signal(s, [](int) { g_stop = true; });
	}
#endif
	const PFN_xrGetInstanceProcAddr get = runtime(argv[2]);
	if (get == nullptr) {
		return 1;
	}
	File file;
#ifdef _WIN32
	g_file = &file;
#endif
	App app;
	if (!app.start(get)) {
		return 1;
	}
	if (file.putAside()) {
		std::this_thread::sleep_for(std::chrono::milliseconds(2500)); // the driver looks every second
	}
	say("Look at each dot until it moves. Keep your head still");
	const int result = calibrate(app, file);
#ifdef _WIN32
	file.restore(); // before leaving the runtime, which can take a while
#endif
	if (g_stop) {
		say("Stopped. Nothing was changed");
	}
	app.leave();
	return result;
}
