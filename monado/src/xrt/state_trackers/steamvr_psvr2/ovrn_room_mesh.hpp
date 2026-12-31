// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The room mesh for SteamVR's Room View 3D ("depth augmented passthrough"), stage 1: test meshes.
 *
 * SteamVR 2.19.6's compositor draws Room View 3D from a mesh it reads from the internal block queue
 * "/lighthouse/depthAugmentedPassthrough/rawMesh"; nothing in SteamVR for Linux creates that queue, so without it the
 * view is black ("Failed to connect to the raw mesh block queue"). What the compositor reads (vrcompositor
 * disassembly, 0x2c8df0..0x2ccfea, 2026-12-03):
 *  - on the queue, once: meshWidth, meshHeight (int32): the grid of each camera's mesh;
 *  - on the queue, each poll: meshIsUpToDate (bool); when true it takes the newest block;
 *  - on the block: meshId (uint64, a repeated id is skipped), leftMeshElementCount, rightMeshElementCount (int32);
 *  - the block's data: meshWidth x meshHeight vertices of 3 floats for camera 0, then the same for camera 1 starting
 *    leftMeshElementCount floats in;
 *  - it draws them as a grid, vertex row * meshWidth + column, triangles (i, i+1, i+W+1) and (i, i+W+1, i+W), through
 *    tracked_camera_reprojection_vs/ps: each vertex is moved by a per-camera matrix and the camera picture is
 *    projected onto it (so the vertices only have to be where the room is, no texture coordinates);
 *  - it writes processingMode (int32) on the queue: 1 while Room View 3D shows, 0 when it stops.
 * The vertices are in SteamVR's raw tracking space (the driver's pose space with its worldFromDriver applied): with a
 * mesh, the draw's model matrix is IVRSystem_026 slot 14, GetRawZeroPoseToStandingAbsoluteTrackingPose (vrcompositor
 * 0x2cc308..0x2cc4c1; without a mesh it's the identity constant at 0xffd20). The earlier test meshes were built
 * around that space's origin instead of the cameras: with the head 1.8 m from it, the 2 m sphere's surface came within
 * 0.3 m of the eye over up to 66% of the view (clipping, stretched triangles: the black boxes), the picture grid left
 * up to 98% with no mesh (offline check, psvr2-test room-view-3d sim, 2026-12-03). The default mesh now follows the
 * cameras: a sphere around each camera's position in raw space, rebuilt as the head moves; stage 2 replaces it with
 * the room's geometry, which stays put in that space.
 *
 * OVRN_ROOM_MESH: room (default: the cone at room size, fixed in the room, room_cone_scale), cone (the far cone, 11 m,
 * following the cameras: see room_mesh_cone), follow (a sphere around each camera in raw space, 2 m: drawn only
 * half by SteamVR 2.19.6, test only), camera (a grid
 * over each camera's picture, read in raw space: test only), probe ( 15 s each, from when Room View 3D starts: sphere, sphere with the other
 * winding, a grid in front of the camera in OpenVR camera axes, the same in OpenCV camera axes), sphere, sphere-flip,
 * openvr, opencv, off. OVRN_ROOM_MESH_DISTANCE: metres (2).
 *
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_backend.hpp"
#include "ovrn_log.hpp"
#include "ovrn_steamvr_internal.hpp"

#include <pthread.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace ovrn {

enum class RoomMeshShape
{
	Sphere,     //!< all around the camera: any axes, only the winding can matter
	SphereFlip, //!< the same, rows reversed (the other winding)
	OpenVR,     //!< in front of the camera along -Z, +Y up
	OpenCV,     //!< in front of the camera along +Z, +Y down
	Camera,     //!< over the camera's own picture: each vertex on a pixel's ray (the lens model), OpenVR axes
	Follow,     //!< a sphere around each camera's position in SteamVR's raw tracking space
	Cone,       //!< a closed cone around each camera, the one shape SteamVR 2.19.6 draws whole (see room_mesh_cone)
	Empty,      //!< every vertex at one point: no triangle covers a pixel (SteamVR not running Room View 3D)
	RoomCone,   //!< the cone at room size (2.5 m), fixed in the room once placed (room_cone_scale)
	SetupFloor, //!< room setup: the floor flat at the driver's floor height, walls around it (room_mesh_setup_floor)
};

inline const char *
room_mesh_shape_name(RoomMeshShape s)
{
	switch (s) {
	case RoomMeshShape::Empty: return "empty (Room View off)";
	case RoomMeshShape::RoomCone: return "room-size cone around each camera (2.5 m, fixed in the room)";
	case RoomMeshShape::SetupFloor: return "flat floor with walls around it (room setup)";
	case RoomMeshShape::Sphere: return "sphere";
	case RoomMeshShape::SphereFlip: return "sphere, other winding";
	case RoomMeshShape::OpenVR: return "grid in front, OpenVR camera axes (-Z forward, +Y up)";
	case RoomMeshShape::OpenCV: return "grid in front, OpenCV camera axes (+Z forward, +Y down)";
	case RoomMeshShape::Camera: return "grid over the camera's picture";
	case RoomMeshShape::Follow: return "sphere around each camera (raw tracking space)";
	case RoomMeshShape::Cone: return "cone around each camera (raw tracking space, far)";
	}
	return "?";
}

/*!
 * One camera's test mesh: @p w x @p h vertices (row-major, row 0 at the top, column 0 at the left as the camera sees
 * it), @p distance metres from the camera, into @p out (3 floats each).
 */
inline void
room_mesh_test_grid(RoomMeshShape shape, int w, int h, float distance, float *out)
{
	const double pi = 3.14159265358979323846;
	for (int r = 0; r < h; r++) {
		for (int c = 0; c < w; c++) {
			float *v = out + 3 * (size_t)(r * w + c);
			const double u = w > 1 ? (double)c / (w - 1) : 0.5; // 0 left .. 1 right
			const double t = h > 1 ? (double)r / (h - 1) : 0.5; // 0 top .. 1 bottom
			double x, y, z;
			if (shape == RoomMeshShape::Sphere || shape == RoomMeshShape::SphereFlip) {
				// Latitude +90 (top row) .. -90, longitude -180 .. +180 around the OpenVR forward (-Z).
				const double tt = shape == RoomMeshShape::SphereFlip ? 1.0 - t : t;
				const double lat = (0.5 - tt) * pi, lon = (u - 0.5) * 2.0 * pi;
				x = std::cos(lat) * std::sin(lon);
				y = std::sin(lat);
				z = -std::cos(lat) * std::cos(lon);
			} else {
				// 160 x 160 degrees in front (the cameras see about 150), equal angles.
				const double half = 80.0 * pi / 180.0;
				const double ax = (u - 0.5) * 2.0 * half, ay = (0.5 - t) * 2.0 * half; // right, up
				const double dx = std::tan(ax * 0.5) * 2.0, dy = std::tan(ay * 0.5) * 2.0;
				const double n = std::sqrt(dx * dx + dy * dy + 1.0);
				if (shape == RoomMeshShape::OpenVR) {
					x = dx / n, y = dy / n, z = -1.0 / n;
				} else {
					x = dx / n, y = -dy / n, z = 1.0 / n;
				}
			}
			v[0] = (float)(x * distance);
			v[1] = (float)(y * distance);
			v[2] = (float)(z * distance);
		}
	}
}

/*!
 * Camera @p cam's grid over its own picture (@p info: the calibration as SteamVR's camera gets it): vertex (r, c) on
 * the ray of pixel (c / (w-1) * width, r / (h-1) * height), points outside the picture's usable circle moved onto it,
 * @p distance metres away, in the camera's OpenVR axes (-Z forward, +Y up, +X right; as Prop_CameraToHeadTransforms).
 * The ray comes from inverting the fitted Extended_FTheta model (r_d = t + k0 t^3 + k1 t^5 + k2 t^7 + k3 t^9), which
 * matches the camera's own model within 1.5 / 3.4 px over the picture (calibration of 2026-12-03's headset).
 */
inline void
room_mesh_camera_grid(const CameraInfo &info, int cam, int w, int h, float distance, float *out)
{
	const double W = info.width, H = info.height;
	const double fx = info.fx[cam], fy = info.fy[cam], cx = info.cx[cam], cy = info.cy[cam];
	const double rmax = 0.5 * std::min(W, H) - 1.0; // the usable circle, pixels
	const double *k = info.ftheta[cam];
	for (int r = 0; r < h; r++) {
		for (int c = 0; c < w; c++) {
			double px = (w > 1 ? (double)c / (w - 1) : 0.5) * W;
			double py = (h > 1 ? (double)r / (h - 1) : 0.5) * H;
			const double dpx = px - cx, dpy = py - cy, dr = std::hypot(dpx, dpy);
			if (dr > rmax) {
				px = cx + dpx * rmax / dr;
				py = cy + dpy * rmax / dr;
			}
			const double xd = (px - cx) / fx, yd = (py - cy) / fy, rd = std::hypot(xd, yd);
			// Solve rd = t + k0 t^3 + ... for the angle t (Newton, from t = rd).
			double t = rd;
			for (int it = 0; it < 30; it++) {
				double f = t - rd, df = 1.0;
				for (int i = 0; i < 4; i++) {
					f += k[i] * std::pow(t, 2 * i + 3);
					df += (2 * i + 3) * k[i] * std::pow(t, 2 * i + 2);
				}
				if (std::fabs(df) < 1e-9) {
					break;
				}
				const double step = f / df;
				t -= step;
				if (std::fabs(step) < 1e-10) {
					break;
				}
			}
			t = std::max(0.0, std::min(t, 1.5)); // at most ~86 degrees off the axis
			const double sx = rd > 1e-12 ? xd / rd : 0.0, sy = rd > 1e-12 ? yd / rd : 0.0;
			// OpenCV axes (x right, y down, z forward) to OpenVR camera axes (x right, y up, -z forward).
			const double x = std::sin(t) * sx, y = -std::sin(t) * sy, z = -std::cos(t);
			float *v = out + 3 * (size_t)(r * w + c);
			v[0] = (float)(x * distance);
			v[1] = (float)(y * distance);
			v[2] = (float)(z * distance);
		}
	}
}

/*!
 * The mesh as SteamVR 2.19.6's compositor actually draws it: it builds the grid's index buffer with 32-bit indices
 * (vrcompositor 0x2c4c62: (i, i+1, i+W+1, i, i+W+1, i+W) per cell, 4 bytes each) but binds it as 16-bit
 * (vkCmdBindIndexBuffer VK_INDEX_TYPE_UINT16, capture 2026-12-03) and draws the 32-bit count of indices. The GPU then
 * reads every second index as 0 and only the first half: per cell (r, c), i = r * W + c, of the first half of the cells,
 * the triangles (i, 0, i+1) and (i, 0, i+W+1), all fanning from vertex 0. Any other mesh comes out half drawn: the
 * black lower half with the saw-tooth edge in the headset frames. A SteamVR bug; this is the shape that survives it:
 * vertex 0 an apex far below the camera and the first row's other vertices on one ring far above and around (column
 * c at 360 * (c-1) / (W-2) degrees, the first and last close the ring; the other rows at the apex, so each wedge is
 * drawn once), so every drawn fan is the same closed cone, more
 * than 10 m from the camera everywhere (a far projection, as the 15 m test sphere that looked right). Ring order:
 * longitude decreasing, so each drawn triangle faces the camera the way the fans SteamVR drew from our sphere's top
 * pole did (normal check); the other order was culled whole (all-black headset frames, capture B15).
 */
inline void
room_mesh_cone(const Vec3 &c, int w, int h, float *out, double scale = 1.0)
{
	const double pi = 3.14159265358979323846;
	// Ring 60 degrees above the camera's horizon; at scale 1 the cone is 11 m out at the camera's height.
	const double apex_down = 30.0 * scale, ring_up = 52.0 * scale, ring_r = 30.0 * scale;
	for (int r = 0; r < h; r++) {
		for (int col = 0; col < w; col++) {
			float *v = out + 3 * (size_t)(r * w + col);
			/*
			 * Only the first row is the ring (columns 1..W-1, the first and last at the same longitude: 62 wedges);
			 * vertex 0 and every other row are the apex, so the triangles they make have no area. With every row on the
			 * ring, SteamVR's fans drew each wedge 46-48 times over (depth test off): every pixel of Room View 3D shaded
			 * ~47 times a frame, its frames came late and SteamVR switched off wait-for-present for the session ("possible
			 * display bug", 10 of 10 times Room View 3D was first drawn whole, 2026-12-03): jitter everywhere, the
			 * dashboard too. Now each wedge is drawn once.
			 */
			if (r > 0 || col == 0) {
				v[0] = (float)c.x;
				v[1] = (float)(c.y - apex_down);
				v[2] = (float)c.z;
				continue;
			}
			const double lon = pi - 2.0 * pi * (double)(col - 1) / (double)(w - 2);
			v[0] = (float)(c.x + ring_r * std::sin(lon));
			v[1] = (float)(c.y + ring_up);
			v[2] = (float)(c.z - ring_r * std::cos(lon));
		}
	}
}

/*!
 * The room-size cone (RoomMeshShape::RoomCone): room_mesh_cone scaled to kRoomConeMetres out at the camera's height,
 * the same directions covered (up to 60 degrees above the horizon). SteamVR projects each camera picture onto it and
 * corrects for the head's movement as if the room were at that distance: the far cone (11-50 m) left everything
 * nearer swimming as the head moved (head positions of 2026-12-02: objects at 1.5 m off by a p90 0.64-0.69 deg over a
 * picture's 45 ms). From a camera 1.6 m up: walls 2.5 m (cone) / 2-3 m (a room), the floor 28 degrees down 2.4 / 3.4 m,
 * 60 degrees down 3.1 / 1.85 m (the far cone: 11, ~23, ~30 m). A cone because only cones survive SteamVR's index
 * reading (room_mesh_cone); one with its tip on the floor would either leave the view above ~2 degrees uncovered or
 * pass 0.9 m from the cameras.
 */
inline constexpr double kRoomConeMetres = 2.5;

inline double
room_cone_scale()
{
	return kRoomConeMetres / (30.0 * 30.0 / 82.0); // room_mesh_cone at scale 1: 30 * 30 / (30 + 52) m out
}

/*!
 * During SteamVR's room setup: the floor flat where it is, for the user to line SteamVR's floor up with. On the room cone a
 * floor point 1 m ahead was drawn 0.9 m under the real floor and one at 0.5 m 2 m under it (cameras 1.52 m up), and the
 * floor was set there: 0.44, 2.05, 1.37, 1.60 and 0.82 m too low (2026-12-30 22:15).
 *
 * Every triangle SteamVR draws has vertex 0 in it (room_mesh_cone), so vertex 0 is the floor point under the camera
 * (@p floor_y) and each layer a fan from it, the later over the earlier (no depth test): the walls as cones, the steepest
 * first (it alone reaches 60 degrees up, but passes close to the camera), then the floor to kSetupFloorMetres. A row at
 * vertex 0 between two layers: the triangles from one row to the next have no area.
 */
inline constexpr double kSetupFloorMetres = 5.0;
//! The walls' cones: metres out per metre up. From 1.5 m up: 0.75, 1.5 and 2.4 m away at the camera's height.
inline constexpr double kSetupWalls[3] = {0.5, 1.0, 1.6};

inline void
room_mesh_setup_floor(const Vec3 &c, double floor_y, int w, int h, float *out)
{
	const double pi = 3.14159265358979323846;
	const double up = 20.0; // the cones' height: with it the steepest reaches 61 degrees up from 1.5 m
	for (int r = 0; r < h; r++) {
		const int layer = r % 2 == 0 ? r / 2 : -1;
		for (int col = 0; col < w; col++) {
			float *v = out + 3 * (size_t)(r * w + col);
			double radius = 0, y = floor_y;
			if (col > 0 && layer >= 0 && layer < 3) {
				radius = kSetupWalls[layer] * up;
				y += up;
			} else if (col > 0 && layer == 3) {
				radius = kSetupFloorMetres;
			}
			const double lon = pi - 2.0 * pi * (double)(col - 1) / (double)(w - 2); // the ring order of room_mesh_cone
			v[0] = (float)(c.x + radius * std::sin(lon));
			v[1] = (float)y;
			v[2] = (float)(c.z - radius * std::cos(lon));
		}
	}
}

//! Whether the cameras are where a head is over that floor, sitting or standing: else the floor isn't there.
inline bool
room_mesh_floor_plausible(double camera_y, double floor_y)
{
	return camera_y - floor_y > 0.9 && camera_y - floor_y < 2.2;
}

/*!
 * The rawMesh queue and the thread that fills it while SteamVR asks for it (processingMode 1). Created with the
 * camera's SteamVR queue (Camera::setProperties), stopped with it.
 */
class RoomMesh
{
public:
	//! Each camera's position in SteamVR's raw tracking space now; false while the head isn't tracked.
	using Placement = std::function<bool(Vec3 out[2])>;
	//! The floor's height there: measured from the pictures, or (not @p measured) only where the driver assumes it.
	using FloorHeight = std::function<double(bool *measured)>;

	static constexpr int kW = 64;
	static constexpr int kH = 48;
	//! The compositor's vertex: xyz and two floats it doesn't fill (tracked_camera_reprojection_vs, stride 20).
	static constexpr int kVertexBytes = 20;
	static constexpr const char *kQueue = "/lighthouse/depthAugmentedPassthrough/rawMesh";

	~RoomMesh()
	{
		stop();
	}

	//! Creates the queue on @p queue / @p paths (SteamVR's internal interfaces) and starts the thread.
	bool
	start(steamvr::FrameQueue *queue,
	      steamvr::Paths *paths,
	      const CameraInfo &info,
	      Placement placement = nullptr,
	      FloorHeight floor = nullptr)
	{
		m_info = info;
		m_placement = std::move(placement);
		m_floor = std::move(floor);
		const char *mode = getenv("OVRN_ROOM_MESH");
		m_mode = mode != nullptr && mode[0] != '\0' ? mode : "room";
		if (m_mode == "off") {
			log("ovrn: room mesh for Room View 3D: off (OVRN_ROOM_MESH=off): Room View 3D stays black\n");
			return false;
		}
		const char *dist = getenv("OVRN_ROOM_MESH_DISTANCE");
		if (dist != nullptr && atof(dist) > 0.1) {
			m_distance = (float)atof(dist);
		}
		if (queue == nullptr || paths == nullptr) {
			log("ovrn: room mesh for Room View 3D: SteamVR offers no internal queue: Room View 3D stays black\n");
			return false;
		}
		const uint32_t bytes = (uint32_t)(2 * kW * kH * 3 * sizeof(float));
		if (queue->Create(&m_handle, kQueue, bytes, 512, 4) != steamvr::QueueResult::Ok) {
			m_handle = vr::k_ulInvalidPropertyContainer;
			log("ovrn: room mesh for Room View 3D: SteamVR didn't create %s: Room View 3D stays black\n", kQueue);
			return false;
		}
		m_queue = queue;
		m_paths = paths;
		steamvr::set_path(m_paths, m_handle, "/lighthouse/depthAugmentedPassthrough/meshWidth", (int32_t)kW);
		steamvr::set_path(m_paths, m_handle, "/lighthouse/depthAugmentedPassthrough/meshHeight", (int32_t)kH);
		steamvr::set_path(m_paths, m_handle, "/lighthouse/depthAugmentedPassthrough/meshIsUpToDate", false);
		m_quit = false;
		m_thread = std::thread(&RoomMesh::loop, this);
		log("ovrn: room mesh for Room View 3D: %s ready (%dx%d per camera, %.1f m, OVRN_ROOM_MESH=%s)\n", kQueue, kW,
		    kH, m_distance, m_mode.c_str());
		return true;
	}

	void
	stop()
	{
		{
			std::lock_guard<std::mutex> l(m_mutex);
			m_quit = true;
			m_cv.notify_all();
		}
		if (m_thread.joinable()) {
			m_thread.join();
		}
		if (m_queue != nullptr && m_handle != vr::k_ulInvalidPropertyContainer) {
			m_queue->Destroy(m_handle);
		}
		m_queue = nullptr;
		m_handle = vr::k_ulInvalidPropertyContainer;
	}

	/*!
	 * Whether camera pictures go to SteamVR: the shape is written while they do and SteamVR runs Room View 3D, the
	 * empty mesh otherwise (loop). Camera::updateRate calls it whenever the picture rate is decided.
	 */
	void
	setVisible(bool on)
	{
		m_visible = on;
	}

	//! SteamVR's room setup is open (any thread): the floor is drawn flat meanwhile (room_mesh_setup_floor).
	void
	setRoomSetup(bool on)
	{
		m_setup = on;
	}

	//! Whether the shape is offered (setVisible), for tests.
	bool
	visible() const
	{
		return m_visible.load();
	}

	//! For tests: the shape shown @p seconds after Room View 3D started, in mode @p mode.
	static bool
	shapeAt(const std::string &mode, double seconds, RoomMeshShape *out)
	{
		if (mode == "room") {
			*out = RoomMeshShape::RoomCone;
		} else if (mode == "cone") {
			*out = RoomMeshShape::Cone;
		} else if (mode == "follow") {
			*out = RoomMeshShape::Follow;
		} else if (mode == "sphere") {
			*out = RoomMeshShape::Sphere;
		} else if (mode == "sphere-flip") {
			*out = RoomMeshShape::SphereFlip;
		} else if (mode == "openvr") {
			*out = RoomMeshShape::OpenVR;
		} else if (mode == "opencv") {
			*out = RoomMeshShape::OpenCV;
		} else if (mode == "camera") {
			*out = RoomMeshShape::Camera;
		} else if (mode == "radius") {
			// 20 s each: the sphere at 15 m (SteamVR's own dome's radius), then at the set distance (2 m).
			*out = ((long)(seconds / kRadiusSeconds)) % 2 == 0 ? RoomMeshShape::Sphere : RoomMeshShape::SphereFlip;
		} else if (mode == "probe") {
			static const RoomMeshShape order[4] = {RoomMeshShape::Sphere, RoomMeshShape::SphereFlip,
			                                       RoomMeshShape::OpenVR, RoomMeshShape::OpenCV};
			*out = order[((long)(seconds / kProbeSeconds)) % 4];
		} else {
			return false;
		}
		return true;
	}

	static constexpr double kProbeSeconds = 15.0;
	static constexpr double kRadiusSeconds = 20.0;
	//! Follow: a new mesh once a camera moved this far (2 m sphere: 5 mm is ~0.15 deg of parallax at most).
	static constexpr double kFollowStepMetres = 0.005;
	//! Cone: a new mesh once a camera moved this far (10 m away: 5 cm is 0.3 degrees at most).
	static constexpr double kConeStepMetres = 0.05;
	//! Room cone: placed again once a camera is this far from where it was placed (one jump instead of one per 5 cm).
	static constexpr double kRoomReplaceMetres = 1.5;
	//! Room setup's floor: sooner, its walls are nearer. The floor itself stays where it is.
	static constexpr double kSetupReplaceMetres = 0.4;
	//! Tests: how many follow meshes were sent.
	uint64_t
	followSent() const
	{
		return m_followSent;
	}
	static constexpr float kFarMetres = 15.0f;

	//! SteamVR runs Room View 3D now (any thread).
	bool
	running3d() const
	{
		return m_running3d;
	}

private:
	int32_t
	processingMode()
	{
		int32_t v = 0;
		vr::PropertyTypeTag_t tag = 0;
		uint32_t need = 0;
		if (steamvr::read_path(m_paths, m_handle, "/lighthouse/depthAugmentedPassthrough/processingMode", &v,
		                       sizeof(v), &tag, &need) != vr::TrackedProp_Success ||
		    tag != vr::k_unInt32PropertyTag) {
			return 0;
		}
		return v;
	}

	bool
	write(RoomMeshShape shape)
	{
		vr::PropertyContainerHandle_t block = vr::k_ulInvalidPropertyContainer;
		void *buffer = nullptr;
		if (m_queue->AcquireWriteOnlyBlock(m_handle, &block, &buffer) != steamvr::QueueResult::Ok ||
		    buffer == nullptr) {
			return false;
		}
		float *f = static_cast<float *>(buffer);
		const int per = kW * kH * 3;
		RoomMeshShape draw = shape;
		float distance = m_distance;
		if (m_mode == "radius") {
			distance = shape == RoomMeshShape::Sphere ? kFarMetres : m_distance;
			draw = RoomMeshShape::Sphere;
		}
		if (draw == RoomMeshShape::Empty) {
			// Every vertex at the camera: all triangles have no area, nothing is drawn whatever SteamVR does with it.
			for (int c = 0; c < 2; c++) {
				for (int i = 0; i < kW * kH; i++) {
					f[(size_t)c * per + 3 * i + 0] = (float)m_at[c].x;
					f[(size_t)c * per + 3 * i + 1] = (float)m_at[c].y;
					f[(size_t)c * per + 3 * i + 2] = (float)m_at[c].z;
				}
			}
		} else if (draw == RoomMeshShape::Cone) {
			room_mesh_cone(m_at[0], kW, kH, f);
			room_mesh_cone(m_at[1], kW, kH, f + per);
		} else if (draw == RoomMeshShape::RoomCone) {
			room_mesh_cone(m_at[0], kW, kH, f, room_cone_scale());
			room_mesh_cone(m_at[1], kW, kH, f + per, room_cone_scale());
		} else if (draw == RoomMeshShape::SetupFloor) {
			room_mesh_setup_floor(m_at[0], m_floorY, kW, kH, f);
			room_mesh_setup_floor(m_at[1], m_floorY, kW, kH, f + per);
		} else if (draw == RoomMeshShape::Follow) {
			for (int c = 0; c < 2; c++) {
				float *g = f + (size_t)c * per;
				room_mesh_test_grid(RoomMeshShape::Sphere, kW, kH, distance, g);
				for (int i = 0; i < kW * kH; i++) {
					g[3 * i + 0] += (float)m_at[c].x;
					g[3 * i + 1] += (float)m_at[c].y;
					g[3 * i + 2] += (float)m_at[c].z;
				}
			}
		} else if (draw == RoomMeshShape::Camera) {
			room_mesh_camera_grid(m_info, 0, kW, kH, distance, f);
			room_mesh_camera_grid(m_info, 1, kW, kH, distance, f + per);
		} else {
			room_mesh_test_grid(draw, kW, kH, distance, f);
			room_mesh_test_grid(draw, kW, kH, distance, f + per);
		}
		m_lastDistance = distance;
		m_id++;
		steamvr::set_path(m_paths, block, "/lighthouse/depthAugmentedPassthrough/meshId", (uint64_t)m_id);
		// leftMeshElementCount: where camera 1's vertices start in the block, in floats (the compositor reads them at
		// data + count * 4). rightMeshElementCount: the byte size of camera 1's vertex buffer upload (the compositor
		// stores it as that buffer's upload size, mov [buffer+8], r13d at 0x2ccc63): its 20-byte vertices (xyz and two
		// unused floats), 64 x 48 x 20. With the float count there (9216) only 9216 bytes, 460 of 3072 vertices, reached
		// that eye's buffer and the rest stayed invalid: warped, black and changing as the head moved (capture
		// 2026-12-03 B13: 61440 bytes into one eye's buffer, 9216 into the other's).
		steamvr::set_path(m_paths, block, "/lighthouse/depthAugmentedPassthrough/leftMeshElementCount",
		                  (int32_t)per);
		steamvr::set_path(m_paths, block, "/lighthouse/depthAugmentedPassthrough/rightMeshElementCount",
		                  (int32_t)(kW * kH * kVertexBytes));
		m_queue->ReleaseWriteOnlyBlock(m_handle, block);
		steamvr::set_path(m_paths, m_handle, "/lighthouse/depthAugmentedPassthrough/meshIsUpToDate", true);
		return true;
	}

	void
	loop()
	{
		pthread_setname_np(pthread_self(), "OVRN room mesh");
		bool on = false;
		std::chrono::steady_clock::time_point started;
		int shown = -1;
		int setup_floor = -1; // this room setup: -1 not decided yet, 0 no plausible floor, 1 drawn flat
		for (;;) {
			{
				std::unique_lock<std::mutex> l(m_mutex);
				m_cv.wait_for(l, std::chrono::milliseconds(16), [this]() { return m_quit; });
				if (m_quit) {
					return;
				}
			}
			const bool want = processingMode() == 1;
			m_running3d = want;
			if (want != on) {
				on = want;
				shown = -1;
				started = std::chrono::steady_clock::now();
				log("ovrn: room mesh: SteamVR %s Room View 3D (processingMode %d)\n", on ? "started" : "stopped",
				    on ? 1 : 0);
			}
			/*
			 * The shape exactly while SteamVR runs Room View 3D (its processingMode: it does so only while it draws Room
			 * View 3D, for Room View, for its view before the headset is tracked, or at the bounds; vrcompositor 2.19.6
			 * 0x262ba8 -> 0x2c9140) and camera pictures go to SteamVR; the empty mesh otherwise, so a shape it could
			 * draw after stopping (22:51:36.9 -> 22:51:41.9, 2026-12-03) never covers its sky. When to show the room is
			 * SteamVR's alone: an empty mesh while it ran Room View 3D at the start of a direct-mode session, before
			 * the headset was tracked (2026-12-04 01:29:57-01:30:03), left an empty room in place of its sky.
			 */
			if (!on || !m_visible.load()) {
				if (shown != (int)RoomMeshShape::Empty && write(RoomMeshShape::Empty)) {
					shown = (int)RoomMeshShape::Empty;
					log("ovrn: room mesh: %s, the mesh emptied (SteamVR's sky stays uncovered)\n",
					    !on ? "SteamVR isn't running Room View 3D" : "no camera pictures go to SteamVR");
				}
				continue;
			}
			if (shown == (int)RoomMeshShape::Empty) {
				shown = -1; // SteamVR runs Room View 3D with pictures: the shape again
			}
			const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
			RoomMeshShape shape = RoomMeshShape::Sphere;
			if (!shapeAt(m_mode, s, &shape)) {
				shapeAt("sphere", 0, &shape);
			}
			if (shape == RoomMeshShape::Follow || shape == RoomMeshShape::Cone || shape == RoomMeshShape::RoomCone) {
				Vec3 at[2];
				if (!m_placement || !m_placement(at)) {
					continue; // not tracked: the last mesh stays
				}
				if (!m_setup.load() || !m_floor) {
					setup_floor = -1;
				} else if (shape == RoomMeshShape::RoomCone) {
					// Decided once each time it opens: the user may bend down to touch the floor.
					// A measured one takes its place as soon as it's there, and follows a better answer.
					bool measured = false;
					const double y = m_floor(&measured);
					if (setup_floor < 0 || (measured && std::abs(y - m_floorY) > 0.01)) {
						m_floorY = y;
						setup_floor = measured || room_mesh_floor_plausible(at[0].y, m_floorY) ? 1 : 0;
						if (setup_floor == 1) {
							shown = -1; // the same shape at another height
						}
						log("ovrn: room mesh: room setup: the driver's %s floor is at %.2f m, %.2f m under the cameras: %s\n",
						    measured ? "measured" : "assumed", m_floorY, at[0].y - m_floorY,
						    setup_floor == 1 ? "the picture's floor is drawn there"
						                     : "no height for a head, the picture stays on the cone");
					}
					if (setup_floor == 1) {
						shape = RoomMeshShape::SetupFloor;
					}
				}
				double moved = 0;
				for (int c = 0; c < 2; c++) {
					moved = std::max(moved, std::sqrt((at[c].x - m_at[c].x) * (at[c].x - m_at[c].x) +
					                                  (at[c].y - m_at[c].y) * (at[c].y - m_at[c].y) +
					                                  (at[c].z - m_at[c].z) * (at[c].z - m_at[c].z)));
				}
				// The cone is far away: a new one only once a camera moved 5 cm (rare uploads); the sphere every 5 mm.
				// The room cone stays where it was placed (in the room: head movement is then corrected against it; a
				// cone that followed the head jumped the picture at each move), until a camera is kRoomReplaceMetres
				// away. The far cone and the test sphere follow.
				const double step = shape == RoomMeshShape::RoomCone     ? kRoomReplaceMetres
				                    : shape == RoomMeshShape::SetupFloor ? kSetupReplaceMetres
				                    : shape == RoomMeshShape::Cone       ? kConeStepMetres
				                                                         : kFollowStepMetres;
				if ((int)shape == shown && moved < step) {
					continue;
				}
				m_at[0] = at[0];
				m_at[1] = at[1];
				if (write(shape)) {
					m_followSent++;
					// With the Room View capture: how many meshes went out in the last second.
					static const bool capture = getenv("OVRN_ROOM_VIEW_CAPTURE") != nullptr;
					const auto tnow = std::chrono::steady_clock::now();
					if (capture && tnow - m_rateSince >= std::chrono::seconds(1)) {
						log("ovrn: room mesh: %llu meshes sent in the last %.1f s\n",
						    (unsigned long long)(m_followSent - m_rateCount),
						    std::chrono::duration<double>(tnow - m_rateSince).count());
						m_rateSince = tnow;
						m_rateCount = m_followSent;
					}
					if (shown != (int)shape) {
						log("ovrn: room mesh: showing %s (camera 0 at %.2f %.2f %.2f)\n", room_mesh_shape_name(shape),
						    at[0].x, at[0].y, at[0].z);
					}
					shown = (int)shape;
				}
				continue;
			}
			if ((int)shape == shown) {
				continue;
			}
			if (write(shape)) {
				shown = (int)shape;
				log("ovrn: room mesh: showing %s at %.1f m (mesh %llu, %.0f s after Room View 3D started)\n",
				    m_mode == "radius" ? "sphere" : room_mesh_shape_name(shape), m_lastDistance,
				    (unsigned long long)m_id, s);
			} else {
				log("ovrn: room mesh: no free block in %s\n", kQueue);
			}
		}
	}

	steamvr::FrameQueue *m_queue = nullptr;
	steamvr::Paths *m_paths = nullptr;
	vr::PropertyContainerHandle_t m_handle = vr::k_ulInvalidPropertyContainer;
	std::atomic<bool> m_visible{false}; //!< setVisible
	std::atomic<bool> m_running3d{false};
	std::string m_mode;
	CameraInfo m_info;
	Placement m_placement;
	FloorHeight m_floor;
	double m_floorY = 0;              //!< (the thread) of the room setup open now
	std::atomic<bool> m_setup{false}; //!< setRoomSetup
	Vec3 m_at[2] = {};
	std::atomic<uint64_t> m_followSent{0};
	std::chrono::steady_clock::time_point m_rateSince{};
	uint64_t m_rateCount = 0;
	float m_distance = 2.0f;
	float m_lastDistance = 2.0f;
	uint64_t m_id = 0;
	std::mutex m_mutex;
	std::condition_variable m_cv;
	bool m_quit = false;
	std::thread m_thread;
};

} // namespace ovrn
