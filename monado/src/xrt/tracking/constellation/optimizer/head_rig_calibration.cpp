// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Self-calibration of the cameras of a headset-mounted rig against each other.
 * @ingroup tracking
 */

#include "head_rig_calibration.hpp"

#include "math/m_api.h"
#include "os/os_threading.h"
#include "util/u_logging.h"

#include "os/os_time.h"

#ifdef XRT_OS_WINDOWS
#include "xrt/xrt_windows.h" // SetThreadPriority/GetCurrentThread for the worker-thread seams below.
#endif

#include <ceres/ceres.h>
#include <ceres/rotation.h>

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <set>
#include <dirent.h>
// setpriority(PRIO_PROCESS, ...) and syscall(SYS_gettid) are POSIX-only; the worker-thread seams
// below use SetThreadPriority on Windows instead.
#ifndef XRT_OS_WINDOWS
#include <sys/resource.h>
#include <sys/syscall.h>
#endif
#include <unistd.h>

#ifdef XRT_OS_WINDOWS
#include "os/os_rename.h"
#else
#define XRT_RENAME(from, to) rename(from, to)
#endif

namespace xrt::tracking::constellation::optimizer::head_rig {

namespace {

//! Most frames kept per unit (across sessions; a random one is replaced when full, so old sessions fade out).
constexpr size_t kMaxFrames = 6000;
//! At most one frame per device this often: neighbouring exposures add little.
constexpr int64_t kKeepEveryNs = 50 * 1000 * 1000;
//! A camera counts in a frame with at least this many labelled LEDs, a frame needs two such cameras.
constexpr size_t kMinLedsPerCamera = 4;
//! Pending exposures are complete once the newest one is this much later (every camera has reported).
constexpr int64_t kPendingNs = 150 * 1000 * 1000;
//! Merge views within this of each other as one exposure.
constexpr int64_t kSameExposureNs = 2 * 1000 * 1000;
//! Save the collected frames (in the background) after this many new ones: a session can end any time.
constexpr size_t kSaveEveryNew = 500;
//! A fit needs this many frames, this many with each camera, and new data since the last one.
constexpr size_t kMinFrames = 1500;
constexpr size_t kMinFramesPerCamera = 300;
constexpr size_t kFitEveryNew = 1500;
//! The halves alternate blocks of this length.
constexpr int64_t kBlockNs = 3 * 1000 * 1000 * 1000ll;
//! Acceptance: each half's fit improves the other half's median error by this factor, and the halves agree.
constexpr double kMinImprovement = 0.9;
constexpr double kAgreeTurnRad = 0.3 * M_PI / 180.0;
constexpr double kAgreeShiftM = 0.003;
constexpr double kAgreeLens = 0.005;
//! At most this many fits a session without settling (then collecting stops until the next session).
constexpr size_t kMaxFitsPerSession = 8;
/*!
 * The check once settled: exposures in the first 20 ms of every 500 ms (every camera of an exposure alike, about six
 * frames a second), scored in batches the way the fit scores data (device poses solved from all cameras, the rig as
 * calibrated: each camera's median LED error), so it compares with the level the fit measured per camera when it
 * settled. A warning when a camera is above both kCheckFactor times its level and kCheckMinRisePx more in
 * kCheckOverBatches scored batches in a row. Per camera: the front pair sees most LEDs, and in the median over all
 * cameras a side camera turned by 1 deg barely showed (offline, 2026-12-07, the session's 6000 frames: overall 0.55 ->
 * 0.6-0.95 px, that camera 1.4-2.7 -> 2.6-9 px).
 *
 * (2026-12-07, live: the earlier check took the device pose from one camera and measured the others against it; one
 * camera's pose is noisy in depth, so that error was 1.2 px median and 2 px at p90 with the cameras calibrated, and
 * varied with distance and motion; with a one-moment reference of 0.76 px it warned in normal play.)
 */
constexpr int64_t kCheckEveryNs = 500 * 1000 * 1000;
constexpr int64_t kCheckWindowNs = 20 * 1000 * 1000;
constexpr size_t kCheckBatch = 600;
constexpr double kCheckFactor = 1.5;
constexpr double kCheckMinRisePx = 0.5;
constexpr size_t kCheckOverBatches = 2;
//! A camera is scored in a batch with at least this many LEDs seen.
constexpr size_t kCheckMinObs = 100;
//! A saved calibration without the fit's level (older files): it's measured on this many of the saved frames.
constexpr size_t kLevelFrames = 1500;
//! Robust loss scale and the error past which an observation is left out after the first solve (pixels).
constexpr double kHuberPx = 2.0;
constexpr double kOutlierPx = 8.0;

struct Rig
{
	double R[9]; // factory rotation camera i -> camera 0, row major
	double t[3];
};

Rig
rig_of(const xrt_pose &p)
{
	struct xrt_matrix_3x3 m;
	math_matrix_3x3_from_quat(&p.orientation, &m);
	Rig r;
	for (int i = 0; i < 9; i++) {
		r.R[i] = m.v[i];
	}
	r.t[0] = p.position.x;
	r.t[1] = p.position.y;
	r.t[2] = p.position.z;
	return r;
}

/*
 * One LED in one camera: device pose (angle axis, position) in camera 0, the camera's correction (angle axis, shift
 * in camera 0) on top of its factory pose, and its lens scale. x_cam = Rf^T (Rg^T (p - tg) - tf).
 */
struct ReprojectionCost
{
	ReprojectionCost(double u, double v, const xrt_vec3 &led, const Rig &rig, const CameraIntrinsics &k)
	    : u(u), v(v), rig(rig), k(k)
	{
		l[0] = led.x;
		l[1] = led.y;
		l[2] = led.z;
	}

	template <typename T>
	bool
	operator()(const T *pose, const T *corr, const T *lens, T *res) const
	{
		T led[3] = {T(l[0]), T(l[1]), T(l[2])};
		T p[3];
		ceres::AngleAxisRotatePoint(pose, led, p);
		p[0] += pose[3];
		p[1] += pose[4];
		p[2] += pose[5];
		T q[3] = {p[0] - corr[3], p[1] - corr[4], p[2] - corr[5]};
		T neg[3] = {-corr[0], -corr[1], -corr[2]};
		T r[3];
		ceres::AngleAxisRotatePoint(neg, q, r); // Rg^T (p - tg)
		r[0] -= T(rig.t[0]);
		r[1] -= T(rig.t[1]);
		r[2] -= T(rig.t[2]);
		T x[3];
		for (int i = 0; i < 3; i++) { // Rf^T r
			x[i] = T(rig.R[0 * 3 + i]) * r[0] + T(rig.R[1 * 3 + i]) * r[1] + T(rig.R[2 * 3 + i]) * r[2];
		}
		if (x[2] < T(0.01)) {
			res[0] = T(0);
			res[1] = T(0);
			return true;
		}
		res[0] = lens[0] * T(k.fx) * x[0] / x[2] + T(k.cx) - T(u);
		res[1] = lens[0] * T(k.fy) * x[1] / x[2] + T(k.cy) - T(v);
		return true;
	}

	double u, v, l[3];
	Rig rig;
	CameraIntrinsics k;
};

struct Params
{
	std::array<std::array<double, 6>, kMaxCameras> corr{};
	std::array<double, kMaxCameras> lens{1.0, 1.0, 1.0, 1.0};
};

Params
params_of(const Correction &c)
{
	Params p;
	for (size_t i = 0; i < kMaxCameras; i++) {
		p.corr[i] = {c.turn[i].x, c.turn[i].y, c.turn[i].z, c.shift[i].x, c.shift[i].y, c.shift[i].z};
		p.lens[i] = c.valid ? c.lens[i] : 1.0;
		if (!c.valid) {
			p.corr[i] = {0, 0, 0, 0, 0, 0};
		}
	}
	return p;
}

Correction
correction_of(const Params &p)
{
	Correction c;
	for (size_t i = 0; i < kMaxCameras; i++) {
		c.turn[i] = {(float)p.corr[i][0], (float)p.corr[i][1], (float)p.corr[i][2]};
		c.shift[i] = {(float)p.corr[i][3], (float)p.corr[i][4], (float)p.corr[i][5]};
		c.lens[i] = p.lens[i];
	}
	c.turn[0] = {0, 0, 0};
	c.shift[0] = {0, 0, 0};
	c.valid = true;
	return c;
}

struct SolveResult
{
	Params params;
	double median_px{1e9};
	size_t observations{0};
	//! Each camera's median error (-1 without observations) and its number of observations.
	std::array<double, kMaxCameras> camera_median_px{-1.0, -1.0, -1.0, -1.0};
	std::array<size_t, kMaxCameras> camera_observations{};
};

//! The level of @p r, a solve with the rig fixed.
Level
level_of(const SolveResult &r)
{
	Level l;
	l.all = r.median_px;
	l.cam = r.camera_median_px;
	return l;
}

//! Whether a camera's error in a check batch is well above its level.
bool
camera_over(double batch_px, double level_px)
{
	return level_px > 0 && batch_px > std::max(kCheckFactor * level_px, level_px + kCheckMinRisePx);
}

/*!
 * Solve the device poses (and with @p fit_rig the corrections of cameras 1.. and every lens scale) over @p frames;
 * returns the median reprojection error over the observations kept.
 */
SolveResult
solve(const std::vector<Frame> &frames,
      const std::vector<Rig> &rigs,
      const std::vector<CameraIntrinsics> &intr,
      Params params,
      bool fit_rig)
{
	const size_t ncam = std::min(rigs.size(), kMaxCameras);
	std::vector<std::array<double, 6>> poses(frames.size());
	for (size_t f = 0; f < frames.size(); f++) {
		const xrt_quat &q = frames[f].T_cam0_device.orientation;
		const double wxyz[4] = {q.w, q.x, q.y, q.z};
		ceres::QuaternionToAngleAxis(wxyz, poses[f].data());
		poses[f][3] = frames[f].T_cam0_device.position.x;
		poses[f][4] = frames[f].T_cam0_device.position.y;
		poses[f][5] = frames[f].T_cam0_device.position.z;
	}
	std::vector<std::vector<bool>> keep(frames.size());
	for (size_t f = 0; f < frames.size(); f++) {
		keep[f].assign(frames[f].obs.size(), true);
	}

	auto residual = [&](size_t f, size_t o) {
		const Observation &ob = frames[f].obs[o];
		ReprojectionCost cost(ob.u, ob.v, ob.led, rigs[ob.camera], intr[ob.camera]);
		double r[2];
		cost(poses[f].data(), params.corr[ob.camera].data(), &params.lens[ob.camera], r);
		return std::hypot(r[0], r[1]);
	};

	for (int round = 0; round < 2; round++) {
		ceres::Problem problem;
		for (size_t f = 0; f < frames.size(); f++) {
			for (size_t o = 0; o < frames[f].obs.size(); o++) {
				const Observation &ob = frames[f].obs[o];
				if (!keep[f][o] || ob.camera >= ncam) {
					continue;
				}
				auto *cost = new ceres::AutoDiffCostFunction<ReprojectionCost, 2, 6, 6, 1>(
				    new ReprojectionCost(ob.u, ob.v, ob.led, rigs[ob.camera], intr[ob.camera]));
				problem.AddResidualBlock(cost, new ceres::HuberLoss(kHuberPx), poses[f].data(),
				                         params.corr[ob.camera].data(), &params.lens[ob.camera]);
			}
		}
		for (size_t c = 0; c < ncam; c++) {
			if (!problem.HasParameterBlock(params.corr[c].data())) {
				continue;
			}
			if (!fit_rig || c == 0) {
				problem.SetParameterBlockConstant(params.corr[c].data());
			}
			if (!fit_rig) {
				problem.SetParameterBlockConstant(&params.lens[c]);
			}
		}
		ceres::Solver::Options options;
		options.linear_solver_type = ceres::DENSE_SCHUR;
		options.max_num_iterations = 40;
		options.num_threads = 1;
		options.logging_type = ceres::SILENT;
		ceres::Solver::Summary summary;
		ceres::Solve(options, &problem, &summary);

		if (round == 0) {
			for (size_t f = 0; f < frames.size(); f++) {
				for (size_t o = 0; o < frames[f].obs.size(); o++) {
					keep[f][o] = residual(f, o) < kOutlierPx;
				}
			}
		}
	}

	std::vector<double> errs;
	for (size_t f = 0; f < frames.size(); f++) {
		for (size_t o = 0; o < frames[f].obs.size(); o++) {
			if (frames[f].obs[o].camera < ncam) {
				errs.push_back(residual(f, o));
			}
		}
	}
	SolveResult out;
	out.params = params;
	out.observations = errs.size();
	if (!errs.empty()) {
		std::nth_element(errs.begin(), errs.begin() + errs.size() / 2, errs.end());
		out.median_px = errs[errs.size() / 2];
	}
	for (size_t c = 0; c < ncam; c++) {
		std::vector<double> ce;
		for (size_t f = 0; f < frames.size(); f++) {
			for (size_t o = 0; o < frames[f].obs.size(); o++) {
				if (frames[f].obs[o].camera == c) {
					ce.push_back(residual(f, o));
				}
			}
		}
		out.camera_observations[c] = ce.size();
		if (!ce.empty()) {
			std::nth_element(ce.begin(), ce.begin() + ce.size() / 2, ce.end());
			out.camera_median_px[c] = ce[ce.size() / 2];
		}
	}
	return out;
}

double
turn_diff(const std::array<double, 6> &a, const std::array<double, 6> &b)
{
	return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

double
shift_diff(const std::array<double, 6> &a, const std::array<double, 6> &b)
{
	return std::sqrt((a[3] - b[3]) * (a[3] - b[3]) + (a[4] - b[4]) * (a[4] - b[4]) + (a[5] - b[5]) * (a[5] - b[5]));
}

uint64_t
fnv(uint64_t h, int64_t v)
{
	for (int i = 0; i < 8; i++) {
		h ^= (uint64_t)((v >> (8 * i)) & 0xff);
		h *= 0x100000001b3ull;
	}
	return h;
}

} // namespace

xrt_pose
corrected_cam0_cam(const Correction &c, size_t i, const xrt_pose &factory_cam0_cam)
{
	if (!c.valid || i == 0 || i >= kMaxCameras) {
		return factory_cam0_cam;
	}
	xrt_pose g{};
	math_quat_exp_so3(&c.turn[i], &g.orientation);
	g.position = c.shift[i];
	xrt_pose out;
	math_pose_transform(&g, &factory_cam0_cam, &out);
	return out;
}

HeadRigCalibration::HeadRigCalibration(const std::vector<xrt_pose> &factory_cam0_cam,
                                       const std::vector<CameraIntrinsics> &intr,
                                       const std::string &dir,
                                       int64_t min_span_ns,
                                       enum u_logging_level log_level,
                                       bool recalibrate)
    : factory(factory_cam0_cam), intr(intr), min_span_ns(min_span_ns), log_level(log_level)
{
	// The unit's key: its factory calibration (every unit's differs), rounded so float noise doesn't change it.
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < factory.size(); i++) {
		const xrt_pose &p = factory[i];
		h = fnv(h, std::llround(p.position.x * 1e4));
		h = fnv(h, std::llround(p.position.y * 1e4));
		h = fnv(h, std::llround(p.position.z * 1e4));
		h = fnv(h, std::llround(p.orientation.x * 1e5));
		h = fnv(h, std::llround(p.orientation.y * 1e5));
		h = fnv(h, std::llround(p.orientation.z * 1e5));
		h = fnv(h, std::llround(p.orientation.w * 1e5));
		h = fnv(h, std::llround(intr[i].fx * 100));
		h = fnv(h, std::llround(intr[i].cx * 100));
		h = fnv(h, std::llround(intr[i].cy * 100));
	}
	char name[64];
	snprintf(name, sizeof(name), "/constellation_head_rig_%016" PRIx64 ".txt", h);
	path = dir + name; // a new unit's file; load() switches to the saved file that matches
	const bool found = load(dir);
	if (found && recalibrate) {
		// Recalibrating (the user's choice): the saved correction and data go, the file is rewritten as it fills.
		in_use = Correction{};
		frames.clear();
		settled = false;
		settled_level = Level{};
		new_since_fit = 0;
	}
	collecting.store(!settled);
	have_correction.store(in_use.valid);
	U_LOG_IFL_I(log_level, "Head camera calibration: %s%s", !found ? "no saved calibration for this headset yet: "
	                                                                 "measuring while you play"
	            : recalibrate ? "recalibrating as asked: measuring again while you play"
	            : settled     ? "this headset's saved calibration is in use (settled: nothing measured)"
	            : in_use.valid ? "this headset's saved calibration is in use, still confirming it while you play"
	                           : "measuring while you play (data from earlier sessions kept)",
	            found ? (" (" + path + ")").c_str() : "");
}

HeadRigCalibration::~HeadRigCalibration()
{
	if (worker.joinable()) {
		worker.join();
	}
	if (collecting.load() && new_since_save > 0) {
		save(in_use, frames, settled, settled_level, new_since_fit);
	}
}

Correction
HeadRigCalibration::current() const
{
	std::lock_guard<std::mutex> g(lock);
	return in_use;
}

void
HeadRigCalibration::push(int64_t timestamp_ns,
                         uint8_t camera,
                         uint8_t device,
                         const xrt_pose &Tcv_cam_device,
                         const std::vector<Observation> &obs)
{
	if (camera >= factory.size() || camera >= kMaxCameras || obs.size() < kMinLedsPerCamera) {
		return;
	}
	std::lock_guard<std::mutex> g(lock);

	auto it = pending.end();
	for (auto p = pending.lower_bound({timestamp_ns - kSameExposureNs, 0});
	     p != pending.end() && p->first.first <= timestamp_ns + kSameExposureNs; ++p) {
		if (p->first.second == device) {
			it = p;
			break;
		}
	}
	if (it == pending.end()) {
		Frame f{};
		f.timestamp_ns = timestamp_ns;
		f.session = session;
		f.device = device;
		f.source_camera = camera;
		// The device in camera 0: the rig as in use, then this camera's pose of the device.
		const xrt_pose T0c = corrected_cam0_cam(in_use, camera, factory[camera]);
		math_pose_transform(&T0c, &Tcv_cam_device, &f.T_cam0_device);
		it = pending.emplace(std::make_pair(timestamp_ns, device), std::move(f)).first;
	}
	for (const Observation &o : obs) {
		it->second.obs.push_back(o);
	}
	flushPendingLocked(timestamp_ns);
}

void
HeadRigCalibration::flushPendingLocked(int64_t now_ns)
{
	while (!pending.empty() && now_ns - pending.begin()->first.first > kPendingNs) {
		Frame f = std::move(pending.begin()->second);
		pending.erase(pending.begin());

		std::array<size_t, kMaxCameras> per{};
		for (const Observation &o : f.obs) {
			per[o.camera]++;
		}
		size_t cams = 0;
		for (size_t n : per) {
			cams += n >= kMinLedsPerCamera ? 1 : 0;
		}
		if (cams < 2) {
			continue;
		}
		checkFrameLocked(f);
		if (!collecting.load()) {
			continue;
		}
		auto last = last_kept_ns.find(f.device);
		if (last != last_kept_ns.end() && f.timestamp_ns - last->second < kKeepEveryNs) {
			continue;
		}
		last_kept_ns[f.device] = f.timestamp_ns;
		if (frames.size() < kMaxFrames) {
			frames.push_back(std::move(f));
		} else {
			rng_state ^= rng_state << 13;
			rng_state ^= rng_state >> 7;
			rng_state ^= rng_state << 17;
			frames[rng_state % frames.size()] = std::move(f);
		}
		new_since_fit++;
		new_since_save++;
	}
	maybeStartFitLocked();
	if (collecting.load() && !fitting.load() && new_since_save >= kSaveEveryNew) {
		new_since_save = 0;
		if (worker.joinable()) {
			worker.join();
		}
		fitting.store(true);
		worker = std::thread(&HeadRigCalibration::saveThread, this, frames, in_use, settled, settled_level, new_since_fit);
	}
}

void
HeadRigCalibration::checkFrameLocked(const Frame &f)
{
	if (!settled || !in_use.valid) {
		return;
	}
	check_batch.push_back(f);
	if (check_batch.size() < kCheckBatch) {
		return;
	}
	if (fitting.load()) {
		// The worker is busy (a save): keep the newest frames, score them when it's free.
		if (check_batch.size() >= 2 * kCheckBatch) {
			check_batch.erase(check_batch.begin(), check_batch.begin() + kCheckBatch);
		}
		return;
	}
	std::vector<Frame> level_frames;
	if (settled_level.all <= 0 && !frames.empty()) {
		// No level from the fit (a file from before it was stored): measure it on the saved frames, evenly spread.
		const size_t n = std::min(kLevelFrames, frames.size());
		for (size_t k = 0; k < n; k++) {
			level_frames.push_back(frames[k * frames.size() / n]);
		}
	}
	if (worker.joinable()) {
		worker.join(); // finished: fitting is cleared last, after its locked part
	}
	fitting.store(true);
	worker = std::thread(&HeadRigCalibration::checkThread, this, std::move(check_batch), std::move(level_frames),
	                     in_use);
	check_batch = {};
}

void
HeadRigCalibration::checkThread(std::vector<Frame> batch, std::vector<Frame> level_frames, Correction c)
{
	os_thread_name_self("CT head calib");
#ifdef XRT_OS_WINDOWS
	// Windows has no per-thread nice value; below-normal is the native "background worker" equivalent.
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(XRT_OS_OSX)
	// macOS: POSIX nice is per process, so this would lower the whole runtime, tracking included,
	// below other apps. The calibration threads keep the process priority (WP-07 decision).
#else
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 15);
#endif
	std::vector<Rig> rigs;
	for (const xrt_pose &p : factory) {
		rigs.push_back(rig_of(p));
	}
	const Params params = params_of(c);
	Level level;
	{
		std::lock_guard<std::mutex> g(lock);
		level = settled_level;
	}
	const bool new_level = level.all <= 0 && !level_frames.empty();
	if (new_level) {
		level = level_of(solve(level_frames, rigs, intr, params, false));
	}
	const SolveResult r = solve(batch, rigs, intr, params, false);

	std::vector<Frame> to_save;
	{
		std::lock_guard<std::mutex> g(lock);
		if (new_level) {
			settled_level = level;
			to_save = frames;
			U_LOG_IFL_I(log_level, "Head camera calibration: its level measured on %zu saved frames: %.2f px",
			            level_frames.size(), level.all);
		}
		char cams[256] = "";
		char moved[64] = "";
		int n = 0, m = 0;
		bool warn = false;
		for (size_t i = 0; i < rigs.size() && i < kMaxCameras; i++) {
			const bool scored = r.camera_observations[i] >= kCheckMinObs;
			if (scored) {
				// A camera without enough LEDs in this batch keeps its count.
				check_over[i] = camera_over(r.camera_median_px[i], level.cam[i]) ? check_over[i] + 1 : 0;
			}
			if (n < (int)sizeof(cams)) {
				n += scored ? snprintf(cams + n, sizeof(cams) - n, " cam%zu %.2f (%.2f)", i, r.camera_median_px[i],
				                       level.cam[i])
				            : snprintf(cams + n, sizeof(cams) - n, " cam%zu - (%.2f)", i, level.cam[i]);
			}
			if (check_over[i] >= kCheckOverBatches) {
				warn = true;
				if (m < (int)sizeof(moved)) {
					m += snprintf(moved + m, sizeof(moved) - m, " %zu", i);
				}
			}
		}
		U_LOG_IFL_I(log_level,
		            "Head camera calibration check: %zu frames, the cameras agree to %.2f px (%.2f px when "
		            "calibrated); per camera (when calibrated):%s",
		            batch.size(), r.median_px, level.all, cams);
		if (warn && !check_warned) {
			check_warned = true;
			U_LOG_IFL_W(log_level,
			            "Head camera calibration: camera%s disagree%s with the others again (per camera (when "
			            "calibrated):%s): the headset's cameras may have moved (a knock?); DriverKit's Recalibrate "
			            "cameras measures again",
			            moved, m > 3 ? "" : "s", cams);
		}
	}
	if (new_level) {
		// Store the level, so it's measured once.
		save(c, to_save, true, level, 0);
	}
	fitting.store(false);
}

bool
HeadRigCalibration::wants(int64_t timestamp_ns) const
{
	if (collecting.load(std::memory_order_relaxed)) {
		return true;
	}
	return have_correction.load(std::memory_order_relaxed) && timestamp_ns % kCheckEveryNs < kCheckWindowNs;
}

void
HeadRigCalibration::saveThread(std::vector<Frame> data, Correction c, bool is_settled, Level level, size_t unfitted)
{
	os_thread_name_self("CT head calib");
#ifdef XRT_OS_WINDOWS
	// Windows has no per-thread nice value; below-normal is the native "background worker" equivalent.
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(XRT_OS_OSX)
	// macOS: POSIX nice is per process, so this would lower the whole runtime, tracking included,
	// below other apps. The calibration threads keep the process priority (WP-07 decision).
#else
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 15);
#endif
	save(c, data, is_settled, level, unfitted);
	fitting.store(false);
}

void
HeadRigCalibration::maybeStartFitLocked()
{
	if (!collecting.load() || fitting.load() || new_since_fit < kFitEveryNew || frames.size() < kMinFrames) {
		return;
	}
	// Enough of every camera, and enough time covered (blocks with data), or the halves can't check each other.
	std::array<size_t, kMaxCameras> per_cam{};
	std::set<std::pair<uint16_t, int64_t>> blocks;
	for (const Frame &f : frames) {
		std::array<bool, kMaxCameras> seen{};
		for (const Observation &o : f.obs) {
			seen[o.camera] = true;
		}
		for (size_t c = 0; c < kMaxCameras; c++) {
			per_cam[c] += seen[c] ? 1 : 0;
		}
		blocks.insert({f.session, f.timestamp_ns / kBlockNs});
	}
	for (size_t c = 0; c < factory.size() && c < kMaxCameras; c++) {
		if (per_cam[c] < kMinFramesPerCamera) {
			return;
		}
	}
	if ((int64_t)blocks.size() * kBlockNs < min_span_ns) {
		return;
	}
	new_since_fit = 0;
	new_since_save = 0;
	if (worker.joinable()) {
		worker.join();
	}
	fitting.store(true);
	worker = std::thread(&HeadRigCalibration::fitThread, this, frames, in_use);
}

void
HeadRigCalibration::fitThread(std::vector<Frame> data, Correction start)
{
	os_thread_name_self("CT head calib");
	// Background work: below the tracking, game and compositor threads (raising nice needs no privileges).
#ifdef XRT_OS_WINDOWS
	// Windows has no per-thread nice value; below-normal is the native "background worker" equivalent.
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(XRT_OS_OSX)
	// macOS: POSIX nice is per process, so this would lower the whole runtime, tracking included,
	// below other apps. The calibration threads keep the process priority (WP-07 decision).
#else
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 15);
#endif
	const int64_t start_ns = os_monotonic_get_ns();

	std::vector<Rig> rigs;
	for (const xrt_pose &p : factory) {
		rigs.push_back(rig_of(p));
	}
	std::vector<Frame> half[2];
	for (const Frame &f : data) {
		half[(f.timestamp_ns / kBlockNs + f.session) % 2].push_back(f);
	}
	const Params cur = params_of(start);
	SolveResult fit[2], base[2], cross[2];
	for (int h = 0; h < 2; h++) {
		fit[h] = solve(half[h], rigs, intr, cur, true);
	}
	for (int h = 0; h < 2; h++) {
		base[h] = solve(half[h], rigs, intr, cur, false);
		cross[h] = solve(half[h], rigs, intr, fit[1 - h].params, false);
	}
	bool agree = true;
	double worst_turn = 0, worst_shift = 0, worst_lens = 0;
	for (size_t c = 1; c < rigs.size() && c < kMaxCameras; c++) {
		worst_turn = std::max(worst_turn, turn_diff(fit[0].params.corr[c], fit[1].params.corr[c]));
		worst_shift = std::max(worst_shift, shift_diff(fit[0].params.corr[c], fit[1].params.corr[c]));
	}
	for (size_t c = 0; c < rigs.size() && c < kMaxCameras; c++) {
		worst_lens = std::max(worst_lens, std::fabs(fit[0].params.lens[c] - fit[1].params.lens[c]));
	}
	agree = worst_turn <= kAgreeTurnRad && worst_shift <= kAgreeShiftM && worst_lens <= kAgreeLens;
	const bool better = cross[0].median_px < kMinImprovement * base[0].median_px &&
	                    cross[1].median_px < kMinImprovement * base[1].median_px;

	char line[768];
	int n = snprintf(line, sizeof(line),
	                 "Head camera calibration: %zu frames; held-out halves %.2f -> %.2f px and %.2f -> %.2f px, halves "
	                 "differ by %.2f deg / %.1f mm / %.2f %% lens: ",
	                 data.size(), base[0].median_px, cross[0].median_px, base[1].median_px, cross[1].median_px,
	                 worst_turn * 180.0 / M_PI, worst_shift * 1000.0, worst_lens * 100.0);
	Correction result{};
	bool ok = false;
	if (better && agree) {
		SolveResult all = solve(data, rigs, intr, cur, true);
		result = correction_of(all.params);
		ok = true;
		n += snprintf(line + n, sizeof(line) - n, "accepted (%.2f px):", all.median_px);
		for (size_t c = 0; c < rigs.size() && c < kMaxCameras && n < (int)sizeof(line); c++) {
			n += snprintf(line + n, sizeof(line) - n, " cam%zu turn %.2f %.2f %.2f deg shift %.1f %.1f %.1f mm lens %.4f;",
			              c, result.turn[c].x * 180.0 / M_PI, result.turn[c].y * 180.0 / M_PI,
			              result.turn[c].z * 180.0 / M_PI, result.shift[c].x * 1000.0, result.shift[c].y * 1000.0,
			              result.shift[c].z * 1000.0, result.lens[c]);
		}
	} else {
		snprintf(line + n, sizeof(line) - n, "kept the current one (%s)",
		         !better ? "a half's fit didn't improve the other half" : "the halves disagree");
	}

	U_LOG_IFL_I(log_level, "%s (fit took %.1f s)", line, (double)(os_monotonic_get_ns() - start_ns) / 1e9);
	bool is_settled = false;
	Level level;
	size_t unfitted = 0;
	{
		std::lock_guard<std::mutex> g(lock);
		fits_this_session++;
		if (ok) {
			in_use = result;
			accepted = result;
			have_accepted = true;
			have_correction.store(true);
			// The next fit, on fresh data, confirms it.
			confirming = true;
		} else if (!better && start.valid) {
			// A fit on fresh data finds nothing better than the calibration in use: it's settled, measuring stops.
			settled = true;
			// The level the check compares with: the fresh data's error with this calibration, scored as the
			// check scores its batches.
			settled_level.all = 0.5 * (base[0].median_px + base[1].median_px);
			for (size_t c = 0; c < kMaxCameras; c++) {
				const double a = base[0].camera_median_px[c], b = base[1].camera_median_px[c];
				settled_level.cam[c] = a > 0 && b > 0 ? 0.5 * (a + b) : std::max(a, b);
			}
			collecting.store(false);
			U_LOG_IFL_I(log_level,
			            "Head camera calibration: settled (the cameras agree to %.2f px): nothing more is measured, "
			            "this calibration is used from now on",
			            settled_level.all);
		}
		if (!settled && fits_this_session >= kMaxFitsPerSession) {
			collecting.store(false);
			U_LOG_IFL_I(log_level, "Head camera calibration: %zu fits this session without settling: measuring "
			            "again next session", fits_this_session);
		}
		is_settled = settled;
		level = settled_level;
		unfitted = new_since_fit; // collected while this fit ran
	}
	// Save the collected data either way (the next session adds to it), with the correction now in use.
	save(ok ? result : start, data, is_settled, level, unfitted);
	fitting.store(false);
}

bool
HeadRigCalibration::takeAccepted(Correction &out)
{
	std::lock_guard<std::mutex> g(lock);
	if (!have_accepted) {
		return false;
	}
	have_accepted = false;
	out = accepted;
	return true;
}

bool
HeadRigCalibration::readFile(const std::string &file,
                             std::vector<xrt_pose> &layout,
                             std::vector<CameraIntrinsics> &layout_intr,
                             Correction &c,
                             std::vector<Frame> &out_frames,
                             uint16_t &max_session,
                             bool &out_settled,
                             Level &out_settled_level,
                             size_t &out_unfitted)
{
	FILE *f = fopen(file.c_str(), "r");
	if (f == nullptr) {
		return false;
	}
	char tag[32];
	int version = 0, valid = 0;
	max_session = 0;
	layout.clear();
	layout_intr.clear();
	out_settled = false;
	out_settled_level = Level{};
	bool ok = fscanf(f, "%31s %d", tag, &version) == 2 && std::string(tag) == "head_rig" &&
	          (version >= 1 && version <= 4);
	if (ok && version >= 2) {
		size_t n = 0;
		ok = fscanf(f, " layout %zu", &n) == 1 && n <= kMaxCameras;
		for (size_t i = 0; ok && i < n; i++) {
			size_t idx;
			xrt_pose p{};
			CameraIntrinsics k{};
			ok = fscanf(f, " cam %zu %f %f %f %f %f %f %f %lf %lf %lf %lf", &idx, &p.position.x, &p.position.y,
			            &p.position.z, &p.orientation.x, &p.orientation.y, &p.orientation.z, &p.orientation.w, &k.fx,
			            &k.fy, &k.cx, &k.cy) == 12;
			layout.push_back(p);
			layout_intr.push_back(k);
		}
	}
	out_unfitted = 0;
	if (ok && version >= 3) {
		int st = 0;
		ok = fscanf(f, " state %d %lf %zu", &st, &out_settled_level.all, &out_unfitted) == 3;
		out_settled = st != 0;
		if (ok && version >= 4) {
			Level &l = out_settled_level;
			ok = fscanf(f, " levels %lf %lf %lf %lf", &l.cam[0], &l.cam[1], &l.cam[2], &l.cam[3]) == 4;
		} else {
			// Version 3's level was the earlier check's (one camera's pose against the others), not comparable.
			out_settled_level = Level{};
		}
	}
	ok = ok && fscanf(f, " corr %d", &valid) == 1;
	c = Correction{};
	for (size_t i = 0; ok && i < kMaxCameras; i++) {
		size_t idx;
		ok = fscanf(f, " cam %zu %f %f %f %f %f %f %lf", &idx, &c.turn[i].x, &c.turn[i].y, &c.turn[i].z,
		            &c.shift[i].x, &c.shift[i].y, &c.shift[i].z, &c.lens[i]) == 8;
	}
	c.valid = valid != 0;
	size_t count = 0;
	ok = ok && fscanf(f, " frames %zu", &count) == 1;
	out_frames.clear();
	for (size_t k = 0; ok && k < count && k < kMaxFrames; k++) {
		Frame fr{};
		unsigned ses = 0, dev = 0;
		long long t = 0;
		size_t nobs = 0;
		xrt_pose &p = fr.T_cam0_device;
		if (fscanf(f, " f %u %lld %u %f %f %f %f %f %f %f %zu", &ses, &t, &dev, &p.orientation.x, &p.orientation.y,
		           &p.orientation.z, &p.orientation.w, &p.position.x, &p.position.y, &p.position.z, &nobs) != 11) {
			ok = false;
			break;
		}
		fr.session = (uint16_t)ses;
		fr.timestamp_ns = t;
		fr.device = (uint8_t)dev;
		for (size_t o = 0; o < nobs && o < 64; o++) {
			Observation ob{};
			unsigned cam = 0;
			if (fscanf(f, " %u %f %f %f %f %f", &cam, &ob.u, &ob.v, &ob.led.x, &ob.led.y, &ob.led.z) != 6) {
				ok = false;
				break;
			}
			ob.camera = (uint8_t)cam;
			if (ob.camera < factory.size()) {
				fr.obs.push_back(ob);
			}
		}
		max_session = std::max(max_session, fr.session);
		out_frames.push_back(std::move(fr));
	}
	fclose(f);
	return ok;
}

bool
HeadRigCalibration::load(const std::string &dir)
{
	/*
	 * The headset sends its calibration block again now and then, and the copies differ slightly (2026-12-07: a
	 * new copy at 14:00 changed the cameras' layout enough that a key from the rounded layout changed, and the
	 * session started without the data collected 4 minutes earlier). Two units differ far more: the 11-19 headset
	 * and the current one by 0.85-0.94 deg, up to 3.9 mm and 0.65 % in focal length per camera. So each file keeps
	 * the layout it was made with, and the one within tolerance of ours is this unit's.
	 */
	constexpr double kSameUnitDeg = 0.3, kSameUnitMm = 2.0, kSameUnitFocal = 0.003;
	std::vector<std::string> files;
	if (DIR *d = opendir(dir.c_str())) {
		while (struct dirent *e = readdir(d)) {
			const std::string n = e->d_name;
			if (n.rfind("constellation_head_rig_", 0) == 0 && n.size() > 4 && n.substr(n.size() - 4) == ".txt") {
				files.push_back(dir + "/" + n);
			}
		}
		closedir(d);
	}
	std::string best;
	double best_score = 1e9;
	std::string report;
	for (const std::string &file : files) {
		std::vector<xrt_pose> lay;
		std::vector<CameraIntrinsics> lk;
		Correction c;
		std::vector<Frame> fr;
		uint16_t ms;
		bool st;
		Level lvl;
		size_t unf;
		// Only the header and layout are needed here: frames are read for the chosen file below.
		if (!readFile(file, lay, lk, c, fr, ms, st, lvl, unf) || lay.size() != factory.size()) {
			continue;
		}
		double deg = 0, mm = 0, focal = 0;
		for (size_t i = 0; i < factory.size(); i++) {
			// The turn between them, 2 atan2(|v|, |w|) of a^-1 b (acos of the dot product loses small angles).
			const xrt_quat &a = lay[i].orientation, &b = factory[i].orientation;
			const double w = a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z;
			const double vx = a.w * b.x - a.x * b.w - a.y * b.z + a.z * b.y;
			const double vy = a.w * b.y + a.x * b.z - a.y * b.w - a.z * b.x;
			const double vz = a.w * b.z - a.x * b.y + a.y * b.x - a.z * b.w;
			deg = std::max(deg, 2.0 * std::atan2(std::sqrt(vx * vx + vy * vy + vz * vz), std::fabs(w)) * 180.0 / M_PI);
			mm = std::max(mm, 1000.0 * std::sqrt(std::pow(lay[i].position.x - factory[i].position.x, 2) +
			                                     std::pow(lay[i].position.y - factory[i].position.y, 2) +
			                                     std::pow(lay[i].position.z - factory[i].position.z, 2)));
			focal = std::max(focal, std::fabs(lk[i].fx / intr[i].fx - 1.0));
		}
		if (deg <= kSameUnitDeg && mm <= kSameUnitMm && focal <= kSameUnitFocal) {
			const double score = deg / kSameUnitDeg + mm / kSameUnitMm + focal / kSameUnitFocal;
			if (score < best_score) {
				best_score = score;
				best = file;
				char line[160];
				snprintf(line, sizeof(line), "%.3f deg, %.2f mm, %.3f %% focal", deg, mm, focal * 100.0);
				report = line;
			}
		}
	}

	std::vector<xrt_pose> lay;
	std::vector<CameraIntrinsics> lk;
	Correction c;
	std::vector<Frame> fr;
	uint16_t ms = 0;
	bool st = false;
	Level lvl;
	size_t unf = 0;
	if (best.empty() || !readFile(best, lay, lk, c, fr, ms, st, lvl, unf)) {
		return false;
	}
	path = best;
	U_LOG_IFL_I(log_level, "Head camera calibration: this headset's saved calibration found, its cameras' layout "
	            "then and now differ by at most %s", report.c_str());

	/*
	 * The correction measured where the cameras are; the factory layout it was relative to may have moved a little
	 * since (a new copy of the block): keep the calibrated cameras where they were measured, relative to the layout
	 * now. Camera i at G_i * F_old_i becomes G'_i * F_new_i with G'_i = G_i * F_old_i * F_new_i^-1, and the lens
	 * scale keeps the calibrated focal length (scale * fx).
	 */
	if (c.valid) {
		for (size_t i = 0; i < factory.size() && i < kMaxCameras; i++) {
			if (i > 0) {
				const xrt_pose calibrated = corrected_cam0_cam(c, i, lay[i]);
				xrt_pose inv_new, g;
				math_pose_invert(&factory[i], &inv_new);
				math_pose_transform(&calibrated, &inv_new, &g);
				// q and -q are the same turn: the short way round (w >= 0), or the log gives a turn near 360 deg.
				if (g.orientation.w < 0.0f) {
					g.orientation.x = -g.orientation.x;
					g.orientation.y = -g.orientation.y;
					g.orientation.z = -g.orientation.z;
					g.orientation.w = -g.orientation.w;
				}
				math_quat_ln_so3(&g.orientation, &c.turn[i]);
				c.shift[i] = g.position;
			}
			c.lens[i] = c.lens[i] * lk[i].fx / intr[i].fx;
		}
	}
	in_use = c;
	frames = std::move(fr);
	settled = st && c.valid;
	settled_level = lvl;
	// Data collected since the last fit (in earlier sessions too) counts towards the next one.
	new_since_fit = std::min(unf, frames.size());
	session = (uint16_t)(ms + 1);
	return true;
}

void
HeadRigCalibration::save(const Correction &c,
                         const std::vector<Frame> &data,
                         bool is_settled,
                         const Level &level,
                         size_t unfitted)
{
	const std::string tmp = path + ".tmp";
	FILE *f = fopen(tmp.c_str(), "w");
	if (f == nullptr) {
		U_LOG_IFL_W(log_level, "Head camera calibration: can't write %s", tmp.c_str());
		return;
	}
	// Version 2: the factory layout (camera i in camera 0, OpenCV axes, and its pinhole intrinsics) the correction
	// is relative to, which identifies the unit (HeadRigCalibration::load).
	fprintf(f, "head_rig 4\nlayout %zu\n", factory.size());
	for (size_t i = 0; i < factory.size(); i++) {
		const xrt_pose &p = factory[i];
		fprintf(f, "cam %zu %.7f %.7f %.7f %.8f %.8f %.8f %.8f %.4f %.4f %.4f %.4f\n", i, p.position.x, p.position.y,
		        p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w, intr[i].fx,
		        intr[i].fy, intr[i].cx, intr[i].cy);
	}
	// Version 3: settled (nothing measured any more) and the check's level then. Version 4: that level is the fit's
	// (the fresh data's error with the calibration, device poses solved from all cameras), as the check scores, and
	// per camera after it.
	fprintf(f, "state %d %.4f %zu levels %.4f %.4f %.4f %.4f\n", is_settled ? 1 : 0, level.all, unfitted, level.cam[0],
	        level.cam[1], level.cam[2], level.cam[3]);
	fprintf(f, "corr %d\n", c.valid ? 1 : 0);
	for (size_t i = 0; i < kMaxCameras; i++) {
		fprintf(f, "cam %zu %.8f %.8f %.8f %.6f %.6f %.6f %.6f\n", i, c.turn[i].x, c.turn[i].y, c.turn[i].z,
		        c.shift[i].x, c.shift[i].y, c.shift[i].z, c.lens[i]);
	}
	fprintf(f, "frames %zu\n", data.size());
	for (const Frame &fr : data) {
		const xrt_pose &p = fr.T_cam0_device;
		fprintf(f, "f %u %lld %u %.7f %.7f %.7f %.7f %.5f %.5f %.5f %zu", (unsigned)fr.session,
		        (long long)fr.timestamp_ns, (unsigned)fr.device, p.orientation.x, p.orientation.y, p.orientation.z,
		        p.orientation.w, p.position.x, p.position.y, p.position.z, fr.obs.size());
		for (const Observation &o : fr.obs) {
			fprintf(f, " %u %.3f %.3f %.5f %.5f %.5f", (unsigned)o.camera, o.u, o.v, o.led.x, o.led.y, o.led.z);
		}
		fprintf(f, "\n");
	}
	fclose(f);
	if (XRT_RENAME(tmp.c_str(), path.c_str()) != 0) {
		U_LOG_IFL_W(log_level, "Head camera calibration: can't replace %s", path.c_str());
	}
}

} // namespace xrt::tracking::constellation::optimizer::head_rig
