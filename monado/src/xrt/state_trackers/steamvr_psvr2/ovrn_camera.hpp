// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The headset's passthrough cameras for SteamVR (Room View, Room Setup): the PS VR2's bottom camera pair,
 *         the pair Sony's driver shows, as one side-by-side greyscale NV12 frame.
 *
 * Two ways to SteamVR, both fed from the same frames:
 *  - the published IVRCameraComponent (openvr_driver.h): SteamVR's frame buffers (SetCameraFrameBuffering) or our
 *    own, GetVideoStreamFrame, and the sink callback;
 *  - SteamVR's internal camera frame queue "/lighthouse/camera/raw_frames" (ovrn_steamvr_internal.hpp), which is how
 *    PSVR2Toolkit gets the picture shown with SteamVR 2.x; used only when SteamVR hands the interfaces out.
 *
 * The headset driver calls back on its USB thread with the BC4 image pair; that only copies it. A worker thread
 * decodes, brightens (the frames average ~25/255; OVRN_CAMERA_GAMMA, default 0.5 as the hand tracking uses) and
 * delivers. Images are streamed only while SteamVR wants them, so the headset's camera mode is changed only then:
 * between StartVideoStream and StopVideoStream, or while the internal frame queue has a reader. SteamVR 2.19's
 * Room View and its settings page camera test never called StartVideoStream on this driver (2026-11-18 20:02-20:17,
 * the compositor set up Room View but no start ever came), so the queue's reader is watched as well (4x a second;
 * stopped 2 s after the last reader leaves, so a brief reconnect doesn't toggle the headset's camera mode).
 *
 * Lens model and frustum follow PSVR2Toolkit's hmd_device_camera.cpp (MIT): Extended_FTheta for the distorted
 * frame, and a 3.25x zoom (focal length / 3.25) for the undistorted one so it covers the cameras' wide view.
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_ring_log.hpp"
#include "ovrn_backend.hpp"
#include "ovrn_camera_shown.hpp"
#include "ovrn_log.hpp"
#include "ovrn_room_mesh.hpp"
#include "ovrn_steamvr_internal.hpp"

#include "openvr_driver.h"
#ifdef _WIN32
#include "ovrn_settings.hpp"
#include "ovrn_steamvr_check_windows.hpp"
#include "os/os_time.h"
#endif
#ifdef XRT_FEATURE_RECOLOR_CAMERA
#include "../../compositor/main/comp_recolor_chroma.h"
#include "os/os_time.h"
// Weak: the SteamVR driver links the compositor, tests of this file don't (then nothing is coloured).
extern "C" void
comp_recolor_chroma_request(void) __attribute__((weak));
extern "C" bool
comp_recolor_chroma_get(uint8_t *uv, size_t size, uint32_t *out_w, uint32_t *out_h, int64_t *out_exposure_ns)
    __attribute__((weak));
#endif

#define BCDEC_BC4BC5_PRECISE
#include "bcdec.h"

#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
#include <pthread.h>
#include <immintrin.h>
#endif
#ifdef _MSC_VER
#include <intrin.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace ovrn {

/*!
 * One helper thread that runs a job while the caller does its own share (Camera::decode: one camera each). run() then
 * wait(), from one thread at a time.
 */
class DecodeHelper
{
public:
	DecodeHelper() : m_thread([this] { loop(); }) {}
	~DecodeHelper()
	{
		{
			std::lock_guard<std::mutex> l(m_mutex);
			m_quit = true;
		}
		m_cv.notify_all();
		m_thread.join();
	}
	DecodeHelper(const DecodeHelper &) = delete;
	DecodeHelper &operator=(const DecodeHelper &) = delete;

	void
	run(std::function<void()> job)
	{
		{
			std::lock_guard<std::mutex> l(m_mutex);
			m_job = std::move(job);
			m_done = false;
		}
		m_cv.notify_all();
	}

	void
	wait()
	{
		std::unique_lock<std::mutex> l(m_mutex);
		m_cv.wait(l, [this] { return m_done; });
	}

private:
	void
	loop()
	{
		std::unique_lock<std::mutex> l(m_mutex);
		while (true) {
			m_cv.wait(l, [this] { return m_quit || m_job; });
			if (m_quit) {
				return;
			}
			std::function<void()> job = std::move(m_job);
			m_job = nullptr;
			l.unlock();
			job();
			l.lock();
			m_done = true;
			m_cv.notify_all();
		}
	}

	std::mutex m_mutex;
	std::condition_variable m_cv;
	std::function<void()> m_job;
	bool m_done = true, m_quit = false;
	std::thread m_thread;
};

class Camera final : public vr::IVRCameraComponent
{
public:
	static constexpr uint32_t kStride = 1024; //!< BC4 rows are 1024 pixels wide; the image is the left 1016
	static constexpr float kZoom = 3.25f;     //!< undistorted view: focal length / kZoom (PSVR2Toolkit's value)
	static constexpr double kRate = 59.94;    //!< mode 0x10 image pairs per second (the headset's camera rate)
	/*!
	 * Pictures per second (every 4th pair) during room setup and while Room View may be open without our knowing:
	 * this SteamVR has no setting for it (constructRoomView), or a game hid a Room View left open. SteamVR's compositor copies every
	 * picture it gets to the GPU through its Vulkan transfer ring buffer (256 MB), shown or not, and SteamVR 2.18.4
	 * aborts when another upload finds no room in it ("Vulkan transfer ring buffer overflow", -203: 2026-11-21 to
	 * 11-29). At 15 a second it still aborted (2026-11-29, 13:33:08 and 13:33:59,
	 * no press of the headset button), so known to be hidden, none is. Shown, Room View gets every one.
	 */
	static constexpr double kSetupRate = 15.0;
	/*!
	 * No picture for this long once SteamVR has large uploads of its own to do (a game starting, a controller added
	 * during the session: two of the 2026-11-29 aborts). Makes the abort rarer; it can't rule it out, as the pictures
	 * sent before are in the buffer already.
	 */
	static constexpr int64_t kUploadPauseNs = 3 * 1000000000LL;
	/*!
	 * Stopping leaves SteamVR's transfer buffer wherever it happens to be, and near its end the next larger upload that
	 * isn't a picture aborts the compositor (ovrn_ring_log.hpp; 2026-11-29 19:34: Room View closed at about 96%, abort
	 * 8.6 s later). So once Room View is closed the pictures go on until one has started the buffer over: at most as
	 * long as they take to fill it once, and this much more.
	 */
	static constexpr double kDrainMargin = 1.2;
	//! Pictures sent after the last start over that are too few to matter (the ones under way then).
	static constexpr uint64_t kDrainMinPictures = 4;
	/*!
	 * On a SteamVR that aborts: the buffer is also started over while Room View is closed, where nothing of ours would do
	 * it (2026-12-01 16:45, 0 pictures sent: not once in 327 s, then the abort). SteamVR's own start alone leaves it some
	 * 100 MB full. After the start, and then this often; not while the dashboard is open or a game has just changed.
	 * SteamVR can still abort, it's only rarer.
	 */
	static constexpr int64_t kFirstRestartNs = 20 * 1000000000LL;
	static constexpr int64_t kRestartNs = 120 * 1000000000LL;
	static constexpr int64_t kStatusNs = 60 * 1000000000LL;
	static constexpr int64_t kQuietNs = 10 * 1000000000LL; //!< after a game change, a controller added, the dashboard
	static constexpr int64_t kRoomSetupNs = 180 * 1000000000LL; //!< room setup without an end: over after this

	Camera(Backend *backend, const CameraInfo &info) : m_backend(backend), m_info(info)
	{
		/*
		 * Half size (CameraInfo::half, DriverKit's "Lighter camera picture"): each 2x2 pixels averaged, a quarter of
		 * the data. SteamVR's compositor copies every frame to the GPU through its transfer ring buffer while it
		 * shows the camera (a user's PC, 2026-11-21: 3.1 MB 60 times a second filled it every 1.43 s, and it once
		 * aborted on a full one). Pixel-based values SteamVR gets (frame size, intrinsics) are scaled with it; the
		 * normalized and angular ones (distortion, projection) don't change.
		 */
		m_scale = info.half ? 2 : 1;
		m_w = 2 * info.width / m_scale; // side by side
		m_h = info.height / m_scale;
		m_frameBytes = (size_t)m_w * m_h * 3 / 2;
		m_own[0].resize(m_frameBytes);
		m_own[1].resize(m_frameBytes);
		const char *g = getenv("OVRN_CAMERA_GAMMA");
		const double parsed = g != nullptr ? strtod(g, nullptr) : 0.0;
		const float gamma = parsed > 0.0 && parsed < 4.0 ? (float)parsed : 0.5f;
		for (int i = 0; i < 256; i++) {
			m_lut[i] = (uint8_t)lroundf(255.0f * powf(i / 255.0f, gamma));
		}
		m_gamma = gamma;
	}

	~Camera()
	{
		shutdown();
	}

	/*!
	 * Stops for good: the watcher, the stream and its worker, then SteamVR's frame queue. The headset calls it at
	 * its Deactivate, so nothing writes to SteamVR after that (OpenVR); a later StartVideoStream doesn't start it
	 * again. Once only (the destructor calls it too).
	 */
	void
	shutdown()
	{
		{
			std::lock_guard<std::mutex> l(m_watchMutex);
			m_watchQuit = true;
			m_watchCv.notify_all();
		}
		if (m_watcher.joinable()) {
			m_watcher.join();
		}
		m_roomMesh.stop();
		{
			std::lock_guard<std::mutex> l(m_controlMutex);
			if (m_shutDown) {
				return;
			}
			m_shutDown = true;
			m_streamRequested = false;
			m_readerActive = false;
			stop();
		}
		if (m_queue != nullptr && m_queueHandle != vr::k_ulInvalidPropertyContainer) {
			m_queue->Destroy(m_queueHandle);
		}
		m_queue = nullptr;
		m_queueHandle = vr::k_ulInvalidPropertyContainer;
	}

	/*!
	 * The headset's camera properties, and SteamVR's internal frame queue if it offers one (HMD activation).
	 * Property values as PSVR2Toolkit sets them for Sony's driver, including the three version numbers it notes
	 * SteamVR needs before it shows a camera.
	 */
	void
	setProperties(vr::PropertyContainerHandle_t c)
	{
		vr::CVRPropertyHelpers *p = vr::VRProperties();
		p->SetBoolProperty(c, vr::Prop_HasCamera_Bool, true);
		p->SetBoolProperty(c, vr::Prop_HasCameraComponent_Bool, true);
		p->SetBoolProperty(c, vr::Prop_AllowCameraToggle_Bool, true);
		p->SetInt32Property(c, vr::Prop_NumCameras_Int32, 2);
		// Room View 3D (SteamVR Settings > Camera): without this SteamVR offers only 2D and says "Room View 3D is not
		// supported on this headset / system configuration" (its settings page: !m_bSupportsRoomViewDepthProjection).
		// 3D projects the picture with the lens model and the cameras' placement, both set below.
		p->SetBoolProperty(c, vr::Prop_SupportsRoomViewDepthProjection_Bool, true);
		p->SetUint64Property(c, vr::Prop_FPGAVersion_Uint64, 0x104);
		p->SetUint64Property(c, vr::Prop_FirmwareVersion_Uint64, 0x56456BA0);
		p->SetUint64Property(c, vr::Prop_CameraFirmwareVersion_Uint64, 0x200040049);
		vr::HmdMatrix34_t toHead[2];
		for (int i = 0; i < 2; i++) {
			toHead[i] = matrix(m_info.cam_in_head[i]);
		}
		p->SetProperty(c, vr::Prop_CameraToHeadTransform_Matrix34, &toHead[0], sizeof(vr::HmdMatrix34_t),
		               vr::k_unHmdMatrix34PropertyTag);
		p->SetProperty(c, vr::Prop_CameraToHeadTransforms_Matrix34_Array, toHead, sizeof(toHead),
		               vr::k_unHmdMatrix34PropertyTag);
		p->SetInt32Property(c, vr::Prop_CameraFrameLayout_Int32,
		                    vr::EVRTrackedCameraFrameLayout_Stereo | vr::EVRTrackedCameraFrameLayout_HorizontalLayout);
		p->SetInt32Property(c, vr::Prop_CameraStreamFormat_Int32, vr::CVS_FORMAT_NV12);
		int32_t fn[2] = {vr::VRDistortionFunctionType_Extended_FTheta, vr::VRDistortionFunctionType_Extended_FTheta};
		p->SetProperty(c, vr::Prop_CameraDistortionFunction_Int32_Array, fn, sizeof(fn), vr::k_unInt32PropertyTag);
		double coeffs[2][vr::k_unMaxDistortionFunctionParameters];
		memcpy(coeffs, m_info.ftheta, sizeof(coeffs));
		p->SetProperty(c, vr::Prop_CameraDistortionCoefficients_Float_Array, coeffs, sizeof(coeffs),
		               vr::k_unDoublePropertyTag);
		vr::HmdVector4_t white[2] = {{{1, 1, 1, 1}}, {{1, 1, 1, 1}}};
		p->SetProperty(c, vr::Prop_CameraWhiteBalance_Vector4_Array, white, sizeof(white),
		               vr::k_unHmdVector4PropertyTag);
		p->SetFloatProperty(c, vr::Prop_CameraExposureTime_Float, (float)(1.0 / kRate));
		p->SetFloatProperty(c, vr::Prop_CameraGlobalGain_Float, 1.0f);

		vr::EVRInitError e = vr::VRInitError_None;
		m_queue = static_cast<steamvr::FrameQueue *>(
		    vr::VRDriverContext()->GetGenericInterface(steamvr::kFrameQueueVersion, &e));
		m_paths = static_cast<steamvr::Paths *>(
		    vr::VRDriverContext()->GetGenericInterface(steamvr::kPathsVersion, &e));
#ifdef _WIN32
		if (!steamvr_internal_usable()) {
			m_queue = nullptr; // SteamVR gets the cameras by the published IVRCameraComponent only
			m_paths = nullptr;
		}
#endif
		if (m_queue != nullptr && m_paths != nullptr &&
		    m_queue->Create(&m_queueHandle, "/lighthouse/camera/raw_frames", (uint32_t)m_frameBytes, 512, 8) ==
		        steamvr::QueueResult::Ok) {
			steamvr::set_path(m_paths, m_queueHandle, "/width", (int32_t)m_w);
			steamvr::set_path(m_paths, m_queueHandle, "/height", (int32_t)m_h);
			steamvr::set_path(m_paths, m_queueHandle, "/format", (int32_t)vr::CVS_FORMAT_NV12);
			m_watcher = std::thread(&Camera::watchLoop, this);
			// Room View 3D's mesh (ovrn_room_mesh.hpp), on the same internal interfaces.
			// The cameras' positions in SteamVR's raw tracking space (the head pose with the room's worldFromDriver).
			m_roomMesh.start(m_queue, m_paths, m_info, [this](Vec3 out[2]) {
				TrackedPose head;
				if (!m_backend->headPose(now_ns(), &head) || !head.position_valid) {
					return false;
				}
				const WorldTransform w = m_backend->worldFromDriver();
				for (int c = 0; c < 2; c++) {
					const Vec3 o = quat_rotate(head.pose.orientation, m_info.cam_in_head[c].position);
					const Vec3 p{head.pose.position.x + o.x, head.pose.position.y + o.y, head.pose.position.z + o.z};
					const Vec3 r = quat_rotate(w.rotation, p);
					out[c] = Vec3{r.x + w.translation.x, r.y + w.translation.y, r.z + w.translation.z};
				}
				// With the Room View capture: once a second the poses it can be lined up with (monotonic seconds,
				// the capture's clock).
				static const bool capture = getenv("OVRN_ROOM_VIEW_CAPTURE") != nullptr;
				const int64_t t = now_ns();
				if (capture && t - m_poseLogNs >= 1000000000LL) {
					m_poseLogNs = t;
					const Pose &h = head.pose;
					log("ovrn: room view poses t=%.3f head pos %.4f %.4f %.4f quat %.5f %.5f %.5f %.5f; worldFromDriver "
					    "quat %.5f %.5f %.5f %.5f pos %.4f %.4f %.4f; camera 0 raw %.4f %.4f %.4f, camera 1 raw %.4f "
					    "%.4f %.4f\n",
					    t * 1e-9, h.position.x, h.position.y, h.position.z, h.orientation.x, h.orientation.y,
					    h.orientation.z, h.orientation.w, w.rotation.x, w.rotation.y, w.rotation.z, w.rotation.w,
					    w.translation.x, w.translation.y, w.translation.z, out[0].x, out[0].y, out[0].z, out[1].x,
					    out[1].y, out[1].z);
				}
				return true;
			}, [this](bool *measured) {
				double y = 0;
				*measured = m_backend->measuredFloor(&y);
				return *measured ? y : (double)m_backend->worldFromDriver().translation.y;
			});
		} else {
			m_queue = nullptr;
			m_queueHandle = vr::k_ulInvalidPropertyContainer;
		}
		float pitch[2], yaw[2];
		for (int i = 0; i < 2; i++) {
			view_angles(m_info.cam_in_head[i], &pitch[i], &yaw[i]);
		}
		const Pose &p0 = m_info.cam_in_head[0], &p1 = m_info.cam_in_head[1];
		const double baseline = std::sqrt((p1.position.x - p0.position.x) * (p1.position.x - p0.position.x) +
		                                  (p1.position.y - p0.position.y) * (p1.position.y - p0.position.y) +
		                                  (p1.position.z - p0.position.z) * (p1.position.z - p0.position.z));
		log("ovrn: passthrough cameras: %ux%u side by side (%s, %s), NV12, gamma %.2f; lens model fit %.2f / %.2f px "
		    "rms; camera 0 looks %.1f deg %s, %.1f deg %s, camera 1 %.1f deg %s, %.1f deg %s, %.0f mm apart (%s); "
		    "SteamVR's camera frame queue: %s\n",
		    m_w, m_h, m_scale == 2 ? "half size" : "full size", m_info.half_source.c_str(), m_gamma,
		    m_info.fit_rms_px[0], m_info.fit_rms_px[1], std::fabs(pitch[0]),
		    pitch[0] < 0 ? "down" : "up", std::fabs(yaw[0]), yaw[0] > 0 ? "left" : "right", std::fabs(pitch[1]),
		    pitch[1] < 0 ? "down" : "up", std::fabs(yaw[1]), yaw[1] > 0 ? "left" : "right", baseline * 1000.0,
		    m_info.tracker_poses ? "the controller tracker's camera poses, OVRN_CAMERA_POSES=tracker"
		                         : "measured placement",
		    m_queue != nullptr ? "yes (used)" : "not offered (published interface only)");
	}

	// IVRCameraComponent

	bool
	GetCameraFrameDimensions(vr::ECameraVideoStreamFormat, uint32_t *w, uint32_t *h) override
	{
		*w = m_w;
		*h = m_h;
		return true;
	}

	bool
	GetCameraFrameBufferingRequirements(int *count, uint32_t *bytes) override
	{
		*count = 3;
		*bytes = (uint32_t)m_frameBytes;
		return true;
	}

	bool
	SetCameraFrameBuffering(int count, void **buffers, uint32_t bytes) override
	{
		std::lock_guard<std::mutex> l(m_frameMutex);
		m_steamBuffers.clear();
		if (buffers != nullptr && count > 0 && bytes >= m_frameBytes) {
			m_steamBuffers.assign(buffers, buffers + count);
		}
		return true;
	}

	bool
	SetCameraVideoStreamFormat(vr::ECameraVideoStreamFormat format) override
	{
		return format == vr::CVS_FORMAT_NV12;
	}

	vr::ECameraVideoStreamFormat
	GetCameraVideoStreamFormat() override
	{
		return vr::CVS_FORMAT_NV12;
	}

	bool
	StartVideoStream() override
	{
		std::lock_guard<std::mutex> l(m_controlMutex);
		m_streamRequested = true;
		return update("SteamVR's StartVideoStream");
	}

	void
	StopVideoStream() override
	{
		std::lock_guard<std::mutex> l(m_controlMutex);
		m_streamRequested = false;
		update("SteamVR's StopVideoStream");
	}

	/*!
	 * One look at the internal queue's reader (the watcher thread calls it 4x a second; public for the tests):
	 * streams while a reader is there, stops @p linger_ns after the last one left.
	 */
	void
	readerCheck(bool has_reader, int64_t now, int64_t linger_ns = 2000000000)
	{
		std::lock_guard<std::mutex> l(m_controlMutex);
		if (has_reader) {
			m_lastReaderNs = now;
			if (!m_readerActive) {
				m_readerActive = true;
				update("a reader on SteamVR's camera frame queue");
			}
		} else if (m_readerActive && now - m_lastReaderNs >= linger_ns) {
			m_readerActive = false;
			update("no reader on SteamVR's camera frame queue");
		}
	}

	bool
	IsVideoStreamActive(bool *paused, float *elapsed) override
	{
		if (paused != nullptr) {
			*paused = !m_running.load();
		}
		if (elapsed != nullptr) {
			*elapsed = m_running.load() ? (float)((now_ns() - m_startNs) * 1e-9) : 0.0f;
		}
		return m_running.load();
	}

	const vr::CameraVideoStreamFrame_t *
	GetVideoStreamFrame() override
	{
		std::lock_guard<std::mutex> l(m_frameMutex);
		return m_haveFrame ? &m_frame : nullptr;
	}

	void
	ReleaseVideoStreamFrame(const vr::CameraVideoStreamFrame_t *) override
	{}

	bool
	SetAutoExposure(bool) override
	{
		return false;
	}

	bool
	PauseVideoStream() override
	{
		std::lock_guard<std::mutex> l(m_controlMutex);
		m_streamRequested = false;
		update("SteamVR's PauseVideoStream");
		return true;
	}

	bool
	ResumeVideoStream() override
	{
		std::lock_guard<std::mutex> l(m_controlMutex);
		m_streamRequested = true;
		return update("SteamVR's ResumeVideoStream");
	}

	bool
	GetCameraDistortion(uint32_t cam, float u, float v, float *out_u, float *out_v) override
	{
		if (cam >= 2) {
			return false;
		}
		// From the (zoomed) undistorted image to the camera's own image, both normalized 0..1 per camera.
		const double x = (u * m_info.width - cx(cam)) / m_info.fx[cam] * kZoom;
		const double y = (v * m_info.height - m_info.cy[cam]) / m_info.fy[cam] * kZoom;
		const double r = std::hypot(x, y);
		double s = 1.0;
		if (r > 1e-9) {
			const double t = std::atan(r);
			double rd = t;
			for (int k = 0; k < 4; k++) {
				rd += m_info.ftheta[cam][k] * std::pow(t, 2 * k + 3);
			}
			s = rd / r;
		}
		*out_u = (float)((x * s * m_info.fx[cam] + cx(cam)) / m_info.width);
		*out_v = (float)((y * s * m_info.fy[cam] + m_info.cy[cam]) / m_info.height);
		return true;
	}

	bool
	GetCameraProjection(uint32_t cam, vr::EVRTrackedCameraFrameType, float n, float f, vr::HmdMatrix44_t *out) override
	{
		if (cam >= 2) {
			return false;
		}
		const double fx = m_info.fx[cam] / kZoom, fy = m_info.fy[cam] / kZoom;
		// As PSVR2Toolkit's GetCameraProjection: the right edge over the side-by-side frame's double width.
		const double l = -cx(cam) * n / fx, r = (2.0 * m_info.width - cx(cam)) * n / fx;
		const double t = m_info.cy[cam] * n / fy, b = -(m_info.height - m_info.cy[cam]) * n / fy;
		memset(out, 0, sizeof(*out));
		out->m[0][0] = (float)(2 * n / (r - l));
		out->m[0][2] = (float)((r + l) / (r - l));
		out->m[1][1] = (float)(2 * n / (t - b));
		out->m[1][2] = (float)((t + b) / (t - b));
		out->m[2][2] = -(f + n) / (f - n);
		out->m[2][3] = -2 * f * n / (f - n);
		out->m[3][2] = -1;
		return true;
	}

	bool
	SetFrameRate(int, int) override
	{
		return false;
	}

	bool
	SetCameraVideoSinkCallback(vr::ICameraVideoSinkCallback *sink) override
	{
		std::lock_guard<std::mutex> l(m_frameMutex);
		m_sink = sink;
		return true;
	}

	bool
	GetCameraCompatibilityMode(vr::ECameraCompatibilityMode *) override
	{
		return false;
	}

	bool
	SetCameraCompatibilityMode(vr::ECameraCompatibilityMode) override
	{
		return false;
	}

	bool
	GetCameraFrameBounds(vr::EVRTrackedCameraFrameType, uint32_t *l, uint32_t *t, uint32_t *w, uint32_t *h) override
	{
		if (l != nullptr) {
			*l = 0;
		}
		if (t != nullptr) {
			*t = 0;
		}
		if (w != nullptr) {
			*w = m_w;
		}
		if (h != nullptr) {
			*h = m_h;
		}
		return true;
	}

	bool
	GetCameraIntrinsics(uint32_t cam,
	                    vr::EVRTrackedCameraFrameType type,
	                    vr::HmdVector2_t *focal,
	                    vr::HmdVector2_t *center,
	                    vr::EVRDistortionFunctionType *dist,
	                    double coeffs[vr::k_unMaxDistortionFunctionParameters]) override
	{
		if (cam >= 2) {
			return false;
		}
		const bool distorted = type == vr::VRTrackedCameraFrameType_Distorted;
		const double zoom = distorted ? 1.0 : kZoom;
		// In the delivered frame's pixels (half of them at half size).
		if (focal != nullptr) {
			focal->v[0] = (float)(m_info.fx[cam] / zoom / m_scale);
			focal->v[1] = (float)(m_info.fy[cam] / zoom / m_scale);
		}
		if (center != nullptr) {
			center->v[0] = (float)(cx(cam) / m_scale);
			center->v[1] = (float)(m_info.cy[cam] / m_scale);
		}
		if (dist != nullptr) {
			*dist = distorted ? vr::VRDistortionFunctionType_Extended_FTheta : vr::VRDistortionFunctionType_None;
		}
		if (coeffs != nullptr) {
			memcpy(coeffs, m_info.ftheta[cam], sizeof(double) * vr::k_unMaxDistortionFunctionParameters);
		}
		return true;
	}

	//! Frames delivered so far (tests and diagnostics).
	uint64_t
	frames() const
	{
		return m_sequence.load();
	}

	/*!
	 * Decode one BC4 image pair into an NV12 frame (side by side, brightened, grey chroma); at half size each 2x2
	 * pixels are averaged (in the camera's own values, then brightened). Public for the tests.
	 */
	void
	decode(const uint8_t *pair, uint8_t *nv12) const
	{
		/*
		 * Bit for bit what bcdec_bc4 (BCDEC_BC4BC5_PRECISE) followed by m_lut gives (tests_ovrn_camera compares the
		 * two on random pictures; the palette table on every endpoint pair), at less than half its CPU time: bcdec's
		 * palette arithmetic was 80% of it. Each block's 8 values come from a table of value - a0 by a1 - a0, are
		 * brightened once (not per pixel), and its 16 pixels are picked with one byte shuffle where the CPU has
		 * SSSE3 (else one by one).
		 */
		// The two cameras at once (the right one on a helper thread): half the time to SteamVR (2026-12-03: decode
		// and hand-over 1.7-1.85 ms median of a picture's 17-18 ms age at hand-over).
		m_decodeHelper.run([&] { decodeCamera(pair, nv12, 1); });
		decodeCamera(pair, nv12, 0);
		memset(nv12 + (size_t)m_w * m_h, 128, (size_t)m_w * m_h / 2);
#ifdef XRT_FEATURE_RECOLOR_CAMERA
		colourChroma(nv12 + (size_t)m_w * m_h);
#endif
		m_decodeHelper.wait();
	}

#ifdef XRT_FEATURE_RECOLOR_CAMERA
	/*!
	 * Recolor (DriverKit's Recolor camera): the chroma of recolor's newest coloured picture goes into this picture's
	 * grey chroma (@p uv, NV12's U, V plane), so the views SteamVR draws itself (Room View, over a game or SteamVR
	 * Home, a game showing the room) are in colour, whenever SteamVR reads the camera (user 2026-12-10: always; the
	 * setting turns it off). In direct mode recolor runs in Monado's compositor; in SteamVR's own mode on its own
	 * device (comp_recolor_host, ovrn_backend_monado.cpp). The colour is a picture or two older than the brightness,
	 * which colour's slow change hides. Nothing waits for it: no colour yet, or none for half a second, and the
	 * picture stays grey.
	 */
	void
	colourChroma(uint8_t *uv) const
	{
		static const bool on = getenv("RECOLOR_CAMERA") != nullptr && strcmp(getenv("RECOLOR_CAMERA"), "1") == 0;
		if (!on || comp_recolor_chroma_request == nullptr || comp_recolor_chroma_get == nullptr) {
			return;
		}
		if (m_lent) {
			return; // nobody sees it, and asking for colour keeps the cameras from the hands
		}
		comp_recolor_chroma_request();
		m_recolorPictures++;
		// The compositor's chroma is at full size (half the cameras' pixels each way, both cameras: 2 x 1016 x 1016
		// bytes at most), whatever size this picture is.
		const size_t most = 2 * (size_t)1016 * 1016;
		if (m_recolorUv.size() < most) {
			m_recolorUv.resize(most);
		}
		uint32_t w = 0, h = 0;
		int64_t exposure = 0;
		const int64_t now = (int64_t)os_monotonic_get_ns();
		const bool have = comp_recolor_chroma_get(m_recolorUv.data(), m_recolorUv.size(), &w, &h, &exposure) &&
		                  now - exposure < 500 * 1000 * 1000LL;
		const uint32_t pairs = m_w / 2, rows = m_h / 2; // this picture's chroma: U, V pairs per row, rows
		if (have && w == pairs && h == rows) {
			memcpy(uv, m_recolorUv.data(), (size_t)pairs * 2 * rows);
			m_recolorColoured++;
		} else if (have && w == pairs * 2 && h == rows * 2) {
			// Half size pictures: the mean of each 2x2 chroma pixels.
			for (uint32_t y = 0; y < rows; y++) {
				const uint8_t *a = &m_recolorUv[(size_t)(2 * y) * w * 2], *b = a + (size_t)w * 2;
				uint8_t *o = uv + (size_t)y * pairs * 2;
				for (uint32_t x = 0; x < pairs; x++) {
					for (int c = 0; c < 2; c++) {
						o[x * 2 + c] = (uint8_t)((a[x * 4 + c] + a[x * 4 + 2 + c] + b[x * 4 + c] + b[x * 4 + 2 + c] + 2) / 4);
					}
				}
			}
			m_recolorColoured++;
		}
		if (now - m_recolorLogNs > 30 * 1000 * 1000 * 1000LL) {
			if (m_recolorLogNs != 0) {
				log("ovrn: recolor: %llu of %llu pictures to SteamVR in colour in the last 30 s\n",
				    (unsigned long long)m_recolorColoured, (unsigned long long)m_recolorPictures);
			}
			m_recolorLogNs = now;
			m_recolorPictures = m_recolorColoured = 0;
		}
	}
#endif

	//! One camera's image of the pair into its half of the NV12 frame (decode).
	void
	decodeCamera(const uint8_t *pair, uint8_t *nv12, int cam) const
	{
		static const bool shuffle = has_ssse3();
		const uint32_t h = m_info.height;
		const uint32_t ow = m_info.width / m_scale; // one camera's width in the delivered frame
		const size_t row_bytes = (kStride / 4) * 8;
		const size_t image_bytes = (size_t)kStride * h / 2;
		const uint8_t *src = pair + cam * image_bytes;
		for (uint32_t by = 0; by < h / 4; by++) {
			uint8_t *out = nv12 + (size_t)(by * 4 / m_scale) * m_w + cam * ow;
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
			if (shuffle) {
				decode_row_ssse3(src + by * row_bytes, out);
				continue;
			}
#endif
			decode_row_plain(src + by * row_bytes, out);
		}
	}

	/*!
	 * A BC4 (unsigned) block's 8 values into @p pal[0..7], exactly as bcdec's BCDEC_BC4BC5_PRECISE: value k is
	 * (wA * a0 + wB * a1 + 32768) >> 16 with wA + wB = 65536, so a0 + ((wB * (a1 - a0) + 32768) >> 16): a table by
	 * a1 - a0 (8 KB), plus a0.
	 */
	static void
	bc4_palette(uint64_t block, uint8_t pal[8])
	{
		const uint64_t w = bc4_palette_word(block);
		memcpy(pal, &w, 8);
	}

	//! bc4_palette's 8 values as one word, value k in byte k (little-endian order).
	static uint64_t
	bc4_palette_word(uint64_t block)
	{
		struct Table
		{
			uint8_t v[2][511][8]; // [a0 > a1][a1 - a0 + 255]: value - a0 (mod 256); the 4-value mode's 6, 7 are fixed
			Table()
			{
				static const int w6[6] = {9363, 18724, 28086, 37450, 46812, 56173};
				static const int w4[4] = {13107, 26215, 39321, 52429};
				for (int d = -255; d <= 255; d++) {
					uint8_t *o6 = v[1][d + 255], *o4 = v[0][d + 255];
					o6[0] = o4[0] = 0;
					o6[1] = o4[1] = (uint8_t)d;
					for (int k = 0; k < 6; k++) {
						o6[2 + k] = (uint8_t)((w6[k] * d + 32768) >> 16);
					}
					for (int k = 0; k < 4; k++) {
						o4[2 + k] = (uint8_t)((w4[k] * d + 32768) >> 16);
					}
					o4[6] = o4[7] = 0;
				}
			}
		};
		static const Table table;
		const int a0 = (int)(block & 0xFF), a1 = (int)((block >> 8) & 0xFF);
		const int six = a0 > a1;
		const uint8_t *o = table.v[six][a1 - a0 + 255];
		// pal[k] = o[k] + a0 (mod 256) for all 8 at once, in one 64-bit word without carries between the bytes.
		uint64_t ov;
		memcpy(&ov, o, 8);
		const uint64_t av = 0x0101010101010101ull * (uint64_t)a0;
		const uint64_t hi = 0x8080808080808080ull;
		const uint64_t sum = ((ov & ~hi) + (av & ~hi)) ^ ((ov ^ av) & hi);
		// The 4-value mode's last two are 0 and 255.
		return six ? sum : (sum & 0x0000FFFFFFFFFFFFull) | 0xFF00000000000000ull;
	}

	//! The 8 values of @p w (one per byte) through m_lut.
	inline uint64_t
	brighten(uint64_t w) const
	{
		uint64_t r = 0;
		for (int k = 0; k < 8; k++) {
			r |= (uint64_t)m_lut[(w >> (8 * k)) & 0xFF] << (8 * k);
		}
		return r;
	}

	/*!
	 * One row of blocks (one camera, 4 picture rows) into @p out (its first picture row in the delivered frame).
	 * Per block: the 8 values (bc4_palette), brightened at full size (once per value), then the 16 pixels picked by
	 * their 3-bit indices; at half size the 2x2 averages brightened.
	 */
	void
	decode_row_plain(const uint8_t *row, uint8_t *out) const
	{
		for (uint32_t bx = 0; bx < m_info.width / 4; bx++) {
			uint64_t block;
			memcpy(&block, row + bx * 8, 8);
			uint8_t pal[8];
			bc4_palette(block, pal);
			if (m_scale == 1) {
				for (int k = 0; k < 8; k++) {
					pal[k] = m_lut[pal[k]];
				}
			}
			uint8_t px[16];
			const uint64_t idx = block >> 16;
			for (int i = 0; i < 16; i++) {
				px[i] = pal[(idx >> (3 * i)) & 7];
			}
			store_block(px, out, bx);
		}
	}

#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
	//! decode_row_plain with the 16 pixels picked by one byte shuffle (SSSE3).
#ifdef _MSC_VER // has every instruction set's intrinsics anywhere
	void
#else
	__attribute__((target("ssse3"))) void
#endif
	decode_row_ssse3(const uint8_t *row, uint8_t *out) const
	{
		const uint32_t *t = index_bytes();
		for (uint32_t bx = 0; bx < m_info.width / 4; bx++) {
			uint64_t block;
			memcpy(&block, row + bx * 8, 8);
			// The palette stays in a register (written as bytes and read back as one load it stalled the shuffle).
			uint64_t pal = bc4_palette_word(block);
			if (m_scale == 1) {
				pal = brighten(pal);
			}
			const uint64_t idx = block >> 16;
			const __m128i i = _mm_setr_epi32((int)t[idx & 4095], (int)t[(idx >> 12) & 4095],
			                                 (int)t[(idx >> 24) & 4095], (int)t[(idx >> 36) & 4095]);
			alignas(16) uint8_t px[16];
			_mm_store_si128(reinterpret_cast<__m128i *>(px),
			                _mm_shuffle_epi8(_mm_set_epi64x(0, (long long)pal), i));
			store_block(px, out, bx);
		}
	}
#endif

	//! Block @p bx's 16 pixels @p px (row by row, brightened at full size) into the frame.
	inline void
	store_block(const uint8_t px[16], uint8_t *out, uint32_t bx) const
	{
		if (m_scale == 1) {
			uint8_t *dst = out + bx * 4;
			for (int y = 0; y < 4; y++) {
				memcpy(dst + (size_t)y * m_w, px + 4 * y, 4);
			}
			return;
		}
		uint8_t avg[4];
		bc4_average_2x2(px, avg);
		uint8_t *dst = out + bx * 2;
		dst[0] = m_lut[avg[0]];
		dst[1] = m_lut[avg[1]];
		dst[m_w] = m_lut[avg[2]];
		dst[m_w + 1] = m_lut[avg[3]];
	}

	/*!
	 * The 4x4 block's four 2x2 averages, (sum + 2) / 4, as (0, 0), (1, 0), (0, 1), (1, 1) of the half-size block.
	 */
	static void
	bc4_average_2x2(const uint8_t px[16], uint8_t avg[4])
	{
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
		// SSE2 (every x86-64 CPU): rows summed in pairs, then neighbouring columns.
		const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(px));
		const __m128i z = _mm_setzero_si128();
		const __m128i r01 = _mm_unpacklo_epi8(v, z), r23 = _mm_unpackhi_epi8(v, z); // rows 0, 1 and 2, 3 (u16)
		const __m128i c = _mm_unpacklo_epi64(_mm_add_epi16(r01, _mm_srli_si128(r01, 8)),
		                                     _mm_add_epi16(r23, _mm_srli_si128(r23, 8)));
		const __m128i sum = _mm_madd_epi16(c, _mm_set1_epi16(1));
		const __m128i a = _mm_srli_epi32(_mm_add_epi32(sum, _mm_set1_epi32(2)), 2);
		const __m128i b = _mm_packs_epi32(a, z);
		const uint32_t w = (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(b, z));
		memcpy(avg, &w, 4);
#else
		for (int y = 0; y < 2; y++) {
			for (int x = 0; x < 2; x++) {
				const uint8_t *q = px + y * 8 + x * 2;
				avg[2 * y + x] = (uint8_t)((q[0] + q[1] + q[4] + q[5] + 2) / 4);
			}
		}
#endif
	}

#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64)
	//! Four 3-bit indices (12 bits) as four index bytes.
	static const uint32_t *
	index_bytes()
	{
		static const struct T
		{
			uint32_t v[4096];
			T()
			{
				for (uint32_t i = 0; i < 4096; i++) {
					v[i] = (i & 7) | ((i >> 3 & 7) << 8) | ((i >> 6 & 7) << 16) | ((i >> 9 & 7) << 24);
				}
			}
		} t;
		return t.v;
	}

	static bool
	has_ssse3()
	{
#ifdef _MSC_VER
		int regs[4] = {};
		__cpuid(regs, 1);
		return (regs[2] & (1 << 9)) != 0;
#else
		return __builtin_cpu_supports("ssse3");
#endif
	}
#else
	static bool
	has_ssse3()
	{
		return false;
	}
#endif

public:
	/*!
	 * @p mono_ns (our clock, CLOCK_MONOTONIC) as SteamVR's ticks: CLOCK_MONOTONIC_RAW nanoseconds. vrcompositor turns a
	 * camera picture's /server_time_ticks into the time of the head pose it projects the picture with as
	 * ticks - clock_gettime(CLOCK_MONOTONIC_RAW) (its tick functions, 0x2e7eb0 / 0x2e7f30, used at 0x2c8760). Sent as
	 * CLOCK_MONOTONIC, which runs ahead of the raw clock by the time synchronisation's corrections (183.5 ms after 5 h
	 * on the user's PC, growing with uptime), every picture was placed with a head pose extrapolated that far into the
	 * future: measured +95 ms (p10 +30, p90 +147) against the draw in the Room View captures, the shaking when the head
	 * turns. The offset between the clocks is read each time (it changes slowly).
	 */
	static int64_t
	steamvr_ticks(int64_t mono_ns)
	{
#ifdef _WIN32
		/*
		 * Windows: taken to be QueryPerformanceCounter's, the only system tick there, which our clock is made of too. Not
		 * compared with SteamVR's own yet (a wrong one would make the picture swim when the head turns).
		 * OVRN_STEAMVR_INTERNAL=0: no time.
		 */
		static const bool on = steamvr_internal_wanted();
		return on ? mono_ns / os_ns_per_qpc_tick_get() : 0;
#else
		struct timespec a, raw, b;
		clock_gettime(CLOCK_MONOTONIC, &a);
		clock_gettime(CLOCK_MONOTONIC_RAW, &raw);
		clock_gettime(CLOCK_MONOTONIC, &b);
		const int64_t mono = ((int64_t)a.tv_sec * 1000000000LL + a.tv_nsec + (int64_t)b.tv_sec * 1000000000LL +
		                      b.tv_nsec) /
		                     2;
		const int64_t r = (int64_t)raw.tv_sec * 1000000000LL + raw.tv_nsec;
		return mono_ns - (mono - r);
#endif
	}

private:
	/*!
	 * The image centre SteamVR is given for camera @p cam: camera 1's mirrored (width - cx), as PSVR2Toolkit gives
	 * Sony's camera to SteamVR ("the center seems to be from the right for the right eye", hmd_device_camera.cpp);
	 * without it the right camera's picture was laid out the wrong way round (2026-11-19). The lens model fit keeps
	 * the calibration's own centre, as there.
	 */
	double
	cx(uint32_t cam) const
	{
		return cam == 1 ? m_info.width - m_info.cx[1] : m_info.cx[0];
	}

	//! Where a camera looks (its -Z axis in the head, degrees): pitch positive up, yaw positive left.
	static void
	view_angles(const Pose &p, float *pitch, float *yaw)
	{
		const vr::HmdMatrix34_t m = matrix(p);
		const double fx = -m.m[0][2], fy = -m.m[1][2], fz = -m.m[2][2];
		*pitch = (float)(std::asin(std::max(-1.0, std::min(1.0, fy))) * 180.0 / M_PI);
		*yaw = (float)(std::atan2(-fx, -fz) * 180.0 / M_PI);
	}

	static vr::HmdMatrix34_t
	matrix(const Pose &p)
	{
		const double x = p.orientation.x, y = p.orientation.y, z = p.orientation.z, w = p.orientation.w;
		vr::HmdMatrix34_t m;
		m.m[0][0] = (float)(1 - 2 * (y * y + z * z));
		m.m[0][1] = (float)(2 * (x * y - z * w));
		m.m[0][2] = (float)(2 * (x * z + y * w));
		m.m[1][0] = (float)(2 * (x * y + z * w));
		m.m[1][1] = (float)(1 - 2 * (x * x + z * z));
		m.m[1][2] = (float)(2 * (y * z - x * w));
		m.m[2][0] = (float)(2 * (x * z - y * w));
		m.m[2][1] = (float)(2 * (y * z + x * w));
		m.m[2][2] = (float)(1 - 2 * (x * x + y * y));
		m.m[0][3] = (float)p.position.x;
		m.m[1][3] = (float)p.position.y;
		m.m[2][3] = (float)p.position.z;
		return m;
	}

	//! Start or stop to match what SteamVR wants (call with m_controlMutex held).
	bool
	update(const char *why)
	{
		if (m_shutDown) {
			return false; // after the headset's Deactivate: no new stream
		}
		if (m_streamRequested || m_readerActive) {
			if (m_running.load()) {
				return true;
			}
			if (m_info.no_images) {
				if (!m_noImagesLogged) {
					m_noImagesLogged = true;
					log("ovrn: passthrough wanted (%s), but no picture is sent (CAMERA=noimages)\n", why);
				}
				return true;
			}
			log("ovrn: passthrough wanted (%s)\n", why);
			return start();
		}
		if (m_running.load()) {
			log("ovrn: passthrough not wanted any more (%s)\n", why);
			stop();
		}
		return true;
	}

	void
	watchLoop()
	{
		pthread_setname_np(pthread_self(), "OVRN cam watch");
		std::unique_lock<std::mutex> l(m_watchMutex);
		while (!m_watchQuit) {
			bool has = false;
			const bool ok = m_queue->QueueHasReader(m_queueHandle, &has) == steamvr::QueueResult::Ok;
			l.unlock();
			readerCheck(ok && has, now_ns());
			l.lock();
			m_watchCv.wait_for(l, std::chrono::milliseconds(250), [&] { return m_watchQuit; });
		}
	}

	bool
	start()
	{
		if (m_running.exchange(true)) {
			return true;
		}
		m_startNs = now_ns();
		m_worker = std::thread(&Camera::workerLoop, this);
		const bool ok = m_backend->cameraStart(
		    [this](const uint8_t *pair, size_t size, int64_t exposure_ns) { onImage(pair, size, exposure_ns); });
		const char *on = m_rate.load() != Rate::None
		                     ? "on (camera images streaming)"
		                     : "on (camera images streaming, none to SteamVR until Room View is shown)";
		log("ovrn: passthrough %s\n", ok ? on : "can't start: the backend has no cameras");
		if (!ok) {
			stop();
		}
		return ok;
	}

	void
	stop()
	{
		if (!m_running.exchange(false)) {
			return;
		}
		m_backend->cameraStop();
		{
			std::lock_guard<std::mutex> l(m_inMutex);
			m_cv.notify_all();
		}
		if (m_worker.joinable()) {
			m_worker.join();
		}
		log("ovrn: passthrough off (%llu frames)\n", (unsigned long long)m_sequence.load());
	}

public:
	//! SteamVR's Room View shown or hidden (RunFrame thread, from VREvent_RoomViewShown / Hidden): its word is final.
	void
	setRoomViewShown(bool on)
	{
		openedNow(on);
		m_wantFull = on;
		m_gameHidden = !on;
		updateRate(on ? "Room View shown" : "Room View hidden");
	}

	//! A game (SteamVR's scene application) started or ended (RunFrame thread).
	void
	setGame(bool on)
	{
		if (on == m_game) {
			return;
		}
		m_game = on;
		m_gameHidden = false; // (the picture rate on a SteamVR that aborts only)
		updateRate(on ? "a game started" : "the game ended");
	}

	/*!
	 * The headset button went down, which toggles SteamVR's Room View (RunFrame thread). SteamVR sends
	 * VREvent_RoomViewShown for scene apps only, "not for construct" (openvr_driver.h), so without a game the press is
	 * all there is to go by (no event in any saved session from 2026-11-23 to 11-27). An event that does come corrects
	 * this.
	 */
	void
	roomViewButton()
	{
		openedNow(!m_wantFull);
		m_wantFull = !m_wantFull;
		updateRate(m_wantFull ? "headset button" : "headset button again");
	}

	/*!
	 * SteamVR's setting for Room View without a game, which its dashboard switches (RunFrame thread, as often as it
	 * likes). Unknown (@p known false: this SteamVR doesn't have it): 15 a second while nothing says it's open, so it
	 * is never black. A change is SteamVR's word: off also ends what a button press had us think. Left on, it stays
	 * on through a game; the game's Room View events (setRoomViewShown) then bring it down to 15 a second, not to
	 * none, since no event says when the game is over.
	 */
	void
	constructRoomView(bool known, bool on)
	{
		const Construct c = !known ? Construct::Unknown : (on ? Construct::On : Construct::Off);
		if (m_constructSeen && c == m_construct) {
			return;
		}
		const bool first = !m_constructSeen;
		m_constructSeen = true;
		m_construct = c;
		if (!first) {
			m_gameHidden = false;
			openedNow(c == Construct::On);
			if (c == Construct::Off) {
				m_wantFull = false;
			}
		}
		updateRate("Room View setting");
	}

	/*!
	 * SteamVR's room setup started or was committed (RunFrame thread): at most 15 a second during it, since its own
	 * uploads on top of the full rate overflowed SteamVR's transfer buffer (kSetupRate). Canceling it
	 * sends no event, so it counts for kRoomSetupNs at most.
	 */
	void
	setRoomSetup(bool on, int64_t now)
	{
		m_roomSetupUntilNs = on ? now + kRoomSetupNs : 0;
		m_roomMesh.setRoomSetup(on);
		m_quietFromNs = now + kQuietNs;
		updateRate(on ? "room setup" : "room setup done");
	}

	//! SteamVR is about to upload a lot itself (RunFrame thread): no picture for kUploadPauseNs, or until Room View is opened.
	void
	pauseUploads(int64_t now, const char *why)
	{
		if (!m_protect) {
			return;
		}
		m_pauseUntilNs = now + kUploadPauseNs;
		m_quietFromNs = now + kQuietNs;
		updateRate(why);
	}

	//! SteamVR's compositor log, see kDrainMargin (RunFrame thread; empty: pictures stop at once).
	void
	setRingLog(std::string path)
	{
		m_ringLog.setPath(std::move(path));
	}

	/*!
	 * Whether this SteamVR aborts on a full transfer buffer (RunFrame thread, at the start). One that doesn't needs none
	 * of what protects from it. One that does has the buffer started over now and then as well (kRestartNs).
	 */
	void
	setAborts(RingLog::Aborts a)
	{
		m_protect = a != RingLog::Aborts::No;
		m_restarts = a == RingLog::Aborts::Yes;
	}

	//! SteamVR's dashboard (RunFrame thread): it uploads while it's open.
	void
	setDashboard(bool open, int64_t now)
	{
		m_dashboard = open;
		m_quietFromNs = now + kQuietNs;
	}

	/*!
	 * Lets hand tracking have the cameras while SteamVR doesn't show them (RunFrame thread, every frame). @p hands: hand
	 * tracking is on; without it the cameras are SteamVR's all session. @p in: what the camera doesn't know itself.
	 */
	void
	shareWithHands(bool hands, CameraShown::In in, int64_t now)
	{
		in.setting_known = m_construct != Construct::Unknown;
		in.setting = m_construct == Construct::On;
		in.room_view = m_wantFull;
		in.room_view_3d = m_roomMesh.running3d();
		in.stream = m_streamRequested;
		in.room_setup = in.room_setup || m_roomSetupUntilNs != 0;
		in.sending = m_draining;
		const bool shown = m_shown.update(in, now) || !hands;
		if (shown == !m_lent) {
			return;
		}
		m_lent = !shown;
		m_backend->cameraShown(shown);
		log("ovrn: the cameras are %s (%s)\n", shown ? "SteamVR's" : "hand tracking's",
		    hands ? m_shown.why : "hand tracking is off");
	}

	//! Once per RunFrame: a pause that is over, room setup that never reported its end, the last pictures' end.
	void
	frame(int64_t now)
	{
		if (m_roomSetupUntilNs != 0 && now >= m_roomSetupUntilNs) {
			setRoomSetup(false, now);
		}
		if (m_pauseUntilNs != 0 && now >= m_pauseUntilNs) {
			m_pauseUntilNs = 0;
			updateRate("pause over");
		}
		if (m_draining) {
			if (m_drainUntilNs == 0) {
				m_drainUntilNs = now + drainNs();
				m_drainFromNs = now;
				m_drainFromSeq = m_sequence.load();
			}
			const bool wrapped = m_ringLog.wrapped();
			if (wrapped || now >= m_drainUntilNs) {
				m_wraps += wrapped ? 1 : 0;
				m_wrapNs = wrapped ? now : m_wrapNs;
				const uint64_t sent = m_sequence.load() - m_drainFromSeq;
				m_full = wrapped ? std::max(0.0, 100.0 * (1.0 - (double)sent * (double)m_frameBytes / RingLog::kRingBytes)) : -1;
				log("ovrn: transfer buffer: %s after %.1f s, %llu pictures (%.0f MB): it was about %.0f%% full (-1: unknown)\n",
				    wrapped ? "started over" : "no word of it starting over", (now - m_drainFromNs) * 1e-9,
				    (unsigned long long)sent, (double)sent * (double)m_frameBytes / 1048576.0, m_full);
				if (m_restarts && !wrapped) {
					m_restarts = false; // its log doesn't tell: no use
					log("ovrn: transfer buffer: no more restarts this session (SteamVR's log doesn't report them)\n");
				}
				endDrain(wrapped ? "SteamVR's transfer buffer is at its start" : "SteamVR didn't say its transfer buffer started over");
			}
		} else {
			restartCheck(now);
		}
		status(now);
	}

	/*!
	 * Whether the pair exposed at @p exposure_ns goes to SteamVR (worker thread; public for the tests): every one while
	 * Room View is open, none while it's hidden or SteamVR uploads a lot itself (updateRate), and in room setup one per
	 * 1/kSetupRate s (half a frame of slack, so every 4th of the 59.94 Hz pairs).
	 */
	bool
	deliveryCheck(int64_t exposure_ns)
	{
		const Rate rate = m_rate.load();
		if (rate == Rate::None) {
			return false;
		}
		if (rate != Rate::Full) {
			const int64_t min_ns = (int64_t)(1e9 / kSetupRate - 0.5e9 / kRate);
			const int64_t since = exposure_ns - m_lastDeliveredNs;
			if (m_lastDeliveredNs != 0 && since >= 0 && since < min_ns) {
				return false;
			}
		}
		m_lastDeliveredNs = exposure_ns;
		return true;
	}

	//! The rate pictures reach SteamVR at now; 0 = none are sent.
	double
	deliveryRate() const
	{
		switch (m_rate.load()) {
		case Rate::Full: return kRate;
		case Rate::Reduced: return kRate / std::round(kRate / kSetupRate);
		default: return 0.0;
		}
	}

private:
	//! SteamVR's Room View setting, see constructRoomView.
	enum class Construct
	{
		Unknown,
		Off,
		On,
	};

	//! Which pictures go to SteamVR.
	enum class Rate
	{
		None,
		Reduced, //!< kSetupRate
		Full,  //!< every one
	};

	//! Room View opened (RunFrame thread): a pause from before would show black in its place.
	void
	openedNow(bool on)
	{
		if (on) {
			m_pauseUntilNs = 0;
		}
	}

	//! RunFrame thread: the rate from what Room View, room setup and pauseUploads ask for.
	void
	updateRate(const char *why)
	{
		Rate rate = Rate::None;
		if (!m_protect) {
			/*
			 * A SteamVR that doesn't abort on a full transfer buffer (2.19.5 on) gets every picture while the camera
			 * runs: when it shows them is SteamVR's alone. Gating them by our own reading of Room View's state put the
			 * driver's guesses in SteamVR's way (2026-12-04).
			 */
			rate = Rate::Full;
		} else if (m_pauseUntilNs != 0) {
			rate = Rate::None;
		} else if (m_wantFull || (m_construct == Construct::On && !m_gameHidden)) {
			rate = m_roomSetupUntilNs != 0 ? Rate::Reduced : Rate::Full;
		} else if (m_construct != Construct::Off) {
			rate = Rate::Reduced;
		}
		// Room setup too: its own uploads on top of every picture overflowed the buffer (kSetupRate).
		if (rate != Rate::None || m_pauseUntilNs != 0 || m_roomSetupUntilNs != 0) {
			m_draining = false;
			m_ringLog.close();
		} else if (m_protect && !m_draining && m_running.load() && m_sequence.load() > m_drainedSeq + kDrainMinPictures &&
		           m_ringLog.start()) {
			m_draining = true;
			m_drainUntilNs = 0; // from the next frame() on
			log("ovrn: camera picture goes on until SteamVR's transfer buffer starts over (%s)\n", why);
		}
		if (m_draining) {
			rate = Rate::Full;
		}
		/*
		 * Room View 3D's shape whenever pictures go to SteamVR; whether it's drawn is SteamVR's (RoomMesh: while it runs
		 * Room View 3D). Not while no pictures go (a SteamVR that aborts, Room View closed; an upload pause): its shape
		 * would be black.
		 */
		m_roomMesh.setVisible(rate != Rate::None && m_pauseUntilNs == 0);
		if (m_rate.exchange(rate) != rate) {
			log("ovrn: camera picture %s (%s)\n",
			    rate == Rate::Full ? "at the full rate" : (rate == Rate::Reduced ? "at 15 a second" : "not sent"), why);
		}
	}

	/*!
	 * Starts the buffer over with pictures nobody sees (kRestartNs). Once begun it goes on to the end, also if the
	 * dashboard opens: stopped halfway the buffer would stay nearly full. Only pauseUploads holds it up.
	 */
	void
	restartCheck(int64_t now)
	{
		if (!m_restarts || !m_running.load()) {
			m_restartNs = 0;
			return;
		}
		if (m_restartNs == 0) {
			m_restartNs = now + kFirstRestartNs;
		}
		if (now < m_restartNs || held(now) != nullptr) {
			return;
		}
		m_restartNs = now + kRestartNs;
		if (m_ringLog.start()) {
			m_draining = true;
			m_drainUntilNs = 0;
			updateRate("starting SteamVR's transfer buffer over");
		}
	}

	//! What keeps a restart that's due from beginning (nullptr: nothing).
	const char *
	held(int64_t now) const
	{
		return m_dashboard                        ? "the dashboard is open"
		       : m_roomSetupUntilNs != 0          ? "room setup"
		       : m_pauseUntilNs != 0              ? "SteamVR's own uploads"
		       : m_rate.load() != Rate::None      ? "pictures are being sent"
		       : now < m_quietFromNs              ? "a game, controller, the dashboard or room setup just changed"
		                                          : nullptr;
	}

	//! Once a minute on a SteamVR that may abort: what there is to know if it does (vrcompositor.txt has the abort itself).
	void
	status(int64_t now)
	{
		if (!m_protect || !m_running.load()) {
			return;
		}
		if (m_statusNs == 0) {
			m_statusNs = now;
			m_statusSeq = m_sequence.load();
		}
		if (now - m_statusNs < kStatusNs) {
			return;
		}
		const uint64_t sent = m_sequence.load();
		const char *why = held(now);
		const bool due = m_restarts && m_restartNs != 0 && now >= m_restartNs;
		log("ovrn: transfer buffer: %llu pictures (%.0f MB) sent in the last minute; started over %d times, last %.0f s ago "
		    "(-1: never), about %.0f%% full then (-1: unknown); restarts %s%s%s; room setting %s, dashboard %s\n",
		    (unsigned long long)(sent - m_statusSeq), (double)(sent - m_statusSeq) * (double)m_frameBytes / 1048576.0, m_wraps,
		    m_wrapNs != 0 ? (now - m_wrapNs) * 1e-9 : -1.0, m_full,
		    !m_restarts ? "off" : (m_draining ? "one under way" : (due ? "one due" : "waiting")),
		    due && !m_draining && why != nullptr ? ", held back: " : "", due && !m_draining && why != nullptr ? why : "",
		    m_construct == Construct::On ? "on" : (m_construct == Construct::Off ? "off" : "none"),
		    m_dashboard ? "open" : "not known to be open");
		m_statusNs = now;
		m_statusSeq = sent;
	}

	//! How long the pictures take to fill the buffer once, with the margin.
	int64_t
	drainNs() const
	{
		return (int64_t)(kDrainMargin * RingLog::kRingBytes / (double)m_frameBytes / kRate * 1e9);
	}

	void
	endDrain(const char *why)
	{
		m_draining = false;
		m_ringLog.close();
		m_drainedSeq = m_sequence.load();
		updateRate(why);
	}

	//! USB thread: keep the newest pair for the worker (a pair still waiting is replaced, never queued up).
	void
	onImage(const uint8_t *pair, size_t size, int64_t exposure_ns)
	{
		const size_t need = (size_t)kStride * m_info.height; // two BC4 images
		if (size < need) {
			return;
		}
		const int64_t arrived = now_ns();
		std::lock_guard<std::mutex> l(m_inMutex);
		if (m_haveIn) {
			m_inReplaced++; // the worker hadn't taken the previous pair yet
		}
		m_in.assign(pair, pair + need);
		m_inExposureNs = exposure_ns;
		m_inArrivedNs = arrived;
		m_haveIn = true;
		m_cv.notify_one();
	}

	void
	workerLoop()
	{
		pthread_setname_np(pthread_self(), "OVRN cam work");
		std::vector<uint8_t> pair;
		while (true) {
			int64_t exposure = 0, arrived = 0;
			{
				std::unique_lock<std::mutex> l(m_inMutex);
				m_cv.wait(l, [&] { return m_haveIn || !m_running.load(); });
				if (!m_running.load()) {
					return;
				}
				pair.swap(m_in);
				exposure = m_inExposureNs;
				arrived = m_inArrivedNs;
				m_haveIn = false;
			}
			if (deliveryCheck(exposure)) {
				const int64_t picked = now_ns();
				deliver(pair.data(), exposure);
				noteAges(exposure, arrived, picked, now_ns());
			}
		}
	}

	void
	deliver(const uint8_t *pair, int64_t exposure_ns)
	{
		const uint64_t seq = m_sequence.load();
		// May have changed to none since deliveryCheck let this one through.
		const double rate_now = deliveryRate();
		const double rate = rate_now > 0.0 ? rate_now : kRate;
		/*
		 * Decoded once per frame: into SteamVR's internal frame queue's block when offered, and that copied into the
		 * published path's buffer (decoding both took 2 x 2.15 ms per frame, 26% of a core at 60 Hz; once plus the
		 * 0.16 ms copy, 14%). The block is released only after the copy, so it's read while still ours.
		 */
		vr::PropertyContainerHandle_t block = vr::k_ulInvalidPropertyContainer;
		const uint8_t *decoded = nullptr;
		if (m_queue != nullptr) {
			void *buffer = nullptr;
			if (m_queue->AcquireWriteOnlyBlock(m_queueHandle, &block, &buffer) ==
			        steamvr::QueueResult::Ok &&
			    buffer != nullptr) {
				decode(pair, static_cast<uint8_t *>(buffer));
				decoded = static_cast<const uint8_t *>(buffer);
				steamvr::set_path(m_paths, block, "/server_time_ticks", (uint64_t)steamvr_ticks(exposure_ns));
				steamvr::set_path(m_paths, block, "/frame_sequence", (uint64_t)seq);
				steamvr::set_path(m_paths, block, "/frame_size", (int32_t)m_frameBytes);
				steamvr::set_path(m_paths, block, "/frame_time_monotonic", (double)(exposure_ns * 1e-9));
				steamvr::set_path(m_paths, block, "/delivery_rate", rate);
				steamvr::set_path(m_paths, block, "/elapsed_time", 1.0 / rate);
			} else {
				block = vr::k_ulInvalidPropertyContainer;
			}
		}
		// The published path: SteamVR's buffers if it gave us some, else ours; then the sink callback.
		vr::ICameraVideoSinkCallback *sink = nullptr;
		{
			std::lock_guard<std::mutex> l(m_frameMutex);
			uint8_t *target = nullptr;
			uint32_t index = 0, count = 0;
			if (!m_steamBuffers.empty()) {
				count = (uint32_t)m_steamBuffers.size();
				index = (uint32_t)(seq % count);
				target = static_cast<uint8_t *>(m_steamBuffers[index]);
			} else {
				count = 2;
				index = (uint32_t)(seq % 2);
				target = m_own[index].data();
			}
			if (decoded != nullptr) {
				memcpy(target, decoded, m_frameBytes);
			} else {
				decode(pair, target);
			}
			m_frame = vr::CameraVideoStreamFrame_t{};
			m_frame.m_nStreamFormat = vr::CVS_FORMAT_NV12;
			m_frame.m_nWidth = m_w;
			m_frame.m_nHeight = m_h;
			m_frame.m_nImageDataSize = (uint32_t)m_frameBytes;
			m_frame.m_nFrameSequence = (uint32_t)seq;
			m_frame.m_nBufferIndex = index;
			m_frame.m_nBufferCount = count;
			m_frame.m_flFrameElapsedTime = (exposure_ns - m_startNs) * 1e-9;
			m_frame.m_flFrameDeliveryRate = (float)rate;
			m_frame.m_flFrameCaptureTime_ServerRelative = (exposure_ns - now_ns()) * 1e-9;
			m_frame.m_nFrameCaptureTicks_ServerAbsolute = (uint64_t)steamvr_ticks(exposure_ns);
			m_frame.m_pImageData = (uint64_t)(uintptr_t)target;
			m_haveFrame = true;
			sink = m_sink;
		}
		if (block != vr::k_ulInvalidPropertyContainer) {
			m_queue->ReleaseWriteOnlyBlock(m_queueHandle, block);
		}
		m_sequence.fetch_add(1);
		if (sink != nullptr) {
			sink->OnCameraVideoSinkCallback();
		}
	}

	/*!
	 * Picture ages (worker thread), logged every 10 s while pictures go to SteamVR: SteamVR places each picture with the
	 * head pose at its exposure, which it gets by predicting back from the newest pose with its velocity
	 * (vrcompositor calls IVRSystem::GetDeviceToAbsoluteTrackingPose(raw, -age), 2.19.6, 0x2c87ba). That guess is
	 * off when the head speeds up or slows down, by more the older the picture (head tracking recordings of
	 * 2026-12-02: picture-to-picture change p99 0.7-0.9 deg 45 ms back, 1.0-1.2 deg 60 ms back): the Room View
	 * shake. Every stage the driver adds is measured here: exposure -> USB transfer done -> worker -> handed over.
	 */
	void
	noteAges(int64_t exposure, int64_t arrived, int64_t picked, int64_t done)
	{
		m_ageArrive.push_back((arrived - exposure) / 1e6);
		m_ageWait.push_back((picked - arrived) / 1e6);
		m_ageWork.push_back((done - picked) / 1e6);
		m_ageDone.push_back((done - exposure) / 1e6);
		if (m_agesSinceNs == 0) {
			m_agesSinceNs = done;
		}
		if (done - m_agesSinceNs < age_log_interval_ns) {
			return;
		}
		auto pct = [](std::vector<double> v, double q) {
			std::sort(v.begin(), v.end());
			return v[std::min(v.size() - 1, (size_t)(q * (double)v.size()))];
		};
		int replaced = 0;
		{
			std::lock_guard<std::mutex> l(m_inMutex);
			replaced = m_inReplaced;
			m_inReplaced = 0;
		}
		char line[512];
		snprintf(line, sizeof(line),
		         "ovrn: camera pictures (%.0f s): %zu to SteamVR, %d replaced before the worker took them; age (ms) "
		         "when the USB transfer finished median %.2f p99 %.2f, waiting for the worker %.2f / %.2f, decode and "
		         "hand-over %.2f / %.2f, at hand-over %.2f / %.2f\n",
		         (done - m_agesSinceNs) / 1e9, m_ageDone.size(), replaced, pct(m_ageArrive, 0.5),
		         pct(m_ageArrive, 0.99), pct(m_ageWait, 0.5), pct(m_ageWait, 0.99), pct(m_ageWork, 0.5),
		         pct(m_ageWork, 0.99), pct(m_ageDone, 0.5), pct(m_ageDone, 0.99));
		log("%s", line);
		{
			std::lock_guard<std::mutex> l(m_inMutex);
			m_lastAgeLine = line;
			m_lastAgeAtHandoverMs = pct(m_ageDone, 0.5);
		}
		m_ageArrive.clear();
		m_ageWait.clear();
		m_ageWork.clear();
		m_ageDone.clear();
		m_agesSinceNs = done;
	}

	std::vector<double> m_ageArrive, m_ageWait, m_ageWork, m_ageDone; //!< (worker thread) noteAges
	int64_t m_agesSinceNs = 0;
	std::string m_lastAgeLine;            //!< (m_inMutex) tests
	double m_lastAgeAtHandoverMs = NAN;   //!< (m_inMutex) tests

public:
	//! For tests: whether Room View 3D's shape is offered to SteamVR now.
	bool
	roomMeshVisible() const
	{
		return m_roomMesh.visible();
	}
	//! How often the picture ages are logged (tests shorten it).
	int64_t age_log_interval_ns = 10000000000LL;
	//! For tests: the last picture-age line and its median age at hand-over (ms).
	std::string
	lastAgeLine(double *age_ms = nullptr)
	{
		std::lock_guard<std::mutex> l(m_inMutex);
		if (age_ms != nullptr) {
			*age_ms = m_lastAgeAtHandoverMs;
		}
		return m_lastAgeLine;
	}

private:

	Backend *const m_backend;
	const CameraInfo m_info;
	bool m_noImagesLogged = false; //!< (m_controlMutex)
	uint32_t m_w = 0, m_h = 0;
	uint32_t m_scale = 1; //!< 2 at half size
	size_t m_frameBytes = 0;
	uint8_t m_lut[256];
	float m_gamma = 0.5f;
	mutable DecodeHelper m_decodeHelper; //!< decode: the second camera

	steamvr::FrameQueue *m_queue = nullptr;
	steamvr::Paths *m_paths = nullptr;
	RoomMesh m_roomMesh; //!< Room View 3D's mesh queue (ovrn_room_mesh.hpp)
	int64_t m_poseLogNs = 0; //!< the capture's pose lines (placement callback)
	vr::PropertyContainerHandle_t m_queueHandle = vr::k_ulInvalidPropertyContainer;

	std::mutex m_controlMutex; //!< start / stop, from SteamVR's calls and the queue watcher
	std::atomic<bool> m_streamRequested{false}; //!< written with m_controlMutex held
	bool m_readerActive = false;
	bool m_shutDown = false; //!< m_controlMutex: shutdown() ran
	int64_t m_lastReaderNs = 0;

	std::mutex m_watchMutex;
	std::condition_variable m_watchCv;
	bool m_watchQuit = false;
	std::thread m_watcher;

	std::atomic<bool> m_running{false};
	int64_t m_startNs = 0;
	std::thread m_worker;
	std::atomic<uint64_t> m_sequence{0};
	std::atomic<Rate> m_rate{Rate::Reduced};  //!< Reduced until constructRoomView's first call
	Construct m_construct = Construct::Unknown; //!< (RunFrame thread)
	bool m_constructSeen = false;               //!< (RunFrame thread) constructRoomView was called
	bool m_gameHidden = false;                  //!< (RunFrame thread) a game's Room View is hidden
	bool m_game = false;                        //!< (RunFrame thread) a game is running (setGame)
#ifdef XRT_FEATURE_RECOLOR_CAMERA
	//! (Camera thread) recolor's newest chroma, as comp_recolor_chroma_get gives it.
	mutable std::vector<uint8_t> m_recolorUv;
	mutable uint64_t m_recolorPictures = 0, m_recolorColoured = 0;
	mutable int64_t m_recolorLogNs = 0;
#endif
	bool m_wantFull = false;             //!< (RunFrame thread) Room View open, as far as known
	int64_t m_roomSetupUntilNs = 0;      //!< (RunFrame thread) room setup running until then; 0 = not
	int64_t m_pauseUntilNs = 0;          //!< (RunFrame thread) pauseUploads until then; 0 = not
	RingLog m_ringLog;                   //!< (RunFrame thread)
	CameraShown m_shown;                 //!< (RunFrame thread) shareWithHands
	std::atomic<bool> m_lent{false};     //!< hand tracking may have the cameras
	bool m_draining = false;             //!< (RunFrame thread) Room View is closed, pictures until the buffer wraps
	bool m_protect = true;               //!< (RunFrame thread) unless this SteamVR is known not to abort
	bool m_restarts = false;             //!< (RunFrame thread) from here down to m_quietFromNs: restartCheck
	bool m_dashboard = false;
	int64_t m_restartNs = 0;   //!< the next one, 0 = not running
	int64_t m_quietFromNs = 0; //!< not before
	int64_t m_drainFromNs = 0, m_wrapNs = 0, m_statusNs = 0; //!< (RunFrame thread) for the log, as the rest here
	uint64_t m_drainFromSeq = 0, m_statusSeq = 0;
	int m_wraps = 0;
	double m_full = -1;
	int64_t m_drainUntilNs = 0;          //!< (RunFrame thread) at the latest; 0 = not set yet
	uint64_t m_drainedSeq = 0;           //!< (RunFrame thread) m_sequence at the end of the last drain
	int64_t m_lastDeliveredNs = 0; //!< (worker thread) exposure of the last pair sent to SteamVR

	std::mutex m_inMutex; //!< the pair waiting for the worker
	std::condition_variable m_cv;
	std::vector<uint8_t> m_in;
	int64_t m_inExposureNs = 0;
	int64_t m_inArrivedNs = 0; //!< when onImage got the pair (USB thread)
	int m_inReplaced = 0;       //!< pairs replaced before the worker took them (m_inMutex)
	bool m_haveIn = false;

	std::mutex m_frameMutex; //!< the published frame
	std::vector<void *> m_steamBuffers;
	std::vector<uint8_t> m_own[2];
	vr::CameraVideoStreamFrame_t m_frame = {};
	bool m_haveFrame = false;
	vr::ICameraVideoSinkCallback *m_sink = nullptr;
};

} // namespace ovrn
