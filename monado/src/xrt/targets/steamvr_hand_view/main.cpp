// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-hand-view: the tracked hands, as 3D hands in SteamVR.
 *
 * A program of its own. The driver tracks and writes the joints to shared memory (ovrn_hand_share.hpp); this draws them;
 * SteamVR puts the pictures into the scene (an overlay a hand, hv_place.hpp). It sends SteamVR no input. It doesn't
 * start SteamVR: it connects only to one that is up (hv_ready.hpp), and can be stopped and started meanwhile.
 *
 *   psvr2-hand-view                    until SteamVR closes
 *   psvr2-hand-view --snapshot F.ppm   no SteamVR: demo poses of both hands, both eyes, and what drawing them costs
 */

#include "hv_clicks.hpp"
#include "hv_laser.hpp"
#include "hv_config.hpp"
#include "hv_even.hpp"
#include "hv_gpu.hpp"
#include "hv_place.hpp"
#include "hv_ready.hpp"
#include "hv_shake.hpp"
#include "hv_track.hpp"

#include "ovrn_hand_share.hpp"

#include <openvr.h>

#include <cjson/cJSON.h>

#ifdef _WIN32
#include "os/os_path_windows.hpp"

#include <unistd.h>
#include <timeapi.h>
#endif
#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>

#include <atomic>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>

using namespace hv;
namespace share = ovrn::share;

namespace {

std::atomic<bool> g_stop{false};

std::string
readFile(const std::string &path)
{
	std::ifstream f(path);
	std::stringstream s;
	s << f.rdbuf();
	return s.str();
}

std::string
configDir()
{
#ifdef _WIN32
	const char *x = std::getenv("LOCALAPPDATA"), *h = nullptr; // its counterpart there
#else
	const char *x = std::getenv("XDG_CONFIG_HOME"), *h = std::getenv("HOME");
#endif
	return x != nullptr && *x ? x : std::string(h != nullptr ? h : "") + "/.config";
}

//! SteamVR's client library, from where SteamVR is (nothing to install or link).
struct Library
{
	void *so = nullptr;
	decltype(&vr::VR_InitInternal2) init = nullptr;
	decltype(&vr::VR_ShutdownInternal) shutdown = nullptr;
	decltype(&vr::VR_GetGenericInterface) get = nullptr;

	bool
	load()
	{
		std::vector<std::string> paths;
		cJSON *json = cJSON_Parse(readFile(configDir() + "/openvr/openvrpaths.vrpath").c_str());
		const cJSON *r;
		cJSON_ArrayForEach(r, cJSON_GetObjectItem(json, "runtime"))
		{
			if (cJSON_IsString(r)) {
#ifdef _WIN32
				const std::string folder = xrt::auxiliary::os::path_from_utf8(r->valuestring);
				if (xrt::auxiliary::os::is_full_path(folder)) {
					paths.push_back(folder + "/bin/win64/openvr_api.dll");
				}
#else
				paths.push_back(std::string(r->valuestring) + "/bin/linux64/libopenvr_api.so");
#endif
			}
		}
		cJSON_Delete(json);
#ifdef _WIN32
		paths.push_back("openvr_api.dll");
#else
		paths.push_back("libopenvr_api.so");
#endif
		for (const std::string &p : paths) {
			so = dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL);
			if (so != nullptr) {
				init = (decltype(init))dlsym(so, "VR_InitInternal2");
				shutdown = (decltype(shutdown))dlsym(so, "VR_ShutdownInternal");
				get = (decltype(get))dlsym(so, "VR_GetGenericInterface");
				return init != nullptr && shutdown != nullptr && get != nullptr;
			}
		}
		return false;
	}

	template <typename T>
	T *
	interface(const char *version)
	{
		vr::EVRInitError e = vr::VRInitError_None;
		T *p = static_cast<T *>(get(version, &e));
		if (p == nullptr || e != vr::VRInitError_None) {
			std::fprintf(stderr, "hand view: SteamVR has no %s (%d)\n", version, (int)e);
			return nullptr;
		}
		return p;
	}
};

#ifdef _WIN32
//! When a file was last changed, 0 without it (Windows' stat has whole seconds only).
timespec
changed(const std::string &path)
{
	WIN32_FILE_ATTRIBUTE_DATA d = {};
	if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &d)) {
		return {};
	}
	const uint64_t t = (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime; // in 100 ns
	return {(time_t)(t / 10000000), (long)(t % 10000000 * 100)};
}
#endif

V
point(const vr::HmdMatrix34_t &m, const vr::HmdMatrix34_t &child)
{
	const float x = child.m[0][3], y = child.m[1][3], z = child.m[2][3];
	return {m.m[0][0] * x + m.m[0][1] * y + m.m[0][2] * z + m.m[0][3],
	        m.m[1][0] * x + m.m[1][1] * y + m.m[1][2] * z + m.m[1][3],
	        m.m[2][0] * x + m.m[2][1] * y + m.m[2][2] * z + m.m[2][3]};
}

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

//! The whole hand with a margin for its thickness, placed and both eyes' views made.
bool
view(const Pose &p, const V eye[2], V up, Square &sq, float clip[2][16])
{
	V pts[kJoints + 1];
	std::copy(p.p, p.p + kJoints, pts);
	pts[kJoints] = p.p[1] + unit(p.p[1] - p.p[12]) * 0.09f * (palmSize(p) / palmSize(restPose(false)));
	if (!place(pts, kJoints + 1, eye, up, 0.032f, sq)) {
		return false;
	}
	for (int e = 0; e < 2; e++) {
		throughSquare(sq, eye[e], 0.03f, len(eye[e] - sq.centre) + 1.0f, clip[e]);
	}
	return true;
}

int
snapshot(const char *path, const Config &c)
{
	Gpu gpu;
	if (!gpu.init({}) || !gpu.setQuality(c.px, c.samples)) {
		std::fprintf(stderr, "hand view: %s\n", gpu.error.c_str());
		return 1;
	}
	static const float bends[6][5] = {{0, 0.05f, 0.05f, 0.05f, 0.05f}, {1, 1, 1, 1, 1},
	                                  {0.9f, 0, 1, 1, 1},              {0.55f, 0.55f, 0.1f, 0.1f, 0.1f},
	                                  {0, 0.3f, 0.35f, 0.4f, 0.4f},    {0.2f, 0, 0, 1, 1}};
	const V eye[2] = {{-0.0325f, 1.6f, 0}, {0.0325f, 1.6f, 0}};
	const int w = c.px * 4, h = c.px * 6;
	std::vector<uint8_t> out((size_t)w * h * 3), rgba;
	Pose poses[2];
	for (int row = 0; row < 6; row++) {
		for (int hand = 0; hand < 2; hand++) {
			// Rows 0-3 the back of the hand, 4 and 5 the palm.
			const M3 r = turn({1, 0, 0}, row >= 4 ? -1.9f : 1.0f) *
			             (row >= 4 ? turn({0, 0, 1}, 0.0f) : turn({0, 1, 0}, hand == 0 ? -0.25f : 0.25f));
			poses[hand] = demoPose(hand == 0, bends[row], {hand == 0 ? -0.15f : 0.15f, 1.42f, -0.42f}, r);
			const Pose rest = bindPose(hand == 0);
			Bone b[kBones];
			Square sq;
			float clip[2][16];
			Gpu::Image image;
			Look look = {{c.rgb[0], c.rgb[1], c.rgb[2]}, c.opacity, 1, c.tips, c.wrist, {}, c.style};
			if (!bones(rest, poses[hand], b) || !view(poses[hand], eye, {0, 1, 0}, sq, clip) ||
			    !gpu.draw(hand, b, clip, eye, look, image) || !gpu.read(hand, rgba)) {
				std::fprintf(stderr, "hand view: pose %d failed %s\n", row, gpu.error.c_str());
				return 1;
			}
			for (int y = 0; y < c.px; y++) {
				for (int x = 0; x < c.px * 2; x++) {
					const uint8_t *s = &rgba[(size_t)(y * c.px * 2 + x) * 4];
					const size_t at = ((size_t)(row * c.px + y) * w + hand * c.px * 2 + x) * 3;
					const int bg = ((x / 32 + y / 32) & 1) ? 70 : 45;
					for (int k = 0; k < 3; k++) {
						out[at + k] = (uint8_t)std::min(255, s[k] + bg * (255 - s[3]) / 255);
					}
				}
			}
		}
	}
	if (FILE *f = std::fopen(path, "wb")) {
		std::fprintf(f, "P6\n%d %d\n255\n", w, h);
		std::fwrite(out.data(), 1, out.size(), f);
		std::fclose(f);
	}
	// The cost: both hands, as each refresh would.
	const int n = 900;
	int64_t cpu = 0;
	double gpu_ms = 0;
	for (int i = 0; i < n; i++) {
		const int64_t t0 = share::nowNs();
		for (int hand = 0; hand < 2; hand++) {
			Bone b[kBones];
			Square sq;
			float clip[2][16];
			Gpu::Image image;
			Look look = {{c.rgb[0], c.rgb[1], c.rgb[2]}, c.opacity, 1, c.tips, c.wrist, {}, c.style};
			bones(bindPose(hand == 0), poses[hand], b);
			view(poses[hand], eye, {0, 1, 0}, sq, clip);
			if (!gpu.draw(hand, b, clip, eye, look, image)) {
				std::fprintf(stderr, "hand view: %s\n", gpu.error.c_str());
				return 1;
			}
			gpu_ms += std::max(0.0f, gpu.gpuMs());
		}
		cpu += share::nowNs() - t0;
		std::this_thread::sleep_for(std::chrono::microseconds(2000));
	}
	const Mesh mesh = handMesh(false);
	std::printf("%s: %zu triangles a hand, %d px an eye, both hands: CPU %.3f ms, GPU %.3f ms a refresh\n",
	            gpu.name.c_str(), mesh.indices.size() / 3, c.px, cpu * 1e-6 / n, gpu_ms / n);
	return 0;
}

struct Shown
{
	Track track;
	vr::VROverlayHandle_t overlay = vr::k_ulOverlayHandleInvalid;
	bool visible = false;
	share::Hand joints;
	uint32_t draws = 0, errors = 0, near = 0;
	Even even;
	Shake driver[2], drawn[2]; //!< the wrist, the index fingertip
	explicit Shown(bool left) : track(left) {}
};

int
run(const std::string &config_path, const std::string &profile)
{
	Library lib;
	if (!lib.load()) {
#ifdef _WIN32
		std::fprintf(stderr, "hand view: SteamVR's openvr_api.dll not found\n");
#else
		std::fprintf(stderr, "hand view: SteamVR's libopenvr_api.so not found\n");
#endif
		return 1;
	}
	share::Reader reader;
	std::fprintf(stderr, "hand view: waiting for the driver's hands\n");
	Ready ready;
	vr::EVRInitError e = vr::VRInitError_None;
#ifdef _WIN32
	// Asks SteamVR which of its programs are connected, once they all run. In the background: that never starts SteamVR.
	vr::IVRApplications *apps = nullptr;
	const int64_t began = share::nowNs();
	constexpr int kReadyLookMs = 100;
#else
	constexpr int kReadyLookMs = 250;
#endif
	while (!g_stop) {
		// Opened before this loop's first look; the processes only once the driver writes.
		const bool driver = reader.alive(share::nowNs(), 300000000);
		const bool compositor = driver && processRuns("vrcompositor");
		const bool window = driver && processRuns("vrmonitor");
		bool connected = false;
#ifdef _WIN32
		if (compositor && window && apps == nullptr) {
			lib.init(&e, vr::VRApplication_Background, nullptr);
			if (e == vr::VRInitError_None) {
				apps = lib.interface<vr::IVRApplications>(vr::IVRApplications_Version);
				if (apps == nullptr) {
					lib.shutdown();
				}
			}
		}
		if (!driver && apps != nullptr) { // SteamVR ends or starts again: not held up by us
			lib.shutdown();
			apps = nullptr;
		}
		connected = compositor && window && apps != nullptr &&
		            steamvrUp([&](const char *key) { return apps->GetApplicationProcessId(key); });
#endif
		if (ready.update(share::nowNs(), driver, compositor, window, connected)) {
#ifdef _WIN32
			std::fprintf(stderr, "hand view: SteamVR is up (%s), after %.1f s\n",
			             connected ? "its programs are connected" : "waited", (share::nowNs() - began) * 1e-9);
#endif
			break;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(kReadyLookMs));
	}
#ifdef _WIN32
	if (apps != nullptr) {
		lib.shutdown();
	}
#endif
	if (g_stop) {
		return 0;
	}
	lib.init(&e, vr::VRApplication_Background, nullptr); // never starts SteamVR
	if (e != vr::VRInitError_None) {
		std::fprintf(stderr, "hand view: SteamVR isn't running (%d)\n", (int)e);
		return 1;
	}
	lib.shutdown();
	if (!reader.alive(share::nowNs(), 300000000)) {
		std::fprintf(stderr, "hand view: the driver stopped\n");
		return 1;
	}
	lib.init(&e, vr::VRApplication_Overlay, nullptr);
	if (e != vr::VRInitError_None) {
		std::fprintf(stderr, "hand view: SteamVR refused the connection (%d)\n", (int)e);
		return 1;
	}
	struct Close
	{
		Library &l;
		~Close() { l.shutdown(); }
	} close_vr{lib};
	auto *sys = lib.interface<vr::IVRSystem>(vr::IVRSystem_Version);
	auto *comp = lib.interface<vr::IVRCompositor>(vr::IVRCompositor_Version);
	auto *over = lib.interface<vr::IVROverlay>(vr::IVROverlay_Version);
	if (sys == nullptr || comp == nullptr || over == nullptr) {
		return 1;
	}

	// Before close_vr: SteamVR's client holds on to our device until it shuts down.
	auto gpu = std::make_unique<Gpu>();
	Gpu::Wants wants;
	char text[8192] = {};
	comp->GetVulkanInstanceExtensionsRequired(text, sizeof(text));
	wants.instance_extensions = words(text);
	wants.device = [&](VkInstance i) {
		uint64_t d = 0;
		sys->GetOutputDevice(&d, vr::TextureType_Vulkan, i);
		return (VkPhysicalDevice)d;
	};
	wants.device_extensions = [&](VkPhysicalDevice d) {
		char t[8192] = {};
		comp->GetVulkanDeviceExtensionsRequired(d, t, sizeof(t));
		return words(t);
	};
	Config config = Config::parse(readFile(config_path), profile);
	if (!gpu->init(wants) || !gpu->setQuality(config.px, config.samples)) {
		std::fprintf(stderr, "hand view: Vulkan: %s\n", gpu->error.c_str());
		return 1;
	}
	std::fprintf(stderr, "hand view: drawing on %s, %d px an eye, profile %s\n", gpu->name.c_str(), config.px,
	             config.profile.c_str());

	ClickLog clicks;
	LaserPanel panel;
	auto *models = lib.interface<vr::IVRRenderModels>(vr::IVRRenderModels_Version);
	share::BackWriter back;
	Shown hands[2] = {Shown(true), Shown(false)};
	const Pose rest[2] = {bindPose(true), bindPose(false)};
	for (int h = 0; h < 2; h++) {
		const std::string key = std::string("psvr2.handview.") + (h == 0 ? "left" : "right");
		const vr::EVROverlayError oe =
		    over->CreateOverlay(key.c_str(), h == 0 ? "PS VR2 left hand" : "PS VR2 right hand", &hands[h].overlay);
		if (oe != vr::VROverlayError_None) {
			std::fprintf(stderr, "hand view: no overlay (%d): is another hand view running?\n", (int)oe);
			return 1;
		}
		const vr::VROverlayHandle_t o = hands[h].overlay;
		over->SetOverlayFlag(o, vr::VROverlayFlags_SideBySide_Parallel, true);
		over->SetOverlayFlag(o, vr::VROverlayFlags_IsPremultiplied, true);
		over->SetOverlayFlag(o, vr::VROverlayFlags_VisibleInDashboard, true);
		over->SetOverlayFlag(o, vr::VROverlayFlags_NoBackside, true);
		over->SetOverlayFlag(o, vr::VROverlayFlags_HideLaserIntersection, true);
		over->SetOverlayInputMethod(o, vr::VROverlayInputMethod_None);
		over->SetOverlaySortOrder(o, 90 + (uint32_t)h);
	}

#ifdef _WIN32
	timespec config_time = changed(config_path);
#else
	struct stat st = {};
	timespec config_time = stat(config_path.c_str(), &st) == 0 ? st.st_mtim : timespec{};
#endif
	if (!config.bad.empty()) {
		std::fprintf(stderr, "hand view: hand-view.conf, not understood: %s\n", config.bad.c_str());
	}
	int64_t next_config = 0, next_report = share::nowNs() + 10000000000, cpu_ns = 0, worst_ns = 0, age_ns = 0;
	uint32_t frames = 0, ages = 0, no_head = 0;
	int result = 0;
	bool quit = false;
	while (!g_stop && !quit) {
		vr::VREvent_t event;
		while (sys->PollNextEvent(&event, sizeof(event))) {
			clicks.event(event, over);
			panel.event(event, over, share::nowNs());
			if (event.eventType == vr::VREvent_Quit) {
				sys->AcknowledgeQuit_Exiting();
				quit = true;
			}
		}
		int64_t now = share::nowNs();
		if (now >= next_config) {
			next_config = now + 500000000;
#ifdef _WIN32
			const timespec t = changed(config_path);
#else
			st = {};
			const timespec t = stat(config_path.c_str(), &st) == 0 ? st.st_mtim : timespec{};
#endif
			if (t.tv_sec != config_time.tv_sec || t.tv_nsec != config_time.tv_nsec) {
				config_time = t;
				const Config c = Config::parse(readFile(config_path), profile);
				if ((c.px != config.px || c.samples != config.samples) && !gpu->setQuality(c.px, c.samples)) {
					std::fprintf(stderr, "hand view: Vulkan: %s\n", gpu->error.c_str());
					result = 1;
					break;
				}
				config = c;
				std::fprintf(stderr, "hand view: hand-view.conf read again, profile %s%s%s\n", config.profile.c_str(),
				             c.bad.empty() ? "" : ", not understood: ", c.bad.c_str());
			}
		}
		const bool alive = reader.alive(now);
		const bool any = hands[0].visible || hands[1].visible;
		if (!alive && !any) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
			continue;
		}
		// In step with the headset while a hand shows, else now and then.
		if (!any || over->WaitFrameSync(30) != vr::VROverlayError_None) {
			std::this_thread::sleep_for(std::chrono::milliseconds(any ? 8 : 20));
		}

		now = share::nowNs();
		const int64_t t0 = now;
		vr::TrackedDevicePose_t head;
		const float hz = std::max(30.0f, sys->GetFloatTrackedDeviceProperty(0, vr::Prop_DisplayFrequency_Float));
		// The picture is on the panel from the next refresh on.
		const float seen_in = 1.5f / hz;
		sys->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseRawAndUncalibrated, seen_in, &head, 1);
		const bool dashboard = over->IsDashboardVisible();
		const bool off = !config.shownWith(dashboard);
		const uint32_t laser = dashboard ? over->GetPrimaryDashboardDevice() : share::kNoDevice;
		back.put(now, laser, panel.onMenus(now, dashboard, laser, over, sys, models));
		clicks.menu(now, dashboard, laser, hands[0].joints, hands[1].joints, over, sys);
		V eye[2], up;
		if (head.bPoseIsValid) {
			for (int k = 0; k < 2; k++) {
				eye[k] = point(head.mDeviceToAbsoluteTracking,
				               sys->GetEyeToHeadTransform(k == 0 ? vr::Eye_Left : vr::Eye_Right));
			}
			const auto &m = head.mDeviceToAbsoluteTracking.m;
			up = {m[0][1], m[1][1], m[2][1]};
		} else {
			no_head++;
		}
		for (int h = 0; h < 2; h++) {
			Shown &s = hands[h];
			if (alive) {
				(void)reader.get(h, s.joints); // missed (the driver was writing): the last ones, while fresh
				clicks.update(now, h, s.joints, over, sys);
			}
			const bool tracked =
			    alive && s.joints.active != 0 && now - s.joints.stored_ns < 200000000 && config.show[h] && !off;
			V joints[kJoints];
			for (int i = 0; i < kJoints; i++) {
				joints[i] = {s.joints.pos[i][0], s.joints.pos[i][1], s.joints.pos[i][2]};
			}
			for (int k = 0; k < 2; k++) {
				const int joint = k == 0 ? 1 : 10;
				if (tracked && (s.joints.valid & (1u << joint))) {
					s.driver[k].add(s.joints.stored_ns, joints[joint]);
				} else {
					s.driver[k].lost();
				}
			}
			uint32_t valid = s.joints.valid;
			if (tracked) {
				// The hands for the same moment as the head.
				s.even.add(s.joints.at_ns, valid, joints);
				s.even.get(now + (int64_t)(seen_in * 1e9f), valid, joints);
			} else {
				s.even.lost();
			}
			bool show = s.track.update(now, tracked, s.joints.held != 0, valid, joints, config.track) && head.bPoseIsValid &&
			            config.show[h] && !off;
			Bone b[kBones];
			Square sq;
			float clip[2][16];
			if (show && (!bones(rest[h], s.track.shown, b) || !view(s.track.shown, eye, up, sq, clip))) {
				show = false;
				s.near++;
			}
			if (show) {
				Gpu::Image image;
				Look look = {{config.rgb[0], config.rgb[1], config.rgb[2]}, config.opacity, s.track.opacity,
				                   config.tips, config.wrist, {}, config.style};
				if (config.feedback) {
					glowColor(clicks.glowOf(now, h), look.glow);
				}
				if (!gpu->draw(h, b, clip, eye, look, image)) {
					std::fprintf(stderr, "hand view: Vulkan: %s\n", gpu->error.c_str());
					result = 1;
					quit = true;
					break;
				}
				vr::VRVulkanTextureData_t data = {};
				data.m_nImage = (uint64_t)image.image;
				data.m_pDevice = gpu->device;
				data.m_pPhysicalDevice = gpu->physical;
				data.m_pInstance = gpu->instance;
				data.m_pQueue = gpu->queue;
				data.m_nQueueFamilyIndex = gpu->family;
				data.m_nWidth = image.width;
				data.m_nHeight = image.height;
				data.m_nFormat = (uint32_t)Gpu::kFormat;
				data.m_nSampleCount = 1;
				vr::Texture_t tex = {&data, vr::TextureType_Vulkan, vr::ColorSpace_Gamma};
				const vr::EVROverlayError oe = over->SetOverlayTexture(s.overlay, &tex);
				if (oe != vr::VROverlayError_None && s.errors++ == 0) {
					std::fprintf(stderr, "hand view: SetOverlayTexture: %s\n", over->GetOverlayErrorNameFromEnum(oe));
				}
				const V c[4] = {sq.frame.x, sq.frame.y, sq.frame.z, sq.centre};
				vr::HmdMatrix34_t m;
				for (int i = 0; i < 4; i++) {
					m.m[0][i] = c[i].x;
					m.m[1][i] = c[i].y;
					m.m[2][i] = c[i].z;
				}
				over->SetOverlayWidthInMeters(s.overlay, sq.size);
				over->SetOverlayTransformAbsolute(s.overlay, vr::TrackingUniverseRawAndUncalibrated, &m);
				s.draws++;
				if (tracked) {
					s.drawn[0].add(now, s.track.shown.p[1]);
					s.drawn[1].add(now, s.track.shown.p[10]);
				} else {
					s.drawn[0].lost();
					s.drawn[1].lost();
				}
				if (tracked) {
					age_ns += now - s.joints.stored_ns;
					ages++;
				}
			}
			if (show != s.visible) {
				show ? over->ShowOverlay(s.overlay) : over->HideOverlay(s.overlay);
				s.visible = show;
				std::fprintf(stderr, "hand view: %s hand %s\n", h == 0 ? "left" : "right", show ? "shown" : "hidden");
			}
		}
		const int64_t took = share::nowNs() - t0;
		cpu_ns += took;
		worst_ns = std::max(worst_ns, took);
		frames++;
		if (now >= next_report) {
			next_report = now + 10000000000;
			if (hands[0].draws + hands[1].draws > 0) {
				std::fprintf(stderr,
				             "hand view: 10 s: %u passes, drawn L %u R %u, CPU %.2f ms (worst %.1f), GPU %.2f ms a hand, "
				             "joints %.1f ms old, too near L %u R %u, errors L %u R %u, no head %u\n",
				             frames, hands[0].draws, hands[1].draws, cpu_ns * 1e-6 / frames, worst_ns * 1e-6,
				             gpu->gpuMs(), ages > 0 ? age_ns * 1e-6 / ages : 0.0, hands[0].near, hands[1].near,
				             hands[0].errors, hands[1].errors, no_head);
			}
			for (int h = 0; h < 2; h++) {
				Shown &s = hands[h];
				if (s.draws > 0) {
					std::fprintf(stderr,
					             "hand view: %s shake (mm rms off a straight line; -1: none): still: wrist driver %.2f drawn "
					             "%.2f, index tip %.2f / %.2f (%u samples); moving: wrist %.2f / %.2f, index tip %.2f / %.2f "
					             "(%u samples)\n",
					             h == 0 ? "left" : "right", s.driver[0].still.mm(), s.drawn[0].still.mm(), s.driver[1].still.mm(),
					             s.drawn[1].still.mm(), s.driver[0].still.n, s.driver[0].moving.mm(), s.drawn[0].moving.mm(),
					             s.driver[1].moving.mm(), s.drawn[1].moving.mm(), s.driver[0].moving.n);
				}
				for (Shake *k : {&s.driver[0], &s.driver[1], &s.drawn[0], &s.drawn[1]}) {
					k->clear();
				}
				s.draws = s.errors = s.near = 0;
			}
			frames = ages = no_head = 0;
			cpu_ns = worst_ns = age_ns = 0;
		}
	}
	for (Shown &s : hands) {
		over->HideOverlay(s.overlay);
		over->DestroyOverlay(s.overlay);
	}
	vkDeviceWaitIdle(gpu->device);
	std::fprintf(stderr, "hand view: done%s\n", quit && result == 0 ? " (SteamVR closed)" : "");
	// SteamVR's client still refers to the device until its shutdown: the process' end frees it.
	(void)gpu.release();
	return result;
}

} // namespace

int
main(int argc, char **argv)
{
#ifdef _WIN32
	timeBeginPeriod(1); // sleeps of a few ms (until the process ends)
#else
	setvbuf(stderr, nullptr, _IOLBF, 0);
#endif
	signal(SIGINT, [](int) { g_stop = true; });
	signal(SIGTERM, [](int) { g_stop = true; });
	std::string profile = "veil", snapshot_path, config = configDir() + "/PSVR2-DriverKit/hand-view.conf";
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		if (a == "--snapshot" && i + 1 < argc) {
			snapshot_path = argv[++i];
		} else if (a == "--profile" && i + 1 < argc && Config::isProfile(argv[i + 1])) {
			profile = argv[++i];
		} else if (a == "--config" && i + 1 < argc) {
			config = argv[++i];
		} else {
			std::fprintf(stderr, "usage: psvr2-hand-view [--profile veil|shadow|glass|skin|natural|clay|shell|ink] [--config FILE] [--snapshot FILE.ppm]\n");
			return 2;
		}
	}
	return snapshot_path.empty() ? run(config, profile)
	                             : snapshot(snapshot_path.c_str(), Config::parse(readFile(config), profile));
}
