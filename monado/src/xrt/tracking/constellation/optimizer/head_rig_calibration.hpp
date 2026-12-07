// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Self-calibration of the cameras of a headset-mounted rig against each other.
 * @ingroup tracking
 *
 * The factory calibration of a headset's cameras can be slightly off for a single unit: on a PS VR2 (2026-12-07,
 * psvr2-test replays of the 2026-11-19 recordings) the two side cameras disagreed with the front pair by 3-6 px for
 * the same controller, about 0.5 deg of mounting angle, a few mm and up to 1 % of lens scale, and with lights hidden
 * the tracker lost the controllers far more often than with the cameras made to agree. Every unit has its own error,
 * so the correction is measured on the unit: moments where two or more cameras see the same device, with the LEDs
 * the tracker labelled, are collected during normal use (kept per unit, the factory layout stored with it, across
 * sessions), and a joint fit (every camera's mount relative to camera 0 and lens scale, the device poses free) is
 * accepted only if fits on two halves of the data (alternating time blocks) each improve the other half and agree.
 *
 * It runs once: on a unit without a calibration it collects and fits by itself; after an accepted fit, the next fit
 * on fresh data confirms it (finds nothing better) and the calibration is marked settled, after which nothing is
 * collected or fitted again (2026-12-07, live: the fit after the first accepted one refined it once, the six after
 * that changed nothing and cost ~20 s of a core each). A cheap check stays: about six frames a second, scored in
 * batches as the fit scores data (device poses solved from all cameras, each camera's median LED error), which only
 * warns if a camera stays well above the level the fit measured for it when it settled (the cameras moved, say the
 * headset was knocked); recalibrating is the user's choice.
 */

#pragma once

#include "xrt/xrt_defines.h"
#include "util/u_logging.h"
#include "os/os_threading.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xrt::tracking::constellation::optimizer::head_rig {

constexpr size_t kMaxCameras = 4;

//! One camera's pinhole intrinsics (the undistorted pixel space blobs and LED projections share).
struct CameraIntrinsics
{
	double fx, fy, cx, cy;
};

/*!
 * A rig correction: camera i's pose in camera 0's frame (OpenCV axes) becomes [R(turn_i), shift_i] * factory_i
 * (camera 0 is the reference and keeps its pose), and its projection u = lens_i * fx * x / z + cx.
 */
struct Correction
{
	std::array<xrt_vec3, kMaxCameras> turn{};  //!< Rotation vectors, radians.
	std::array<xrt_vec3, kMaxCameras> shift{}; //!< Metres.
	std::array<double, kMaxCameras> lens{1.0, 1.0, 1.0, 1.0};
	bool valid{false};
};

//! One LED seen by one camera: raw undistorted pinhole pixels (no lens scale) and the LED in the device model frame.
struct Observation
{
	uint8_t camera;
	float u, v;
	xrt_vec3 led;
};

//! One device at one exposure, seen by two or more cameras.
struct Frame
{
	int64_t timestamp_ns;
	//! Which session collected it (clocks restart between sessions): the time blocks of the halves are per session.
	uint16_t session{0};
	uint8_t device;
	//! The camera whose pose of the device T_cam0_device is (the check measures the other cameras against it).
	uint8_t source_camera{0};
	//! The device in camera 0's frame (OpenCV axes), as tracked: the fit's starting point.
	xrt_pose T_cam0_device;
	std::vector<Observation> obs;
};

/*!
 * The error the fit measured with a calibration on fresh data (device poses solved from all cameras, the median LED
 * error in pixels), overall and per camera: the level the check compares with. Negative: unknown.
 */
struct Level
{
	double all{-1.0};
	std::array<double, kMaxCameras> cam{-1.0, -1.0, -1.0, -1.0};
};

//! Camera @p i's pose in camera 0's frame (OpenCV axes) under @p c, from its factory pose.
xrt_pose
corrected_cam0_cam(const Correction &c, size_t i, const xrt_pose &factory_cam0_cam);

class HeadRigCalibration
{
public:
	/*!
	 * @p factory_cam0_cam: each camera's factory pose in camera 0's frame (OpenCV axes), @p intr: its pinhole
	 * intrinsics. @p dir: where the per-unit file lives. Loads a saved correction and the data collected so far.
	 */
	HeadRigCalibration(const std::vector<xrt_pose> &factory_cam0_cam,
	                   const std::vector<CameraIntrinsics> &intr,
	                   const std::string &dir,
	                   int64_t min_span_ns,
	                   enum u_logging_level log_level,
	                   bool recalibrate);
	~HeadRigCalibration();

	//! The correction in use (loaded or accepted this session); valid false if none.
	Correction
	current() const;

	/*!
	 * One camera's view of one device: the LEDs the tracker labelled (raw pixels) and the device pose it found
	 * there, in that camera (OpenCV axes). Thread safe; frames of the same exposure from different cameras merge.
	 */
	void
	push(int64_t timestamp_ns,
	     uint8_t camera,
	     uint8_t device,
	     const xrt_pose &Tcv_cam_device,
	     const std::vector<Observation> &obs);

	//! A correction accepted by a background fit since the last call (then also saved), if any.
	bool
	takeAccepted(Correction &out);

	/*!
	 * Whether the camera samples of the exposure at @p timestamp_ns are wanted: all of them while calibrating, about
	 * two exposures a second for the check once settled (the same answer for every camera of an exposure).
	 */
	bool
	wants(int64_t timestamp_ns) const;

private:
	void
	flushPendingLocked(int64_t now_ns);
	//! The check on one complete frame (lock held).
	void
	checkFrameLocked(const Frame &f);
	void
	maybeStartFitLocked();
	void
	fitThread(std::vector<Frame> frames, Correction start);
	//! Score a batch of checked frames (and first the saved frames, if the level isn't known).
	void
	checkThread(std::vector<Frame> batch, std::vector<Frame> level_frames, Correction c);
	void
	saveThread(std::vector<Frame> frames, Correction c, bool is_settled, Level level, size_t unfitted);
	//! Read a file: its stored layout (empty for version 1 files), correction and frames.
	bool
	readFile(const std::string &file,
	         std::vector<xrt_pose> &layout,
	         std::vector<CameraIntrinsics> &layout_intr,
	         Correction &c,
	         std::vector<Frame> &out_frames,
	         uint16_t &max_session,
	         bool &out_settled,
	         Level &out_settled_level,
	         size_t &out_unfitted);
	//! Find this unit's file (stored layout within tolerance of ours), take over its correction and frames.
	bool
	load(const std::string &dir);
	void
	save(const Correction &c, const std::vector<Frame> &frames, bool is_settled, const Level &level, size_t unfitted);

	std::vector<xrt_pose> factory;
	std::vector<CameraIntrinsics> intr;
	std::string path;
	int64_t min_span_ns;
	enum u_logging_level log_level; //!< The tracker's (its log lines go with the tracker's).
	//! Collecting and fitting (not settled, and the session's fits not used up).
	std::atomic<bool> collecting{true};
	//! A correction is in use (read per sample by wants()).
	std::atomic<bool> have_correction{false};
	//! The calibration is confirmed: nothing collected or fitted again (until a recalibration).
	bool settled{false};
	//! The next fit confirms an accepted one.
	bool confirming{false};
	size_t fits_this_session{0};
	//! The check: the level the fit measured when it settled, how many scored batches in a row each camera has been
	//! well above its level, and the frames gathered for the next batch.
	Level settled_level{};
	std::array<size_t, kMaxCameras> check_over{};
	std::vector<Frame> check_batch;
	bool check_warned{false};

	mutable std::mutex lock;
	Correction in_use{};
	std::vector<Frame> frames;
	std::map<std::pair<int64_t, uint8_t>, Frame> pending;
	std::map<uint8_t, int64_t> last_kept_ns;
	size_t new_since_fit{0};
	size_t new_since_save{0};
	uint64_t rng_state{0x9E3779B97F4A7C15ull};
	uint16_t session{0};

	std::thread worker;
	std::atomic<bool> fitting{false};
	bool have_accepted{false};
	Correction accepted{};
};

} // namespace xrt::tracking::constellation::optimizer::head_rig
