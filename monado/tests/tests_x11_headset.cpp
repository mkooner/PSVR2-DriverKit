// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for getting the PS VR2's display from an X11 desktop (comp_x11_headset.c), with the real libxcb against a
 *         small X server of our own, and through the Vulkan layer as SteamVR's compositor has it.
 */
#include "compositor/main/comp_x11_headset.h"

#include "ovrn_mode_order.hpp"
#include "ovrn_settings.hpp"
#include "ovrn_theater_screen.hpp"
#include "targets/steamvr_psvr2/overlay_rate.h"
#include "targets/steamvr_psvr2/theater_feed.h"

#include <vulkan/vk_layer.h>

#include "catch_amalgamated.hpp"

#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vkGetInstanceProcAddr(VkInstance instance, const char *name);

namespace {

using Bytes = std::vector<uint8_t>;

template <typename T>
void
put(Bytes &b, size_t at, T v)
{
	if (b.size() < at + sizeof(v)) {
		b.resize(at + sizeof(v));
	}
	memcpy(b.data() + at, &v, sizeof(v));
}

template <typename T>
T
get(const Bytes &b, size_t at)
{
	T v = {};
	if (b.size() >= at + sizeof(v)) {
		memcpy(&v, b.data() + at, sizeof(v));
	}
	return v;
}

struct Output
{
	std::string name;
	uint8_t edid[4]; //!< bytes 8 to 11
	uint32_t crtc;   //!< 0: the desktop doesn't use it
};

#define PS_VR2 {0x4d, 0xd9, 0x07, 0xc2}
#define MONITOR {0x1e, 0x6d, 0x06, 0x77}
#define OTHER_SONY {0x4d, 0xd9, 0x01, 0xc2}

//! As much of an X server as RandR needs.
class Server
{
public:
	explicit Server(std::map<uint32_t, Output> outputs, bool refuse = false) : m_outputs(std::move(outputs)), m_refuse(refuse)
	{
		char dir[] = "/tmp/x11-headset-XXXXXX";
		REQUIRE(mkdtemp(dir) != nullptr);
		m_dir = dir;
		m_fd = socket(AF_UNIX, SOCK_STREAM, 0);
		sockaddr_un a = {};
		a.sun_family = AF_UNIX;
		snprintf(a.sun_path, sizeof(a.sun_path), "%s", path().c_str());
		REQUIRE(bind(m_fd, reinterpret_cast<sockaddr *>(&a), sizeof(a)) == 0);
		REQUIRE(listen(m_fd, 8) == 0);
		m_thread = std::thread([this] {
			int c;
			while ((c = accept(m_fd, nullptr, nullptr)) >= 0) {
				serve(c);
				close(c);
			}
		});
	}

	~Server()
	{
		shutdown(m_fd, SHUT_RDWR);
		m_thread.join();
		close(m_fd);
		unlink(path().c_str());
		rmdir(m_dir.c_str());
	}

	std::string
	path() const
	{
		return m_dir + "/X";
	}

	uint32_t
	crtc(uint32_t output)
	{
		std::lock_guard<std::mutex> l(m_lock);
		return m_outputs.at(output).crtc;
	}

	//! As the desktop does.
	void
	turnOn(uint32_t output, uint32_t crtc)
	{
		std::lock_guard<std::mutex> l(m_lock);
		m_outputs.at(output).crtc = crtc;
	}

	std::vector<std::string>
	changes()
	{
		std::lock_guard<std::mutex> l(m_lock);
		return m_changes;
	}

private:
	static bool
	readAll(int c, uint8_t *to, size_t n)
	{
		while (n > 0) {
			const ssize_t r = read(c, to, n);
			if (r <= 0) {
				return false;
			}
			to += r;
			n -= (size_t)r;
		}
		return true;
	}

	static void
	reply(int c, uint16_t sequence, uint8_t data, Bytes b)
	{
		b.resize(std::max<size_t>(32, (b.size() + 3) / 4 * 4));
		b[0] = 1;
		b[1] = data;
		put<uint16_t>(b, 2, sequence);
		put<uint32_t>(b, 4, (uint32_t)(b.size() - 32) / 4);
		(void)!write(c, b.data(), b.size());
	}

	void
	serve(int c)
	{
		uint8_t hello[12];
		if (!readAll(c, hello, sizeof(hello))) {
			return;
		}
		uint16_t name, data;
		memcpy(&name, hello + 6, 2);
		memcpy(&data, hello + 8, 2);
		Bytes auth((name + 3u) / 4 * 4 + (data + 3u) / 4 * 4);
		if (!readAll(c, auth.data(), auth.size())) {
			return;
		}
		Bytes b;
		put<uint8_t>(b, 0, 1);
		put<uint16_t>(b, 2, 11);
		put<uint32_t>(b, 12, 0x200000); // ids
		put<uint32_t>(b, 16, 0x1fffff);
		put<uint16_t>(b, 26, 0xffff);
		put<uint8_t>(b, 28, 1); // screens
		put<uint8_t>(b, 34, 8);
		put<uint8_t>(b, 35, 255);
		put<uint32_t>(b, 40, 77); // the screen's root window
		b.resize(80);
		put<uint16_t>(b, 6, (uint16_t)((b.size() - 8) / 4));
		(void)!write(c, b.data(), b.size());

		for (uint16_t sequence = 1;; sequence++) {
			uint8_t head[4];
			if (!readAll(c, head, sizeof(head))) {
				return;
			}
			uint16_t length;
			memcpy(&length, head + 2, 2);
			Bytes q(head, head + 4);
			q.resize(length * 4u);
			if (!readAll(c, q.data() + 4, q.size() - 4)) {
				return;
			}
			answer(c, sequence, q);
		}
	}

	void
	answer(int c, uint16_t sequence, const Bytes &q)
	{
		std::lock_guard<std::mutex> l(m_lock);
		Bytes b;
		const uint32_t id = get<uint32_t>(q, 4);
		if (q[0] == 98) { // QueryExtension
			put<uint8_t>(b, 8, 1);
			put<uint8_t>(b, 9, 140);
			return reply(c, sequence, 0, b);
		}
		if (q[0] == 16) { // InternAtom
			put<uint32_t>(b, 8, 300);
			return reply(c, sequence, 0, b);
		}
		if (q[0] != 140) {
			return;
		}
		switch (q[1]) {
		case 0: // QueryVersion
			put<uint32_t>(b, 8, 1);
			put<uint32_t>(b, 12, 6);
			return reply(c, sequence, 0, b);
		case 25: { // GetScreenResourcesCurrent
			put<uint32_t>(b, 12, 5);
			put<uint16_t>(b, 18, (uint16_t)m_outputs.size());
			size_t at = 32;
			for (const auto &o : m_outputs) {
				put<uint32_t>(b, at, o.first);
				at += 4;
			}
			return reply(c, sequence, 0, b);
		}
		case 9: { // GetOutputInfo
			const Output &o = m_outputs.at(id);
			put<uint32_t>(b, 12, o.crtc);
			put<uint16_t>(b, 34, (uint16_t)o.name.size());
			b.insert(b.end(), o.name.begin(), o.name.end());
			return reply(c, sequence, 0, b);
		}
		case 15: { // GetOutputProperty
			put<uint32_t>(b, 16, 128);
			b.resize(32 + 128);
			memcpy(b.data() + 32 + 8, m_outputs.at(id).edid, 4);
			return reply(c, sequence, 8, b);
		}
		case 20: { // GetCrtcInfo
			put<int16_t>(b, 12, 100);
			put<uint32_t>(b, 20, 55);
			put<uint16_t>(b, 24, 1);
			size_t n = 0;
			b.resize(32);
			for (const auto &o : m_outputs) {
				if (o.second.crtc == id) {
					put<uint32_t>(b, 32 + 4 * n++, o.first);
				}
			}
			put<uint16_t>(b, 28, (uint16_t)n);
			return reply(c, sequence, 0, b);
		}
		case 21: { // SetCrtcConfig
			std::stringstream s;
			s << "crtc " << id << " mode " << get<uint32_t>(q, 20) << " x " << get<int16_t>(q, 16) << " outputs";
			std::vector<uint32_t> on;
			for (size_t at = 28; at < q.size(); at += 4) {
				on.push_back(get<uint32_t>(q, at));
				s << " " << on.back();
			}
			m_changes.push_back(s.str());
			if (!m_refuse) {
				for (auto &o : m_outputs) {
					if (o.second.crtc == id) {
						o.second.crtc = 0;
					}
				}
				for (uint32_t o : on) {
					m_outputs.at(o).crtc = id;
				}
			}
			return reply(c, sequence, m_refuse ? 3 : 0, b);
		}
		default: return;
		}
	}

	std::mutex m_lock;
	std::map<uint32_t, Output> m_outputs;
	const bool m_refuse;
	std::vector<std::string> m_changes;
	std::string m_dir;
	int m_fd = -1;
	std::thread m_thread;
};

std::vector<std::string> g_log;
void
keep(const char *line)
{
	g_log.push_back(line);
}

//! vkAcquireXlibDisplayEXT: fails while the desktop uses the headset.
struct Vulkan
{
	Server *server;
	uint32_t headset;
	int again = 0; //!< so many times the desktop turns it on right before the call
	int fails = 0; //!< with this, whatever the desktop does
	int calls = 0;

	static int
	take(void *ptr)
	{
		Vulkan &v = *static_cast<Vulkan *>(ptr);
		v.calls++;
		if (v.again > 0) {
			v.again--;
			v.server->turnOn(v.headset, 12);
		}
		if (v.fails != 0) {
			return v.fails;
		}
		return v.server->crtc(v.headset) != 0 ? -3 : 0;
	}
};

int64_t
ms_since(std::chrono::steady_clock::time_point t)
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
}

//! SteamVR's log, as the driver gets it.
struct SteamVrLog : vr::IVRDriverLog, vr::IVRDriverContext
{
	std::string text;

	void
	Log(const char *line) override
	{
		text += line;
	}
	void *
	GetGenericInterface(const char *name, vr::EVRInitError *error) override
	{
		if (error != nullptr) {
			*error = vr::VRInitError_None;
		}
		return strcmp(name, vr::IVRDriverLog_Version) == 0 ? static_cast<vr::IVRDriverLog *>(this) : nullptr;
	}
	vr::DriverHandle_t
	GetDriverHandle() override
	{
		return 1;
	}
};

// The next layer down, for the layer's test.
Vulkan *g_vulkan = nullptr;
void *g_key = &g_key;
struct Handle
{
	void *key;
} g_instance{&g_key}, g_gpu{&g_key};
bool g_extension = true;

VKAPI_ATTR VkResult VKAPI_CALL
next_acquire(VkPhysicalDevice, void *, VkDisplayKHR)
{
	return (VkResult)Vulkan::take(g_vulkan);
}
VKAPI_ATTR VkResult VKAPI_CALL
next_create(const VkInstanceCreateInfo *, const VkAllocationCallbacks *, VkInstance *out)
{
	*out = reinterpret_cast<VkInstance>(&g_instance);
	return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL
next_destroy(VkInstance, const VkAllocationCallbacks *)
{}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
next_gipa(VkInstance, const char *name)
{
	if (strcmp(name, "vkCreateInstance") == 0) {
		return reinterpret_cast<PFN_vkVoidFunction>(next_create);
	}
	if (strcmp(name, "vkDestroyInstance") == 0) {
		return reinterpret_cast<PFN_vkVoidFunction>(next_destroy);
	}
	if (strcmp(name, "vkAcquireXlibDisplayEXT") == 0 && g_extension) {
		return reinterpret_cast<PFN_vkVoidFunction>(next_acquire);
	}
	return nullptr;
}

} // namespace

TEST_CASE("the desktop uses the PS VR2 as a monitor")
{
	g_log.clear();
	SECTION("it's turned off there, the monitor isn't touched")
	{
		Server s({{1, {"DP-0", MONITOR, 11}}, {4, {"DP-4", PS_VR2, 12}}});
		Vulkan v{&s, 4};
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == 0);
		CHECK(v.calls == 1);
		CHECK(s.crtc(1) == 11);
		CHECK(s.changes() == std::vector<std::string>{"crtc 12 mode 0 x 0 outputs"});
		REQUIRE(g_log.size() == 2);
		CHECK(g_log[0] == "X11: the desktop uses the PS VR2 (DP-4) as a monitor: turned off there, for VR");
		CHECK(g_log[1].find("was taken for VR") != std::string::npos);
	}
	SECTION("the desktop turns it on again, three times")
	{
		Server s({{1, {"DP-0", MONITOR, 11}}, {4, {"DP-4", PS_VR2, 0}}});
		Vulkan v{&s, 4, 3};
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == 0);
		CHECK(v.calls == 4);
		CHECK(s.changes().size() == 3);
		CHECK(s.crtc(1) == 11);
	}
	SECTION("mirrored: the monitor keeps its picture")
	{
		Server s({{1, {"DP-0", MONITOR, 11}}, {4, {"DP-4", PS_VR2, 11}}});
		Vulkan v{&s, 4};
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == 0);
		CHECK(s.changes() == std::vector<std::string>{"crtc 11 mode 55 x 100 outputs 1"});
		CHECK(s.crtc(1) == 11);
		CHECK(s.crtc(4) == 0);
	}
	SECTION("the X server refuses")
	{
		Server s({{4, {"DP-4", PS_VR2, 12}}}, true);
		Vulkan v{&s, 4};
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == -3);
		REQUIRE(!g_log.empty());
		CHECK(g_log[0].find("couldn't turn it off") != std::string::npos);
	}
	SECTION("it can't be taken for long: given up, and said")
	{
		Server s({{4, {"DP-4", PS_VR2, 12}}});
		Vulkan v{&s, 4, 1000000};
		const auto t = std::chrono::steady_clock::now();
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == -3);
		CHECK(ms_since(t) >= 3000);
		CHECK(ms_since(t) < 4000);
		CHECK(g_log.back().find("still couldn't be taken") != std::string::npos);
	}
}

TEST_CASE("nothing to free")
{
	g_log.clear();
	SECTION("the desktop doesn't use it: one call, nothing changed")
	{
		Server s({{1, {"DP-0", MONITOR, 11}}, {4, {"DP-4", PS_VR2, 0}}});
		Vulkan v{&s, 4};
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == 0);
		CHECK(v.calls == 1);
		CHECK(s.changes().empty());
		CHECK(g_log.empty());
	}
	SECTION("other monitors, another one from Sony too, and a display that can't be taken: not touched")
	{
		Server s({{1, {"DP-0", MONITOR, 11}}, {2, {"DP-1", OTHER_SONY, 12}}});
		Vulkan v{&s, 1};
		v.fails = -3;
		const auto t = std::chrono::steady_clock::now();
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == -3);
		CHECK(ms_since(t) < 1000);
		CHECK(s.changes().empty());
		CHECK(g_log.empty());
	}
	SECTION("another error comes back at once")
	{
		Server s({{4, {"DP-4", PS_VR2, 0}}});
		Vulkan v{&s, 4};
		v.fails = -1;
		CHECK(x11_headset_take(s.path().c_str(), Vulkan::take, &v, keep) == -1);
		CHECK(v.calls == 1);
	}
	SECTION("no X server: the call as it is")
	{
		CHECK(x11_headset_free("/tmp/no-such-x-server", keep) == -1);
		Server s({{4, {"DP-4", PS_VR2, 12}}});
		Vulkan v{&s, 4};
		CHECK(x11_headset_take("/tmp/no-such-x-server", Vulkan::take, &v, keep) == -3);
		CHECK(v.calls == 1);
		CHECK(s.changes().empty());
	}
}

TEST_CASE("through the layer, in SteamVR's compositor")
{
	char dir[] = "/tmp/x11-layer-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	// Where the driver writes the wanted rate and the layer reads it: the home folder, which Steam's runtime container
	// (the driver) and the host (vrcompositor) share.
	const std::string ours = std::string(dir) + "/.local/state/psvr2-driverkit";
	REQUIRE(mkdir((std::string(dir) + "/.local").c_str(), 0700) == 0);
	REQUIRE(mkdir((std::string(dir) + "/.local/state").c_str(), 0700) == 0);
	REQUIRE(mkdir(ours.c_str(), 0700) == 0);
	std::ofstream(ours + "/steamvr-refresh-hz") << "119.880\n";
	Server s({{1, {"DP-0", MONITOR, 11}}, {4, {"DP-4", PS_VR2, 12}}});
	Vulkan v{&s, 4, 1};
	g_vulkan = &v;
	setenv("HOME", dir, 1);
	setenv("DISPLAY", s.path().c_str(), 1);

	VkLayerInstanceLink link = {};
	link.pfnNextGetInstanceProcAddr = next_gipa;
	VkLayerInstanceCreateInfo chain = {};
	chain.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
	chain.function = VK_LAYER_LINK_INFO;
	chain.u.pLayerInfo = &link;
	VkInstanceCreateInfo info = {};
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pNext = &chain;
	VkInstance instance = VK_NULL_HANDLE;
	auto create = reinterpret_cast<PFN_vkCreateInstance>(vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
	REQUIRE(create(&info, nullptr, &instance) == VK_SUCCESS);

	REQUIRE(prctl(PR_SET_NAME, "vrcompositor") == 0); // the layer goes by it
	using Acquire = VkResult(VKAPI_PTR *)(VkPhysicalDevice, void *, VkDisplayKHR);
	auto acquire = reinterpret_cast<Acquire>(vkGetInstanceProcAddr(instance, "vkAcquireXlibDisplayEXT"));
	REQUIRE(acquire != nullptr);
	CHECK(acquire != next_acquire);
	CHECK(acquire(reinterpret_cast<VkPhysicalDevice>(&g_gpu), nullptr, VK_NULL_HANDLE) == VK_SUCCESS);
	CHECK(s.crtc(4) == 0);
	CHECK(s.crtc(1) == 11);

	std::stringstream told;
	told << std::ifstream(ours + "/display.log").rdbuf();
	CHECK(told.str().find("(DP-4) as a monitor: turned off there") != std::string::npos);
	CHECK(told.str().find("was taken for VR") != std::string::npos);

	// The driver puts it in SteamVR's log, each line once.
	SteamVrLog log;
	vr::VRDriverContext() = &log;
	vr::OpenVRInternal_ModuleServerDriverContext().Clear(); // it keeps the log of the test before
	ovrn::mode_order_forward_log(1000000000);
	CHECK(log.text.find("ovrn: SteamVR's compositor: X11: the desktop uses the PS VR2 (DP-4)") != std::string::npos);
	const std::string once = log.text;
	std::ofstream(ours + "/display.log", std::ios::app) << "half a li";
	ovrn::mode_order_forward_log(3000000000);
	CHECK(log.text == once);
	std::ofstream(ours + "/display.log", std::ios::app) << "ne\n";
	ovrn::mode_order_forward_log(3500000000); // not a second later yet
	CHECK(log.text == once);
	ovrn::mode_order_forward_log(5000000000);
	CHECK(log.text == once + "ovrn: SteamVR's compositor: half a line\n");
	vr::VRDriverContext() = nullptr;

	// Without the extension (Wayland) there is nothing to call.
	reinterpret_cast<PFN_vkDestroyInstance>(vkGetInstanceProcAddr(instance, "vkDestroyInstance"))(instance, nullptr);
	g_extension = false;
	link.pNext = nullptr;
	chain.u.pLayerInfo = &link;
	REQUIRE(create(&info, nullptr, &instance) == VK_SUCCESS);
	CHECK(vkGetInstanceProcAddr(instance, "vkAcquireXlibDisplayEXT") == nullptr);
	g_vulkan = nullptr;
	for (const char *f : {"/steamvr-refresh-hz", "/display.log"}) {
		unlink((ours + f).c_str());
	}
	rmdir(ours.c_str());
	rmdir((std::string(dir) + "/.local/state").c_str());
	rmdir((std::string(dir) + "/.local").c_str());
	rmdir(dir);
}

/*
 * New pictures a second per screen (overlay_rate.c): a fake device whose debug-label function the counter wraps, the
 * compositor's "MIP Gen (<screen>)" labels for a flat game's screen a known number of times each second, other labels
 * that aren't screens, and the 5 s line.
 */
namespace {
std::vector<std::string> g_rate_lines;
int g_next_labels = 0;
VKAPI_ATTR void VKAPI_CALL
fake_begin_label(VkCommandBuffer, const VkDebugUtilsLabelEXT *)
{
	g_next_labels++;
}
void
rate_line(const char *line)
{
	g_rate_lines.emplace_back(line);
}
} // namespace

TEST_CASE("the theater screen's settings reach SteamVR's compositor")
{
	char dir[] = "/tmp/theater-setting-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string home = dir, old_home = getenv("HOME") != nullptr ? getenv("HOME") : "";
	const char *xdg = getenv("XDG_CONFIG_HOME");
	const std::string old_xdg = xdg != nullptr ? xdg : "";
	setenv("HOME", dir, 1);
	unsetenv("XDG_CONFIG_HOME");
	unsetenv("OVRN_THEATER_FULL_RATE");
	SteamVrLog log;
	vr::VRDriverContext() = &log;
	vr::OpenVRInternal_ModuleServerDriverContext().Clear(); // it keeps the log of the test before
	const std::string file = home + "/.local/state/psvr2-driverkit/theater-feed";
	REQUIRE(ovrn::mode_order_mkdirs(home + "/.config/PSVR2-DriverKit/settings.conf"));

	CHECK(ovrn::theater_full_rate_wanted()); // always, unless a start turns it off
	setenv("OVRN_THEATER_FULL_RATE", "0", 1);
	CHECK_FALSE(ovrn::theater_full_rate_wanted());
	unsetenv("OVRN_THEATER_FULL_RATE");

	CHECK_FALSE(ovrn::theater_gamepad_wanted()); // no settings file: off
	std::ofstream(home + "/.config/PSVR2-DriverKit/settings.conf") << "DIRECT_MODE=0\nTHEATER_GAMEPAD=1\n";
	CHECK(ovrn::theater_gamepad_wanted());
	ovrn::theater_feed_setup(true, true);
	CHECK(ovrn::mode_order_read(file) == "valve.steam.desktopgame\n");
	ovrn::theater_feed_setup(false, true); // only the gamepad: the layer watches the screen
	CHECK(ovrn::mode_order_read(file) == "valve.steam.desktopgame\n\nwatch\n");
	ovrn::theater_feed_setup(false, false); // turned off: the last session's goes
	CHECK(access(file.c_str(), F_OK) != 0);

	vr::VRDriverContext() = nullptr;
	setenv("HOME", old_home.c_str(), 1);
	if (xdg != nullptr) {
		setenv("XDG_CONFIG_HOME", old_xdg.c_str(), 1);
	}
	unlink((home + "/.config/PSVR2-DriverKit/settings.conf").c_str());
	for (const char *d : {"/.config/PSVR2-DriverKit", "/.config", "/.local/state/psvr2-driverkit", "/.local/state", "/.local", ""}) {
		rmdir((home + d).c_str());
	}
}

TEST_CASE("only a game in theater mode runs free of Steam's capture")
{
	char dir[] = "/tmp/theater-mode-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string home = dir, state = home + "/.local/state/psvr2-driverkit";
	const std::string feed = state + "/theater-feed", screen = state + "/theater-screen";
	const char *key = "valve.steam.desktopgame.";
	const auto show = [&](const std::string &id) { REQUIRE(ovrn::mode_order_write(screen, key + id + "\n1\n")); };
	// What a game Steam starts with this ID gets, in a process of its own.
	const auto gets_switch = [&](const char *id) {
		const pid_t pid = fork();
		if (pid == 0) {
			setenv("HOME", dir, 1);
			unsetenv("SteamStreamingAllowGameVsync");
			id != nullptr ? setenv("SteamGameId", id, 1) : unsetenv("SteamGameId");
			tf_game_unpaced(nullptr);
			_exit(getenv("SteamStreamingAllowGameVsync") != nullptr ? 1 : 0);
		}
		int status = -1;
		REQUIRE(pid > 0);
		REQUIRE(waitpid(pid, &status, 0) == pid);
		REQUIRE(WIFEXITED(status));
		return WEXITSTATUS(status) == 1;
	};
	REQUIRE(ovrn::mode_order_write(feed, "valve.steam.desktopgame\n"));

	CHECK_FALSE(gets_switch("1145360")); // no theater: nobody, flat or VR
	CHECK_FALSE(gets_switch("438100"));
	show("1145360");
	CHECK(gets_switch("1145360"));
	CHECK_FALSE(gets_switch("438100"));  // a VR game while another game's screen is up
	CHECK_FALSE(gets_switch("145360"));  // only ends like it
	CHECK_FALSE(gets_switch("11453601")); // only starts like it
	CHECK_FALSE(gets_switch(nullptr));   // not started by Steam
	show("4207589967"); // a game added to Steam by hand: its SteamGameId is 4207589967 << 32 | 0x02000000
	CHECK(gets_switch("18071461303276273664"));
	CHECK_FALSE(gets_switch("18071461298981306368")); // another one, without a screen (4207589966)
	REQUIRE(ovrn::mode_order_write(feed, "valve.steam.desktopgame\n\nwatch\n"));
	CHECK_FALSE(gets_switch("18071461303276273664")); // only the gamepad is on
	REQUIRE(ovrn::mode_order_write(feed, "valve.steam.desktopgame\n"));
	const timespec old[2] = {{time(nullptr) - 10, 0}, {time(nullptr) - 10, 0}};
	REQUIRE(utimensat(AT_FDCWD, screen.c_str(), old, 0) == 0);
	CHECK_FALSE(gets_switch("18071461303276273664")); // left behind by a compositor that crashed

	unlink(feed.c_str());
	unlink(screen.c_str());
	for (const char *d : {"/.local/state/psvr2-driverkit", "/.local/state", "/.local", ""}) {
		rmdir((home + d).c_str());
	}
}

TEST_CASE("a flat game is on Steam's theater screen")
{
	char dir[] = "/tmp/theater-screen-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string d = dir, file = d + "/screen", proc = d + "/proc";
	const auto process = [&](const char *pid, const std::string &line) {
		REQUIRE(ovrn::mode_order_write(proc + "/" + pid + "/cmdline", line));
	};
	const auto args = [](const char *a, const char *b, const char *c) {
		return std::string(a) + '\0' + b + '\0' + c + '\0' + "--" + '\0';
	};
	const auto screen = [&](const char *seen) {
		REQUIRE(ovrn::mode_order_write(file, std::string("valve.steam.desktopgame.1145360\n") + seen + "\n"));
	};
	const int64_t s = 1000000000;
	process("10", args("/x/reaper", "SteamLaunch", "AppId=250820")); // SteamVR
	process("11", args("/x/reaper", "SteamLaunch", "AppId=11453601")); // starts like it, another game
	process("12", args("/x/reaper", "SteamLaunch", "AppId=1145360"));

	ovrn::TheaterScreen t(file, proc);
	CHECK_FALSE(t.up(0)); // no screen
	screen("1");
	CHECK(t.up(1 * s));
	screen("0");
	CHECK(t.up(9 * s)); // a still picture: the game runs, its buttons stay its own
	unlink((proc + "/12/cmdline").c_str());
	CHECK_FALSE(t.up(10 * s)); // it ended; the screen's images are still there
	screen("1");
	CHECK_FALSE(t.up(12 * s)); // and its last pictures don't count
	process("13", args("/x/reaper", "SteamLaunch", "AppId=1145360"));
	CHECK(t.up(14 * s)); // started again

	const timespec old[2] = {{time(nullptr) - 10, 0}, {time(nullptr) - 10, 0}};
	REQUIRE(utimensat(AT_FDCWD, file.c_str(), old, 0) == 0);
	CHECK_FALSE(t.up(15 * s)); // the compositor crashed and left the file

	// A game Steam runs some other way: what the compositor sees decides.
	REQUIRE(ovrn::mode_order_write(file, "valve.steam.desktopgame.77\n1\n"));
	ovrn::TheaterScreen other(file, proc);
	CHECK(other.up(1 * s));
	REQUIRE(ovrn::mode_order_write(file, "valve.steam.desktopgame.77\n0\n"));
	CHECK_FALSE(other.up(2 * s));

	// What SteamVR runs as its scene: a VR game, or something of its own.
	process("20", "/s/common/SteamVR/tools/steamvr_environments/game/bin/linuxsteamrt64/steamtours" + std::string(1, '\0'));
	process("21", "Z:\\s\\common\\VRChat\\VRChat.exe" + std::string(1, '\0'));
	CHECK_FALSE(ovrn::scene_is_vr_game(0, proc));
	CHECK_FALSE(ovrn::scene_is_vr_game(20, proc)); // SteamVR Home
	CHECK(ovrn::scene_is_vr_game(21, proc));
	CHECK(ovrn::scene_is_vr_game(22, proc)); // can't be looked up

	for (const char *p : {"10", "11", "12", "13", "20", "21"}) {
		unlink((proc + "/" + p + "/cmdline").c_str());
		rmdir((proc + "/" + p).c_str());
	}
	unlink(file.c_str());
	rmdir(proc.c_str());
	rmdir(dir);
}

TEST_CASE("new pictures a second per screen, in SteamVR's compositor")
{
	void *table = &table; // a dispatchable object is a pointer to its dispatch table; device and command buffer share it
	struct
	{
		void *t;
	} dev_obj = {table}, cmd_obj = {table};
	VkDevice device = reinterpret_cast<VkDevice>(&dev_obj);
	VkCommandBuffer cmd = reinterpret_cast<VkCommandBuffer>(&cmd_obj);
	auto inner = reinterpret_cast<PFN_vkVoidFunction>(fake_begin_label);
	char dir[] = "/tmp/ofr_label_XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string old_home = getenv("HOME") != nullptr ? getenv("HOME") : "";
	setenv("HOME", dir, 1);
	const std::string state = std::string(dir) + "/.local/state/psvr2-driverkit";
	const std::string trigger = state + "/present-rate";

	SECTION("anywhere else, nothing is wrapped")
	{
		ofr_reset_for_tests();
		REQUIRE(prctl(PR_SET_NAME, "someapp") == 0);
		CHECK(ofr_device_proc(device, "vkCmdBeginDebugUtilsLabelEXT", inner, rate_line) == inner);
	}
	SECTION("without the trigger file, handed through")
	{
		ofr_reset_for_tests();
		REQUIRE(prctl(PR_SET_NAME, "vrcompositor") == 0);
		CHECK(ofr_device_proc(device, "vkCmdBeginDebugUtilsLabelEXT", inner, rate_line) == inner);
	}
	SECTION("a game's screen at its rate, second by second")
	{
		REQUIRE(system(("mkdir -p " + state + " && touch " + trigger).c_str()) == 0);
		ofr_reset_for_tests();
		g_rate_lines.clear();
		g_next_labels = 0;
		REQUIRE(prctl(PR_SET_NAME, "vrcompositor") == 0);
		auto begin = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
		    ofr_device_proc(device, "vkCmdBeginDebugUtilsLabelEXT", inner, rate_line));
		REQUIRE(reinterpret_cast<void *>(begin) != reinterpret_cast<void *>(fake_begin_label));
		CHECK(ofr_device_proc(device, "vkCmdDraw", inner, rate_line) == inner); // nothing else is wrapped

		VkDebugUtilsLabelEXT game = {}, bar = {}, other = {};
		game.sType = bar.sType = other.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
		game.pLabelName = "MIP Gen (Wronski) valve.steam.desktop";
		bar.pLabelName = "MIP Gen (valve.steam.gamepadui.bar)";
		other.pLabelName = "Mip downsample";
		const int64_t t0 = 1000LL * 1000000000;
		const int per_second[1] = {30};
		int calls = 0;
		for (int sec = 0; sec < 1; sec++) {
			for (int i = 0; i < per_second[sec]; i++) {
				ofr_set_time_for_tests(t0 + sec * 1000000000LL + i * 30000000LL);
				begin(cmd, &game);
				begin(cmd, &other);
				calls += 2;
			}
			begin(cmd, &bar);
			calls++;
		}
		CHECK(g_next_labels == calls); // every label still reaches the next layer
		CHECK(g_rate_lines.empty());   // nothing until the 5 s are over
		ofr_set_time_for_tests(t0 + 1000000000LL + 1000);
		begin(cmd, &game);
		REQUIRE(g_rate_lines.size() == 1);
		CHECK(g_rate_lines[0] ==
		      "new pictures a second by screen (1 s): valve.steam.desktop 30; valve.steam.gamepadui.bar 1");
		ofr_reset_for_tests();
	}
	ofr_reset_for_tests();
	unlink(trigger.c_str());
	REQUIRE(system(("rm -rf " + std::string(dir)).c_str()) == 0);
	setenv("HOME", old_home.c_str(), 1);
}

/*
 * Frames presented a second in a game (overlay_rate.c): vkQueuePresentKHR wrapped only outside vrcompositor and only
 * while the trigger file exists, counted per second, one line per 5 s, every present still handed on.
 */
namespace {
int g_presents_passed = 0;
VKAPI_ATTR VkResult VKAPI_CALL
fake_present(VkQueue, const VkPresentInfoKHR *)
{
	g_presents_passed++;
	return VK_SUCCESS;
}
} // namespace

TEST_CASE("frames presented a second in a game, with the trigger file")
{
	void *table = &table;
	struct
	{
		void *t;
	} dev_obj = {table}, queue_obj = {table};
	VkDevice device = reinterpret_cast<VkDevice>(&dev_obj);
	VkQueue queue = reinterpret_cast<VkQueue>(&queue_obj);
	auto inner = reinterpret_cast<PFN_vkVoidFunction>(fake_present);
	char dir[] = "/tmp/ofr_present_XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string old_home = getenv("HOME") != nullptr ? getenv("HOME") : "";
	setenv("HOME", dir, 1);
	const std::string state = std::string(dir) + "/.local/state/psvr2-driverkit";
	const std::string trigger = state + "/present-rate";
	REQUIRE(prctl(PR_SET_NAME, "Hades.exe") == 0);

	SECTION("without the trigger file, handed through")
	{
		ofr_reset_for_tests();
		CHECK(ofr_device_proc(device, "vkQueuePresentKHR", inner, rate_line) == inner);
	}
	SECTION("with it, counted second by second")
	{
		REQUIRE(system(("mkdir -p " + state + " && touch " + trigger).c_str()) == 0);
		ofr_reset_for_tests();
		g_rate_lines.clear();
		g_presents_passed = 0;
		auto present = reinterpret_cast<PFN_vkQueuePresentKHR>(
		    ofr_device_proc(device, "vkQueuePresentKHR", inner, rate_line));
		REQUIRE(reinterpret_cast<void *>(present) != reinterpret_cast<void *>(fake_present));
		CHECK(ofr_device_proc(device, "vkCmdBeginDebugUtilsLabelEXT", inner, rate_line) == inner); // game: no labels
		const int64_t t0 = 2000LL * 1000000000;
		const int per_second[1] = {60};
		int calls = 0;
		for (int sec = 0; sec < 1; sec++) {
			for (int i = 0; i < per_second[sec]; i++) {
				ofr_set_time_for_tests(t0 + sec * 1000000000LL + i * 16000000LL);
				CHECK(present(queue, nullptr) == VK_SUCCESS);
				calls++;
			}
		}
		CHECK(g_presents_passed == calls);
		CHECK(g_rate_lines.empty());
		ofr_set_time_for_tests(t0 + 1000000000LL + 1000);
		present(queue, nullptr);
		REQUIRE(g_rate_lines.size() == 1);
		CHECK(g_rate_lines[0] == "frames presented a second by Hades.exe (pid " + std::to_string(getpid()) +
		                             ", 1 s): 60");
	}
	ofr_reset_for_tests();
	unlink(trigger.c_str());
	REQUIRE(system(("rm -rf " + std::string(dir)).c_str()) == 0);
	setenv("HOME", old_home.c_str(), 1);
}
