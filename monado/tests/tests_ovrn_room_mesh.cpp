// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Room View 3D's mesh queue (ovrn_room_mesh.hpp) against a fake SteamVR that reads it as vrcompositor 2.19.6
 *        does (its disassembly, 0x2c8df0..0x2ccfea).
 */

#include "catch_amalgamated.hpp"
#ifdef _WIN32
#include "ovrn_test_windows.hpp"
#endif

#include "ovrn_room_mesh.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using ovrn::RoomMesh;
using ovrn::RoomMeshShape;

namespace {

//! SteamVR's internal queue and paths, in memory: one queue, a few blocks, path values by name per container.
struct FakeSteamVR : ovrn::steamvr::FrameQueue, ovrn::steamvr::Paths
{
	std::mutex m;
	std::map<uint64_t, std::string> names; // path handle -> name
	std::map<std::pair<uint64_t, std::string>, std::vector<uint8_t>> values;
	std::map<std::pair<uint64_t, std::string>, uint32_t> tags;
	std::string queueName;
	uint32_t dataBytes = 0, blockCount = 0;
	std::vector<std::vector<uint8_t>> blocks;
	int written = -1, writing = -1, destroyed = 0;

	static constexpr uint64_t kQueue = 0x7000;
	static uint64_t
	blockHandle(int i)
	{
		return 0x8000 + (uint64_t)i;
	}

	ovrn::steamvr::QueueResult
	Create(vr::PropertyContainerHandle_t *out, const char *path, uint32_t data, uint32_t, uint32_t count,
	       uint32_t) override
	{
		std::lock_guard<std::mutex> l(m);
		queueName = path;
		dataBytes = data;
		blockCount = count;
		blocks.assign(count, std::vector<uint8_t>(data));
		*out = kQueue;
		return ovrn::steamvr::QueueResult::Ok;
	}
	void
	unused_connect() override
	{}
	ovrn::steamvr::QueueResult
	Destroy(vr::PropertyContainerHandle_t) override
	{
		destroyed++;
		return ovrn::steamvr::QueueResult::Ok;
	}
	ovrn::steamvr::QueueResult
	AcquireWriteOnlyBlock(vr::PropertyContainerHandle_t, vr::PropertyContainerHandle_t *out, void **buf) override
	{
		std::lock_guard<std::mutex> l(m);
		writing = (written + 1) % (int)blockCount;
		*out = blockHandle(writing);
		*buf = blocks[writing].data();
		return ovrn::steamvr::QueueResult::Ok;
	}
	ovrn::steamvr::QueueResult
	ReleaseWriteOnlyBlock(vr::PropertyContainerHandle_t, vr::PropertyContainerHandle_t b) override
	{
		std::lock_guard<std::mutex> l(m);
		written = (int)(b - 0x8000);
		return ovrn::steamvr::QueueResult::Ok;
	}
	void
	unused_wait_and_acquire_read() override
	{}
	void
	unused_acquire_read() override
	{}
	void
	unused_release_read() override
	{}
	ovrn::steamvr::QueueResult
	QueueHasReader(vr::PropertyContainerHandle_t, bool *out) override
	{
		*out = true;
		return ovrn::steamvr::QueueResult::Ok;
	}

	vr::ETrackedPropertyError
	ReadPathBatch(vr::PropertyContainerHandle_t c, ovrn::steamvr::PathRead *r, uint32_t n) override
	{
		std::lock_guard<std::mutex> l(m);
		for (uint32_t i = 0; i < n; i++) {
			auto k = std::make_pair((uint64_t)c, names[r[i].path]);
			if (!values.count(k)) {
				r[i].error = vr::TrackedProp_ValueNotProvidedByDevice;
				continue;
			}
			const auto &v = values[k];
			r[i].tag = tags[k];
			r[i].required_bytes = (uint32_t)v.size();
			memcpy(r[i].buffer, v.data(), std::min<size_t>(v.size(), r[i].buffer_bytes));
		}
		return vr::TrackedProp_Success;
	}
	vr::ETrackedPropertyError
	WritePathBatch(vr::PropertyContainerHandle_t c, ovrn::steamvr::PathWrite *w, uint32_t n) override
	{
		std::lock_guard<std::mutex> l(m);
		for (uint32_t i = 0; i < n; i++) {
			auto k = std::make_pair((uint64_t)c, names[w[i].path]);
			const uint8_t *b = static_cast<const uint8_t *>(w[i].buffer);
			values[k] = std::vector<uint8_t>(b, b + w[i].buffer_bytes);
			tags[k] = w[i].tag;
		}
		return vr::TrackedProp_Success;
	}
	vr::ETrackedPropertyError
	StringToHandle(ovrn::steamvr::PathHandle *out, const char *path) override
	{
		std::lock_guard<std::mutex> l(m);
		for (const auto &e : names) {
			if (e.second == path) {
				*out = e.first;
				return vr::TrackedProp_Success;
			}
		}
		*out = names.size() + 1;
		names[*out] = path;
		return vr::TrackedProp_Success;
	}
	void
	unused_handle_to_string() override
	{}

	template <typename T>
	bool
	get(uint64_t c, const std::string &name, uint32_t tag, T *out)
	{
		std::lock_guard<std::mutex> l(m);
		auto k = std::make_pair(c, "/lighthouse/depthAugmentedPassthrough/" + name);
		if (!values.count(k) || tags[k] != tag || values[k].size() != sizeof(T)) {
			return false;
		}
		memcpy(out, values[k].data(), sizeof(T));
		return true;
	}
	//! The compositor's processingMode write (int32 on the queue).
	void
	setProcessing(int32_t v)
	{
		std::lock_guard<std::mutex> l(m);
		auto k = std::make_pair(kQueue, std::string("/lighthouse/depthAugmentedPassthrough/processingMode"));
		values[k] = std::vector<uint8_t>((uint8_t *)&v, (uint8_t *)&v + 4);
		tags[k] = vr::k_unInt32PropertyTag;
	}

	//! One read as vrcompositor does it; false when there's no new mesh.
	struct Read
	{
		uint64_t id = 0;
		std::vector<float> left, right;
	};
	bool
	read(uint64_t *last_id, Read *out)
	{
		bool up = false;
		int32_t w = 0, h = 0, lc = 0, rc = 0;
		uint64_t id = 0;
		if (!get(kQueue, "meshIsUpToDate", vr::k_unBoolPropertyTag, &up) || !up) {
			return false;
		}
		REQUIRE(get(kQueue, "meshWidth", vr::k_unInt32PropertyTag, &w));
		REQUIRE(get(kQueue, "meshHeight", vr::k_unInt32PropertyTag, &h));
		int b;
		{
			std::lock_guard<std::mutex> l(m);
			b = written;
		}
		if (b < 0) {
			return false;
		}
		REQUIRE(get(blockHandle(b), "meshId", vr::k_unUint64PropertyTag, &id));
		if (id == *last_id) {
			return false;
		}
		REQUIRE(get(blockHandle(b), "leftMeshElementCount", vr::k_unInt32PropertyTag, &lc));
		REQUIRE(get(blockHandle(b), "rightMeshElementCount", vr::k_unInt32PropertyTag, &rc));
		const size_t n = (size_t)w * h * 3;
		std::lock_guard<std::mutex> l(m);
		REQUIRE((size_t)lc + n <= dataBytes / sizeof(float));
		// As the compositor uses them: the left count is where the right vertices start (floats), the right count the
		// byte size of the right eye's 20-byte vertex buffer upload.
		REQUIRE((size_t)lc == n);
		REQUIRE((size_t)rc == (size_t)w * h * 20);
		const float *f = reinterpret_cast<const float *>(blocks[b].data());
		out->id = id;
		out->left.assign(f, f + n);
		out->right.assign(f + lc, f + lc + n);
		*last_id = id;
		return true;
	}
};

//! A camera like the PS VR2's: 1016 px, ~150 degrees, a fisheye fitted as Extended_FTheta.
ovrn::CameraInfo
testInfo()
{
	ovrn::CameraInfo i;
	i.width = i.height = 1016;
	for (int c = 0; c < 2; c++) {
		i.fx[c] = i.fy[c] = 300;
		i.cx[c] = 508 + (c ? 4 : -3);
		i.cy[c] = 510;
		i.ftheta[c][0] = -0.05;
		i.ftheta[c][1] = 0.004;
	}
	return i;
}

double
len(const float *v)
{
	return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

} // namespace

TEST_CASE("room mesh: test grids")
{
	std::vector<float> g(RoomMesh::kW * RoomMesh::kH * 3);
	const int w = RoomMesh::kW, h = RoomMesh::kH;
	for (RoomMeshShape s : {RoomMeshShape::Sphere, RoomMeshShape::SphereFlip, RoomMeshShape::OpenVR,
	                        RoomMeshShape::OpenCV}) {
		ovrn::room_mesh_test_grid(s, w, h, 2.0f, g.data());
		double worst = 0;
		for (int i = 0; i < w * h; i++) {
			worst = std::max(worst, std::fabs(len(&g[3 * i]) - 2.0));
		}
		CHECK(worst < 1e-4); // every vertex 2 m from the camera
	}
	// In front of the camera: OpenVR looks along -Z with +Y up, OpenCV along +Z with +Y down; the top-left vertex is
	// up and to the left in both.
	ovrn::room_mesh_test_grid(RoomMeshShape::OpenVR, w, h, 2.0f, g.data());
	for (int i = 0; i < w * h; i++) {
		CHECK(g[3 * i + 2] < 0);
	}
	CHECK(g[0] < 0);
	CHECK(g[1] > 0);
	ovrn::room_mesh_test_grid(RoomMeshShape::OpenCV, w, h, 2.0f, g.data());
	for (int i = 0; i < w * h; i++) {
		CHECK(g[3 * i + 2] > 0);
	}
	CHECK(g[0] < 0);
	CHECK(g[1] < 0);
	// The sphere's top row is straight up; the flipped one has it straight down.
	ovrn::room_mesh_test_grid(RoomMeshShape::Sphere, w, h, 2.0f, g.data());
	CHECK(g[1] == Catch::Approx(2.0).margin(1e-4));
	ovrn::room_mesh_test_grid(RoomMeshShape::SphereFlip, w, h, 2.0f, g.data());
	CHECK(g[1] == Catch::Approx(-2.0).margin(1e-4));
}

TEST_CASE("room mesh: probe order")
{
	RoomMeshShape s;
	REQUIRE(RoomMesh::shapeAt("probe", 0, &s));
	CHECK(s == RoomMeshShape::Sphere);
	RoomMesh::shapeAt("probe", 16, &s);
	CHECK(s == RoomMeshShape::SphereFlip);
	RoomMesh::shapeAt("probe", 31, &s);
	CHECK(s == RoomMeshShape::OpenVR);
	RoomMesh::shapeAt("probe", 46, &s);
	CHECK(s == RoomMeshShape::OpenCV);
	RoomMesh::shapeAt("probe", 61, &s);
	CHECK(s == RoomMeshShape::Sphere);
	CHECK_FALSE(RoomMesh::shapeAt("nonsense", 0, &s));
	REQUIRE(RoomMesh::shapeAt("radius", 0, &s));
	CHECK(s == RoomMeshShape::Sphere); // far
	RoomMesh::shapeAt("radius", 21, &s);
	CHECK(s == RoomMeshShape::SphereFlip); // near (drawn as the sphere at the set distance)
	RoomMesh::shapeAt("radius", 41, &s);
	CHECK(s == RoomMeshShape::Sphere);
}

TEST_CASE("room mesh: the queue as SteamVR's compositor reads it")
{
	setenv("OVRN_ROOM_MESH", "sphere", 1);
	FakeSteamVR fake;
	uint64_t last = 0;
	FakeSteamVR::Read r;
	{
		RoomMesh mesh;
		REQUIRE(mesh.start(&fake, &fake, testInfo()));
		CHECK(fake.queueName == "/lighthouse/depthAugmentedPassthrough/rawMesh");
		CHECK(fake.dataBytes >= 2u * RoomMesh::kW * RoomMesh::kH * 3 * sizeof(float));
		int32_t w = 0, h = 0;
		CHECK(fake.get(FakeSteamVR::kQueue, "meshWidth", vr::k_unInt32PropertyTag, &w));
		CHECK(fake.get(FakeSteamVR::kQueue, "meshHeight", vr::k_unInt32PropertyTag, &h));
		CHECK(w == RoomMesh::kW);
		CHECK(h == RoomMesh::kH);
		// No pictures offered and SteamVR not running Room View 3D at the start: the empty mesh at once.
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		REQUIRE(fake.read(&last, &r));
		CHECK(r.id == 1);
		CHECK(r.left[0] == r.left[3 * 100]); // every vertex at one point
		mesh.setVisible(true); // Room View on (Camera::updateRate)
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		CHECK_FALSE(fake.read(&last, &r)); // pictures offered but SteamVR not running Room View 3D: nothing new
		fake.setProcessing(1);
		bool got = false;
		for (int i = 0; i < 30 && !got; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			got = fake.read(&last, &r);
		}
		REQUIRE(got);
		CHECK(r.id == 2);
		REQUIRE(r.left.size() == (size_t)RoomMesh::kW * RoomMesh::kH * 3);
		REQUIRE(r.right.size() == r.left.size());
		CHECK(len(&r.left[0]) == Catch::Approx(2.0).margin(1e-4));
		CHECK(len(&r.right[3 * 100]) == Catch::Approx(2.0).margin(1e-4));
		// The same mesh isn't sent again; after a stop and a new start it is (a new id).
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		CHECK_FALSE(fake.read(&last, &r));
		// SteamVR stops: the empty mesh at once, so no shape is left that it could draw over its sky.
		fake.setProcessing(0);
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		REQUIRE(fake.read(&last, &r));
		CHECK(r.id == 3);
		CHECK(r.left[0] == r.left[3 * 100]); // every vertex at one point
		fake.setProcessing(1);
		got = false;
		for (int i = 0; i < 30 && !got; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			got = fake.read(&last, &r);
		}
		CHECK(got);
		CHECK(r.id == 4);
		CHECK(len(&r.left[0]) == Catch::Approx(2.0).margin(1e-4));
	}
	CHECK(fake.destroyed == 1); // the queue is taken away at stop
	unsetenv("OVRN_ROOM_MESH");
}

TEST_CASE("room mesh: off")
{
	setenv("OVRN_ROOM_MESH", "off", 1);
	FakeSteamVR fake;
	RoomMesh mesh;
	CHECK_FALSE(mesh.start(&fake, &fake, testInfo()));
	CHECK(fake.queueName.empty());
	unsetenv("OVRN_ROOM_MESH");
}

TEST_CASE("room mesh: grid over the camera's picture")
{
	const ovrn::CameraInfo info = testInfo();
	const int w = RoomMesh::kW, h = RoomMesh::kH;
	std::vector<float> g(w * h * 3);
	for (int cam = 0; cam < 2; cam++) {
		ovrn::room_mesh_camera_grid(info, cam, w, h, 2.0f, g.data());
		double worst = 0;
		for (int i = 0; i < w * h; i++) {
			worst = std::max(worst, std::fabs(len(&g[3 * i]) - 2.0));
			CHECK(std::isfinite(g[3 * i]));
		}
		CHECK(worst < 1e-4);
		// The picture's centre looks straight ahead (-Z); its top-left corner up and to the left; nothing behind.
		const float *mid = &g[3 * ((h / 2) * w + w / 2)];
		CHECK(mid[2] < -1.9f);
		CHECK(g[0] < 0);
		CHECK(g[1] > 0);
		for (int i = 0; i < w * h; i++) {
			CHECK(g[3 * i + 2] < 0.2f);
		}
		// Each vertex projects back onto its pixel through the fitted model (inside the usable circle).
		const int r = 10, c = 20;
		const float *v = &g[3 * (r * w + c)];
		const double x = v[0], y = -v[1], z = -v[2]; // to OpenCV axes
		const double t = std::atan2(std::hypot(x, y), z);
		double rd = t;
		for (int k = 0; k < 4; k++) {
			rd += info.ftheta[cam][k] * std::pow(t, 2 * k + 3);
		}
		const double px = info.cx[cam] + info.fx[cam] * rd * x / std::hypot(x, y);
		const double py = info.cy[cam] + info.fy[cam] * rd * y / std::hypot(x, y);
		const double wantx = (double)c / (w - 1) * info.width, wanty = (double)r / (h - 1) * info.height;
		if (std::hypot(wantx - info.cx[cam], wanty - info.cy[cam]) < 0.5 * info.width - 1) {
			CHECK(px == Catch::Approx(wantx).margin(0.05));
			CHECK(py == Catch::Approx(wanty).margin(0.05));
		}
	}
	RoomMeshShape s;
	REQUIRE(RoomMesh::shapeAt("camera", 5, &s));
	CHECK(s == RoomMeshShape::Camera);
}

TEST_CASE("room mesh: follow keeps a sphere on each camera in raw tracking space")
{
	setenv("OVRN_ROOM_MESH", "follow", 1);
	FakeSteamVR fake;
	std::mutex m;
	ovrn::Vec3 at[2] = {{-1.07, 1.41, -0.58}, {-0.99, 1.41, -0.58}}; // cameras 8 cm apart, 1.8 m from the origin
	bool tracked = true;
	uint64_t last = 0;
	FakeSteamVR::Read r;
	RoomMesh mesh;
	REQUIRE(mesh.start(&fake, &fake, testInfo(), [&](ovrn::Vec3 out[2]) {
		std::lock_guard<std::mutex> l(m);
		out[0] = at[0];
		out[1] = at[1];
		return tracked;
	}));
	mesh.setVisible(true); // Room View on (Camera::updateRate)
	fake.setProcessing(1);
	auto wait_mesh = [&]() {
		for (int i = 0; i < 40; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(25));
			if (fake.read(&last, &r)) {
				return true;
			}
		}
		return false;
	};
	REQUIRE(wait_mesh());
	auto check_around = [&](const std::vector<float> &v, const ovrn::Vec3 &c) {
		double worst = 0;
		for (size_t i = 0; i < v.size() / 3; i++) {
			const double d = std::sqrt((v[3 * i] - c.x) * (v[3 * i] - c.x) + (v[3 * i + 1] - c.y) * (v[3 * i + 1] - c.y) +
			                           (v[3 * i + 2] - c.z) * (v[3 * i + 2] - c.z));
			worst = std::max(worst, std::fabs(d - 2.0));
		}
		return worst;
	};
	CHECK(check_around(r.left, at[0]) < 1e-4); // every left vertex 2 m from camera 0
	CHECK(check_around(r.right, at[1]) < 1e-4);
	// A 2 mm move: no new mesh; a 3 cm move: a new one around the new place.
	{
		std::lock_guard<std::mutex> l(m);
		at[0].x += 0.002;
		at[1].x += 0.002;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	CHECK_FALSE(fake.read(&last, &r));
	{
		std::lock_guard<std::mutex> l(m);
		at[0].z += 0.03;
		at[1].z += 0.03;
	}
	REQUIRE(wait_mesh());
	CHECK(check_around(r.left, at[0]) < 1e-4);
	// Head not tracked: nothing new, the last mesh stays.
	{
		std::lock_guard<std::mutex> l(m);
		tracked = false;
		at[0].y += 0.5;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	CHECK_FALSE(fake.read(&last, &r));
	mesh.stop();
	unsetenv("OVRN_ROOM_MESH");
}

// The triangles SteamVR 2.19.6 really draws from a mesh: its 32-bit grid indices read as 16-bit, first half only.
static std::vector<std::array<int, 3>>
drawn_triangles(int w, int h)
{
	std::vector<uint32_t> idx;
	for (int r = 0; r < h - 1; r++) {
		for (int c = 0; c < w - 1; c++) {
			const uint32_t i = (uint32_t)(r * w + c);
			for (uint32_t v : {i, i + 1, i + w + 1, i, i + w + 1, i + (uint32_t)w}) {
				idx.push_back(v);
			}
		}
	}
	const uint16_t *s = reinterpret_cast<const uint16_t *>(idx.data()); // little-endian, as the GPU reads it
	std::vector<std::array<int, 3>> tris;
	for (size_t t = 0; t + 2 < idx.size(); t += 3) { // the 32-bit count, read as 16-bit values
		std::array<int, 3> tri = {s[t], s[t + 1], s[t + 2]};
		if (tri[0] != tri[1] && tri[1] != tri[2] && tri[0] != tri[2]) {
			tris.push_back(tri);
		}
	}
	return tris;
}

TEST_CASE("room mesh: facing reference: the fans SteamVR drew from the sphere's top pole")
{
	// In the headset frames of the sphere mesh (capture B14) the drawn triangles were (i, 0, i+1) with vertex 0 the
	// sphere's top pole: their facing is the one SteamVR's culling keeps.
	const int w = RoomMesh::kW, h = RoomMesh::kH;
	std::vector<float> g(w * h * 3);
	ovrn::room_mesh_test_grid(RoomMeshShape::Sphere, w, h, 2.0f, g.data());
	auto at = [&](int i) { return ovrn::Vec3{g[3 * i], g[3 * i + 1], g[3 * i + 2]}; };
	int checked = 0;
	for (const auto &t : drawn_triangles(w, h)) {
		const ovrn::Vec3 a = at(t[0]), p = at(t[1]), b = at(t[2]);
		const double fx = (p.y - a.y) * (b.z - a.z) - (p.z - a.z) * (b.y - a.y);
		const double fy = (p.z - a.z) * (b.x - a.x) - (p.x - a.x) * (b.z - a.z);
		const double fz = (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x);
		const double area = std::sqrt(fx * fx + fy * fy + fz * fz);
		if (area < 1e-6) {
			continue;
		}
		checked++;
		CHECK(fx * (0 - a.x) + fy * (0 - a.y) + fz * (0 - a.z) < 0); // camera at the sphere's centre (origin)
	}
	CHECK(checked > 100);
}

TEST_CASE("room mesh: the cone survives SteamVR's 16-bit reading of its index buffer")
{
	const int w = RoomMesh::kW, h = RoomMesh::kH;
	const auto tris = drawn_triangles(w, h);
	REQUIRE(tris.size() > 1000);
	for (const auto &t : tris) {
		REQUIRE(t[1] == 0); // every drawn triangle fans from vertex 0
	}
	const ovrn::Vec3 c{0.05, 1.6, -0.2};
	std::vector<float> g(w * h * 3);
	ovrn::room_mesh_cone(c, w, h, g.data());
	// Every drawn triangle: the apex and two neighbouring ring points (or the same point twice: degenerate), the
	// triangle's plane more than 10 m from the camera.
	auto at = [&](int i) { return ovrn::Vec3{g[3 * i], g[3 * i + 1], g[3 * i + 2]}; };
	int real = 0;
	double nearest = 1e9;
	for (const auto &t : tris) {
		const ovrn::Vec3 a = at(t[0]), p = at(t[1]), b = at(t[2]);
		CHECK(p.y == Catch::Approx(c.y - 30.0).margin(1e-3));
		if (a.y < c.y || b.y < c.y) {
			continue; // a vertex of a row at the apex: no area, nothing drawn
		}
		CHECK(a.y == Catch::Approx(c.y + 52.0).margin(1e-3));
		CHECK(b.y == Catch::Approx(c.y + 52.0).margin(1e-3));
		const double ux = a.x - p.x, uy = a.y - p.y, uz = a.z - p.z, vx = b.x - p.x, vy = b.y - p.y, vz = b.z - p.z;
		const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
		const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
		if (nl < 1e-6) {
			continue; // degenerate (a ring point repeated)
		}
		real++;
		// Facing: n = (p - a) x (b - a) must point away from the camera, as for the fans SteamVR drew from the top
		// pole of our sphere (kept by its back-face culling; the other side was culled, all black, capture B15).
		const double fx = (p.y - a.y) * (b.z - a.z) - (p.z - a.z) * (b.y - a.y);
		const double fy = (p.z - a.z) * (b.x - a.x) - (p.x - a.x) * (b.z - a.z);
		const double fz = (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x);
		CHECK(fx * (c.x - a.x) + fy * (c.y - a.y) + fz * (c.z - a.z) < 0);
		const double d = std::fabs((c.x - p.x) * nx + (c.y - p.y) * ny + (c.z - p.z) * nz) / nl;
		nearest = std::min(nearest, d);
	}
	printf("cone: %d drawn triangles, nearest plane %.1f m from the camera\n", real, nearest);
	CHECK(real > 60);
	CHECK(nearest > 10.0);
	// The fans close the cone, each ring segment (c, c+1), c = 1..62, drawn exactly once: with every row on the ring
	// each was drawn 46-48 times over, and SteamVR's frames came late (wait-for-present switched off, 2026-12-03).
	std::map<std::pair<int, int>, int> seg;
	for (const auto &t : tris) {
		const ovrn::Vec3 a = at(t[0]), b = at(t[2]);
		if (a.y < c.y || b.y < c.y || t[0] == t[2]) {
			continue;
		}
		seg[{t[0], t[2]}]++;
	}
	CHECK(seg.size() == (size_t)(w - 2));
	for (int k = 1; k < w - 1; k++) {
		CHECK(seg[{k, k + 1}] == 1);
	}
}

TEST_CASE("room mesh: with no camera pictures going to SteamVR it gets an empty mesh (its sky stays uncovered)")
{
	setenv("OVRN_ROOM_MESH", "cone", 1);
	FakeSteamVR fake;
	ovrn::Vec3 at[2] = {{0.1, 1.6, 0.2}, {0.18, 1.6, 0.2}};
	uint64_t last = 0;
	FakeSteamVR::Read r;
	RoomMesh mesh;
	REQUIRE(mesh.start(&fake, &fake, testInfo(), [&](ovrn::Vec3 out[2]) {
		out[0] = at[0];
		out[1] = at[1];
		return true;
	}));
	auto wait_mesh = [&]() {
		for (int i = 0; i < 40; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(25));
			if (fake.read(&last, &r)) {
				return true;
			}
		}
		return false;
	};
	auto empty = [](const std::vector<float> &v) {
		for (size_t i = 3; i < v.size(); i++) {
			if (v[i] != v[i % 3]) {
				return false;
			}
		}
		return !v.empty();
	};
	// No pictures from the start: the queue gets the empty mesh before SteamVR runs Room View 3D at all.
	REQUIRE(wait_mesh());
	CHECK(empty(r.left));
	CHECK(empty(r.right));
	// SteamVR runs Room View 3D without pictures going (a SteamVR that aborts, Room View closed): still empty, as a
	// shape would be black (2026-12-03 20:43:18, 22:36:01).
	fake.setProcessing(1);
	if (wait_mesh()) {
		CHECK(empty(r.left));
		CHECK(empty(r.right));
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(150));
	CHECK_FALSE(fake.read(&last, &r)); // once
	// Pictures go: the cone, as SteamVR runs Room View 3D.
	mesh.setVisible(true);
	REQUIRE(wait_mesh());
	CHECK_FALSE(empty(r.left));
	CHECK(std::fabs(r.left[1] - 1.6f) > 10.0f); // the cone's apex, 30 m below
	// Pictures stop while SteamVR goes on: empty again.
	mesh.setVisible(false);
	REQUIRE(wait_mesh());
	CHECK(empty(r.left));
	CHECK(empty(r.right));
	mesh.stop();
}

TEST_CASE("room mesh: the room-size cone: drawn whole by SteamVR, facing the camera, at room distances")
{
	const int w = RoomMesh::kW, h = RoomMesh::kH;
	const auto tris = drawn_triangles(w, h);
	const ovrn::Vec3 c{0.3, 1.6, -0.4};
	std::vector<float> g(w * h * 3);
	ovrn::room_mesh_cone(c, w, h, g.data(), ovrn::room_cone_scale());
	auto at = [&](int i) { return ovrn::Vec3{g[3 * i], g[3 * i + 1], g[3 * i + 2]}; };
	int real = 0;
	for (const auto &t : tris) {
		const ovrn::Vec3 a = at(t[0]), p = at(t[1]), b = at(t[2]);
		const double fx = (p.y - a.y) * (b.z - a.z) - (p.z - a.z) * (b.y - a.y);
		const double fy = (p.z - a.z) * (b.x - a.x) - (p.x - a.x) * (b.z - a.z);
		const double fz = (p.x - a.x) * (b.y - a.y) - (p.y - a.y) * (b.x - a.x);
		if (std::sqrt(fx * fx + fy * fy + fz * fz) < 1e-9) {
			continue;
		}
		real++;
		CHECK(fx * (c.x - a.x) + fy * (c.y - a.y) + fz * (c.z - a.z) < 0); // the facing SteamVR's culling keeps
	}
	CHECK(real > 60);
	// Distance along a direction (elevation e, any heading) from the camera to the cone's mantle: the line from the apex
	// (0, -A) to the ring (R, H) in the vertical plane, r = (y + A) * R / (A + H).
	const double k = ovrn::room_cone_scale(), A = 30.0 * k, H = 52.0 * k, R = 30.0 * k;
	auto dist = [&](double elev_deg) {
		const double e = elev_deg * 3.14159265358979323846 / 180.0;
		// r = s cos e, y = s sin e: s cos e = (s sin e + A) R / (A + H)
		return A * R / ((A + H) * std::cos(e) - R * std::sin(e));
	};
	printf("room cone: level %.2f m, 28 deg down %.2f m, 60 deg down %.2f m, 30 deg up %.2f m\n", dist(0), dist(-28),
	       dist(-60), dist(30));
	CHECK(dist(0) == Catch::Approx(2.5).margin(0.01));
	CHECK(dist(-28) > 2.0);
	CHECK(dist(-28) < 4.0);
	CHECK(dist(-60) < 4.0);
	CHECK(dist(55) > 0.0); // still covered near the ring's 60 degrees
	// Coverage: every ring segment drawn exactly once (no overdraw).
	std::map<std::pair<int, int>, int> seg;
	for (const auto &t : tris) {
		const ovrn::Vec3 a = at(t[0]), b = at(t[2]);
		if (a.y < c.y || b.y < c.y || t[0] == t[2]) {
			continue;
		}
		seg[{t[0], t[2]}]++;
	}
	CHECK(seg.size() == (size_t)(w - 2));
	for (int k = 1; k < w - 1; k++) {
		CHECK(seg[{k, k + 1}] == 1);
	}
}

TEST_CASE("room mesh: the room cone stays where it was placed, placed again after 1.5 m")
{
	unsetenv("OVRN_ROOM_MESH"); // the default
	FakeSteamVR fake;
	std::mutex m;
	ovrn::Vec3 at[2] = {{0.0, 1.6, 0.0}, {0.08, 1.6, 0.0}};
	uint64_t last = 0;
	FakeSteamVR::Read r;
	RoomMesh mesh;
	REQUIRE(mesh.start(&fake, &fake, testInfo(), [&](ovrn::Vec3 out[2]) {
		std::lock_guard<std::mutex> l(m);
		out[0] = at[0];
		out[1] = at[1];
		return true;
	}));
	auto wait_mesh = [&]() {
		for (int i = 0; i < 40; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(25));
			if (fake.read(&last, &r)) {
				return true;
			}
		}
		return false;
	};
	mesh.setVisible(true);
	fake.setProcessing(1);
	REQUIRE(wait_mesh());
	const float apex_y = r.left[1];
	CHECK(apex_y == Catch::Approx(1.6 - 30.0 * ovrn::room_cone_scale()).margin(1e-4));
	// Walking 1 m: the cone stays (head movement is corrected against it).
	{
		std::lock_guard<std::mutex> l(m);
		at[0].x += 1.0;
		at[1].x += 1.0;
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(250));
	CHECK_FALSE(fake.read(&last, &r));
	// 1.6 m from where it was placed: placed again around the cameras.
	{
		std::lock_guard<std::mutex> l(m);
		at[0].x += 0.6;
		at[1].x += 0.6;
	}
	REQUIRE(wait_mesh());
	CHECK(r.left[0] == Catch::Approx(1.6).margin(1e-4)); // the apex under camera 0's new place
	mesh.stop();
}

TEST_CASE("room mesh: room setup draws the floor where it is")
{
	const int w = RoomMesh::kW, h = RoomMesh::kH;
	const ovrn::Vec3 c{0.3, 1.52, -0.4};
	const double floor_y = 0.0;
	std::vector<float> g(w * h * 3);
	ovrn::room_mesh_setup_floor(c, floor_y, w, h, g.data());
	auto at = [&](int i) { return ovrn::Vec3{g[3 * i], g[3 * i + 1], g[3 * i + 2]}; };
	auto sub = [](ovrn::Vec3 a, ovrn::Vec3 b) { return ovrn::Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; };
	auto cross = [](ovrn::Vec3 a, ovrn::Vec3 b) {
		return ovrn::Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
	};
	auto dot = [](ovrn::Vec3 a, ovrn::Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
	std::vector<std::array<ovrn::Vec3, 3>> tris;
	for (const auto &t : drawn_triangles(w, h)) {
		const std::array<ovrn::Vec3, 3> v = {at(t[0]), at(t[1]), at(t[2])};
		const ovrn::Vec3 n = cross(sub(v[1], v[0]), sub(v[2], v[0]));
		if (std::sqrt(dot(n, n)) < 1e-6) {
			continue;
		}
		CHECK(dot(n, sub(c, v[0])) < 0); // the facing SteamVR's culling keeps
		tris.push_back(v);
	}
	CHECK(tris.size() == (size_t)(4 * (w - 2))); // three walls and the floor, each wedge once
	// What a camera at @p c sees along a direction: the last triangle drawn there (no depth test).
	auto seen = [&](double elevation, double heading, ovrn::Vec3 *out) {
		const double e = elevation * M_PI / 180.0, a = heading * M_PI / 180.0;
		const ovrn::Vec3 d{std::cos(e) * std::sin(a), std::sin(e), -std::cos(e) * std::cos(a)};
		int hits = 0;
		for (const auto &v : tris) {
			const ovrn::Vec3 e1 = sub(v[1], v[0]), e2 = sub(v[2], v[0]), p = cross(d, e2), s = sub(c, v[0]);
			const double det = dot(e1, p), u = dot(s, p) / det;
			const ovrn::Vec3 q = cross(s, e1);
			const double k = dot(d, q) / det, t = dot(e2, q) / det;
			if (u < 0 || k < 0 || u + k > 1 || t <= 0) {
				continue;
			}
			*out = ovrn::Vec3{c.x + d.x * t, c.y + d.y * t, c.z + d.z * t};
			hits++;
		}
		return hits;
	};
	for (double heading = 1.0; heading < 360.0; heading += 7.3) {
		for (double elevation = -89.0; elevation <= 60.0; elevation += 1.0) {
			ovrn::Vec3 p;
			CAPTURE(heading, elevation);
			const int hits = seen(elevation, heading, &p);
			REQUIRE(hits > 0); // no hole
			CHECK(hits <= 4);
			if (elevation <= -18.0) {
				CHECK(p.y == Catch::Approx(floor_y).margin(1e-4)); // the floor, at its height
			}
		}
	}
	// The mistake this is for: on the room cone a floor point 1 m ahead is drawn nearly a metre under the floor.
	const double k = ovrn::room_cone_scale(), down = std::atan2(c.y, 1.0);
	const double t = 30.0 * k * 30.0 / (82.0 * std::cos(down) + 30.0 * std::sin(down));
	CHECK(c.y - t * std::sin(down) < -0.8);

	CHECK(ovrn::room_mesh_floor_plausible(1.52, 0.0));
	CHECK(ovrn::room_mesh_floor_plausible(1.15, 0.0));       // sitting
	CHECK_FALSE(ovrn::room_mesh_floor_plausible(0.47, 0.0)); // 2026-12-30 21:18, a start on a leftover position
}

TEST_CASE("room mesh: the flat floor only while room setup is open, and kept when the user bends down")
{
	unsetenv("OVRN_ROOM_MESH"); // the default
	FakeSteamVR fake;
	std::mutex m;
	ovrn::Vec3 at[2] = {{0.0, 1.5, 0.0}, {0.08, 1.5, 0.0}};
	double floor_y = 0.02;
	bool measured = false;
	uint64_t last = 0;
	FakeSteamVR::Read r;
	RoomMesh mesh;
	REQUIRE(mesh.start(
	    &fake, &fake, testInfo(),
	    [&](ovrn::Vec3 out[2]) {
		    std::lock_guard<std::mutex> l(m);
		    out[0] = at[0];
		    out[1] = at[1];
		    return true;
	    },
	    [&](bool *out_measured) {
		    std::lock_guard<std::mutex> l(m);
		    *out_measured = measured;
		    return floor_y;
	    }));
	auto wait_mesh = [&]() {
		for (int i = 0; i < 40; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(25));
			if (fake.read(&last, &r)) {
				return true;
			}
		}
		return false;
	};
	const float cone_tip = (float)(1.5 - 30.0 * ovrn::room_cone_scale());
	mesh.setVisible(true);
	fake.setProcessing(1);
	REQUIRE(wait_mesh());
	CHECK(r.left[1] == Catch::Approx(cone_tip).margin(1e-4));
	mesh.setRoomSetup(true);
	REQUIRE(wait_mesh());
	CHECK(r.left[1] == Catch::Approx(0.02).margin(1e-4));
	CHECK(r.right[1] == Catch::Approx(0.02).margin(1e-4));
	{ // down to touch the floor, a step to the side: placed again, still at the floor
		std::lock_guard<std::mutex> l(m);
		at[0] = {0.5, 0.5, 0.0};
		at[1] = {0.58, 0.5, 0.0};
	}
	REQUIRE(wait_mesh());
	CHECK(r.left[0] == Catch::Approx(0.5).margin(1e-4));
	CHECK(r.left[1] == Catch::Approx(0.02).margin(1e-4));
	mesh.setRoomSetup(false);
	REQUIRE(wait_mesh());
	CHECK(r.left[1] < -5.0f);
	// Opened with the driver's floor nowhere a head can be over: as before.
	mesh.setRoomSetup(true);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	CHECK_FALSE(fake.read(&last, &r));
	// Measured meanwhile, for a user who sits: it's drawn there at once, and moves with a better answer.
	{
		std::lock_guard<std::mutex> l(m);
		measured = true;
		floor_y = -0.31;
	}
	REQUIRE(wait_mesh());
	CHECK(r.left[1] == Catch::Approx(-0.31).margin(1e-4));
	{
		std::lock_guard<std::mutex> l(m);
		floor_y = -0.28;
	}
	REQUIRE(wait_mesh());
	CHECK(r.left[1] == Catch::Approx(-0.28).margin(1e-4));
	mesh.stop();
}
