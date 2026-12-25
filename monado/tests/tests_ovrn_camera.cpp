// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the SteamVR plugin's passthrough cameras (ovrn_camera.hpp, ovrn_camera_fit.hpp): the BC4 pair
 *         decode (layout, crop, brightening, grey chroma), the lens model fit, and the published frame path.
 *
 * With OVRN_CAMERA_TEST_RECORDING=<camera-*.pv2c> (PSVR2_RECORD_CAMERA) it also decodes the 100th recorded mode 0x10
 * transfer and writes it as OVRN_CAMERA_TEST_PGM (default /tmp/ovrn_camera_test.pgm), to look at.
 */

#include "psvr2/psvr2_camera_users.h"
#include "ovrn_camera.hpp"
#include "ovrn_settings.hpp"
#include "ovrn_camera_fit.hpp"
#include "psvr2/psvr2_cam_mount.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <fstream>
#include <functional>
#include <thread>

#include <unistd.h>
#ifdef _WIN32
#include "ovrn_test_windows.hpp"
#include "ovrn_camera_place_windows.hpp"
#endif

using Catch::Approx;

namespace {

constexpr uint32_t W = 1016, H = 1016, STRIDE = 1024;
constexpr size_t IMAGE_BYTES = (size_t)STRIDE * H / 2;

//! A BC4 block: endpoints a > b (8-level), every pixel index 0 (= a) except the ones in @p ones (index 1 = b).
void
bc4_block(uint8_t *out, uint8_t a, uint8_t b, std::initializer_list<int> ones = {})
{
	out[0] = a;
	out[1] = b;
	uint64_t bits = 0;
	for (int p : ones) {
		bits |= (uint64_t)1 << (3 * p);
	}
	for (int i = 0; i < 6; i++) {
		out[2 + i] = (uint8_t)(bits >> (8 * i));
	}
}

//! Two BC4 images: left all @p left, right all @p right; left block (3, 2) has pixel (1, 2) at @p marker.
std::vector<uint8_t>
pair(uint8_t left, uint8_t right, uint8_t marker)
{
	std::vector<uint8_t> v(2 * IMAGE_BYTES);
	for (int cam = 0; cam < 2; cam++) {
		for (uint32_t by = 0; by < H / 4; by++) {
			for (uint32_t bx = 0; bx < STRIDE / 4; bx++) {
				uint8_t *blk = v.data() + cam * IMAGE_BYTES + ((size_t)by * (STRIDE / 4) + bx) * 8;
				if (cam == 0 && bx == 3 && by == 2) {
					bc4_block(blk, left, marker, {2 * 4 + 1});
				} else {
					bc4_block(blk, cam == 0 ? left : right, 0);
				}
			}
		}
	}
	return v;
}

struct FakeBackend : ovrn::Backend
{
	ovrn::CameraImageFn fn;
	int starts = 0, stops = 0;
	bool shown = true;
	int shown_calls = 0;

	bool start(std::string *) override { return true; }
	void stop() override {}
	const char *name() const override { return "fake"; }
	ovrn::DeviceInfo headInfo() override { return {}; }
	ovrn::DisplayInfo display() override { return {}; }
	bool eyePoses(ovrn::Pose *) override { return false; }
	bool headPose(int64_t, ovrn::TrackedPose *) override { return false; }
	bool distortion(int, float, float, ovrn::DistortionUv *) override { return false; }
	bool hasController(ovrn::Hand) override { return false; }
	ovrn::DeviceInfo controllerInfo(ovrn::Hand) override { return {}; }
	bool controllerPose(ovrn::Hand, int64_t, ovrn::TrackedPose *) override { return false; }
	std::vector<ovrn::InputDesc> controllerInputDescs(ovrn::Hand, std::string *) override { return {}; }
	size_t controllerInputs(ovrn::Hand, float *, size_t) override { return 0; }
	void haptic(ovrn::Hand, float, float, float) override {}
	ovrn::WorldTransform worldFromDriver() override { return {}; }
	uint64_t universe() override { return 2; }
	std::string chaperoneJson() override { return {}; }
	void runFrame(int64_t) override {}
	bool cameraStart(ovrn::CameraImageFn f) override
	{
		fn = std::move(f);
		starts++;
		return true;
	}
	void cameraShown(bool s) override
	{
		shown = s;
		shown_calls++;
	}
	void cameraStop() override
	{
		fn = nullptr;
		stops++;
	}
};

ovrn::CameraInfo
info()
{
	ovrn::CameraInfo i;
	i.width = W;
	i.height = H;
	for (int c = 0; c < 2; c++) {
		i.fx[c] = i.fy[c] = 300;
		i.cx[c] = i.cy[c] = 508;
	}
	return i;
}

struct Sink : vr::ICameraVideoSinkCallback
{
	int calls = 0;
	void OnCameraVideoSinkCallback() override { calls++; }
};

} // namespace

TEST_CASE("ovrn camera: the BC4 pair is decoded side by side, cropped to 1016, chroma grey")
{
	setenv("OVRN_CAMERA_GAMMA", "1", 1);
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	std::vector<uint8_t> nv12(2 * W * H * 3 / 2);
	std::vector<uint8_t> src = pair(200, 40, 90);
	cam.decode(src.data(), nv12.data());
	CHECK(nv12[0] == 200);
	CHECK(nv12[W - 1] == 200);         // the left image's last column (1015 of the 1024 stride)
	CHECK(nv12[W] == 40);              // the right image starts at 1016
	CHECK(nv12[2 * W - 1] == 40);
	CHECK(nv12[(size_t)(H - 1) * 2 * W] == 200); // last row
	// The marker: block (3, 2), pixel (1, 2) -> image (13, 10).
	CHECK(nv12[(size_t)10 * 2 * W + 13] == 90);
	CHECK(nv12[(size_t)10 * 2 * W + 12] == 200);
	CHECK(nv12[(size_t)9 * 2 * W + 13] == 200);
	// Chroma: grey.
	CHECK(nv12[(size_t)2 * W * H] == 128);
	CHECK(nv12.back() == 128);
}

TEST_CASE("ovrn camera: brightening (OVRN_CAMERA_GAMMA, default 0.5)")
{
	unsetenv("OVRN_CAMERA_GAMMA");
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	std::vector<uint8_t> nv12(2 * W * H * 3 / 2);
	std::vector<uint8_t> src = pair(64, 0, 255);
	cam.decode(src.data(), nv12.data());
	CHECK(nv12[0] == 128); // 255 * sqrt(64 / 255)
	CHECK(nv12[W] == 0);
	CHECK(nv12[(size_t)10 * 2 * W + 13] == 255);
}

TEST_CASE("ovrn camera: half size (DriverKit's lighter camera picture) averages each 2x2, a quarter of the data")
{
	setenv("OVRN_CAMERA_GAMMA", "1", 1);
	FakeBackend backend;
	ovrn::CameraInfo i = info();
	i.half = true;
	ovrn::Camera cam(&backend, i);
	vr::IVRCameraComponent *c = &cam;
	uint32_t w = 0, h = 0;
	REQUIRE(c->GetCameraFrameDimensions(vr::CVS_FORMAT_NV12, &w, &h));
	CHECK(w == W); // two 508-wide images side by side
	CHECK(h == H / 2);
	int count = 0;
	uint32_t bytes = 0;
	REQUIRE(c->GetCameraFrameBufferingRequirements(&count, &bytes));
	CHECK(bytes == (uint32_t)W * (H / 2) * 3 / 2); // a quarter of the full frame
	std::vector<uint8_t> nv12(bytes);
	std::vector<uint8_t> src = pair(200, 40, 90);
	cam.decode(src.data(), nv12.data());
	const uint32_t ow = W / 2, rw = W; // one image's width, a row of the frame
	CHECK(nv12[0] == 200);
	CHECK(nv12[ow - 1] == 200); // the left image's last column
	CHECK(nv12[ow] == 40);      // the right image starts at 508
	CHECK(nv12[rw - 1] == 40);
	CHECK(nv12[(size_t)(H / 2 - 1) * rw] == 200); // last row
	// The marker pixel (13, 10) falls in the half-size pixel (6, 5) with three 200s: (90 + 3 * 200 + 2) / 4.
	CHECK(nv12[(size_t)5 * rw + 6] == 173);
	CHECK(nv12[(size_t)5 * rw + 5] == 200);
	CHECK(nv12[(size_t)rw * (H / 2)] == 128); // chroma grey
	CHECK(nv12.back() == 128);
	// Pixel-based intrinsics follow the delivered frame; the projection and distortion don't change.
	vr::HmdVector2_t focal, centre;
	vr::EVRDistortionFunctionType type;
	double k[vr::k_unMaxDistortionFunctionParameters];
	REQUIRE(cam.GetCameraIntrinsics(0, vr::VRTrackedCameraFrameType_Distorted, &focal, &centre, &type, k));
	CHECK(focal.v[0] == Approx(150.0f));
	CHECK(centre.v[0] == Approx(254.0f));
	CHECK(centre.v[1] == Approx(254.0f));
	ovrn::Camera full(&backend, info());
	vr::HmdMatrix44_t ph, pf;
	REQUIRE(cam.GetCameraProjection(0, vr::VRTrackedCameraFrameType_Undistorted, 0.1f, 100.0f, &ph));
	REQUIRE(full.GetCameraProjection(0, vr::VRTrackedCameraFrameType_Undistorted, 0.1f, 100.0f, &pf));
	CHECK(ph.m[0][0] == Approx(pf.m[0][0]));
	CHECK(ph.m[0][2] == Approx(pf.m[0][2]));
	float u = 0, v = 0, uf = 0, vf = 0;
	REQUIRE(cam.GetCameraDistortion(1, 0.3f, 0.7f, &u, &v));
	REQUIRE(full.GetCameraDistortion(1, 0.3f, 0.7f, &uf, &vf));
	CHECK(u == Approx(uf));
	CHECK(v == Approx(vf));

	// A frame through the published path at half size.
	std::vector<std::vector<uint8_t>> buffers(count, std::vector<uint8_t>(bytes));
	std::vector<void *> ptrs;
	for (auto &b : buffers) {
		ptrs.push_back(b.data());
	}
	REQUIRE(c->SetCameraFrameBuffering(count, ptrs.data(), bytes));
	REQUIRE(c->StartVideoStream());
	REQUIRE(backend.fn);
	cam.setRoomViewShown(true);
	backend.fn(src.data(), src.size(), ovrn::now_ns());
	for (int n = 0; n < 200 && cam.frames() < 1; n++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	REQUIRE(cam.frames() == 1);
	const vr::CameraVideoStreamFrame_t *f = c->GetVideoStreamFrame();
	REQUIRE(f != nullptr);
	CHECK(f->m_nWidth == W);
	CHECK(f->m_nHeight == H / 2);
	CHECK(memcmp(reinterpret_cast<const uint8_t *>(f->m_pImageData), nv12.data(), bytes) == 0);
	c->StopVideoStream();
}

TEST_CASE("ovrn camera: the lens model fit recovers a fisheye model's coefficients")
{
	struct t_camera_calibration cc = {};
	cc.image_size_pixels.w = W;
	cc.image_size_pixels.h = H;
	cc.intrinsics[0][0] = cc.intrinsics[1][1] = 300;
	cc.intrinsics[0][2] = cc.intrinsics[1][2] = 508;
	cc.intrinsics[2][2] = 1;
	cc.distortion_model = T_DISTORTION_FISHEYE_KB4;
	cc.kb4 = {0.08, -0.02, 0.004, -0.0005};
	double k[8];
	const float rms = ovrn::fit_ftheta(cc, k);
	CHECK(rms < 0.05f);
	CHECK(k[0] == Approx(0.08).margin(2e-3));
	CHECK(k[1] == Approx(-0.02).margin(2e-3));
	CHECK(k[4] == 0.0);
}

TEST_CASE("ovrn camera: frames reach SteamVR through the published interface")
{
	unsetenv("OVRN_CAMERA_GAMMA");
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	vr::IVRCameraComponent *c = &cam;
	uint32_t w = 0, h = 0;
	REQUIRE(c->GetCameraFrameDimensions(vr::CVS_FORMAT_NV12, &w, &h));
	CHECK(w == 2 * W);
	CHECK(h == H);
	CHECK(c->GetCameraVideoStreamFormat() == vr::CVS_FORMAT_NV12);
	CHECK(c->GetVideoStreamFrame() == nullptr); // nothing before the stream starts

	// SteamVR's own buffers.
	int count = 0;
	uint32_t bytes = 0;
	REQUIRE(c->GetCameraFrameBufferingRequirements(&count, &bytes));
	std::vector<std::vector<uint8_t>> buffers(count, std::vector<uint8_t>(bytes));
	std::vector<void *> ptrs;
	for (auto &b : buffers) {
		ptrs.push_back(b.data());
	}
	REQUIRE(c->SetCameraFrameBuffering(count, ptrs.data(), bytes));
	Sink sink;
	REQUIRE(c->SetCameraVideoSinkCallback(&sink));

	REQUIRE(c->StartVideoStream());
	CHECK(backend.starts == 1);
	bool paused = true;
	float elapsed = 0;
	CHECK(c->IsVideoStreamActive(&paused, &elapsed));
	CHECK_FALSE(paused);
	REQUIRE(backend.fn);
	cam.setRoomViewShown(true);
	std::vector<uint8_t> src = pair(200, 40, 90);
	backend.fn(src.data(), src.size(), ovrn::now_ns());
	for (int i = 0; i < 200 && cam.frames() < 1; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	REQUIRE(cam.frames() == 1);
	CHECK(sink.calls == 1);
	const vr::CameraVideoStreamFrame_t *f = c->GetVideoStreamFrame();
	REQUIRE(f != nullptr);
	CHECK(f->m_nWidth == 2 * W);
	CHECK(f->m_nImageDataSize == bytes);
	CHECK(f->m_nFrameSequence == 0);
	const uint8_t *img = reinterpret_cast<const uint8_t *>(f->m_pImageData);
	CHECK(img == buffers[0].data()); // in SteamVR's buffer
	CHECK(img[0] == 226);  // 200 brightened: 255 * sqrt(200 / 255)
	CHECK(img[W] == 101);  // 40 brightened
	CHECK(img[(size_t)2 * W * H] == 128);

	c->StopVideoStream();
	CHECK(backend.stops == 1);
	CHECK_FALSE(c->IsVideoStreamActive(&paused, &elapsed));
}

TEST_CASE("ovrn camera: projection and intrinsics are consistent")
{
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	vr::HmdMatrix44_t p;
	REQUIRE(cam.GetCameraProjection(0, vr::VRTrackedCameraFrameType_Undistorted, 0.1f, 100.0f, &p));
	// As PSVR2Toolkit: the frustum's right edge over the side-by-side frame's double width (2032 px), so with the
	// centre at 508 it spans -508..1524 px: 2 n / (r - l) = f / 1016, (r + l) / (r - l) = 0.5.
	CHECK(p.m[0][2] == Approx(0.5f).margin(1e-5));
	CHECK(p.m[0][0] == Approx((300.0 / 3.25) / 1016.0).epsilon(1e-4));
	vr::HmdVector2_t focal, centre;
	vr::EVRDistortionFunctionType type;
	double k[vr::k_unMaxDistortionFunctionParameters];
	REQUIRE(cam.GetCameraIntrinsics(1, vr::VRTrackedCameraFrameType_Distorted, &focal, &centre, &type, k));
	CHECK(focal.v[0] == Approx(300.0f));
	CHECK(type == vr::VRDistortionFunctionType_Extended_FTheta);
	// The centre maps to itself through the distortion.
	float u = 0, v = 0;
	REQUIRE(cam.GetCameraDistortion(0, 0.5f, 0.5f, &u, &v));
	CHECK(u == Approx(0.5f).margin(1e-4));
	CHECK(v == Approx(0.5f).margin(1e-4));
}

TEST_CASE("ovrn camera: camera 1's image centre is mirrored (width - cx), as PSVR2Toolkit gives it to SteamVR")
{
	ovrn::CameraInfo i = info();
	i.cx[0] = 500;
	i.cx[1] = 520; // the right camera's calibration centre, 4 px right of the middle
	FakeBackend backend;
	ovrn::Camera cam(&backend, i);
	vr::HmdVector2_t focal, centre;
	vr::EVRDistortionFunctionType type;
	double k[vr::k_unMaxDistortionFunctionParameters];
	REQUIRE(cam.GetCameraIntrinsics(0, vr::VRTrackedCameraFrameType_Distorted, &focal, &centre, &type, k));
	CHECK(centre.v[0] == Approx(500.0f)); // camera 0 as calibrated
	REQUIRE(cam.GetCameraIntrinsics(1, vr::VRTrackedCameraFrameType_Distorted, &focal, &centre, &type, k));
	CHECK(centre.v[0] == Approx(1016.0f - 520.0f)); // camera 1 mirrored
	CHECK(centre.v[1] == Approx(508.0f));           // vertical unchanged
	// The mirrored centre is where camera 1's distortion is centred: it maps to itself.
	float u = 0, v = 0;
	REQUIRE(cam.GetCameraDistortion(1, (1016.0f - 520.0f) / 1016.0f, 0.5f, &u, &v));
	CHECK(u == Approx((1016.0f - 520.0f) / 1016.0f).margin(1e-4));
	CHECK(v == Approx(0.5f).margin(1e-4));
}

TEST_CASE("ovrn camera: a recorded frame (OVRN_CAMERA_TEST_RECORDING)")
{
	const char *path = getenv("OVRN_CAMERA_TEST_RECORDING");
	if (path == nullptr) {
		SUCCEED("no recording given");
		return;
	}
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	char magic[4];
	uint32_t version = 0;
	f.read(magic, 4);
	f.read(reinterpret_cast<char *>(&version), 4);
	REQUIRE(std::string(magic, 4) == "PV2C");
	std::vector<uint8_t> transfer;
	int found = 0;
	while (f.good() && found < 100) {
		uint64_t host = 0;
		uint32_t length = 0, dropped = 0;
		f.read(reinterpret_cast<char *>(&host), 8);
		f.read(reinterpret_cast<char *>(&length), 4);
		f.read(reinterpret_cast<char *>(&dropped), 4);
		if (!f.good()) {
			break;
		}
		transfer.resize(length);
		f.read(reinterpret_cast<char *>(transfer.data()), length);
		if (length == 256 + 2 * IMAGE_BYTES) {
			found++;
		}
	}
	REQUIRE(found == 100);
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	std::vector<uint8_t> nv12(2 * W * H * 3 / 2);
	cam.decode(transfer.data() + 256, nv12.data());
	double sum = 0;
	for (size_t i = 0; i < (size_t)2 * W * H; i++) {
		sum += nv12[i];
	}
	const double mean = sum / (2.0 * W * H);
	const char *out = getenv("OVRN_CAMERA_TEST_PGM");
	std::ofstream pgm(out != nullptr ? out : "/tmp/ovrn_camera_test.pgm", std::ios::binary);
	pgm << "P5\n" << 2 * W << " " << H << "\n255\n";
	pgm.write(reinterpret_cast<const char *>(nv12.data()), (std::streamsize)2 * W * H);
	printf("recorded frame decoded: mean brightness %.1f / 255 (after gamma)\n", mean);
	CHECK(mean > 20.0);
}

namespace {

struct LogFile
{
	char path[32] = "/tmp/ovrn_ring_XXXXXX";
	LogFile()
	{
		const int fd = mkstemp(path);
		REQUIRE(fd >= 0);
		close(fd);
	}
	~LogFile()
	{
		unlink(path);
	}
	void
	add(const char *text)
	{
		FILE *f = fopen(path, "a");
		REQUIRE(f != nullptr);
		fputs(text, f);
		fclose(f);
	}
};

const char *const kWrap = "Sun Nov 29 2026 19:34:01.059836 [Info] - Ring Buffer Wrapped!\n";

//! @p n pictures through the whole path to SteamVR.
void
send(FakeBackend &backend, int n)
{
	static int64_t t = 1000000000;
	const std::vector<uint8_t> p = pair(100, 100, 10);
	for (int i = 0; i < n; i++) {
		t += 17000000;
		backend.fn(p.data(), p.size(), t);
		std::this_thread::sleep_for(std::chrono::milliseconds(40));
	}
}

} // namespace

TEST_CASE("ring log: only what's written from the start on, a line in pieces, no log")
{
	LogFile file;
	file.add(kWrap);
	ovrn::RingLog log(file.path);
	CHECK_FALSE(log.wrapped()); // not started
	REQUIRE(log.start());
	CHECK_FALSE(log.wrapped()); // the old one
	file.add("Sun Nov 29 2026 19:34:01.0 [Info] - something else\n");
	CHECK_FALSE(log.wrapped());
	file.add("Sun Nov 29 2026 19:34:01.059836 [Info] - Ring Buf");
	CHECK_FALSE(log.wrapped());
	file.add("fer Wrapped!\n");
	CHECK(log.wrapped());
	CHECK_FALSE(log.wrapped()); // said once
	for (int i = 0; i < 400; i++) {
		file.add("a line of something, so that it's more than one read\n");
	}
	file.add(kWrap);
	file.add("and something after it\n");
	CHECK(log.wrapped());
	file.add(kWrap);
	REQUIRE(log.start());
	CHECK_FALSE(log.wrapped());
	ovrn::RingLog none, missing("/nonexistent/vrcompositor.txt");
	CHECK_FALSE(none.start());
	CHECK_FALSE(missing.start());
	CHECK_FALSE(missing.wrapped());
}

TEST_CASE("ovrn camera: closed, the pictures go on until SteamVR's transfer buffer has started over")
{
	LogFile file;
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	cam.setRingLog(file.path);
	auto rate = [&] { return cam.deliveryRate() > 59.0 ? 60 : (cam.deliveryRate() > 0.0 ? 15 : 0); };
	const int64_t ms = 1000000, s = 1000 * ms;
	int64_t now = 100 * s;

	cam.constructRoomView(true, false);
	CHECK(rate() == 0); // none was ever sent: nothing to wait for
	cam.readerCheck(true, now);
	cam.constructRoomView(true, true);
	cam.constructRoomView(true, false);
	CHECK(rate() == 0); // opened, but no picture went
	cam.constructRoomView(true, true);
	file.add(kWrap);
	send(backend, 8);

	// Closed: goes on, whatever is asked meanwhile, and stops once it has started over.
	cam.constructRoomView(true, false);
	CHECK(rate() == 60);
	for (int i = 0; i < 80; i++, now += 16 * ms) {
		cam.frame(now);
		cam.constructRoomView(true, false);
		REQUIRE(rate() == 60);
	}
	file.add(kWrap);
	cam.frame(now);
	CHECK(rate() == 0);
	cam.frame(now += 16 * ms);
	CHECK(rate() == 0);

	// Closed with next to nothing sent since: at once.
	cam.constructRoomView(true, true);
	send(backend, 2);
	cam.constructRoomView(true, false);
	CHECK(rate() == 0);

	// SteamVR never says so: a little over the 1.45 s the pictures take to fill it, no longer.
	cam.constructRoomView(true, true);
	send(backend, 8);
	cam.constructRoomView(true, false);
	int64_t from = now;
	cam.frame(now);
	while (rate() == 60 && now - from < 10 * s) {
		cam.frame(now += 16 * ms);
	}
	CHECK(now - from > 1600 * ms);
	CHECK(now - from < 1900 * ms);
	CHECK(rate() == 0);

	// Opened again meanwhile: stays on, and a wrap then is nothing.
	cam.constructRoomView(true, true);
	send(backend, 8);
	cam.constructRoomView(true, false);
	cam.frame(now);
	cam.constructRoomView(true, true);
	file.add(kWrap);
	cam.frame(now += 5 * s);
	CHECK(rate() == 60);

	// SteamVR is about to upload a lot: stops at once, and goes on with it when that's over.
	cam.constructRoomView(true, false);
	CHECK(rate() == 60);
	cam.pauseUploads(now, "test");
	CHECK(rate() == 0);
	cam.frame(now += ovrn::Camera::kUploadPauseNs - ms);
	CHECK(rate() == 0);
	cam.frame(now += 2 * ms);
	CHECK(rate() == 60);
	file.add(kWrap);
	cam.frame(now += 16 * ms);
	CHECK(rate() == 0);

	// No log: as before, at once.
	cam.setRingLog("");
	cam.constructRoomView(true, true);
	send(backend, 8);
	cam.constructRoomView(true, false);
	CHECK(rate() == 0);
	cam.shutdown();
}

TEST_CASE("ring log: whether a compositor aborts on a full buffer")
{
	LogFile with, without;
	const std::string filler((1 << 20) - 12, 'x'); // the text across the end of the first block read
	with.add((filler + "Vulkan transfer ring buffer overflow; transfer size %u!\n" + filler).c_str());
	without.add((filler + "No room in the transfer ring buffer for a %u byte upload; creating a staging buffer").c_str());
	using Aborts = ovrn::RingLog::Aborts;
	LogFile empty;
	CHECK(ovrn::RingLog::aborts(with.path) == Aborts::Yes);
	CHECK(ovrn::RingLog::aborts(without.path) == Aborts::No);
	CHECK(ovrn::RingLog::aborts(empty.path) == Aborts::Unknown);
	CHECK(ovrn::RingLog::aborts("") == Aborts::Unknown);
	CHECK(ovrn::RingLog::aborts("/nonexistent/vrcompositor") == Aborts::Unknown);
}

TEST_CASE("ovrn camera: on a SteamVR that aborts, the transfer buffer is started over with Room View closed")
{
	LogFile file;
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	cam.setRingLog(file.path);
	auto rate = [&] { return cam.deliveryRate() > 59.0 ? 60 : (cam.deliveryRate() > 0.0 ? 15 : 0); };
	const int64_t ms = 1000000, s = 1000 * ms;
	int64_t now = 100 * s;
	// How long until pictures go, -1: not within that time.
	auto until = [&](int64_t most) {
		for (const int64_t from = now; now - from <= most; now += 100 * ms) {
			cam.frame(now);
			if (rate() != 0) {
				return (now - from) / s;
			}
		}
		return (int64_t)-1;
	};
	auto wrap = [&] {
		file.add(kWrap);
		cam.frame(now += 16 * ms);
		return rate() == 0;
	};
	cam.constructRoomView(true, false);
	cam.readerCheck(true, now);

	CHECK(until(600 * s) == -1); // not on a SteamVR that doesn't
	cam.setAborts(ovrn::RingLog::Aborts::Unknown);
	CHECK(until(600 * s) == -1);
	cam.setAborts(ovrn::RingLog::Aborts::Yes);
	CHECK(until(600 * s) == 20);
	CHECK(rate() == 60);
	CHECK(wrap());
	const int64_t next = until(600 * s); // from its beginning
	CHECK(next >= 118);
	CHECK(next <= 120);

	// The dashboard opens meanwhile: to the end, it isn't left nearly full.
	cam.setDashboard(true, now);
	cam.frame(now += 100 * ms);
	CHECK(rate() == 60);
	CHECK(wrap());
	CHECK(until(600 * s) == -1); // none while it's open
	cam.setDashboard(false, now);
	const int64_t quiet = until(600 * s);
	CHECK(quiet >= 9);
	CHECK(quiet <= 10);

	// A game starts: stops at once, and to the end after that.
	send(backend, 8);
	cam.pauseUploads(now, "test");
	CHECK(rate() == 0);
	cam.frame(now += ovrn::Camera::kUploadPauseNs + ms);
	CHECK(rate() == 60);
	CHECK(wrap());

	// Room View opened and closed is as before.
	cam.constructRoomView(true, true);
	CHECK(rate() == 60);
	CHECK_FALSE(wrap());
	send(backend, 8);
	cam.constructRoomView(true, false);
	CHECK(rate() == 60);
	cam.frame(now += 16 * ms);
	CHECK(wrap());

	// Its log doesn't say: once, and not again.
	CHECK(until(600 * s) >= 0);
	for (const int64_t from = now; rate() == 60 && now - from < 10 * s;) {
		cam.frame(now += 16 * ms);
	}
	CHECK(rate() == 0);
	CHECK(until(600 * s) == -1);
	cam.shutdown();
}

TEST_CASE("ovrn camera: room setup stops a restart of the transfer buffer at once")
{
	LogFile file;
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	cam.setRingLog(file.path);
	cam.setAborts(ovrn::RingLog::Aborts::Yes);
	const int64_t s = 1000000000;
	int64_t now = 100 * s;
	cam.constructRoomView(true, false);
	cam.readerCheck(true, now);
	for (int i = 0; i < 300 && cam.deliveryRate() == 0.0; i++) {
		cam.frame(now += s / 10);
	}
	REQUIRE(cam.deliveryRate() > 59.0);
	send(backend, 8);
	cam.setRoomSetup(true, now);
	CHECK(cam.deliveryRate() == 0.0);
	for (int i = 0; i < 300; i++) {
		cam.frame(now += s / 10);
		REQUIRE(cam.deliveryRate() == 0.0);
	}
	// Done: it isn't left nearly full.
	cam.setRoomSetup(false, now);
	CHECK(cam.deliveryRate() > 59.0);
	file.add(kWrap);
	cam.frame(now += s / 10);
	CHECK(cam.deliveryRate() == 0.0);
	// Opened in it: at most 15 a second, as before.
	cam.setRoomSetup(true, now);
	cam.constructRoomView(true, true);
	CHECK(cam.deliveryRate() > 14.0);
	CHECK(cam.deliveryRate() < 15.1);
	cam.shutdown();
}

TEST_CASE("ovrn camera: Room View opened during a pause shows the pictures at once")
{
	using Aborts = ovrn::RingLog::Aborts;
	const int64_t s = 1000000000;
	for (Aborts a : {Aborts::No, Aborts::Yes, Aborts::Unknown}) {
		for (int how = 0; how < 3; how++) { // the dashboard's setting, the headset button, a game's event
			CAPTURE((int)a, how);
			LogFile file;
			FakeBackend backend;
			ovrn::Camera cam(&backend, info());
			cam.setRingLog(file.path);
			cam.setAborts(a);
			auto open = [&](bool on) {
				if (how == 0) {
					cam.constructRoomView(true, on);
				} else if (how == 1) {
					cam.roomViewButton();
				} else {
					cam.setRoomViewShown(on);
				}
			};
			cam.constructRoomView(true, false);
			cam.readerCheck(true, 1 * s);
			cam.pauseUploads(1 * s, "test"); // a program connects, then Room View is opened (2026-12-01 10:14:58)
			cam.frame(1 * s + s / 2);
			// Held back only on a SteamVR that may abort; one that doesn't gets every picture (SteamVR shows them).
			CHECK((cam.deliveryRate() == 0.0) == (a != Aborts::No));
			open(true);
			CHECK(cam.deliveryRate() > 59.0);
			cam.constructRoomView(true, how == 0); // read once a second: still open
			cam.frame(2 * s);
			CHECK(cam.deliveryRate() > 59.0);

			// A game starts while it's open: held back only on a SteamVR that may abort, and reading the setting again
			// doesn't end that.
			cam.pauseUploads(3 * s, "test");
			cam.constructRoomView(true, how == 0);
			CHECK((cam.deliveryRate() > 59.0) == (a == Aborts::No));
			cam.frame(3 * s + ovrn::Camera::kUploadPauseNs);
			CHECK(cam.deliveryRate() > 59.0);

			// Closed: one that may abort goes on until its buffer has started over, one that doesn't goes on anyway.
			send(backend, 8);
			open(false);
			CHECK(cam.deliveryRate() > 59.0);
			cam.shutdown();
		}
	}
}

TEST_CASE("ovrn camera: streams while SteamVR's frame queue has a reader (Room View never calls StartVideoStream)")
{
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	const int64_t s = 1000000000;
	cam.readerCheck(false, 1 * s);
	CHECK(backend.starts == 0);
	cam.readerCheck(true, 2 * s);
	CHECK(backend.starts == 1);
	cam.readerCheck(true, 3 * s);
	cam.readerCheck(false, 4 * s); // 1 s after the last reader: keeps streaming
	CHECK(backend.stops == 0);
	cam.readerCheck(true, 4 * s + s / 2); // back again: no restart
	CHECK(backend.starts == 1);
	cam.readerCheck(false, 7 * s); // 2.5 s gone: stops
	CHECK(backend.stops == 1);

	// StartVideoStream keeps it on while the reader leaves, and the reader keeps it on after StopVideoStream.
	vr::IVRCameraComponent *c = &cam;
	REQUIRE(c->StartVideoStream());
	CHECK(backend.starts == 2);
	cam.readerCheck(true, 8 * s);
	c->StopVideoStream();
	CHECK(backend.stops == 1);
	cam.readerCheck(false, 11 * s);
	CHECK(backend.stops == 2);
}

namespace {

//! SteamVR and the headset as they are in a session: tracked, the dashboard closed, Room View off.
ovrn::CameraShown::In
quiet()
{
	ovrn::CameraShown::In in;
	in.head_tracked = true;
	in.window = in.dashboard = in.bounds = in.walls = false;
	return in;
}

//! The headset's camera mode with this camera, as ovrn_backend_monado.cpp and psvr2.c have it.
psvr2_camera_mode
mode(const FakeBackend &b, bool hands)
{
	psvr2_camera_want w[PSVR2_CAMERA_USERS] = {};
	w[PSVR2_CAMERA_HANDS] = hands ? PSVR2_CAMERA_WANT_ALL : PSVR2_CAMERA_WANT_NONE;
	w[PSVR2_CAMERA_STEAMVR] = b.starts == b.stops ? PSVR2_CAMERA_WANT_NONE
	                          : b.shown           ? PSVR2_CAMERA_WANT_BOTTOM
	                                              : PSVR2_CAMERA_WANT_BOTTOM_IF_FREE;
	return psvr2_camera_pick(w, PSVR2_CAMERA_MODE_OFF);
}

constexpr psvr2_camera_mode kPassthrough = PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4, kFour = PSVR2_CAMERA_MODE_10;

} // namespace

TEST_CASE("ovrn camera: with both controllers on, SteamVR has the cameras all session, whatever it shows")
{
	FakeBackend b;
	ovrn::Camera cam(&b, info());
	int64_t t = 1000000000;
	cam.readerCheck(true, t);
	for (int i = 0; i < 400; i++, t += 50000000) {
		cam.constructRoomView(true, i % 80 < 20);
		cam.setRoomViewShown(i % 60 < 30);
		cam.shareWithHands(false, quiet(), t);
		REQUIRE(mode(b, false) == kPassthrough);
	}
	CHECK(b.shown_calls == 0); // the headset is never told anything new
	CHECK(b.starts == 1);
	CHECK(b.stops == 0);
	cam.shutdown();
}

TEST_CASE("ovrn camera: hands get all four cameras until SteamVR shows them, then passthrough at once")
{
	FakeBackend b;
	ovrn::Camera cam(&b, info());
	const int64_t ms = 1000000;
	int64_t t = 1000 * ms;
	ovrn::CameraShown::In in = quiet();
	const auto run = [&](int64_t for_ms, bool hands = true) {
		for (int64_t end = t + for_ms * ms; t < end; t += 10 * ms) {
			cam.shareWithHands(hands, in, t);
		}
		return mode(b, hands);
	};
	cam.readerCheck(true, t);
	CHECK(run(10000) == kPassthrough); // SteamVR's Room View setting isn't known yet
	cam.constructRoomView(true, false);
	CHECK(run(2500) == kFour);

	// Each way SteamVR shows the cameras: the passthrough mode in the very next frame, the hands' 2 s after.
	const auto shows = [&](const char *what, const std::function<void(bool)> &set) {
		INFO(what);
		set(true);
		CHECK(run(10) == kPassthrough);
		CHECK(run(60000) == kPassthrough);
		set(false);
		CHECK(run(1500) == kPassthrough);
		CHECK(run(1000) == kFour);
	};
	vr::IVRCameraComponent *c = &cam;
	shows("Room View in the dashboard", [&](bool on) { cam.constructRoomView(true, on); });
	shows("Room View over a game", [&](bool on) { cam.setRoomViewShown(on); });
	shows("the headset's button", [&](bool) { cam.roomViewButton(); });
	shows("a game with the camera", [&](bool on) { on ? (void)c->StartVideoStream() : c->StopVideoStream(); });
	shows("room setup", [&](bool on) { in.room_setup = on; });
	shows("the headset not tracked", [&](bool on) { in.head_tracked = !on; });
	shows("the dashboard's camera window", [&](bool on) { in.window = in.dashboard = on; });
	shows("the playspace's walls", [&](bool on) { in.bounds = in.walls = on; });

	// Only one half of the last two: nothing to see. SteamVR's camera switched off: neither.
	in.window = in.walls = true;
	CHECK(run(3000) == kFour);
	in.dashboard = in.bounds = true;
	in.camera_on = false;
	CHECK(run(3000) == kFour);
	in = quiet();

	// Controllers on: SteamVR's again at once. Off: the hands'.
	CHECK(run(10, false) == kPassthrough);
	CHECK(run(5000, false) == kPassthrough);
	CHECK(run(10) == kFour);

	// Room View opened and closed over and over: never back to the hands in between.
	for (int i = 0; i < 50; i++) {
		cam.constructRoomView(true, i % 2 == 0);
		CHECK(run(300) == kPassthrough);
	}
	CHECK(b.starts == 1); // SteamVR's camera itself never stopped
	CHECK(b.stops == 0);
	cam.shutdown();
}

TEST_CASE("ovrn camera: no picture while Room View is hidden, every one while it's shown, 15 a second in room setup")
{
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	const double period = 1e9 / 59.94; // the headset's camera pairs
	int64_t t = 1000000000;
	auto count = [&](int pairs) {
		int sent = 0;
		for (int i = 0; i < pairs; i++, t += (int64_t)period) {
			sent += cam.deliveryCheck(t) ? 1 : 0;
		}
		return sent;
	};
	cam.constructRoomView(true, false);
	CHECK(cam.deliveryRate() == 0.0); // hidden at the start
	CHECK(count(600) == 0);
	cam.setRoomViewShown(true);
	CHECK(cam.deliveryRate() > 59.0);
	CHECK(count(600) == 600); // shown: all of them
	cam.setRoomViewShown(false);
	CHECK(count(600) == 0);
	cam.setRoomSetup(true, t); // hidden stays hidden
	CHECK(count(600) == 0);
	cam.setRoomViewShown(true); // shown during it: 15 a second, every 4th pair
	CHECK(cam.deliveryRate() > 14.0);
	CHECK(cam.deliveryRate() < 15.1);
	CHECK(count(600) == 150);
	// Jittered timestamps (+-2 ms) still give one in four, never two close together.
	int sent = 0;
	int64_t last = 0, closest = INT64_MAX;
	for (int i = 0; i < 600; i++, t += (int64_t)period) {
		const int64_t ts = t + ((i * 7919) % 5 - 2) * 1000000;
		if (cam.deliveryCheck(ts)) {
			if (last != 0) {
				closest = std::min(closest, ts - last);
			}
			last = ts;
			sent++;
		}
	}
	CHECK(sent >= 145);
	CHECK(sent <= 155);
	CHECK(closest > 55000000); // at least ~55 ms apart
	// A clock step backwards doesn't stall delivery.
	CHECK(cam.deliveryCheck(t - 5000000000LL));
}

TEST_CASE("ovrn camera: the headset button gives the full rate without SteamVR's Room View event")
{
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	const int64_t s = 1000000000;
	auto full = [&] { return cam.deliveryRate() > 59.0; };

	cam.constructRoomView(true, false);
	CHECK(!full());
	cam.roomViewButton();
	CHECK(full());
	cam.roomViewButton();
	CHECK(!full());

	// SteamVR's event after the press says the same: no second toggle. One that disagrees wins.
	cam.roomViewButton();
	cam.setRoomViewShown(true);
	CHECK(full());
	cam.setRoomViewShown(false);
	CHECK(!full());
	cam.roomViewButton();
	CHECK(full());

	// Uploads of SteamVR's own (a game starting, a controller added): no picture for a while, shown or not.
	cam.pauseUploads(1 * s, "test");
	CHECK(cam.deliveryRate() == 0.0);
	CHECK(!cam.deliveryCheck(1 * s));
	cam.frame(1 * s + ovrn::Camera::kUploadPauseNs - 1);
	CHECK(cam.deliveryRate() == 0.0);
	cam.pauseUploads(2 * s, "test"); // another one during it: counted from the last
	cam.frame(1 * s + ovrn::Camera::kUploadPauseNs);
	CHECK(cam.deliveryRate() == 0.0);
	cam.frame(2 * s + ovrn::Camera::kUploadPauseNs);
	CHECK(full());
	CHECK(cam.deliveryCheck(3 * s)); // the full 60 a second again
	// Hidden during a pause stays hidden after it; shown during one is shown at once (black until it was over, before).
	cam.pauseUploads(4 * s, "test");
	cam.roomViewButton();
	cam.frame(4 * s + ovrn::Camera::kUploadPauseNs);
	CHECK(cam.deliveryRate() == 0.0);
	cam.pauseUploads(5 * s, "test");
	cam.roomViewButton();
	CHECK(full());
	cam.frame(5 * s + ovrn::Camera::kUploadPauseNs);
	CHECK(full());

	// Room setup: 15 a second, also for a press or an event during it; Room View's state comes back after it.
	cam.setRoomSetup(true, 10 * s);
	CHECK(!full());
	cam.setRoomViewShown(true);
	CHECK(!full());
	cam.setRoomSetup(false, 20 * s);
	CHECK(full());
	cam.setRoomSetup(true, 30 * s);
	cam.roomViewButton(); // closed during it
	cam.setRoomSetup(false, 40 * s);
	CHECK(!full());

	// Canceled (no end event): over after three minutes, and a commit without a start changes nothing.
	cam.roomViewButton();
	cam.setRoomSetup(true, 100 * s);
	cam.frame(279 * s);
	CHECK(!full());
	cam.frame(280 * s);
	CHECK(full());
	cam.setRoomSetup(false, 300 * s);
	CHECK(full());
}

TEST_CASE("ovrn camera: Room View opened in SteamVR's dashboard (its setting)")
{
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	auto rate = [&] { return cam.deliveryRate() > 59.0 ? 60 : (cam.deliveryRate() > 0.0 ? 15 : 0); };
	const int64_t s = 1000000000;

	// Not known (yet, or this SteamVR has no such setting): 15 a second, never black.
	CHECK(rate() == 15);
	cam.constructRoomView(false, false);
	CHECK(rate() == 15);
	cam.roomViewButton();
	CHECK(rate() == 60);
	cam.roomViewButton();
	CHECK(rate() == 15);
	cam.setRoomViewShown(true);
	CHECK(rate() == 60);
	cam.setRoomViewShown(false);
	CHECK(rate() == 15);

	// Known: nothing while closed, every picture while open, however often it's read.
	ovrn::Camera known(&backend, info());
	auto krate = [&] { return known.deliveryRate() > 59.0 ? 60 : (known.deliveryRate() > 0.0 ? 15 : 0); };
	known.constructRoomView(true, false);
	CHECK(krate() == 0);
	for (int i = 0; i < 3; i++) {
		known.constructRoomView(true, true);
		CHECK(krate() == 60);
		known.constructRoomView(true, true);
		CHECK(krate() == 60);
		known.constructRoomView(true, false);
		CHECK(krate() == 0);
	}
	// A press opens it; reading the setting unchanged doesn't undo that, the dashboard closing it does.
	known.roomViewButton();
	known.constructRoomView(true, false);
	CHECK(krate() == 60);
	known.constructRoomView(true, true);
	known.constructRoomView(true, false);
	CHECK(krate() == 0);
	// Open when SteamVR starts, and the press that closes it arrives before the setting.
	ovrn::Camera open(&backend, info());
	open.constructRoomView(true, true);
	CHECK(open.deliveryRate() > 59.0);
	open.roomViewButton();
	open.constructRoomView(true, false);
	CHECK(open.deliveryRate() == 0.0);
	// A game while it's left on: 15 a second once hidden, every one while shown, 60 a second after a change.
	open.constructRoomView(true, true);
	open.setRoomViewShown(true);
	CHECK(open.deliveryRate() > 59.0);
	open.setRoomViewShown(false);
	CHECK(open.deliveryRate() > 14.0);
	CHECK(open.deliveryRate() < 15.1);
	open.constructRoomView(true, true);
	CHECK(open.deliveryRate() < 15.1);
	open.setRoomViewShown(true);
	CHECK(open.deliveryRate() > 59.0);
	open.setRoomViewShown(false);
	open.constructRoomView(true, false);
	CHECK(open.deliveryRate() == 0.0);
	open.constructRoomView(true, true);
	CHECK(open.deliveryRate() > 59.0);
	// Room setup and the upload pause apply to it too.
	open.setRoomSetup(true, 1 * s);
	CHECK(open.deliveryRate() < 15.1);
	open.setRoomSetup(false, 2 * s);
	open.pauseUploads(3 * s, "test");
	CHECK(open.deliveryRate() == 0.0);
	open.frame(3 * s + ovrn::Camera::kUploadPauseNs);
	CHECK(open.deliveryRate() > 59.0);
}

TEST_CASE("ovrn camera: CAMERA=noimages sets the camera up but never sends a picture")
{
	FakeBackend backend;
	ovrn::CameraInfo i = info();
	i.no_images = true;
	ovrn::Camera cam(&backend, i);
	const int64_t s = 1000000000;
	cam.readerCheck(true, 1 * s); // SteamVR's compositor reads the queue at once
	cam.readerCheck(true, 2 * s);
	vr::IVRCameraComponent *c = &cam;
	CHECK(c->StartVideoStream()); // SteamVR still sees a camera that answers
	CHECK(backend.starts == 0);   // but the headset's picture is never started
	cam.readerCheck(false, 5 * s);
	c->StopVideoStream();
	CHECK(backend.stops == 0);
}

TEST_CASE("ovrn camera: the camera mode setting (OVRN_CAMERA_MODE, else DriverKit's CAMERA)")
{
	std::string source, invalid;
	unsetenv("OVRN_CAMERA");
#ifdef _WIN32
	const char *const config = "LOCALAPPDATA"; // its counterpart there
#else
	const char *const config = "XDG_CONFIG_HOME";
#endif
	setenv(config, "/nonexistent-ovrn-test", 1); // no settings file
	unsetenv("OVRN_CAMERA_MODE");
	CHECK(ovrn::camera_mode(&source, &invalid) == ovrn::CameraMode::On);
	CHECK(source == "default");
	setenv("OVRN_CAMERA_MODE", "noimages", 1);
	CHECK(ovrn::camera_mode(&source, &invalid) == ovrn::CameraMode::NoImages);
	setenv("OVRN_CAMERA_MODE", "off", 1);
	CHECK(ovrn::camera_mode(&source, &invalid) == ovrn::CameraMode::Off);
	setenv("OVRN_CAMERA_MODE", "sideways", 1);
	invalid.clear();
	CHECK(ovrn::camera_mode(&source, &invalid) == ovrn::CameraMode::On);
	CHECK(invalid == "sideways");
	unsetenv("OVRN_CAMERA_MODE");
	setenv("OVRN_CAMERA", "0", 1); // the older switch
	CHECK(ovrn::camera_mode(&source, &invalid) == ovrn::CameraMode::Off);
	unsetenv("OVRN_CAMERA");
	unsetenv(config);
}

TEST_CASE("ovrn camera: the passthrough cameras' true placement from a calibration block (OVRN_CAMERA_TEST_BLOCK)")
{
	const char *path = getenv("OVRN_CAMERA_TEST_BLOCK");
	if (path == nullptr) {
		SUCCEED("no calibration block given");
		return;
	}
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::vector<uint8_t> block((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	struct xrt_pose c[2];
	REQUIRE(psvr2_bottom_cameras_in_head(block.data(), (uint32_t)block.size(), c));
	float pitch[2], yaw[2];
	for (int i = 0; i < 2; i++) {
		psvr2_cam_mount_view_angles(&c[i].orientation, &pitch[i], &yaw[i]);
	}
	// Camera 0 measured from motion (camera rotation vs gyro, 2026-11-17): 28.2 deg down, 16.1 deg left.
	CHECK(pitch[0] == Approx(-28.2f).margin(2.0f));
	CHECK(yaw[0] == Approx(16.1f).margin(2.0f));
	// Camera 1 the mirror image: down as much, to the right.
	CHECK(pitch[1] == Approx(pitch[0]).margin(2.0f));
	CHECK(yaw[1] == Approx(-yaw[0]).margin(2.0f));
	// Camera 0 on the left, camera 1 on the right, ~8 cm apart.
	CHECK(c[0].position.x < 0.0f);
	CHECK(c[1].position.x > 0.0f);
	const float dx = c[1].position.x - c[0].position.x;
	CHECK(dx == Approx(0.079f).margin(0.01f));
}

/*
 * SteamVR's undistortion table (GetCameraDistortion over the zoomed undistorted image) with our fitted FTheta model vs
 * the camera's own model, as PSVR2Toolkit computes it (applyDistortionTransform with Sony's 20 parameters). Needs a
 * calibration block (OVRN_CAMERA_TEST_BLOCK); prints where the two disagree.
 */
TEST_CASE("ovrn camera: undistortion table, fitted model vs the camera's own (OVRN_CAMERA_TEST_BLOCK)")
{
	const char *path = getenv("OVRN_CAMERA_TEST_BLOCK");
	if (path == nullptr) {
		SUCCEED("no calibration block given");
		return;
	}
	std::ifstream f(path, std::ios::binary);
	REQUIRE(f.good());
	std::vector<uint8_t> block((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	REQUIRE(block.size() >= 0x18 + 4 * 228);
	for (int e = 0; e < 4; e++) {
		const uint8_t *p = block.data() + 0x18 + 228 * e;
		uint32_t id;
		uint16_t w, h;
		float K[9];
		double coff[20];
		memcpy(&id, p, 4);
		memcpy(&w, p + 4, 2);
		memcpy(&h, p + 6, 2);
		memcpy(K, p + 8, 36);
		memcpy(coff, p + 44, 160);
		if (id >= 2 || K[0] <= 0) {
			continue;
		}
		struct t_camera_calibration cc = {};
		cc.image_size_pixels.w = w;
		cc.image_size_pixels.h = h;
		cc.intrinsics[0][0] = K[0];
		cc.intrinsics[1][1] = K[4];
		cc.intrinsics[0][2] = K[2];
		cc.intrinsics[1][2] = K[5];
		cc.intrinsics[2][2] = 1;
		cc.distortion_model = T_DISTORTION_PSVR2;
		for (int i = 0; i < 20; i++) {
			cc.psvr2.params[i] = coff[i];
		}
		double ft[8];
		const float rms = ovrn::fit_ftheta(cc, ft);
		struct t_camera_model_params mp;
		t_camera_model_params_from_t_camera_calibration(&cc, &mp);
		const double fx = K[0], fy = K[4], cxt = K[2], cy = K[5];
		const double cxm = id == 1 ? w - cxt : cxt; // SteamVR's centre for the camera (mirrored for camera 1)
		const double Z = 3.25;
		const int N = 48;
		int ours_out_true_in = 0, true_out = 0, both_in = 0;
		double worst = 0;
		std::string map;
		for (int iv = 0; iv < N; iv++) {
			for (int iu = 0; iu < N; iu++) {
				const double u = (iu + 0.5) / N, v = (iv + 0.5) / N;
				const double x = (u * w - cxm) / fx * Z, y = (v * h - cy) / fy * Z;
				// Ours: the fitted FTheta, as Camera::GetCameraDistortion.
				const double r = std::hypot(x, y), t = std::atan(r);
				double rd = t;
				for (int k = 0; k < 4; k++) {
					rd += ft[k] * std::pow(t, 2 * k + 3);
				}
				const double s = r > 1e-9 ? rd / r : 1.0;
				const double ou = (x * s * fx + cxm) / w, ov = (y * s * fy + cy) / h;
				// The camera's own model.
				float px, py;
				const bool ok = t_camera_models_project(&mp, (float)x, (float)y, 1.0f, &px, &py) &&
				                std::isfinite(px) && std::isfinite(py);
				const double tu = ok ? (((px - cxt) / fx) * fx + cxm) / w : -1, tv = ok ? py / h : -1;
				const bool tin = ok && std::hypot(px - cxt, py - cy) < 0.5 * std::min(w, h);
				const bool oin = ou >= 0 && ou <= 1 && ov >= 0 && ov <= 1 &&
				                 std::hypot(ou * w - cxm, ov * h - cy) < 0.5 * std::min(w, h);
				char ch = ' ';
				if (tin && oin) {
					both_in++;
					const double d = std::hypot((ou - tu) * w, (ov - tv) * h);
					worst = std::max(worst, d);
					ch = d > 10 ? 'd' : '.';
				} else if (tin && !oin) {
					ours_out_true_in++;
					ch = 'X';
				} else if (!tin) {
					true_out++;
					ch = oin ? 'g' : ' ';
				}
				map += ch;
			}
			map += '\n';
		}
		printf("camera %u intrinsics: w %u h %u fx %.6f fy %.6f cx %.6f cy %.6f ftheta %.9g %.9g %.9g %.9g\n", id, w, h, fx,
		       fy, cxt, cy, ft[0], ft[1], ft[2], ft[3]);
		printf("camera %u: FTheta fit rms %.2f px; table %dx%d: both usable %d, ours lost where the camera sees %d, "
		       "outside the camera %d; worst disagreement %.1f px\n%s",
		       id, rms, N, N, both_in, ours_out_true_in, true_out, worst, map.c_str());
		CHECK(rms < 5.0f);
	}
}

#ifdef _WIN32
TEST_CASE("ovrn camera: the cameras' place in the headset (Windows)")
{
	// As psvr2_bottom_cameras_in_head() gives them: the head origin midway, 79 mm apart, each looking its own way.
	ovrn::Pose cams[2];
	cams[0].position = {-0.0395, 0.0004, -0.0002};
	cams[1].position = {0.0395, -0.0004, 0.0002};
	cams[0].orientation = {-0.25, 0.15, 0.04, 0.95};
	cams[1].orientation = {-0.25, -0.15, -0.04, 0.95};
	const ovrn::Pose before[2] = {cams[0], cams[1]};
	REQUIRE(ovrn::place_cameras_in_head(cams));
	// Near where the resting controllers of the Windows recording have them (10.7 to 12.4 cm forward, 0.3 to 1.4 cm down).
	// The driver's call isn't covered here: its log line shows the place, and SteamVR's camera poses were measured.
	const double mx = (cams[0].position.x + cams[1].position.x) / 2, my = (cams[0].position.y + cams[1].position.y) / 2,
	             mz = (cams[0].position.z + cams[1].position.z) / 2;
	CHECK(mx == Approx(0.0).margin(1e-9));
	CHECK(my == Approx(-0.0085).margin(0.008));
	CHECK(mz == Approx(-0.1155).margin(0.009));
	// Nothing else changes: their distance and directions are the calibration's.
	CHECK(cams[1].position.x - cams[0].position.x == Approx(0.079).margin(1e-9));
	CHECK(cams[1].position.y - cams[0].position.y == Approx(before[1].position.y - before[0].position.y).margin(1e-9));
	CHECK(cams[1].position.z - cams[0].position.z == Approx(before[1].position.z - before[0].position.z).margin(1e-9));
	for (int c = 0; c < 2; c++) {
		CHECK(cams[c].orientation.x == before[c].orientation.x);
		CHECK(cams[c].orientation.y == before[c].orientation.y);
		CHECK(cams[c].orientation.z == before[c].orientation.z);
		CHECK(cams[c].orientation.w == before[c].orientation.w);
	}
	// Never twice, and not on the controller tracker's poses: with its own place, or camera 0 on the head origin.
	const ovrn::Vec3 once = cams[0].position;
	CHECK_FALSE(ovrn::place_cameras_in_head(cams));
	CHECK(cams[0].position.z == once.z);
	cams[0].position = {0.0, 0.0, 0.0};
	cams[1].position = {0.079, 0.0, 0.0};
	CHECK_FALSE(ovrn::place_cameras_in_head(cams));
	CHECK(cams[0].position.z == 0.0);
}

//! Before anything asks for it (once per process): the clock is off on Windows otherwise.
static const int g_internal = setenv("OVRN_STEAMVR_INTERNAL", "1", 1);

TEST_CASE("ovrn camera: picture time stamps in Windows' ticks (QueryPerformanceCounter)")
{
	REQUIRE(g_internal == 0);
	LARGE_INTEGER ticks, per_s;
	QueryPerformanceFrequency(&per_s);
	const int64_t mono = ovrn::now_ns();
	QueryPerformanceCounter(&ticks);
	const int64_t got = ovrn::Camera::steamvr_ticks(mono);
	CHECK(std::llabs(got - ticks.QuadPart) < per_s.QuadPart / 500); // within 2 ms
	// 30 ms ago in our clock is 30 ms ago in SteamVR's.
	CHECK(std::llabs((ovrn::Camera::steamvr_ticks(mono - 30000000) - got) + per_s.QuadPart * 30 / 1000) <= 1);
}
#else
TEST_CASE("ovrn camera: picture time stamps in SteamVR's clock (CLOCK_MONOTONIC_RAW ns)")
{
	// SteamVR reads /server_time_ticks against clock_gettime(CLOCK_MONOTONIC_RAW) (vrcompositor 0x2e7eb0): a stamp
	// of "now" in our clock must come out as "now" in the raw clock.
	struct timespec raw;
	const int64_t mono = ovrn::now_ns();
	clock_gettime(CLOCK_MONOTONIC_RAW, &raw);
	const int64_t want = (int64_t)raw.tv_sec * 1000000000LL + raw.tv_nsec;
	const int64_t got = ovrn::Camera::steamvr_ticks(mono);
	CHECK(std::llabs(got - want) < 2000000); // within 2 ms (the calls in between)
	// 30 ms ago in our clock is 30 ms ago in SteamVR's.
	CHECK(std::llabs((ovrn::Camera::steamvr_ticks(mono - 30000000) - got) + 30000000) < 1000);
}
#endif

namespace {

//! The decode as it was (bcdec_bc4 into a 4x4 buffer, then the brightening table), for the comparison below.
void
reference_decode(const uint8_t *pair, uint8_t *nv12, int scale, const uint8_t lut[256])
{
	const uint32_t ow = W / scale, mw = 2 * ow, mh = H / scale;
	const size_t row_bytes = (STRIDE / 4) * BCDEC_BC4_BLOCK_SIZE, image_bytes = (size_t)STRIDE * H / 2;
	uint8_t block[16];
	for (int cam = 0; cam < 2; cam++) {
		const uint8_t *src = pair + cam * image_bytes;
		for (uint32_t by = 0; by < H / 4; by++) {
			for (uint32_t bx = 0; bx < W / 4; bx++) {
				bcdec_bc4(src + by * row_bytes + bx * BCDEC_BC4_BLOCK_SIZE, block, 4, 0);
				if (scale == 1) {
					for (int y = 0; y < 4; y++) {
						for (int x = 0; x < 4; x++) {
							nv12[(size_t)(by * 4 + y) * mw + cam * ow + bx * 4 + x] = lut[block[y * 4 + x]];
						}
					}
					continue;
				}
				for (int y = 0; y < 2; y++) {
					for (int x = 0; x < 2; x++) {
						const uint8_t *q = block + y * 8 + x * 2;
						nv12[(size_t)(by * 2 + y) * mw + cam * ow + bx * 2 + x] =
						    lut[(q[0] + q[1] + q[4] + q[5] + 2) / 4];
					}
				}
			}
		}
	}
	memset(nv12 + (size_t)mw * mh, 128, (size_t)mw * mh / 2);
}

} // namespace

TEST_CASE("ovrn camera: the decode gives bcdec's picture bit for bit (random blocks, full and half size), and its time")
{
	unsetenv("OVRN_CAMERA_GAMMA"); // the default brightening
	std::vector<uint8_t> src(2 * IMAGE_BYTES);
	uint64_t r = 0x9E3779B97F4A7C15ull;
	for (auto &b : src) {
		r ^= r << 13, r ^= r >> 7, r ^= r << 17;
		b = (uint8_t)r;
	}
	for (int half = 0; half < 2; half++) {
		FakeBackend backend;
		ovrn::CameraInfo i = info();
		i.half = half != 0;
		ovrn::Camera cam(&backend, i);
		const int scale = half ? 2 : 1;
		const size_t bytes = (size_t)(2 * W / scale) * (H / scale) * 3 / 2;
		std::vector<uint8_t> got(bytes), want(bytes);
		uint8_t lut[256];
		const float gamma = 0.5f; // DriverKit's default (OVRN_CAMERA_GAMMA unset)
		for (int k = 0; k < 256; k++) {
			lut[k] = (uint8_t)lroundf(255.0f * powf(k / 255.0f, gamma));
		}
		cam.decode(src.data(), got.data());
		reference_decode(src.data(), want.data(), scale, lut);
		CHECK((got == want)); // as one yes or no: Catch would write both pictures out as text
		// The path for CPUs without SSSE3, row by row.
		std::vector<uint8_t> plain(bytes);
		const size_t row_bytes = (STRIDE / 4) * 8;
		for (int c = 0; c < 2; c++) {
			for (uint32_t by = 0; by < H / 4; by++) {
				cam.decode_row_plain(src.data() + c * IMAGE_BYTES + by * row_bytes,
				                     plain.data() + (size_t)(by * 4 / scale) * (2 * W / scale) + c * (W / scale));
			}
		}
		memset(plain.data() + (size_t)(2 * W / scale) * (H / scale), 128, bytes - (size_t)(2 * W / scale) * (H / scale));
		CHECK((plain == want));
		const int n = 30;
		auto t0 = std::chrono::steady_clock::now();
		for (int k = 0; k < n; k++) {
			reference_decode(src.data(), want.data(), scale, lut);
		}
		auto t1 = std::chrono::steady_clock::now();
		for (int k = 0; k < n; k++) {
			cam.decode(src.data(), got.data());
		}
		auto t2 = std::chrono::steady_clock::now();
		printf("decode %s: before %.2f ms, now %.2f ms per picture pair\n", half ? "half size" : "full size",
		       std::chrono::duration<double, std::milli>(t1 - t0).count() / n,
		       std::chrono::duration<double, std::milli>(t2 - t1).count() / n);
	}
}

TEST_CASE("ovrn camera: the BC4 palette table equals bcdec for every endpoint pair")
{
	int bad = 0;
	for (int a0 = 0; a0 < 256; a0++) {
		for (int a1 = 0; a1 < 256; a1++) {
			for (int k = 0; k < 8; k++) {
				uint64_t b = (uint64_t)a0 | ((uint64_t)a1 << 8);
				for (int i = 0; i < 16; i++) {
					b |= (uint64_t)k << (16 + 3 * i);
				}
				uint8_t raw[8], blk[16];
				memcpy(raw, &b, 8); // bcdec reads the block through a pointer cast: give it bytes
				bcdec_bc4(raw, blk, 4, 0);
				alignas(16) uint8_t pal[16] = {};
				ovrn::Camera::bc4_palette(b, pal);
				bad += pal[k] != blk[0];
			}
		}
	}
	CHECK(bad == 0);
}

TEST_CASE("ovrn camera: picture ages are measured per stage and logged (exposure -> USB done -> worker -> SteamVR)")
{
	unsetenv("OVRN_CAMERA_GAMMA");
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	cam.age_log_interval_ns = 100000000; // 0.1 s
	vr::IVRCameraComponent *c = &cam;
	int count = 0;
	uint32_t bytes = 0;
	REQUIRE(c->GetCameraFrameBufferingRequirements(&count, &bytes));
	std::vector<std::vector<uint8_t>> buffers(count, std::vector<uint8_t>(bytes));
	std::vector<void *> ptrs;
	for (auto &b : buffers) {
		ptrs.push_back(b.data());
	}
	REQUIRE(c->SetCameraFrameBuffering(count, ptrs.data(), bytes));
	REQUIRE(c->StartVideoStream());
	REQUIRE(backend.fn);
	cam.setRoomViewShown(true);
	std::vector<uint8_t> src = pair(200, 40, 90);
	// Pictures exposed 30 ms before they arrive, at 60 a second, for 0.4 s.
	for (int i = 0; i < 24; i++) {
		backend.fn(src.data(), src.size(), ovrn::now_ns() - 30000000);
		std::this_thread::sleep_for(std::chrono::microseconds(16683));
	}
	double age = NAN;
	const std::string line = cam.lastAgeLine(&age);
	printf("%s", line.c_str());
	CHECK(line.find("to SteamVR") != std::string::npos);
	CHECK(age >= 30.0);
	CHECK(age < 40.0); // 30 ms before arrival + the decode (a few ms)
	c->StopVideoStream();
}

TEST_CASE("ovrn camera: Room View 3D's shape is offered whenever pictures go to SteamVR (SteamVR decides when it's drawn)")
{
	// A SteamVR that doesn't abort: pictures always go, so the shape is always offered; the room mesh writes it only
	// while SteamVR runs Room View 3D (for Room View, before the headset is tracked, at the bounds), whatever our
	// reading of Room View's state (2026-12-04 01:29:57: an empty shape then left an empty room in place of the sky).
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	cam.setAborts(ovrn::RingLog::Aborts::No);
	cam.constructRoomView(true, false);
	CHECK(cam.roomMeshVisible());
	cam.setGame(true);
	cam.setRoomViewShown(false);
	CHECK(cam.roomMeshVisible());
	cam.setRoomViewShown(true);
	CHECK(cam.roomMeshVisible());
	cam.setGame(false);
	CHECK(cam.roomMeshVisible());
}

TEST_CASE("ovrn camera: on a SteamVR that aborts, the shape only while pictures go (else it would be black)")
{
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	cam.setAborts(ovrn::RingLog::Aborts::Yes);
	cam.constructRoomView(true, false); // closed, no game: no pictures
	CHECK_FALSE(cam.roomMeshVisible());
	cam.setRoomViewShown(true); // shown: every picture
	CHECK(cam.roomMeshVisible());
	cam.pauseUploads(1000000000, "test"); // SteamVR uploading a lot: no pictures
	CHECK_FALSE(cam.roomMeshVisible());
}

TEST_CASE("ovrn camera: on a SteamVR that doesn't abort, every picture goes to SteamVR whatever Room View's state")
{
	FakeBackend backend;
	ovrn::Camera cam(&backend, info());
	cam.setAborts(ovrn::RingLog::Aborts::No);
	auto full = [&] { return cam.deliveryRate() > 59.0; };
	cam.constructRoomView(true, false);
	CHECK(full());
	cam.setGame(true);
	CHECK(full());
	cam.setRoomViewShown(true);
	CHECK(full());
	cam.setRoomViewShown(false);
	CHECK(full());
	cam.setRoomSetup(true, 1000000000);
	CHECK(full());
	cam.setGame(false);
	CHECK(full());
}
