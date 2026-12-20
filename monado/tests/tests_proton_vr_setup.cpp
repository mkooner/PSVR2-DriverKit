// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for DriverKit's Proton VR setup (targets/proton_vr_setup): the library loaded and asked the way
 *         Proton's VR setup does (vrclient_x64/unixlib.cpp, vrclient_init + vrclient_init_registry), through Proton's
 *         own declarations of the two interfaces, so a slot in the wrong place fails here.
 *
 * The library under test is built with its own socket name (see tests/CMakeLists.txt): the test listens on that one, so
 * a running monado-service is never touched and doesn't change the results.
 */

#include "catch_amalgamated.hpp"

#include <dlfcn.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

extern "C" bool
proton_vr_setup_monado_listening(const char *proc_net_unix);

/*
 * Proton's declarations (vrclient_x64/unix_private_generated.h, Proton 11): the order is what matters, the argument
 * types are Proton's with its structs as pointers. Not in an unnamed namespace: with no class of the test's own
 * deriving from them, the optimizer would then call the pure virtual functions themselves (Proton's are in a shared
 * header too).
 */
namespace proton_decl {

struct HmdColor
{
	float r, g, b, a;
};

struct u_IVRClientCore_IVRClientCore_003
{
	virtual uint32_t
	Init(uint32_t, const char *) = 0;
	virtual void
	Cleanup() = 0;
	virtual uint32_t
	IsInterfaceVersionValid(const char *) = 0;
	virtual void *
	GetGenericInterface(const char *, uint32_t *) = 0;
	virtual int8_t
	BIsHmdPresent() = 0;
	virtual const char *
	GetEnglishStringForHmdError(uint32_t) = 0;
	virtual const char *
	GetIDForVRInitError(uint32_t) = 0;
};

struct u_IVRCompositor_IVRCompositor_028
{
	virtual void
	SetTrackingSpace(uint32_t) = 0;
	virtual uint32_t
	GetTrackingSpace() = 0;
	virtual uint32_t
	WaitGetPoses(void *, uint32_t, void *, uint32_t) = 0;
	virtual uint32_t
	GetLastPoses(void *, uint32_t, void *, uint32_t) = 0;
	virtual uint32_t
	GetLastPoseForTrackedDeviceIndex(uint32_t, void *, void *) = 0;
	virtual uint32_t
	Submit(uint32_t, const void *, const void *, uint32_t) = 0;
	virtual uint32_t
	SubmitWithArrayIndex(uint32_t, const void *, uint32_t, const void *, uint32_t) = 0;
	virtual void
	ClearLastSubmittedFrame() = 0;
	virtual void
	PostPresentHandoff() = 0;
	virtual int8_t
	GetFrameTiming(void *, uint32_t) = 0;
	virtual uint32_t
	GetFrameTimings(void *, uint32_t) = 0;
	virtual float
	GetFrameTimeRemaining() = 0;
	virtual void
	GetCumulativeStats(void *, uint32_t) = 0;
	virtual void
	FadeToColor(float, float, float, float, float, int8_t) = 0;
	virtual HmdColor
	GetCurrentFadeColor(int8_t) = 0;
	virtual void
	FadeGrid(float, int8_t) = 0;
	virtual float
	GetCurrentGridAlpha() = 0;
	virtual uint32_t
	SetSkyboxOverride(const void *, uint32_t) = 0;
	virtual void
	ClearSkyboxOverride() = 0;
	virtual void
	CompositorBringToFront() = 0;
	virtual void
	CompositorGoToBack() = 0;
	virtual void
	CompositorQuit() = 0;
	virtual int8_t
	IsFullscreen() = 0;
	virtual uint32_t
	GetCurrentSceneFocusProcess() = 0;
	virtual uint32_t
	GetLastFrameRenderer() = 0;
	virtual int8_t
	CanRenderScene() = 0;
	virtual void
	ShowMirrorWindow() = 0;
	virtual void
	HideMirrorWindow() = 0;
	virtual int8_t
	IsMirrorWindowVisible() = 0;
	virtual void
	CompositorDumpImages() = 0;
	virtual int8_t
	ShouldAppRenderWithLowResources() = 0;
	virtual void
	ForceInterleavedReprojectionOn(int8_t) = 0;
	virtual void
	ForceReconnectProcess() = 0;
	virtual void
	SuspendRendering(int8_t) = 0;
	virtual uint32_t
	GetMirrorTextureD3D11(uint32_t, void *, void **) = 0;
	virtual void
	ReleaseMirrorTextureD3D11(void *) = 0;
	virtual uint32_t
	GetMirrorTextureGL(uint32_t, uint32_t *, void **) = 0;
	virtual int8_t
	ReleaseSharedGLTexture(uint32_t, void *) = 0;
	virtual void
	LockGLSharedTextureForAccess(void *) = 0;
	virtual void
	UnlockGLSharedTextureForAccess(void *) = 0;
	virtual uint32_t
	GetVulkanInstanceExtensionsRequired(char *, uint32_t) = 0;
	virtual uint32_t
	GetVulkanDeviceExtensionsRequired(void *, char *, uint32_t) = 0;
	virtual void
	SetExplicitTimingMode(uint32_t) = 0;
	virtual uint32_t
	SubmitExplicitTimingData() = 0;
	virtual int8_t
	IsMotionSmoothingEnabled() = 0;
	virtual int8_t
	IsMotionSmoothingSupported() = 0;
	virtual int8_t
	IsCurrentSceneFocusAppLoading() = 0;
	virtual uint32_t
	SetStageOverride_Async(const char *, const void *, const void *, uint32_t) = 0;
	virtual void
	ClearStageOverride() = 0;
	virtual int8_t
	GetCompositorBenchmarkResults(void *, uint32_t) = 0;
	virtual uint32_t
	GetLastPosePredictionIDs(uint32_t *, uint32_t *) = 0;
	virtual uint32_t
	GetPosesForFrame(uint32_t, void *, uint32_t) = 0;
};

} // namespace proton_decl

namespace {

using proton_decl::HmdColor;
using proton_decl::u_IVRClientCore_IVRClientCore_003;
using proton_decl::u_IVRCompositor_IVRCompositor_028;

using Factory = void *(*)(const char *, int *);

constexpr uint32_t kBackground = 3; // VRApplication_Background
constexpr uint32_t kScene = 1;      // VRApplication_Scene

//! The library built for the test, loaded as Proton's vrclient_init does (dlopen RTLD_NOW, both factories looked up).
struct Library
{
	void *handle = nullptr;
	Factory core_factory = nullptr;
	Factory hmd_factory = nullptr;

	Library()
	{
		handle = dlopen(PROTON_VR_SETUP_TEST_MODULE, RTLD_NOW);
		INFO((handle == nullptr ? dlerror() : ""));
		REQUIRE(handle != nullptr);
		core_factory = reinterpret_cast<Factory>(dlsym(handle, "VRClientCoreFactory"));
		hmd_factory = reinterpret_cast<Factory>(dlsym(handle, "HmdSystemFactory"));
		REQUIRE(core_factory != nullptr);
		REQUIRE(hmd_factory != nullptr);
	}
	~Library()
	{
		if (handle != nullptr) {
			dlclose(handle);
		}
	}
};

//! A listening abstract socket with the test library's name (@<name>-<uid>), as monado-service listens on its own.
struct FakeService
{
	int fd = -1;

	FakeService()
	{
		fd = socket(AF_UNIX, SOCK_STREAM, 0);
		REQUIRE(fd >= 0);
		struct sockaddr_un addr = {};
		addr.sun_family = AF_UNIX;
		const int n = snprintf(addr.sun_path + 1, sizeof(addr.sun_path) - 1, "%s-%u",
		                       PROTON_VR_SETUP_TEST_SOCKET, (unsigned)getuid());
		const socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)n);
		REQUIRE(bind(fd, reinterpret_cast<struct sockaddr *>(&addr), len) == 0);
		REQUIRE(listen(fd, 1) == 0);
	}
	~FakeService()
	{
		if (fd >= 0) {
			close(fd);
		}
	}
};

std::string
temp_file(const std::string &text)
{
	char name[] = "/tmp/proton_vr_setup_XXXXXX";
	const int fd = mkstemp(name);
	REQUIRE(fd >= 0);
	REQUIRE(write(fd, text.data(), text.size()) == (ssize_t)text.size());
	close(fd);
	return name;
}

} // namespace

TEST_CASE("proton_vr_setup: Proton's VR setup gets its answers while the service listens")
{
	Library lib;
	FakeService service;

	int rc = -1;
	auto *core = static_cast<u_IVRClientCore_IVRClientCore_003 *>(lib.core_factory("IVRClientCore_003", &rc));
	REQUIRE(core != nullptr);
	CHECK(rc == 0);

	// vrclient_init_registry, in Proton's order.
	REQUIRE(core->Init(kBackground, nullptr) == 0);
	CHECK(core->BIsHmdPresent() == 1);

	uint32_t error = 99;
	auto *compositor =
	    static_cast<u_IVRCompositor_IVRCompositor_028 *>(core->GetGenericInterface("IVRCompositor_028", &error));
	REQUIRE(compositor != nullptr);
	CHECK(error == 0);

	// Proton asks the size, allocates that much (a size of 0 would fail its malloc), then asks again into it.
	const uint32_t length = compositor->GetVulkanInstanceExtensionsRequired(nullptr, 0);
	CHECK(length == 1);
	char buffer[8] = "garbage";
	CHECK(compositor->GetVulkanInstanceExtensionsRequired(buffer, length) == 1);
	CHECK(std::string(buffer).empty());

	int fake_gpu = 0;
	const uint32_t device_length = compositor->GetVulkanDeviceExtensionsRequired(&fake_gpu, nullptr, 0);
	CHECK(device_length == 1);
	char device_buffer[8] = "garbage";
	CHECK(compositor->GetVulkanDeviceExtensionsRequired(&fake_gpu, device_buffer, device_length) == 1);
	CHECK(std::string(device_buffer).empty());

	// The other slots are there and harmless.
	const HmdColor color = compositor->GetCurrentFadeColor(0);
	CHECK(color.a == 0.0f);
	CHECK(compositor->GetFrameTimeRemaining() == 0.0f);
	compositor->SetTrackingSpace(1);
	CHECK(compositor->GetPosesForFrame(0, nullptr, 0) == 0);

	core->Cleanup();
	CHECK(core->GetGenericInterface("IVRCompositor_028", &error) == nullptr);
	CHECK(error == 105);
}

TEST_CASE("proton_vr_setup: games starting OpenVR are refused")
{
	Library lib;
	FakeService service;
	int rc = -1;
	auto *core = static_cast<u_IVRClientCore_IVRClientCore_003 *>(lib.core_factory("IVRClientCore_003", &rc));
	REQUIRE(core != nullptr);

	CHECK(core->Init(kScene, nullptr) == 130); // VRInitError_Init_InvalidApplicationType
	uint32_t error = 0;
	CHECK(core->GetGenericInterface("IVRCompositor_028", &error) == nullptr);
	CHECK(error == 105);
	CHECK(core->GetGenericInterface("IVRSystem_022", &error) == nullptr);
	CHECK(std::string(core->GetIDForVRInitError(130)) == "VRInitError_Init_InvalidApplicationType");

	CHECK(lib.core_factory("IVRClientCore_002", &rc) == nullptr);
	CHECK(rc == 105);
	CHECK(lib.hmd_factory("IVRSystem_022", &rc) == nullptr);
	CHECK(rc == 105);
}

TEST_CASE("proton_vr_setup: no service, Proton gets SteamVR's own answer")
{
	Library lib;
	int rc = -1;
	auto *core = static_cast<u_IVRClientCore_IVRClientCore_003 *>(lib.core_factory("IVRClientCore_003", &rc));
	REQUIRE(core != nullptr);

	CHECK(core->Init(kBackground, nullptr) == 121); // VRInitError_Init_NoServerForBackgroundApp
	CHECK(core->BIsHmdPresent() == 0);
	uint32_t error = 0;
	CHECK(core->GetGenericInterface("IVRCompositor_028", &error) == nullptr);
}

TEST_CASE("proton_vr_setup: the service's sockets in /proc/net/unix")
{
	const std::string heading = "Num       RefCount Protocol Flags    Type St Inode Path\n";
	const std::string uid = std::to_string(getuid());
	const std::string runtime = "/run/user/" + uid;
	setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);

	SECTION("the abstract socket, listening")
	{
		const std::string f =
		    temp_file(heading + "0000000000000000: 00000002 00000000 00010000 0001 01 270237 @" +
		              PROTON_VR_SETUP_TEST_SOCKET_MAIN + "-" + uid + "\n");
		CHECK(proton_vr_setup_monado_listening(f.c_str()));
		unlink(f.c_str());
	}
	SECTION("the socket file, listening")
	{
		const std::string f =
		    temp_file(heading + "0000000000000000: 00000002 00000000 00010000 0001 01 270236 " + runtime + "/" +
		              PROTON_VR_SETUP_TEST_SOCKET_MAIN + "\n");
		CHECK(proton_vr_setup_monado_listening(f.c_str()));
		unlink(f.c_str());
	}
	SECTION("only connections (an app's end), nothing listening")
	{
		const std::string f =
		    temp_file(heading + "0000000000000000: 00000003 00000000 00000000 0001 03 274188 " + runtime + "/" +
		              PROTON_VR_SETUP_TEST_SOCKET_MAIN + "\n");
		CHECK_FALSE(proton_vr_setup_monado_listening(f.c_str()));
		unlink(f.c_str());
	}
	SECTION("another user's service, another socket, unnamed sockets")
	{
		const std::string f =
		    temp_file(heading + "0000000000000000: 00000002 00000000 00010000 0001 01 1 @" +
		              PROTON_VR_SETUP_TEST_SOCKET_MAIN + "-" + std::to_string(getuid() + 1) + "\n" +
		              "0000000000000000: 00000002 00000000 00010000 0001 01 2 /run/user/" + uid +
		              "/wayland-0\n" + "0000000000000000: 00000002 00000000 00010000 0001 01 3\n");
		CHECK_FALSE(proton_vr_setup_monado_listening(f.c_str()));
		unlink(f.c_str());
	}
	SECTION("no such file")
	{
		CHECK_FALSE(proton_vr_setup_monado_listening("/nonexistent/proc/net/unix"));
	}
}
