// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Driver direct mode (DriverKit's Direct mode setting, DIRECT_MODE=1 in its settings file, or
 *         OVRN_DIRECT_MODE=1; off by default; brought over from the old plugin's ovrd_direct_mode.hpp on 2026-11-24):
 *         SteamVR's compositor hands its finished eye images to the driver
 *         instead of driving the display itself. The images SteamVR renders into are shared Vulkan images we allocate
 *         (as ALVR's Linux OvrDirectModeComponent does). With an output (setOutput, Monado's compositor running
 *         inside vrserver) they are imported into it as swapchains and every SteamVR frame is submitted as projection
 *         layers with the head pose SteamVR rendered it with: Monado's compositor re-warps them to the latest pose,
 *         distorts them and shows them on the headset, paced by its own frame timing. Without an output, SteamVR is
 *         paced on a steady clock at the display rate and the frames are only logged.
 *
 * Log (OVRN_DIRECT_MODE_LOG, csv), host times are CLOCK_MONOTONIC ns:
 *   C,host_ns,pid,vk_format,width,height,samples,handle0,handle1,handle2,dmabuf_bytes  (CreateSwapTextureSet)
 *   S,host_ns,layer,predict_s,tx,ty,tz,qx,qy,qz,qw,tex_l,tex_r,depth_l,depth_r,umin,vmin,umax,vmax,err_mm,err_deg
 *     (err: SteamVR's pose mapped back to the device's space vs the device's own pose at the predicted time)
 *   P,host_ns,sync_handle,layers,frame_id,display_ns,submitted,target_err_ns,gpu_wait_us,gpu_sync   (Present)
 *     gpu_sync: 0 not used, 1 SteamVR's writes finished (waited gpu_wait_us), 2 timed out, 3 no semaphore found,
 *     4 import/wait error; target_err_ns: SteamVR's prediction target - Monado's display time (measurement only)
 *   Q,host_ns,frames_to_throttle,extra_frames_to_predict,woke_ns                       (PostPresent, after pacing)
 *   X,host_ns,handle  /  Y,host_ns,pid                                                 (destroy set / all of a pid)
 *   R,host_ns,frame_id,display_ns,render px,py,pz,qx,qy,qz,qw,pred px,py,pz,qx,qy,qz,qw
 *     (layer 0 at submit, device space: the pose the game rendered with, and the device's own prediction for the
 *     frame's display time made now; analysis/shown_pose_error.py compares both with T)
 *   U,host_ns,target_ns,px,py,pz,qx,qy,qz,qw   (every head pose handed to SteamVR; target_ns 0: not a frame pose)
 *   T,host_ns,px,py,pz,qx,qy,qz,qw   (the device's pose at host_ns: where the head was; every 2 ms from a sampler
 *     thread, plus at Present and PostPresent)
 */

#pragma once

#include "openvr_driver.h"
#include "ovrn_log.hpp"
#include "os/os_time.h"

#include "xrt/xrt_compositor.h"
#include "xrt/xrt_device.h"
#include "math/m_api.h"
#ifndef _WIN32
#include "ovrn_steamvr_sync.hpp"
#include "ovrn_vk_wait.hpp"
#include "ovrn_frame_recorder.hpp"
#endif
#include "ovrn_direct_room.hpp"
#ifndef _WIN32
#include "ovrn_xr_link.h"
#endif

#include <pthread.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <mutex>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

/*!
 * One head pose per frame (direct mode): the pose for a display time is computed once, by whichever thread asks first
 * (frame start or the 1 ms pose thread), and the same pose is returned for that display time afterwards, so the game's
 * pose and SteamVR's layer label (mHmdPose) are the same pose.
 */
class OvrnFramePose
{
public:
	/*!
	 * The pose for @p display_ns; @p out_target gets the display time of the pose returned. A request for an older
	 * display time than the cached one (a thread that read the target just before the clock thread moved it on) gets
	 * the newer frame's pose, never a recomputed old one (audit 3: that sent SteamVR a stale pose after the new one).
	 */
	template <typename Compute>
	vr::DriverPose_t
	get(int64_t display_ns, Compute compute, int64_t *out_target = NULL)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (display_ns > m_target) {
			m_pose = compute();
			m_target = display_ns;
		}
		if (out_target != NULL) {
			*out_target = m_target;
		}
		return m_pose;
	}

private:
	std::mutex m_mutex;
	int64_t m_target = 0;
	vr::DriverPose_t m_pose = {};
};

#ifdef _WIN32
#include "ovrn_direct_mode_windows.hpp"
#else

/*!
 * SteamVR's pipeline after a declared vsync: how long after the display time a vsync stands for (declared vsync +
 * vsync lead) the image drawn with that vsync's frame pose is shown. The pose for a new frame is predicted for that
 * display time + this, so it's the time the image will really be shown at.
 *
 * Learned per window of first images (an image with a pose no earlier image had): an application that draws several
 * images with one pose (WWHD interpolating 90 fps from 30 Hz logic: 3 images per pose at 90 Hz, 2 at 120 Hz) has the
 * repeats shown a refresh later each, which isn't SteamVR's delay. The samples are grouped by whole refreshes and the
 * largest group's median is taken: the frames a refresh off (a missed hand-over, the application's own timing) don't
 * pull it (the median of 9 with half steps swung between 16 and 57 ms in WWHD at 90 Hz, 2026-12-03, where the first
 * images were shown 45.4 ms after their vsync in 69%, lead + 3 refreshes; SteamVR's own frames 12.0 ms in 92%).
 * The samples don't depend on the delay in use (shown - vsync display time), so a step doesn't invalidate them.
 */
class OvrnDelayLearner
{
public:
	static constexpr int kWindow = 24;
	//! SteamVR's own images are learned from only this long after the last application image.
	static constexpr int64_t kOwnAfterNs = 1000000000LL;
	//! Changes smaller than this are noise (the window's median moves by microseconds).
	static constexpr int64_t kDeadbandNs = 200000;

	/*!
	 * A first image's sample (@p app: an application's image, else SteamVR's own) at @p now_ns; true when the pipeline
	 * changed (pipelineNs()). One source at a time: during a game, SteamVR's own images come in between (340 in 32 s
	 * of WWHD) with a pipeline 3 refreshes shorter, and a window holding both swung the delay by whole refreshes.
	 */
	bool
	add(int64_t sample_ns, int64_t period_ns, bool app, int64_t now_ns)
	{
		if (period_ns <= 0) {
			return false;
		}
		if (app) {
			m_lastAppNs = now_ns;
		} else if (m_lastAppNs != 0 && now_ns - m_lastAppNs < kOwnAfterNs) {
			return false; // an application draws: its images set the delay
		}
		if (app != m_app) {
			m_app = app; // a new source: a new window
			m_samples.clear();
		}
		m_samples.push_back(sample_ns);
		if ((int)m_samples.size() < kWindow) {
			return false;
		}
		std::map<long long, std::vector<int64_t>> groups;
		for (int64_t v : m_samples) {
			groups[std::llround((double)v / (double)period_ns)].push_back(v);
		}
		long long best_k = 0;
		const std::vector<int64_t> *best = nullptr;
		for (const auto &g : groups) {
			if (best == nullptr || g.second.size() > best->size()) {
				best = &g.second; // ties: the earlier group (std::map order)
				best_k = g.first;
			}
		}
		std::vector<int64_t> v = *best;
		std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
		const int64_t value = v[v.size() / 2];
		m_share = (double)best->size() / (double)m_samples.size();
		m_windows++;
		m_samples.clear();
		// A move by half a refresh or more only when two windows in a row agree on it.
		if (m_have && std::llabs(value - m_pipelineNs) >= period_ns / 2) {
			if (!m_pending || m_pendingK != best_k) {
				m_pending = true;
				m_pendingK = best_k;
				return false;
			}
		}
		m_pending = false;
		if (m_have && std::llabs(value - m_pipelineNs) < kDeadbandNs) {
			return false;
		}
		m_have = true;
		m_pipelineNs = value;
		return true;
	}

	int64_t
	pipelineNs() const
	{
		return m_pipelineNs;
	}
	//! The largest group's share of the last window.
	double
	share() const
	{
		return m_share;
	}
	int
	windows() const
	{
		return m_windows;
	}

private:
	std::vector<int64_t> m_samples;
	int64_t m_pipelineNs = 0;
	int64_t m_lastAppNs = 0;
	double m_share = 0.0;
	int m_windows = 0;
	long long m_pendingK = 0;
	bool m_have = false, m_pending = false, m_app = false;
};

/*!
 * The vsync lead from the two deadlines SteamVR's frame really has (the hand-over takes it at Monado's wake-up,
 * without waiting, OvrnDirectMode::handoff_wait):
 *  - its Present must come before the hand-over wakes: lead >= wake-up before display + compose time (Present -
 *    declared vsync, 99th percentile, frames SteamVR started a refresh later left out);
 *  - its GPU writes and our copy must be done when Monado's compositor starts, kCompositorAheadNs before display
 *    (Monado's fake pacing for this display: present 4 ms before display + its compositing, at least 3 ms): lead >=
 *    7 ms + GPU ready after the vsync (99th) + copy (99th).
 * The lead used is wake-up + one refresh - 1 ms (as early as possible: a frame there before the previous refresh's
 * wake-up would be taken a refresh early), at least 12 ms (the value confirmed at 90 Hz); up by 1 ms, down by 0.25 ms a
 * second at most. The needs above are logged beside it. Recorded 2026-12-03 (WWHD, 120 Hz): the
 * fixed 12 ms left frames late by a median 1.1 ms; waiting for them inside Monado's frame made Monado skip 3.8
 * displays a second (it counts the wait as the client's work and wakes it ever earlier).
 */
class OvrnLeadLearner
{
public:
	static constexpr int kMax = 512;
	static constexpr int kMin = 100;
	static constexpr int64_t kFloorNs = 12000000;
	static constexpr int64_t kSpareNs = 500000;
	//! Kept before the next refresh's wake-up (its spread: p90 0.1-1 ms after the median).
	static constexpr int64_t kHeadroomNs = 1000000;
	static constexpr int64_t kStepUpNs = 1000000;
	static constexpr int64_t kStepDownNs = 250000;
	static constexpr int64_t kCompositorAheadNs = 7000000;

	//! Present - declared vsync.
	void
	addCompose(int64_t ns, int64_t period_ns)
	{
		if (ns >= 0 && ns < period_ns) {
			push(m_compose, m_posC, ns);
		}
	}
	//! SteamVR's GPU writes done - declared vsync.
	void
	addReady(int64_t ns, int64_t period_ns)
	{
		if (ns >= 0 && ns < 2 * period_ns) {
			push(m_ready, m_posR, ns);
		}
	}
	//! Our copy into Monado's swapchain (GPU time).
	void
	addCopy(int64_t ns)
	{
		if (ns >= 0) {
			push(m_copy, m_posK, ns);
		}
	}
	//! Monado's display time - when it woke the hand-over.
	void
	addWake(int64_t ns)
	{
		if (ns > 0) {
			push(m_wake, m_posW, ns);
		}
	}

	//! The next lead from @p lead (call about once a second); @p lead itself until there are enough samples.
	int64_t
	update(int64_t lead, int64_t period_ns)
	{
		if ((int)m_compose.size() < kMin || (int)m_wake.size() < kMin / 4) {
			return lead;
		}
		m_wakeNs = pct(m_wake, 0.5);
		m_composeNs = pct(m_compose, 0.99);
		m_readyNs = (int)m_ready.size() >= kMin ? pct(m_ready, 0.99) : m_composeNs;
		m_copyNs = (int)m_copy.size() >= kMin / 4 ? pct(m_copy, 0.99) : 0;
		// As early as possible: just before the next refresh's wake-up. Earlier frames cost only a longer pose
		// prediction (Monado re-warps the rotation); in a model of Monado's pacing fitted to the WWHD logs (90 and
		// 120 Hz) the hitches fell to SteamVR's own gaps there, and rose steeply past it. The two needs are kept for
		// the log: below them some frames are late whatever is done.
		m_needNs = std::max(m_wakeNs + m_composeNs, kCompositorAheadNs + m_readyNs + m_copyNs) + kSpareNs;
		m_wantNs = std::max(kFloorNs, m_wakeNs + period_ns - kHeadroomNs);
		return lead + std::max(-kStepDownNs, std::min(kStepUpNs, m_wantNs - lead));
	}

	int64_t wantNs() const { return m_wantNs; }
	int64_t needNs() const { return m_needNs; }
	int64_t wakeNs() const { return m_wakeNs; }
	int64_t composeNs() const { return m_composeNs; }
	int64_t readyNs() const { return m_readyNs; }
	int64_t copyNs() const { return m_copyNs; }

private:
	static void
	push(std::vector<int64_t> &v, int &pos, int64_t x)
	{
		if ((int)v.size() < kMax) {
			v.push_back(x);
		} else {
			v[pos] = x;
		}
		pos = (pos + 1) % kMax;
	}
	static int64_t
	pct(std::vector<int64_t> v, double p)
	{
		const size_t k = std::min(v.size() - 1, (size_t)(p * (double)v.size()));
		std::nth_element(v.begin(), v.begin() + k, v.end());
		return v[k];
	}
	std::vector<int64_t> m_compose, m_ready, m_copy, m_wake;
	int m_posC = 0, m_posR = 0, m_posK = 0, m_posW = 0;
	int64_t m_wantNs = 0, m_needNs = 0, m_wakeNs = 0, m_composeNs = 0, m_readyNs = 0, m_copyNs = 0;
};

class OvrnDirectMode : public vr::IVRDriverDirectModeComponent
{
public:
	//! Where the frames go: Monado's compositor (xcn NULL: log only).
	struct Output
	{
		struct xrt_compositor_native *xcn = NULL;
		struct xrt_device *head = NULL;
		struct xrt_fov fov[2] = {};
		struct xrt_pose eye_in_head[2] = {XRT_POSE_IDENTITY, XRT_POSE_IDENTITY};
	};

	//! Maps a pose SteamVR reports (its world) back to the head device's own tracking space.
	std::function<struct xrt_pose(const struct xrt_pose &)> world_to_device;
	/*!
	 * Called in PostPresent once Monado's next frame is known, before the vsync event, with its display time: the
	 * driver submits the headset pose for it there, so SteamVR has it when it wakes the game (Valve's direct-mode
	 * sequence: "block until running start, sample and submit your tracked device poses, then call VsyncEvent").
	 */
	std::function<void(int64_t display_ns)> on_frame_start;
	//! The head device, for the pose check in the log (also without an output).
	struct xrt_device *check_head = NULL;

	/*!
	 * Wait for SteamVR's writes into the submitted images before handing them to Monado's compositor (default on,
	 * OVRN_DIRECT_MODE_GPU_SYNC): on NVIDIA nothing else orders Monado's reads after SteamVR's / the app's GPU
	 * writes, so a frame could be shown partly drawn, mixed with the image's previous content (ALVR PR #3425). The
	 * signal is SteamVR's per-texture timeline semaphore (ovrn_steamvr_sync.hpp).
	 */
	bool gpu_sync = true;

	/*!
	 * Diagnostics (OVRN_DIRECT_MODE_CAPTURE=<s>): once, <s> seconds after the first frame with two or more layers,
	 * the finished images of that frame's layers (left eye) are written next to the log as
	 * <log>-layer<N>.rgba ("w h vkformat" line, then raw RGBA bytes; analysis/layer_capture.py turns them into PNGs).
	 * 0: off.
	 */
	double capture_after_s = 0.0;

	//! The cameras in the game's place. Its source is set before start().
	ovrn::DirectRoom room;

	//! Before start(): the compositor to show the frames with.
	void
	setOutput(const Output &out)
	{
		m_out = out;
	}

	bool
	hasOutput() const
	{
		return m_out.xcn != NULL;
	}

	//! A U row: the head pose handed to SteamVR (TrackedDevicePoseUpdated) for display time @p target_ns.
	void
	logSubmittedPose(int64_t target_ns, const vr::DriverPose_t &pose)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (target_ns != 0 && target_ns != m_hist[(m_histPos + kHist - 1) % kHist].target) {
			// A new frame pose: remember it, to recognise it in SteamVR's labels (SubmitLayer).
			Hist &h = m_hist[m_histPos];
			h.target = target_ns;
			h.anchor = target_ns == m_targetNs.load() ? m_targetAnchorNs.load() : 0;
			for (int i = 0; i < 3; i++) {
				h.p[i] = pose.vecPosition[i];
			}
			h.q[0] = pose.qRotation.x;
			h.q[1] = pose.qRotation.y;
			h.q[2] = pose.qRotation.z;
			h.q[3] = pose.qRotation.w;
			m_histPos = (m_histPos + 1) % kHist;
			if (m_rec.on()) {
				OvrnFrameRecorder::Rec r = {};
				r.kind = 'U';
				r.t0 = os_monotonic_get_ns();
				r.t1 = target_ns;
				for (int i = 0; i < 3; i++) {
					r.f[i] = (float)h.p[i];
				}
				for (int i = 0; i < 4; i++) {
					r.f[3 + i] = (float)h.q[i];
				}
				m_rec.push(r);
			}
		}
		if (m_log != NULL) {
			const vr::HmdQuaternion_t &q = pose.qRotation;
			fprintf(m_log, "U,%lld,%lld,%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f\n",
			        (long long)os_monotonic_get_ns(), (long long)target_ns, pose.vecPosition[0],
			        pose.vecPosition[1], pose.vecPosition[2], q.x, q.y, q.z, q.w);
		}
	}

	/*!
	 * The display time the frame a game starts now will really be shown at (0 until the first frame): Monado's
	 * display time of the current frame plus the measured delay of SteamVR's pipeline (m_delayNs, learned from every
	 * game frame: when Monado showed it minus the time its pose was for). 2026-11-18 12:01: game frames were shown
	 * 22.5 ms after the display time of the frame they started in.
	 */
	//! SteamVR's measured pipeline delay added to the pose target (for tests and logs).
	int64_t
	pipelineDelayNs() const
	{
		return m_delayNs.load();
	}

	int64_t
	displayTarget() const
	{
		return m_targetNs.load(); // fixed for the frame (set at its start), so one pose per frame
	}

	//! The eye-to-head poses changed (IPD dial).
	void
	setEyes(const struct xrt_pose eye_in_head[2])
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_out.eye_in_head[0] = eye_in_head[0];
		m_out.eye_in_head[1] = eye_in_head[1];
	}

	~OvrnDirectMode()
	{
		stop();
	}

	//! Start the vsync clock; @p log_path may be NULL or empty (summaries only).
	void
	start(float display_hz, const char *log_path)
	{
		m_periodNs = (int64_t)llround(1e9 / (display_hz > 1.0f ? display_hz : 90.0f));
		if (log_path != NULL && log_path[0] != '\0') {
			m_log = fopen(log_path, "w");
			m_logPath = log_path;
			if (m_logPath.size() > 4 && m_logPath.compare(m_logPath.size() - 4, 4, ".csv") == 0) {
				m_logPath.resize(m_logPath.size() - 4);
			}
			if (m_log != NULL) {
				fprintf(m_log, "# direct mode, display period %lld ns\n", (long long)m_periodNs);
				ovrn::log("Direct mode: logging frames to %s\n", log_path);
			} else {
				ovrn::log("Direct mode: can't write %s\n", log_path);
			}
		}
		m_gridNs = os_monotonic_get_ns();
		m_summaryNs = m_gridNs;
		m_leadNs = vsync_lead_ns;
		if (m_out.xcn != NULL && gpu_sync) {
			std::string why;
			if (m_vk.init(0, &why)) {
				ovrn::log("Direct mode: waiting for SteamVR's writes on %s (timeline semaphores)\n",
				         m_vk.gpuName().c_str());
			} else {
				ovrn::log("Direct mode: can't wait for SteamVR's writes (%s), frames unsynchronized\n", why.c_str());
			}
		}
		const char *frame_log = getenv("OVRN_FRAME_LOG");
		if (frame_log != NULL && frame_log[0] != '\0') {
			ovrn::log(m_rec.start(frame_log) ? "Direct mode: frame timing to %s (memory only on live threads)\n"
			                                : "Direct mode: can't write %s\n",
			         frame_log);
		}
		m_running = true;
		m_vsyncThread = std::thread(&OvrnDirectMode::vsyncLoop, this);
		if (m_out.xcn != NULL) {
			m_frameThread = std::thread(&OvrnDirectMode::frameLoop, this);
		}
		if (m_log != NULL && check_head != NULL) {
			// The reference for "where the head was" at any display time: the device's own pose every 2 ms.
			m_truthThread = std::thread([this]() {
				pthread_setname_np(pthread_self(), "OVRN truth");
				while (m_running) {
					os_nanosleep(2000000);
					logTruth();
				}
			});
		}
		if (m_out.xcn == NULL) {
			ovrn::log("Direct mode: on, frames logged only, vsync every %.3f ms\n", m_periodNs / 1e6);
		} else {
			ovrn::log("Direct mode: on, frames shown by Monado's compositor\n");
		}
	}

	void
	stop()
	{
		if (m_running.exchange(false) && m_vsyncThread.joinable()) {
			m_vsyncThread.join();
		}
		m_frameCv.notify_all();
		if (m_frameThread.joinable()) {
			m_frameThread.join();
		}
		m_rec.stop();
		if (m_truthThread.joinable()) {
			m_truthThread.join();
		}
		{
			std::lock_guard<std::mutex> comp_lock(m_compMutex);
			forgetShownLocked();
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		for (auto &set : m_sets) {
			for (int i = 0; i < 3; i++) {
				if (set.second.fds[i] >= 0) {
					close(set.second.fds[i]);
				}
			}
			xrt_swapchain_reference(&set.second.xsc, NULL);
		}
		m_sets.clear();
		m_handleToSet.clear();
		m_vk.destroy();
		m_sync.forgetAll();
		if (m_log != NULL) {
			fclose(m_log);
			m_log = NULL;
		}
	}

	// IVRDriverDirectModeComponent

	void
	CreateSwapTextureSet(uint32_t unPid, const SwapTextureSetDesc_t *desc, SwapTextureSet_t *out) override
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		*out = {};
		Set set = {};
		set.pid = unPid;
		set.compositor = isCompositorPid(unPid);
		set.uid = ++m_setUid;
		set.desc = *desc;
		// As ALVR: sampled + transfer source + input attachment, mutable format (sRGB views); no compute access,
		// sRGB formats can't be storage images.
		const uint32_t usage = 0x1 /* TRANSFER_SRC */ | 0x4 /* SAMPLED */ | 0x80 /* INPUT_ATTACHMENT */;
		const uint32_t create = 0x8 /* MUTABLE_FORMAT */;
		off_t dmabuf_bytes = -1;
		bool ok = true;
		for (int i = 0; i < 3 && ok; i++) {
			vr::SharedTextureHandle_t h = 0;
			ok = vr::VRIPCResourceManager()->NewSharedVulkanImage(desc->nFormat, desc->nWidth, desc->nHeight,
			                                                      true, false, false, 1, 1, create, usage, &h);
			if (!ok) {
				ovrn::log("Direct mode: NewSharedVulkanImage failed (format %u %ux%u)\n", desc->nFormat,
				         desc->nWidth, desc->nHeight);
				break;
			}
			set.handles[i] = h;
			uint64_t ipc = 0;
			int fd = -1;
			if (!vr::VRIPCResourceManager()->RefResource(h, &ipc) ||
			    !vr::VRIPCResourceManager()->ReceiveSharedFd(ipc, &fd)) {
				ovrn::log("Direct mode: no fd for shared image %d\n", i);
				ok = false;
				break;
			}
			set.fds[i] = fd;
			if (i == 0) {
				dmabuf_bytes = lseek(fd, 0, SEEK_END);
				lseek(fd, 0, SEEK_SET);
			}
		}
		if (!ok) {
			for (int i = 0; i < 3; i++) {
				if (set.handles[i] != 0) {
					vr::VRIPCResourceManager()->UnrefResource(set.handles[i]);
				}
				if (set.fds[i] >= 0) {
					close(set.fds[i]);
				}
			}
		} else {
			for (int i = 0; i < 3; i++) {
				out->rSharedTextureHandles[i] = set.handles[i];
				m_handleToSet[set.handles[i]] = set.handles[0];
			}
			importLocked(set);
			m_sets[set.handles[0]] = set;
		}
		ovrn::log("Direct mode: CreateSwapTextureSet pid %u format %u %ux%u x%u samples: %s, dma-buf %lld bytes\n",
		         unPid, desc->nFormat, desc->nWidth, desc->nHeight, desc->nSampleCount, ok ? "ok" : "FAILED",
		         (long long)dmabuf_bytes);
		if (m_log != NULL) {
			fprintf(m_log, "C,%lld,%u,%u,%u,%u,%u,%llu,%llu,%llu,%lld\n", (long long)os_monotonic_get_ns(),
			        unPid, desc->nFormat, desc->nWidth, desc->nHeight, desc->nSampleCount,
			        (unsigned long long)set.handles[0], (unsigned long long)set.handles[1],
			        (unsigned long long)set.handles[2], ok ? (long long)dmabuf_bytes : -1LL);
		}
	}

	void
	DestroySwapTextureSet(vr::SharedTextureHandle_t handle) override
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_handleToSet.find(handle);
		if (it != m_handleToSet.end()) {
			destroySetLocked(it->second);
		}
		if (m_log != NULL) {
			fprintf(m_log, "X,%lld,%llu\n", (long long)os_monotonic_get_ns(), (unsigned long long)handle);
		}
	}

	void
	DestroyAllSwapTextureSets(uint32_t unPid) override
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		std::vector<vr::SharedTextureHandle_t> ids;
		for (auto &set : m_sets) {
			if (set.second.pid == unPid) {
				ids.push_back(set.first);
			}
		}
		for (auto id : ids) {
			destroySetLocked(id);
		}
		if (m_log != NULL) {
			fprintf(m_log, "Y,%lld,%u\n", (long long)os_monotonic_get_ns(), unPid);
		}
	}

	void
	GetNextSwapTextureSetIndex(vr::SharedTextureHandle_t handles[2], uint32_t (*indices)[2]) override
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (int eye = 0; eye < 2; eye++) {
			auto it = m_handleToSet.find(handles[eye]);
			if (it == m_handleToSet.end()) {
				continue;
			}
			Set &set = m_sets[it->second];
			set.next = (set.next + 1) % 3;
			if (indices != NULL) {
				(*indices)[eye] = set.next;
			}
			if (eye == 0 && m_rec.on()) {
				OvrnFrameRecorder::Rec r = {};
				r.kind = 'G';
				r.t0 = os_monotonic_get_ns();
				r.h0 = set.uid;
				r.j = (int32_t)set.next;
				m_rec.push(r);
			}
		}
	}

	void
	SubmitLayer(const SubmitLayerPerEye_t (&perEye)[2]) override
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		const int64_t now = os_monotonic_get_ns();
		const vr::HmdMatrix34_t &m = perEye[0].mHmdPose;
		float q[4];
		matrix_to_quat(m, q);
		struct xrt_pose world = {{q[0], q[1], q[2], q[3]}, {m.m[0][3], m.m[1][3], m.m[2][3]}};
		/*
		 * SteamVR labels an application's image with exactly the pose the application drew it with (2026-12-01, VR-
		 * WakerHD at 90 fps: 1718 of 1718 turning frames, 0.000 deg against the view poses the game submitted in
		 * xrEndFrame; sync_check.py). The label is kept: Monado re-warps from it. It's found among our frame poses
		 * only for its display time, which the pipeline delay is steered by. Until then the image was given the frame
		 * pose before its label (from 2026-11-18): that came from pairing each SubmitLayer with the game's previous
		 * frame (SteamVR's xrEndFrame returns only after it composed the frame), and it re-warped every game frame from
		 * one refresh too old a pose: the head-turn shake.
		 */
		const struct xrt_pose label_device = world_to_device ? world_to_device(world) : world; // SteamVR's own
		int64_t pose_target = 0, label_target = 0, pose_anchor = 0;
		bool app_image = false;
		uint64_t set_uid = 0;
		int32_t image = -1;
		{
			auto it = m_handleToSet.find(perEye[0].hTexture);
			app_image = it != m_handleToSet.end() && !m_sets[it->second].compositor;
			if (it != m_handleToSet.end()) {
				const Set &set = m_sets[it->second];
				set_uid = set.uid;
				for (int i = 0; i < 3; i++) {
					image = set.handles[i] == perEye[0].hTexture ? i : image;
				}
			}
		}
		const int k = findHistLocked(world);
		if (k >= 0) {
			label_target = m_hist[k].target;
			// SteamVR's own images (dashboard, home) too: their pose delay is learned from them when no application
			// draws (until 2026-12-03 only applications' images: with SteamVR alone the delay stayed at its first guess,
			// one refresh too long, 89-94% of frames shown a refresh before their pose time).
			pose_target = label_target;
			pose_anchor = m_hist[k].anchor;
			if (app_image) {
				m_labelFound++;
			} else {
				m_labelOwn++;
			}
		} else if (app_image) {
			m_labelUnknown++;
		}
		if (m_rec.on()) {
			OvrnFrameRecorder::Rec r = {};
			r.kind = 'L';
			r.t0 = now;
			r.i = m_layers;
			r.t1 = label_target;
			r.t2 = pose_target;
			r.flags = app_image ? 1 : 0;
			r.h0 = set_uid;
			r.j = image;
			r.t3 = (int64_t)(perEye[0].flHmdPosePredictionTimeInSecondsFromNow * 1e9);
			m_rec.push(r);
		}
		struct xrt_pose device = world_to_device ? world_to_device(world) : world;
		if (m_layers < kMaxLayers) {
			Layer &L = m_layerBuf[m_layers];
			L.head = device;
			L.poseTarget = pose_target;
			L.poseAnchor = pose_anchor;
			L.app = app_image;
			for (int e = 0; e < 2; e++) {
				L.tex[e] = perEye[e].hTexture;
				L.bounds[e] = perEye[e].bounds;
			}
		}
		// Check the space mapping: the device's own pose at the time SteamVR predicted to.
		float err_mm = NAN, err_deg = NAN;
		if (check_head != NULL && m_layers == 0) {
			struct xrt_space_relation rel = {};
			const int64_t at = now + (int64_t)(perEye[0].flHmdPosePredictionTimeInSecondsFromNow * 1e9);
			if (xrt_device_get_tracked_pose(check_head, XRT_INPUT_GENERIC_HEAD_POSE, at, &rel) == XRT_SUCCESS) {
				const struct xrt_pose &lp = label_device;
				struct xrt_vec3 d = {lp.position.x - rel.pose.position.x, lp.position.y - rel.pose.position.y,
				                     lp.position.z - rel.pose.position.z};
				err_mm = 1000.0f * sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
				float dot = fabsf(lp.orientation.x * rel.pose.orientation.x + lp.orientation.y * rel.pose.orientation.y +
				                  lp.orientation.z * rel.pose.orientation.z + lp.orientation.w * rel.pose.orientation.w);
				err_deg = 2.0f * acosf(fminf(1.0f, dot)) * 57.29578f;
			}
		}
		if (m_log != NULL) {
			const vr::VRTextureBounds_t &b = perEye[0].bounds;
			fprintf(m_log,
			        "S,%lld,%d,%.6f,%.5f,%.5f,%.5f,%.6f,%.6f,%.6f,%.6f,%llu,%llu,%llu,%llu,%.4f,%.4f,%.4f,%.4f,%.2f,%.3f\n",
			        (long long)now, m_layers, perEye[0].flHmdPosePredictionTimeInSecondsFromNow, m.m[0][3],
			        m.m[1][3], m.m[2][3], q[0], q[1], q[2], q[3], (unsigned long long)perEye[0].hTexture,
			        (unsigned long long)perEye[1].hTexture, (unsigned long long)perEye[0].hDepthTexture,
			        (unsigned long long)perEye[1].hDepthTexture, b.uMin, b.vMin, b.uMax, b.vMax, err_mm, err_deg);
		}
		if (m_layers == 0 && !std::isnan(err_mm)) {
			m_errMm.push_back(err_mm);
			m_errDeg.push_back(err_deg);
		}
		if (m_layers == 0) {
			m_predictS.push_back(perEye[0].flHmdPosePredictionTimeInSecondsFromNow);
			m_lastSubmitNs = now;
			m_lastPredictS = perEye[0].flHmdPosePredictionTimeInSecondsFromNow;
		}
		m_layers++;
	}

	/*!
	 * Hands the frame to the frame thread (frameLoop) and returns at once: SteamVR's submit thread is never held
	 * (ALVR PR #3425: holding it made vrcompositor's WaitForAcquire time out and render into the texture still being
	 * read). Only the values the frame's GPU writes will signal are read here, as they must be read at Present.
	 */
	void
	Present(vr::SharedTextureHandle_t syncTexture) override
	{
		logTruth();
		const int64_t t_in = os_monotonic_get_ns();
		if (m_out.xcn != NULL && gpu_sync && m_vk.ready()) {
			maybeCapture(); // opt-in (capture_after_s), blocks once
		}
		Pending p = {};
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			p.n = std::min(m_layers, kMaxLayers);
			for (int l = 0; l < p.n; l++) {
				p.layers[l] = m_layerBuf[l];
			}
		}
		if (m_out.xcn != NULL && gpu_sync && m_vk.ready()) {
			for (int l = 0; l < p.n; l++) {
				for (int e = 0; e < 2; e++) {
					const vr::SharedTextureHandle_t t = p.layers[l].tex[e];
					bool seen = false;
					for (int k = 0; k < p.nWaits; k++) {
						seen = seen || p.waits[k].texture == t;
					}
					if (t == 0 || seen || p.nWaits >= kMaxWaits) {
						continue;
					}
					Wait w = {};
					w.texture = t;
					w.sem = m_sync.semaphoreOf(t);
					if (w.sem == 0 || !m_sync.value(w.sem, &w.value)) {
						p.missing = true;
						continue;
					}
					p.waits[p.nWaits++] = w;
				}
			}
			p.sync = true;
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		const int64_t now = os_monotonic_get_ns();
		p.valid = true;
		p.presentNs = now;
		p.vsyncNs = m_lastVsyncNs.load();
		p.syncTexture = syncTexture;
		p.layerCount = m_layers;
		p.lastSubmitNs = m_lastSubmitNs;
		p.predictS = m_lastPredictS;
		if (m_out.xcn != NULL) {
			noteArrivalLocked(now);
			if (m_pending.valid) {
				// The frame thread didn't take the previous frame yet: this newer one replaces it.
				m_replaced++;
				logPresentLocked(m_pending, -1, 0, false, 0, 0);
				OvrnFrameRecorder::Rec r = {};
				r.kind = 'R';
				r.t0 = m_pending.presentNs;
				m_rec.push(r);
			}
			m_pending = p;
			m_frameCv.notify_one();
		} else {
			logPresentLocked(p, m_frameId, m_displayNs, false, 0, 0);
		}
		if (m_lastPresentNs != 0) {
			m_presentGapsMs.push_back((now - m_lastPresentNs) / 1e6);
		}
		m_lastPresentNs = now;
		m_lastPresentAt = now;
		m_frames++;
		m_layerSum += m_layers;
		m_layers = 0;
		const int64_t call_ns = os_monotonic_get_ns() - t_in;
		m_presentCallUs.push_back(call_ns / 1e3);
		if (m_rec.on()) {
			OvrnFrameRecorder::Rec r = {};
			r.kind = 'P';
			r.t0 = now;
			r.layers = (uint8_t)std::min(p.layerCount, 255);
			r.i = (int32_t)std::min<int64_t>(call_ns, INT32_MAX);
			m_rec.push(r);
		}
		summaryLocked(now);
	}

	//! With Monado's compositor: holds until the next declared vsync (the clock thread sends the vsync events).
	void
	PostPresent(const Throttling_t *throttling) override
	{
		int64_t woke;
		if (m_out.xcn != NULL) {
			// Hold SteamVR's submit thread until the next declared vsync (+ throttled frames), measured from the
			// last declared one so a skipped tick doesn't lengthen it (ALVR's PaceAfterPresent); at most 2 periods.
			const int64_t period = m_gridPeriodNs.load() > 0 ? m_gridPeriodNs.load() : m_periodNs;
			const int64_t last = m_lastVsyncNs.load();
			const int64_t now = os_monotonic_get_ns();
			if (hold && last != 0) {
				const uint32_t thr = throttling ? throttling->nFramesToThrottle : 0;
				int64_t until = last + period * (1 + (int64_t)thr);
				until = std::min(until, now + 2 * period);
				if (until > now) {
					os_nanosleep(until - now);
				}
			}
			woke = os_monotonic_get_ns();
		} else {
			// Hold SteamVR's compositor until the next tick of the display clock, as ALVR does: it then starts
			// its next frame one display period after the last.
			woke = waitNextTick();
		}
		logTruth();
		if (m_rec.on()) {
			OvrnFrameRecorder::Rec r = {};
			r.kind = 'Q';
			r.t0 = os_monotonic_get_ns();
			r.i = throttling ? (int32_t)throttling->nFramesToThrottle : 0;
			r.j = throttling ? (int32_t)throttling->nAdditionalFramesToPredict : 0;
			m_rec.push(r);
		}
		if (m_log != NULL) {
			std::lock_guard<std::mutex> lock(m_mutex);
			fprintf(m_log, "Q,%lld,%u,%u,%lld\n", (long long)os_monotonic_get_ns(),
			        throttling ? throttling->nFramesToThrottle : 0u,
			        throttling ? throttling->nAdditionalFramesToPredict : 0u, (long long)woke);
		}
	}

	void
	GetFrameTiming(vr::DriverDirectMode_FrameTiming *timing) override
	{
		if (timing == NULL || timing->m_nSize < sizeof(vr::DriverDirectMode_FrameTiming)) {
			return;
		}
		timing->m_nNumFramePresents = 1;
		timing->m_nNumMisPresented = 0;
		timing->m_nNumDroppedFrames = 0;
		timing->m_nReprojectionFlags = 0; // overlaps the throttle mask, must not be echoed back
	}

private:
	struct Set
	{
		uint32_t pid = 0;
		SwapTextureSetDesc_t desc = {};
		vr::SharedTextureHandle_t handles[3] = {0, 0, 0};
		int fds[3] = {-1, -1, -1};
		uint32_t next = 0;
		struct xrt_swapchain *xsc = NULL; //!< imported into Monado's compositor
		bool compositor = false;          //!< created by vrcompositor (SteamVR draws it itself)
		bool copied = false;              //!< xsc is Monado's own swapchain, SteamVR's images are copied into it
		uint64_t uid = 0;                 //!< unique per set (copy image keys; pointers can be reused)
	};

	static constexpr int kMaxLayers = 8;
	struct Layer
	{
		struct xrt_pose head;          //!< SteamVR's render pose, in the device's space
		vr::SharedTextureHandle_t tex[2];
		vr::VRTextureBounds_t bounds[2];
		int64_t poseTarget; //!< the display time of the frame pose given as its pose (0: SteamVR's label kept)
		int64_t poseAnchor; //!< the display time the vsync that pose was handed out at stands for (0: unknown)
		bool app;           //!< an application's image (else SteamVR's own)
	};
	static constexpr int kMaxWaits = 2 * kMaxLayers;
	struct Wait
	{
		vr::SharedTextureHandle_t texture;
		uint64_t sem;
		uint64_t value; //!< the value this frame's write signals (read at Present)
	};
	//! A presented frame, from Present to the frame thread.
	struct Pending
	{
		bool valid;
		Layer layers[kMaxLayers];
		int n;          //!< layers kept
		int layerCount; //!< layers SteamVR submitted
		Wait waits[kMaxWaits];
		int nWaits;
		bool sync;    //!< GPU sync on
		bool missing; //!< an image had no semaphore (yet)
		int64_t presentNs;
		int64_t vsyncNs; //!< the vsync declared last before the Present
		vr::SharedTextureHandle_t syncTexture;
		int64_t lastSubmitNs;
		float predictS;
		int dstIndex[kMaxLayers][2]; //!< Monado swapchain image the copy went to (-1: SteamVR's image itself)
	};

	//! Import a new set's three images into Monado's compositor as one swapchain.
	void
	importLocked(Set &set)
	{
		if (m_out.xcn == NULL) {
			return;
		}
		struct xrt_swapchain_create_info info = {};
		info.bits = (enum xrt_swapchain_usage_bits)(XRT_SWAPCHAIN_USAGE_COLOR | XRT_SWAPCHAIN_USAGE_SAMPLED |
		                                            XRT_SWAPCHAIN_USAGE_TRANSFER_SRC |
		                                            XRT_SWAPCHAIN_USAGE_INPUT_ATTACHMENT |
		                                            XRT_SWAPCHAIN_USAGE_MUTABLE_FORMAT);
		info.format = set.desc.nFormat;
		info.sample_count = 1;
		info.width = set.desc.nWidth;
		info.height = set.desc.nHeight;
		info.face_count = 1;
		info.array_size = 1;
		info.mip_count = 1;
		// The sRGB / UNORM pair (Monado creates sRGB images as UNORM with sRGB views).
		uint32_t pair = 0;
		switch (set.desc.nFormat) {
		case 43: pair = 37; break; // R8G8B8A8_SRGB / UNORM
		case 37: pair = 43; break;
		case 50: pair = 44; break; // B8G8R8A8_SRGB / UNORM
		case 44: pair = 50; break;
		default: break;
		}
		info.formats[info.format_count++] = set.desc.nFormat;
		if (pair != 0) {
			info.formats[info.format_count++] = pair;
		}
		if (copy_mode && (m_vk.ready() || test_copy)) {
			// Monado's own swapchain: SteamVR's images are copied into it each frame with the GPU synchronisation
			// the hardware needs (OvrnVkWait::copy), as Monado's own Vulkan clients hand images over.
			info.bits = (enum xrt_swapchain_usage_bits)(info.bits | XRT_SWAPCHAIN_USAGE_TRANSFER_DST);
			xrt_result_t cret;
			{
				std::lock_guard<std::mutex> comp_lock(m_compMutex);
				cret = xrt_comp_create_swapchain(&m_out.xcn->base, &info, &set.xsc);
			}
			set.copied = cret == XRT_SUCCESS && set.xsc != NULL;
			ovrn::log("Direct mode: Monado swapchain for copies (format %u %ux%u): %s (%d)\n", set.desc.nFormat,
			         set.desc.nWidth, set.desc.nHeight, set.copied ? "ok" : "FAILED", (int)cret);
			if (set.copied) {
				return;
			}
		}
		struct xrt_image_native natives[3] = {};
		for (int i = 0; i < 3; i++) {
			natives[i].handle = dup(set.fds[i]); // the compositor takes ownership
			natives[i].size = 0;
			natives[i].use_dedicated_allocation = true;
		}
		xrt_result_t xret;
		{
			std::lock_guard<std::mutex> comp_lock(m_compMutex);
			xret = xrt_comp_import_swapchain(&m_out.xcn->base, &info, natives, 3, &set.xsc);
		}
		if (xret != XRT_SUCCESS) {
			for (int i = 0; i < 3; i++) {
				close(natives[i].handle);
			}
			set.xsc = NULL;
		}
		ovrn::log("Direct mode: import into Monado's compositor (format %u %ux%u): %s (%d)\n", set.desc.nFormat,
		         set.desc.nWidth, set.desc.nHeight, xret == XRT_SUCCESS ? "ok" : "FAILED", (int)xret);
	}

	//! T row: the head device's own pose now (the reference for where the head really was).
	void
	logTruth()
	{
		if (m_log == NULL || check_head == NULL) {
			return;
		}
		const int64_t now = os_monotonic_get_ns();
		struct xrt_space_relation rel = {};
		if (xrt_device_get_tracked_pose(check_head, XRT_INPUT_GENERIC_HEAD_POSE, now, &rel) != XRT_SUCCESS) {
			return;
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_log != NULL) {
			const struct xrt_pose &p = rel.pose;
			fprintf(m_log, "T,%lld,%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f\n", (long long)now, p.position.x,
			        p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z,
			        p.orientation.w);
		}
	}

	/*!
	 * Waits until every image of @p p has been written (SteamVR's per-texture timeline semaphore reaches the value
	 * read at Present). @p state: 1 all done, 2 a wait timed out, 3 an image had no semaphore (yet), 4 import/wait
	 * error. Bounded by one frame period in total. Runs on the frame thread, never on SteamVR's.
	 */
	void
	waitForWrites(const Pending &p, int *state, int64_t *waited_ns)
	{
		const int64_t t0 = os_monotonic_get_ns();
		int result = p.missing ? 3 : 1;
		for (int k = 0; k < p.nWaits; k++) {
			const Wait &w = p.waits[k];
			const int64_t left = std::max<int64_t>(0, t0 + m_periodNs - (int64_t)os_monotonic_get_ns());
			const uint64_t sem = w.sem;
			OvrnVkWait::Result r =
			    m_vk.wait(sem, w.value, (uint64_t)left, [this, sem]() { return m_sync.dupFd(sem); });
			if (r == OvrnVkWait::kTimeout) {
				result = std::max(result, 2);
			} else if (r == OvrnVkWait::kError) {
				result = 4;
			}
		}
		*state = (!p.sync || (p.nWaits == 0 && !p.missing)) ? 0 : result;
		*waited_ns = os_monotonic_get_ns() - t0;
	}

	//! The layer capture (capture_after_s), on the frame's finished images.
	void
	maybeCapture()
	{
		if (capture_after_s <= 0.0 || m_captured || m_logPath.empty()) {
			return;
		}
		const int64_t now = os_monotonic_get_ns();
		struct Item
		{
			int layer;
			int fd;
			uint32_t w, h, format;
		};
		std::vector<Item> items;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			if (m_layers < 2) {
				return;
			}
			if (m_multiLayerSinceNs == 0) {
				m_multiLayerSinceNs = now;
			}
			if (now - m_multiLayerSinceNs < (int64_t)(capture_after_s * 1e9)) {
				return;
			}
			m_captured = true;
			for (int l = 0; l < std::min(m_layers, kMaxLayers); l++) {
				auto it = m_handleToSet.find(m_layerBuf[l].tex[0]);
				if (it == m_handleToSet.end()) {
					continue;
				}
				Set &set = m_sets[it->second];
				for (int i = 0; i < 3; i++) {
					if (set.handles[i] == m_layerBuf[l].tex[0] && set.fds[i] >= 0) {
						items.push_back({l, dup(set.fds[i]), set.desc.nWidth, set.desc.nHeight, set.desc.nFormat});
					}
				}
			}
		}
		for (const Item &it : items) {
			std::string path = m_logPath + "-layer" + std::to_string(it.layer) + ".rgba";
			std::string why;
			bool ok = m_vk.capture(it.fd, it.w, it.h, it.format, path.c_str(), &why);
			ovrn::log("Direct mode: captured layer %d (%ux%u format %u) to %s: %s\n", it.layer, it.w, it.h,
			         it.format, path.c_str(), ok ? "ok" : why.c_str());
		}
	}

	/*!
	 * The hand-over thread: gives SteamVR's newest frame to Monado. Per Monado frame: wait for its wake-up, take the
	 * newest presented frame (waiting for one at most until handoff_margin before its display time), wait for its GPU
	 * writes, copy it (copyLayers) and commit it. It doesn't pace SteamVR: Monado's app pacing moves this thread's
	 * wake-up with its own measured frame times (u_pacing_app.c), so SteamVR's vsync events and poses come from the
	 * steady clock thread (clockLoop) instead. A Monado frame without a usable new SteamVR frame gets the last frame
	 * shown again (repeatLast), which Monado re-warps to the head pose of the moment.
	 */
	void
	frameLoop()
	{
		pthread_setname_np(pthread_self(), "OVRN frame");
		struct xrt_compositor *xc = &m_out.xcn->base;
		while (m_running) {
			int64_t id = 0, display = 0, period = 0;
			xrt_result_t xret = xrt_comp_wait_frame(xc, &id, &display, &period);
			const int64_t woke = os_monotonic_get_ns();
			if (xret != XRT_SUCCESS) {
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					m_waitFails++;
				}
				os_nanosleep(m_periodNs);
				continue;
			}
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				m_frameId = id;
				m_displayNs = display;
				m_monadoPeriodNs = period;
			}
			// The display grid for the clock thread (Monado's display times are on its vblank grid).
			if (period > 0) {
				m_gridPeriodNs = period;
			}
			m_gridAnchorNs = display;
			m_displayAt = display;
			const int64_t vsync_ns = m_lastVsyncNs.load();
			if (test_handover_delay_ns > 0) {
				os_nanosleep(test_handover_delay_ns); // tests: a slow hand-over must not move SteamVR's clock
			}
			// The newest presented frame. Taken at Monado's wake-up as it is (handoff_wait off): a wait for SteamVR's
			// next frame inside Monado's frame counts as this client's work in Monado's pacing (u_pacing_app: wake-up
			// to delivery), which then wakes it earlier and skips displays (3.8 a second at 120 Hz, 2026-12-03). The
			// vsync lead puts SteamVR's frames before the wake-up instead (OvrnLeadLearner).
			const int64_t deadline = handoff_wait ? display - handoff_margin_ns : woke;
			Pending p = {};
			{
				std::unique_lock<std::mutex> lock(m_mutex);
				m_deadlineNs = deadline;
				m_lastFrameMissed = false;
				m_leadLearner.addWake(display - woke);
				const int64_t per = period > 0 ? period : m_periodNs;
				if (m_lastDisplayNs != 0 && display - m_lastDisplayNs > per * 3 / 2) {
					m_monadoSkips += (int)((display - m_lastDisplayNs + per / 2) / per) - 1;
				}
				m_lastDisplayNs = display;
				m_waitingForFrame = true;
				const auto until = std::chrono::steady_clock::now() +
				                   std::chrono::nanoseconds(std::max<int64_t>(0, deadline - os_monotonic_get_ns()));
				m_frameCv.wait_until(lock, until, [this]() { return m_pending.valid || !m_running; });
				m_waitingForFrame = false;
				if (m_pending.valid) {
					p = m_pending;
					m_pending.valid = false;
				}
			}
			if (!p.valid) {
				const bool repeated = repeatLast(id, display);
				std::lock_guard<std::mutex> lock(m_mutex);
				m_lastFrameMissed = true;
				m_missed++;
				m_repeated += repeated ? 1 : 0;
				recordFrameLocked(woke, id, display, vsync_ns, p, 0, 0, 4);
				continue;
			}
			int sync_state = 0;
			int64_t sync_wait_ns = 0;
			const int64_t wait_start = os_monotonic_get_ns();
			if (p.sync) {
				waitForWrites(p, &sync_state, &sync_wait_ns);
			}
			if (p.vsyncNs != 0 && (sync_state == 0 || sync_state == 1)) {
				// When SteamVR's GPU writes were done (a lower bound, the Present, if nothing was left to wait for).
				const int64_t ready = sync_wait_ns > 0 ? wait_start + sync_wait_ns : p.presentNs;
				const int64_t per = m_gridPeriodNs.load() > 0 ? m_gridPeriodNs.load() : m_periodNs;
				std::lock_guard<std::mutex> lock(m_mutex);
				m_leadLearner.addReady(ready - p.vsyncNs, per);
			}
			if (sync_state == 2 || sync_state == 4) {
				// A write that didn't finish in time (or a failed wait) would be shown half drawn: the last frame is
				// shown again instead (audit 9). Without a semaphore yet (sync 3) there is nothing to wait on: shown
				// as is (a mitigation, as before).
				const bool repeated = repeatLast(id, display);
				std::lock_guard<std::mutex> lock(m_mutex);
				m_repeated += repeated ? 1 : 0;
				m_syncStates[sync_state]++;
				m_syncDropped++;
				logPresentLocked(p, id, display, false, 0, sync_wait_ns, sync_state);
				recordFrameLocked(woke, id, display, vsync_ns, p, sync_wait_ns, sync_state, 16);
				continue;
			}
			if (!copyLayers(p, sync_state)) {
				const bool repeated = repeatLast(id, display);
				std::lock_guard<std::mutex> lock(m_mutex);
				m_repeated += repeated ? 1 : 0;
				m_copyFails++;
				logPresentLocked(p, id, display, false, 0, sync_wait_ns, sync_state);
				recordFrameLocked(woke, id, display, vsync_ns, p, sync_wait_ns, sync_state, 8);
				continue;
			}
			lookForKey(p);
			probeAlpha(p);
			// Build the frame under m_mutex, but hand it to Monado without it: layer_commit renders the whole frame
			// synchronously (comp_compositor.c), which must not block SteamVR's Present, the clock thread's pose
			// and vsync, or the pose thread (audit 1).
			Prepared prep;
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				prepareLocked(p, id, display, &prep);
			}
			bool begun = false;
			const bool submitted = submitPrepared(prep, id, display, &begun);
			releasePrepared(&prep);
			// Nothing of the new frame could be shown (no layer usable): the last frame again, not a black one.
			const bool repeated = !submitted && !begun && repeatLast(id, display);
			std::lock_guard<std::mutex> lock(m_mutex);
			m_repeated += repeated ? 1 : 0;
			int64_t target_err = 0;
			if (p.layerCount > 0 && p.lastSubmitNs != 0) {
				// SteamVR's prediction target for this frame vs the time Monado shows it (measurement only).
				const int64_t target = p.lastSubmitNs + (int64_t)(p.predictS * 1e9);
				target_err = target - display;
				m_targetErrMs.push_back(target_err / 1e6);
			}
			if (sync_state != 0) {
				m_syncStates[sync_state]++;
				if (sync_state == 1) {
					m_syncWaitUs.push_back(sync_wait_ns / 1e3);
				}
			}
			m_submitted += submitted ? 1 : 0;
			if (submitted && p.n > 0 && p.layers[0].poseTarget != 0) {
				// When this image is shown minus the time its pose was for: steer the pose target onto it.
				const int64_t err = display - p.layers[0].poseTarget;
				m_delayErrMs.push_back(err / 1e6);
				m_recentErrMs.push_back(err / 1e6);
				if (m_recentErrMs.size() > 30) {
					m_recentErrMs.erase(m_recentErrMs.begin());
				}
				// Learn SteamVR's pipeline from the first image of each pose only (OvrnDelayLearner): a repeat of a pose is
				// shown a refresh later each time, which isn't SteamVR's delay.
				const Layer &L0 = p.layers[0];
				// The last pose per source: SteamVR's own images come in between an application's repeats.
				int64_t &last_target = L0.app ? m_lastAppTarget : m_lastOwnTarget;
				if (L0.poseTarget != last_target && L0.poseAnchor != 0) {
					last_target = L0.poseTarget;
					m_firstImages++;
					const int64_t period = m_gridPeriodNs.load() > 0 ? m_gridPeriodNs.load() : m_periodNs;
					if (m_delayLearner.add(display - L0.poseAnchor, period, L0.app, display)) {
						const int64_t lead = m_leadNs.load();
						m_delayNs = std::max<int64_t>(0, std::min<int64_t>(lead + 6 * period,
						                                                     lead + m_delayLearner.pipelineNs()));
					}
				}
			}
			logPresentLocked(p, id, display, submitted, target_err, sync_wait_ns, sync_state);
			recordFrameLocked(woke, id, display, vsync_ns, p, sync_wait_ns, sync_state, submitted ? 1 : 0);
		}
	}

	//! F row (OVRN_FRAME_LOG): one Monado frame as the frame thread handled it.
	void
	recordFrameLocked(int64_t woke,
	                  int64_t id,
	                  int64_t display,
	                  int64_t vsync_ns,
	                  const Pending &p,
	                  int64_t wait_ns,
	                  int sync_state,
	                  int flags)
	{
		if (!m_rec.on()) {
			return;
		}
		OvrnFrameRecorder::Rec r = {};
		r.kind = 'F';
		r.t0 = woke;
		r.t1 = id;
		r.t2 = display;
		r.t3 = vsync_ns;
		r.t4 = p.valid ? p.presentNs : 0;
		r.i = (int32_t)(wait_ns / 1000);
		r.sync = (int8_t)sync_state;
		r.flags = (uint8_t)flags;
		r.layers = (uint8_t)(p.valid ? std::min(p.layerCount, 255) : 0);
		uint64_t *h[2] = {&r.h0, &r.h1};
		for (int l = 0; l < 2 && l < p.n; l++) {
			auto it = m_handleToSet.find(p.layers[l].tex[0]);
			*h[l] = it != m_handleToSet.end() ? it->second : 0;
		}
		m_rec.push(r);
	}

	//! P row for a presented frame (@p frame_id -1: replaced by a newer frame before it was shown).
	void
	logPresentLocked(const Pending &p,
	                 int64_t frame_id,
	                 int64_t display,
	                 bool submitted,
	                 int64_t target_err,
	                 int64_t sync_wait_ns,
	                 int sync_state = 0)
	{
		if (m_log != NULL) {
			fprintf(m_log, "P,%lld,%llu,%d,%lld,%lld,%d,%lld,%.1f,%d\n", (long long)p.presentNs,
			        (unsigned long long)p.syncTexture, p.layerCount, (long long)frame_id, (long long)display,
			        submitted ? 1 : 0, (long long)target_err, sync_wait_ns / 1e3, sync_state);
		}
	}

	/*!
	 * Tells Monado frame @p frame_id won't be submitted. Monado's multi compositor then drops the client's last
	 * delivered frame (multi_compositor_discard_frame -> multi_compositor_retire_delivered_locked), so that display
	 * period shows no layers at all: black. Only for when there is nothing to show yet (repeatLast).
	 */
	void
	discardFrameLocked(int64_t frame_id)
	{
		struct xrt_compositor *xc = &m_out.xcn->base;
		if (xrt_comp_begin_frame(xc, frame_id) == XRT_SUCCESS) {
			xrt_comp_discard_frame(xc, frame_id);
		}
	}

	//! A frame ready for Monado: its layers with references to their swapchains (built under m_mutex).
	struct Prepared
	{
		int n = 0;
		struct xrt_layer_data d[kMaxLayers];
		struct xrt_swapchain *xsc[kMaxLayers][XRT_MAX_VIEWS];
		//! Every layer is in Monado's own copy swapchains (copy mode): the images stay ours, so the frame can be
		//! shown again later. SteamVR's own images (no copy) are drawn into again by SteamVR: never repeated.
		bool repeatable = false;
	};

	/*!
	 * Frame @p frame_id with the last frame shown (its images and the head pose they were drawn with; Monado re-warps
	 * it to the pose of the moment), for a Monado frame SteamVR had no usable new frame for: a game that missed its
	 * frame, a write that didn't finish, a failed copy. Before 2026-11-24 such a frame was discarded, which Monado
	 * shows as black (discardFrameLocked): rare random black frames in direct mode (2026-11-24 11:50 session, 3-58
	 * "Monado frames without one" per 10 s). The image stays valid: it is in our copy swapchain, whose next copy
	 * goes to another image (3 per set, and Monado's wait_image waits while a delivered layer still uses one).
	 * False when there is no frame to repeat yet (then discarded, as at the start).
	 */
	bool
	repeatLast(int64_t frame_id, int64_t display_ns)
	{
		std::lock_guard<std::mutex> comp_lock(m_compMutex);
		struct xrt_compositor *xc = &m_out.xcn->base;
		const ovrn::DirectRoom::Show show = room.frame(os_monotonic_get_ns(), m_last.n);
		const bool in_room = show != ovrn::DirectRoom::Show::Game;
		if (m_last.n == 0 && !in_room) {
			discardFrameLocked(frame_id);
			return false;
		}
		if (xrt_comp_begin_frame(xc, frame_id) != XRT_SUCCESS) {
			return false;
		}
		const uint32_t game_alpha = gameRoomLocked(in_room);
		struct xrt_layer_frame_data fd = {};
		fd.frame_id = frame_id;
		fd.display_time_ns = display_ns;
		fd.env_blend_mode = in_room || game_alpha != 0 ? XRT_BLEND_MODE_ALPHA_BLEND : XRT_BLEND_MODE_OPAQUE;
		if (xrt_comp_layer_begin(xc, &fd) != XRT_SUCCESS) {
			xrt_comp_discard_frame(xc, frame_id);
			return false;
		}
		int shown = 0;
		for (int l = 0; l < m_last.n; l++) {
			if (hidden(show, m_last.d[l])) {
				shown++;
				continue;
			}
			struct xrt_layer_data d = m_last.d[l];
			d.timestamp = display_ns;
			cutOut(show, &d);
			gameOverRoom(game_alpha, &d);
			struct xrt_swapchain *xsc[XRT_MAX_VIEWS] = {m_last.xsc[l][0], m_last.xsc[l][1]};
			if (xrt_comp_layer_projection(xc, m_out.head, xsc, &d) == XRT_SUCCESS) {
				shown++;
			}
		}
		return xrt_comp_layer_commit(xc, XRT_GRAPHICS_SYNC_HANDLE_INVALID) == XRT_SUCCESS && (shown > 0 || in_room);
	}

	//! The frame just shown becomes the one repeatLast shows (its own swapchain references); under m_compMutex.
	void
	rememberShownLocked(const Prepared &prep)
	{
		forgetShownLocked();
		if (!prep.repeatable) {
			return;
		}
		for (int l = 0; l < prep.n; l++) {
			m_last.d[l] = prep.d[l];
			for (int e = 0; e < 2; e++) {
				m_last.xsc[l][e] = NULL;
				xrt_swapchain_reference(&m_last.xsc[l][e], prep.xsc[l][e]);
			}
		}
		m_last.n = prep.n;
		m_last.repeatable = true;
	}

	void
	forgetShownLocked()
	{
		for (int l = 0; l < m_last.n; l++) {
			for (int e = 0; e < 2; e++) {
				xrt_swapchain_reference(&m_last.xsc[l][e], NULL);
			}
		}
		m_last.n = 0;
		m_last.repeatable = false;
	}

	//! Hands @p prep to Monado as frame @p frame_id (without m_mutex). Nothing to show: the frame is discarded, so
	//! Monado keeps showing the last one instead of an empty (black) frame (audit 8).
	bool
	submitPrepared(const Prepared &prep, int64_t frame_id, int64_t display_ns, bool *out_begun)
	{
		std::lock_guard<std::mutex> comp_lock(m_compMutex);
		struct xrt_compositor *xc = &m_out.xcn->base;
		*out_begun = false;
		if (prep.n == 0) {
			return false; // nothing usable: the caller shows the last frame again
		}
		if (xrt_comp_begin_frame(xc, frame_id) != XRT_SUCCESS) {
			return false;
		}
		*out_begun = true;
		const ovrn::DirectRoom::Show show = room.frame(os_monotonic_get_ns(), prep.n);
		const bool in_room = show != ovrn::DirectRoom::Show::Game;
		const uint32_t game_alpha = gameRoomLocked(in_room);
		struct xrt_layer_frame_data fd = {};
		fd.frame_id = frame_id;
		fd.display_time_ns = display_ns;
		fd.env_blend_mode = in_room || game_alpha != 0 ? XRT_BLEND_MODE_ALPHA_BLEND : XRT_BLEND_MODE_OPAQUE;
		if (xrt_comp_layer_begin(xc, &fd) != XRT_SUCCESS) {
			xrt_comp_discard_frame(xc, frame_id);
			return false;
		}
		int shown = 0;
		for (int l = 0; l < prep.n; l++) {
			if (hidden(show, prep.d[l])) {
				shown++; // the room is in its place
				continue;
			}
			struct xrt_swapchain *xsc[XRT_MAX_VIEWS] = {prep.xsc[l][0], prep.xsc[l][1]};
			struct xrt_layer_data d = prep.d[l];
			cutOut(show, &d);
			gameOverRoom(game_alpha, &d);
			if (xrt_comp_layer_projection(xc, m_out.head, xsc, &d) == XRT_SUCCESS) {
				shown++;
			}
		}
		// Layers already given can't be taken back: commit even if one was refused.
		const bool ok = xrt_comp_layer_commit(xc, XRT_GRAPHICS_SYNC_HANDLE_INVALID) == XRT_SUCCESS && shown > 0;
		if (ok && shown == prep.n) {
			rememberShownLocked(prep);
		}
		return ok;
	}

	void
	releasePrepared(Prepared *prep)
	{
		std::lock_guard<std::mutex> comp_lock(m_compMutex);
		for (int l = 0; l < prep->n; l++) {
			for (int e = 0; e < 2; e++) {
				xrt_swapchain_reference(&prep->xsc[l][e], NULL);
			}
		}
		prep->n = 0;
	}

	//! The game's layer (SteamVR's first, see prepareLocked); the others are blended over it.
	static bool
	isScene(const struct xrt_layer_data &d)
	{
		return (d.flags & XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT) == 0;
	}

	//! The game's layer is left out: the room is in its place.
	static bool
	hidden(ovrn::DirectRoom::Show show, const struct xrt_layer_data &d)
	{
		return isScene(d) && (show == ovrn::DirectRoom::Show::Room || show == ovrn::DirectRoom::Show::Over);
	}

	/*!
	 * The room behind SteamVR's only picture, its background (the key colour) cut out. While SteamVR's room setup is
	 * open, what SteamVR draws semi-transparently over the background (Playspace Setup's paint, its laser) is kept at
	 * its opacity (ovrn::roomUnmix); otherwise the colour range (ovrn::roomKey), which also keeps SteamVR's
	 * semi-transparent boundary grid off the camera picture (the user doesn't want it there, 2026-12-02).
	 */
	void
	cutOut(ovrn::DirectRoom::Show show, struct xrt_layer_data *d)
	{
		if (show == ovrn::DirectRoom::Show::Keyed && isScene(*d)) {
			// Not blended by its own alpha: what SteamVR or a game left in there isn't meant for this.
			d->proj.chroma_key = room.roomSetup() ? ovrn::roomUnmix(room.keyColour()) : ovrn::roomKey();
		}
	}

	/*!
	 * Mixed reality games on SteamVR (tools/xr_layer, psvr2_xr_link.h): SteamVR's OpenXR runtime offers games only
	 * OPAQUE; our OpenXR layer adds ALPHA_BLEND while we offer it (renewed here every frame, cameras there), hands the
	 * game's ALPHA_BLEND frames to SteamVR as OPAQUE and tells us. While a game does, its picture is blended over the
	 * cameras by its alpha (the frame ALPHA_BLEND, the game's layer by its alpha: gameOverRoom), as on monado-service.
	 * Room View (@p in_room) goes first. Returns the alpha flags for the game's layer (0: not now). Under m_compMutex.
	 */
	uint32_t
	gameRoomLocked(bool in_room)
	{
		const int64_t now = os_monotonic_get_ns();
		if (room.available()) {
			m_xrLink.offer(now);
		}
		uint32_t flags = 0;
		int32_t pid = 0;
		const bool wanted = room.available() && m_xrLink.wanted(now, &flags, &pid);
		if (wanted != m_gameRoom) {
			m_gameRoom = wanted;
			if (wanted) {
				ovrn::log("Direct mode: a mixed reality game (pid %d) wants the room behind it: its picture blended "
				          "over the cameras by its alpha (%s alpha)\n",
				          pid, (flags & XRT_LAYER_COMPOSITION_UNPREMULTIPLIED_ALPHA_BIT) ? "unpremultiplied" : "premultiplied");
			} else {
				ovrn::log("Direct mode: the mixed reality game stopped asking for the room (%llu frames so far)\n",
				          (unsigned long long)m_xrLink.frames());
			}
		}
		if (!wanted || in_room) {
			return 0;
		}
		return XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT |
		       (flags & XRT_LAYER_COMPOSITION_UNPREMULTIPLIED_ALPHA_BIT);
	}

	//! The game's layer blended over the cameras by its alpha (@p alpha from gameRoomLocked; 0: as it is).
	static void
	gameOverRoom(uint32_t alpha, struct xrt_layer_data *d)
	{
		if (alpha != 0 && isScene(*d)) {
			d->flags = (enum xrt_layer_composition_flags)(d->flags | alpha);
		}
	}

	/*!
	 * While a mixed reality game wants the room (gameRoomLocked): every 5 s, how much of the game's picture as SteamVR
	 * hands it over is see-through (its alpha on a 32x32 grid), logged. Whether SteamVR keeps the game's alpha decides
	 * whether the room shows behind it (2026-12-08: unknown).
	 */
	void
	probeAlpha(const Pending &p)
	{
		const int64_t t0 = os_monotonic_get_ns();
		if (!m_gameRoom || t0 - m_alphaProbeNs < 5 * 1000000000LL) {
			return;
		}
		m_alphaProbeNs = t0;
		constexpr uint32_t kGrid = 32;
		std::vector<uint8_t> px;
		uint64_t key = 0;
		uint32_t w = 0, h = 0, format = 0;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_handleToSet.find(p.layers[0].tex[0]);
			if (it != m_handleToSet.end() && p.dstIndex[0][0] >= 0) {
				const Set &set = m_sets[it->second];
				key = dstKey(set.uid, (uint32_t)p.dstIndex[0][0]);
				w = set.desc.nWidth;
				h = set.desc.nHeight;
				format = set.desc.nFormat;
			}
		}
		const bool known = format == 37 || format == 43 || format == 44 || format == 50; // RGBA8 and BGRA8
		if (!known || key == 0 || !m_vk.readGrid(key, w, h, kGrid, &px) || px.size() < 4) {
			ovrn::log("Direct mode: the game's alpha couldn't be read (format %u, %ux%u)\n", format, w, h);
			return;
		}
		const size_t n = px.size() / 4;
		size_t clear = 0, part = 0;
		double sum = 0;
		for (size_t i = 0; i < n; i++) {
			const uint8_t a = px[4 * i + 3];
			clear += a < 8;
			part += a >= 8 && a <= 247;
			sum += a;
		}
		ovrn::log("Direct mode: the game's picture as SteamVR hands it over: %.0f%% see-through, %.0f%% partly, %.0f%% "
		          "solid, alpha %.0f on average (%zu points, format %u, %ux%u)\n",
		          100.0 * clear / n, 100.0 * part / n, 100.0 * (n - clear - part) / n, sum / n, n, format, w, h);
	}

	//! Looks for the key colour in SteamVR's only picture (DirectRoom::setPixels), after copyLayers.
	void
	lookForKey(const Pending &p)
	{
		const int64_t t0 = os_monotonic_get_ns();
		if (!room.wantsPixels(t0, p.n)) {
			return;
		}
		constexpr uint32_t kGrid = 32;
		std::vector<uint8_t> px;
		uint32_t format = 0;
		bool ok = false;
		if (test_pixels) {
			ok = test_pixels(&px);
		} else {
			uint64_t key = 0;
			uint32_t w = 0, h = 0;
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				auto it = m_handleToSet.find(p.layers[0].tex[0]);
				if (it != m_handleToSet.end() && p.dstIndex[0][0] >= 0) {
					const Set &set = m_sets[it->second];
					key = dstKey(set.uid, (uint32_t)p.dstIndex[0][0]);
					w = set.desc.nWidth;
					h = set.desc.nHeight;
					format = set.desc.nFormat;
				}
			}
			const bool known = format == 37 || format == 43 || format == 44 || format == 50; // RGBA8 and BGRA8
			ok = key != 0 && known && m_vk.readGrid(key, w, h, kGrid, &px);
		}
		const bool key = room.setPixels(ok ? px : std::vector<uint8_t>());
		if (m_keyLogs < 8 && (m_keyLogs == 0 || key != m_keyWas)) {
			m_keyLogs++;
			m_keyWas = key;
			const size_t n = px.size() / 4;
			size_t found = 0;
			double in[3] = {}, all[3] = {};
			for (size_t i = 0; i < n; i++) {
				const bool k = ovrn::DirectRoom::isKey(&px[4 * i]);
				found += k;
				for (int c = 0; c < 3; c++) {
					all[c] += px[4 * i + c];
					in[c] += k ? px[4 * i + c] : 0;
				}
			}
			const double f = found > 0 ? (double)found : 1, m = n > 0 ? (double)n : 1;
			ovrn::log("Direct mode: the room's key colour %s SteamVR's picture (%.0f%% of %zu points, there %.0f %.0f %.0f; all "
			          "%.0f %.0f %.0f; format %u, read in %.2f ms)\n",
			          key ? "is in" : "isn't in", 100.0 * found / m, n, in[0] / f, in[1] / f, in[2] / f, all[0] / m, all[1] / m,
			          all[2] / m, format, (os_monotonic_get_ns() - t0) / 1e6);
		}
	}

	//! Builds @p prep from @p p's layers (references the swapchains so a set destroyed meanwhile stays valid).
	void
	prepareLocked(const Pending &p, int64_t frame_id, int64_t display_ns, Prepared *prep)
	{
		prep->n = 0;
		prep->repeatable = true;
		for (int l = 0; l < std::min(p.n, max_layers); l++) {
			const Layer &L = p.layers[l];
			struct xrt_swapchain *xsc[XRT_MAX_VIEWS] = {};
			struct xrt_layer_data d = {};
			bool flip[2] = {false, false};
			d.type = XRT_LAYER_PROJECTION;
			d.name = XRT_INPUT_GENERIC_HEAD_POSE;
			d.timestamp = display_ns;
			// SteamVR's first layer is the scene, later ones (dashboard, overlays) are blended over it.
			d.flags = l > 0 ? XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT
			                : (enum xrt_layer_composition_flags)0;
			d.color_scale = {1.0f, 1.0f, 1.0f, 1.0f};
			d.color_bias = {0.0f, 0.0f, 0.0f, 0.0f};
			d.view_count = 2;
			bool ok = true;
			for (int e = 0; e < 2 && ok; e++) {
				auto it = m_handleToSet.find(L.tex[e]);
				if (it == m_handleToSet.end() || m_sets[it->second].xsc == NULL) {
					ok = false;
					break;
				}
				Set &set = m_sets[it->second];
				uint32_t index = 0;
				for (uint32_t i = 0; i < 3; i++) {
					if (set.handles[i] == L.tex[e]) {
						index = i;
					}
				}
				if (set.copied) {
					if (p.dstIndex[l][e] < 0) {
						ok = false; // not copied this frame
						break;
					}
					index = (uint32_t)p.dstIndex[l][e];
				} else {
					prep->repeatable = false; // SteamVR's own image: it draws into it again
				}
				xsc[e] = set.xsc;
				vr::VRTextureBounds_t b = L.bounds[e];
				if (b.vMin > b.vMax) {
					std::swap(b.vMin, b.vMax);
					flip[e] = true;
				}
				struct xrt_layer_projection_view_data &v = d.proj.v[e];
				v.sub.image_index = index;
				v.sub.array_index = 0;
				v.sub.norm_rect = {b.uMin, b.vMin, b.uMax - b.uMin, b.vMax - b.vMin};
				v.sub.rect.offset = {(int)lroundf(b.uMin * set.desc.nWidth), (int)lroundf(b.vMin * set.desc.nHeight)};
				v.sub.rect.extent = {(int)lroundf((b.uMax - b.uMin) * set.desc.nWidth),
				                     (int)lroundf((b.vMax - b.vMin) * set.desc.nHeight)};
				v.fov = m_out.fov[e];
				math_pose_transform(&L.head, &m_out.eye_in_head[e], &v.pose);
			}
			// flip_y is per layer in Monado, bounds are per eye in SteamVR (audit 12).
			if (ok && flip[0] != flip[1]) {
				if (!m_flipWarned) {
					ovrn::log("Direct mode: a layer flips one eye but not the other; not shown\n");
					m_flipWarned = true;
				}
				ok = false;
			}
			d.flip_y = flip[0];
			if (!ok) {
				continue;
			}
			if (l == 0 && m_log != NULL) {
				struct xrt_space_relation pred = {};
				xrt_device_get_tracked_pose(m_out.head, XRT_INPUT_GENERIC_HEAD_POSE, display_ns, &pred);
				const struct xrt_pose &r = L.head;
				const struct xrt_pose &q = pred.pose;
				fprintf(m_log,
				        "R,%lld,%lld,%lld,%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f,%.6f,%.6f,%.6f,%.7f,%.7f,%.7f,%.7f\n",
				        (long long)os_monotonic_get_ns(), (long long)frame_id, (long long)display_ns,
				        r.position.x, r.position.y, r.position.z, r.orientation.x, r.orientation.y,
				        r.orientation.z, r.orientation.w, q.position.x, q.position.y, q.position.z,
				        q.orientation.x, q.orientation.y, q.orientation.z, q.orientation.w);
			}
			const int k = prep->n++;
			prep->d[k] = d;
			for (int e = 0; e < 2; e++) {
				prep->xsc[k][e] = NULL;
				xrt_swapchain_reference(&prep->xsc[k][e], xsc[e]);
			}
		}
	}

	void
	destroySetLocked(vr::SharedTextureHandle_t id)
	{
		auto it = m_sets.find(id);
		if (it == m_sets.end()) {
			return;
		}
		for (int i = 0; i < 3; i++) {
			if (it->second.handles[i] != 0) {
				vr::VRIPCResourceManager()->UnrefResource(it->second.handles[i]);
				m_handleToSet.erase(it->second.handles[i]);
			}
			if (it->second.fds[i] >= 0) {
				close(it->second.fds[i]);
			}
		}
		if (it->second.copied) {
			std::vector<uint64_t> dst;
			for (uint64_t i = 0; i < 3; i++) {
				dst.push_back(dstKey(it->second.uid, (uint32_t)i));
			}
			m_vk.forgetImages(std::vector<uint64_t>(it->second.handles, it->second.handles + 3), dst);
		}
		{
			std::lock_guard<std::mutex> comp_lock(m_compMutex);
			xrt_swapchain_reference(&it->second.xsc, NULL);
		}
		std::vector<uint64_t> textures(it->second.handles, it->second.handles + 3);
		m_vk.forget(m_sync.forget(textures));
		m_sets.erase(it);
	}

	//! Sleep until the next display-clock tick after now; returns the tick time.
	int64_t
	waitNextTick()
	{
		const int64_t now = os_monotonic_get_ns();
		const int64_t grid = m_gridNs;
		const int64_t tick = grid + ((now - grid) / m_periodNs + 1) * m_periodNs;
		os_nanosleep(tick - now);
		return tick;
	}

	/*!
	 * Tells SteamVR about each vsync of the steady display clock (Prop_DriverDirectModeSendsVsyncEvents_Bool).
	 * With Monado's compositor, the frame thread sends them paced by Monado's frames; this clock then only runs
	 * while that thread sent none for 100 ms, so SteamVR never waits forever for a vsync to start a frame.
	 */
	/*!
	 * SteamVR's vsync clock with Monado's compositor (Valve's driver direct mode sequence, as ALVR's vsync.rs): a
	 * steady grid on Monado's display timing that doesn't follow the frames. Each declared vsync V is
	 * the vsync lead (m_leadNs: vsync_lead_ns, then learned) before a Monado display time; at V - running_start_ns ("running start") the head pose for the
	 * display time the frame SteamVR starts now will be shown at is submitted, then VsyncEvent with the time until V.
	 */
	void
	clockLoop()
	{
		while (m_running) {
			const int64_t period = m_gridPeriodNs.load() > 0 ? m_gridPeriodNs.load() : m_periodNs;
			const int64_t anchor = m_gridAnchorNs.load();
			const int64_t now = os_monotonic_get_ns();
			int64_t v;
			if (anchor == 0) {
				v = now + running_start_ns + period; // no Monado frame yet: a provisional grid
			} else {
				const int64_t base = anchor - m_leadNs.load();
				// The first grid vsync whose running start is after now: floor division, also when base is ahead
				// of now (truncation skipped a vsync there, audit 6).
				const int64_t x = now + running_start_ns - base;
				const int64_t n = (x >= 0 ? x / period : -((-x + period - 1) / period)) + 1;
				v = base + n * period;
			}
			const int64_t fire = v - running_start_ns;
			if (fire > now) {
				os_nanosleep(fire - now);
			}
			if (!m_running) {
				break;
			}
			const int64_t lead = m_leadNs.load();
			if (m_delayNs.load() == 0 && anchor != 0) {
				// First guess: shown at the display time the vsync stands for (SteamVR's own frames: 12.0 ms after the
				// vsync at a 12 ms lead in 92% of frames, 2026-12-03); then learned (OvrnDelayLearner).
				m_delayNs = lead;
			}
			m_targetAnchorNs = v + lead;
			m_targetNs = v + m_delayNs.load();
			if (on_frame_start) {
				on_frame_start(displayTarget());
			}
			const int64_t t = os_monotonic_get_ns();
			vr::VRServerDriverHost()->VsyncEvent((double)(v - t) / 1e9);
			m_lastVsyncNs = v;
			m_lastFrameVsyncNs = t;
		}
	}

	void
	vsyncLoop()
	{
		pthread_setname_np(pthread_self(), "OVRN vsync");
		if (m_out.xcn != NULL) {
			clockLoop();
			return;
		}
		while (m_running) {
			waitNextTick();
			if (m_out.xcn != NULL && os_monotonic_get_ns() - m_lastFrameVsyncNs.load() < 100000000LL) {
				continue;
			}
			vr::VRServerDriverHost()->VsyncEvent(0.0);
			m_clockVsyncs++;
		}
	}

	/*!
	 * Where a SteamVR frame arrived against the hand-over cut-off (measurement only): while the hand-over thread waited
	 * for it (spare time before the cut-off), after that Monado frame gave up and showed the last one again (late),
	 * or before the thread woke for the next Monado frame.
	 */
	void
	noteArrivalLocked(int64_t now)
	{
		const int64_t v = m_lastVsyncNs.load();
		if (v != 0) {
			m_afterVsyncMs.push_back((now - v) / 1e6);
			const int64_t period = m_gridPeriodNs.load() > 0 ? m_gridPeriodNs.load() : m_periodNs;
			m_leadLearner.addCompose(now - v, period);
			if (learn_lead && now - m_leadUpdateNs >= 1000000000LL) {
				m_leadUpdateNs = now;
				const int64_t lead = m_leadNs.load();
				const int64_t next = m_leadLearner.update(lead, period);
				if (next != lead) {
					// The declared vsync moves earlier by the change: the pose target stays on the same display time.
					m_leadNs = next;
					m_delayNs = m_delayNs.load() + (next - lead);
				}
			}
		}
		if (m_deadlineNs == 0) {
			return;
		}
		if (m_waitingForFrame) {
			m_spareMs.push_back((m_deadlineNs - now) / 1e6);
		} else if (m_lastFrameMissed && now > m_deadlineNs) {
			m_lateMs.push_back((now - m_deadlineNs) / 1e6);
		} else {
			m_beforeWake++;
		}
	}

	void
	summaryLocked(int64_t now)
	{
		if (now - m_summaryNs < 10LL * 1000000000LL) {
			return;
		}
		const double secs = (now - m_summaryNs) / 1e9;
		auto pct = [](std::vector<double> v, double p) -> double {
			if (v.empty()) {
				return NAN;
			}
			std::sort(v.begin(), v.end());
			return v[std::min(v.size() - 1, (size_t)(p * (v.size() - 1) + 0.5))];
		};
		std::vector<double> pred_ms;
		for (float s : m_predictS) {
			pred_ms.push_back(s * 1e3);
		}
		ovrn::log("Direct mode (%.0f s): %d frames (%.1f/s), %.2f layers/frame; Present interval median %.2f p99 %.2f "
		         "ms; pose predicted median %.2f (%.2f-%.2f) ms ahead; %zu image sets; shown %d, wait failures %d; "
		         "pose vs device median %.1f mm / %.2f deg, p99 %.1f mm / %.2f deg; %d clock vsyncs; SteamVR's "
		         "target - display median %+.2f (%+.2f..%+.2f) ms; GPU sync: %d waited (median %.0f us, p99 %.0f "
		         "us), %d timed out, %d without semaphore, %d errors; Present call median %.0f us, max %.0f us; %d "
		         "frames replaced, %d Monado frames without one, %d shown again; labels found %d, unknown %d; pose target delay "
		         "%.2f ms, shown - pose time median %+.2f (p10 %+.2f, p90 %+.2f) ms; GPU copy median %.0f us, p99 %.0f "
		         "us, %d failed; SteamVR frame arrival (hand-over cut-off %.1f ms before display, the wake-up unless waiting): %d while waited for, "
		         "spare median %.2f p10 %.2f p1 %.2f ms; %d after the cut-off (frame shown again), late by median "
		         "%.2f max %.2f ms; %d before the hand-over thread woke; Present - declared vsync median %+.2f p90 "
		         "%+.2f p99 %+.2f ms\n",
		         secs, m_frames, m_frames / secs, m_frames ? (double)m_layerSum / m_frames : 0.0,
		         pct(m_presentGapsMs, 0.5), pct(m_presentGapsMs, 0.99), pct(pred_ms, 0.5), pct(pred_ms, 0.01),
		         pct(pred_ms, 0.99), m_sets.size(), m_submitted, m_waitFails, pct(m_errMm, 0.5),
		         pct(m_errDeg, 0.5), pct(m_errMm, 0.99), pct(m_errDeg, 0.99), m_clockVsyncs.exchange(0),
		         pct(m_targetErrMs, 0.5), pct(m_targetErrMs, 0.01), pct(m_targetErrMs, 0.99), m_syncStates[1],
		         pct(m_syncWaitUs, 0.5), pct(m_syncWaitUs, 0.99), m_syncStates[2], m_syncStates[3],
		         m_syncStates[4], pct(m_presentCallUs, 0.5), pct(m_presentCallUs, 1.0), m_replaced, m_missed,
		         m_repeated, m_labelFound, m_labelUnknown, m_delayNs.load() / 1e6, pct(m_delayErrMs, 0.5), pct(m_delayErrMs, 0.1),
		         pct(m_delayErrMs, 0.9), pct(m_copyUs, 0.5), pct(m_copyUs, 0.99), m_copyFails,
		         handoff_wait ? handoff_margin_ns / 1e6 : m_leadLearner.wakeNs() / 1e6, (int)m_spareMs.size(), pct(m_spareMs, 0.5), pct(m_spareMs, 0.1),
		         pct(m_spareMs, 0.01), (int)m_lateMs.size(), pct(m_lateMs, 0.5), pct(m_lateMs, 1.0), m_beforeWake,
		         pct(m_afterVsyncMs, 0.5), pct(m_afterVsyncMs, 0.9), pct(m_afterVsyncMs, 0.99));
		// A second line: the summary above is near the log's 1024-character line (ovrn_log.hpp), which cut these off.
		ovrn::log("Direct mode timing (%.0f s): %d displays skipped by Monado; vsync lead %.2f ms (%s, wanted %.2f, "
		         "needed %.2f: wake-up %.2f before display, compose p99 %.2f, GPU ready p99 %.2f, copy p99 %.2f); pose "
		         "delay from %d first images (%d of SteamVR's own), pipeline %+.2f ms, largest group %.0f%%\n",
		         secs, m_monadoSkips, m_leadNs.load() / 1e6, learn_lead ? "learned" : "fixed",
		         m_leadLearner.wantNs() / 1e6, m_leadLearner.needNs() / 1e6, m_leadLearner.wakeNs() / 1e6,
		         m_leadLearner.composeNs() / 1e6, m_leadLearner.readyNs() / 1e6, m_leadLearner.copyNs() / 1e6,
		         m_firstImages, m_labelOwn, m_delayLearner.pipelineNs() / 1e6, m_delayLearner.share() * 100.0);
		m_firstImages = 0;
		m_labelOwn = 0;
		m_monadoSkips = 0;
		m_spareMs.clear();
		m_lateMs.clear();
		m_beforeWake = 0;
		m_afterVsyncMs.clear();
		m_copyUs.clear();
		m_copyFails = 0;
		m_labelFound = 0;
		m_labelUnknown = 0;
		m_delayErrMs.clear();
		m_presentCallUs.clear();
		m_replaced = 0;
		m_missed = 0;
		m_repeated = 0;
		m_targetErrMs.clear();
		m_syncWaitUs.clear();
		for (int &c : m_syncStates) {
			c = 0;
		}
		m_submitted = 0;
		m_waitFails = 0;
		m_errMm.clear();
		m_errDeg.clear();
		if (m_log != NULL) {
			fflush(m_log);
		}
		m_summaryNs = now;
		m_frames = 0;
		m_layerSum = 0;
		m_presentGapsMs.clear();
		m_predictS.clear();
	}

	static void
	matrix_to_quat(const vr::HmdMatrix34_t &m, float q[4])
	{
		const float tr = m.m[0][0] + m.m[1][1] + m.m[2][2];
		float x, y, z, w;
		if (tr > 0.0f) {
			float s = sqrtf(tr + 1.0f) * 2.0f;
			w = 0.25f * s;
			x = (m.m[2][1] - m.m[1][2]) / s;
			y = (m.m[0][2] - m.m[2][0]) / s;
			z = (m.m[1][0] - m.m[0][1]) / s;
		} else if (m.m[0][0] > m.m[1][1] && m.m[0][0] > m.m[2][2]) {
			float s = sqrtf(1.0f + m.m[0][0] - m.m[1][1] - m.m[2][2]) * 2.0f;
			w = (m.m[2][1] - m.m[1][2]) / s;
			x = 0.25f * s;
			y = (m.m[0][1] + m.m[1][0]) / s;
			z = (m.m[0][2] + m.m[2][0]) / s;
		} else if (m.m[1][1] > m.m[2][2]) {
			float s = sqrtf(1.0f + m.m[1][1] - m.m[0][0] - m.m[2][2]) * 2.0f;
			w = (m.m[0][2] - m.m[2][0]) / s;
			x = (m.m[0][1] + m.m[1][0]) / s;
			y = 0.25f * s;
			z = (m.m[1][2] + m.m[2][1]) / s;
		} else {
			float s = sqrtf(1.0f + m.m[2][2] - m.m[0][0] - m.m[1][1]) * 2.0f;
			w = (m.m[1][0] - m.m[0][1]) / s;
			x = (m.m[0][2] + m.m[2][0]) / s;
			y = (m.m[1][2] + m.m[2][1]) / s;
			z = 0.25f * s;
		}
		q[0] = x;
		q[1] = y;
		q[2] = z;
		q[3] = w;
	}

	std::mutex m_mutex;
	std::map<vr::SharedTextureHandle_t, Set> m_sets;                           //!< by the set's first handle
	std::map<vr::SharedTextureHandle_t, vr::SharedTextureHandle_t> m_handleToSet; //!< any handle -> first
	FILE *m_log = NULL;
	std::atomic<bool> m_running{false};
	std::thread m_vsyncThread;
	std::thread m_truthThread;
	int64_t m_periodNs = 11111111;
	int64_t m_gridNs = 0;
	int m_layers = 0;

	// 10 s summary
	int64_t m_summaryNs = 0;
	int64_t m_lastPresentNs = 0;
	int m_frames = 0;
	int m_layerSum = 0;
	std::vector<double> m_presentGapsMs;
	std::vector<float> m_predictS;
	std::vector<double> m_errMm, m_errDeg;
	int m_submitted = 0;
	int m_waitFails = 0;
	std::atomic<int64_t> m_lastPresentAt{0};
	std::atomic<int64_t> m_displayAt{0}; //!< displayTarget()
	std::string m_logPath;                //!< the log path without .csv (for captures)
	bool m_captured = false;
	int64_t m_multiLayerSinceNs = 0;
	ovrn_steamvr_sync::Sync m_sync;
	OvrnVkWait m_vk;
	int m_syncStates[5] = {0, 0, 0, 0, 0};
	std::vector<double> m_syncWaitUs;
	int64_t m_monadoPeriodNs = 0;
	int64_t m_lastSubmitNs = 0;              //!< layer 0's SubmitLayer time of the current frame
	float m_lastPredictS = 0.0f;             //!< and SteamVR's prediction (s from then)
	std::vector<double> m_targetErrMs;
	std::atomic<int> m_clockVsyncs{0}; //!< vsync events from the steady clock (not Monado's frames)

	// Output to Monado's compositor
	Output m_out;
	Layer m_layerBuf[kMaxLayers];
	int64_t m_frameId = -1; //!< the frame thread's current Monado frame
	int64_t m_displayNs = 0;
	std::thread m_frameThread;
	std::condition_variable m_frameCv;
	Pending m_pending = {};              //!< the newest presented frame not taken by the frame thread yet
	std::atomic<int64_t> m_lastFrameVsyncNs{0};
	int m_replaced = 0;                  //!< presented frames replaced before the frame thread took them
	int m_missed = 0;                    //!< Monado frames SteamVR delivered no frame for in time
	// SteamVR frame arrival vs the hand-over cut-off (measurement only, m_mutex).
	int64_t m_deadlineNs = 0;            //!< the hand-over cut-off of the Monado frame being handled
	bool m_waitingForFrame = false;      //!< the hand-over thread waits for a SteamVR frame now
	bool m_lastFrameMissed = false;      //!< that Monado frame got no SteamVR frame (shown again)
	std::vector<double> m_spareMs;       //!< arrived while waited for: ms before the cut-off
	std::vector<double> m_lateMs;        //!< arrived after its Monado frame gave up: ms after the cut-off
	int m_beforeWake = 0;                //!< arrived before the hand-over thread woke for its Monado frame
	std::vector<double> m_afterVsyncMs;  //!< Present - the vsync declared to SteamVR
	int m_repeated = 0;                  //!< Monado frames given the last frame again (repeatLast)
	std::vector<double> m_presentCallUs; //!< time spent in Present (SteamVR's thread)
	OvrnFrameRecorder m_rec;             //!< OVRN_FRAME_LOG
	std::vector<double> m_copyUs;        //!< GPU copy time per frame
	int m_copyFails = 0;
	int m_syncDropped = 0; //!< frames not shown because their write didn't finish in time
	uint64_t m_lastDstKey = 0;           //!< for tests: the last copy destination of layer 0's left eye
	uint64_t m_lastSrcKey = 0;           //!< and its source (SteamVR's image)
	uint64_t m_setUid = 0;
	bool m_flipWarned = false;
	ovrn::XrLink m_xrLink;               //!< (under m_compMutex) gameRoomLocked
	bool m_gameRoom = false;             //!< (under m_compMutex) a mixed reality game wants the room
	int64_t m_alphaProbeNs = 0;          //!< (frame thread) probeAlpha
	int m_keyLogs = 0;                   //!< (frame thread) lookForKey
	bool m_keyWas = false;
	Prepared m_last;                     //!< the last frame shown, for repeatLast (under m_compMutex)
	std::mutex m_compMutex;              //!< serializes calls into Monado's compositor (never held with m_mutex
	                                     //!< taken after it: m_mutex -> m_compMutex only)

public:
	//! For tests: the pixels instead of the GPU's (lookForKey).
	std::function<bool(std::vector<uint8_t> *)> test_pixels;

	//! OVRN_DIRECT_MODE_COPY (default on): copy SteamVR's images into Monado's own swapchains (see importLocked).
	bool copy_mode = true;

	//! For tests: the first pixel (RGBA8) of the image Monado was last given for layer 0's left eye.
	bool
	readLastOutputPixel(uint8_t out[4])
	{
		uint64_t key;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			key = m_lastDstKey;
		}
		return key != 0 && m_vk.readFirstPixel(key, out);
	}

	//! For tests: the first pixel of SteamVR's image that was copied into it.
	bool
	readLastSourcePixel(uint8_t out[4])
	{
		uint64_t key;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			key = m_lastSrcKey;
		}
		return key != 0 && m_vk.readFirstSourcePixel(key, out);
	}

	//! For tests: SteamVR frames since the last summary that arrived while waited for, late, before the wake-up.
	void
	testArrivals(int *spare, int *late, int *before_wake)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		*spare = (int)m_spareMs.size();
		*late = (int)m_lateMs.size();
		*before_wake = m_beforeWake;
	}

	//! For tests: the median of the last shown - pose time errors (ms), NAN if none.
	double
	recentDelayErrMs()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		std::vector<double> v(m_recentErrMs.begin(), m_recentErrMs.end());
		if (v.empty()) {
			return NAN;
		}
		std::sort(v.begin(), v.end());
		return v[v.size() / 2];
	}

private:
	static uint64_t
	dstKey(uint64_t set_uid, uint32_t index)
	{
		return (set_uid << 2) | index;
	}

	/*!
	 * For copied sets: takes a Monado swapchain image for every image of @p p (Monado's acquire/wait/release), copies
	 * SteamVR's image into it on the GPU (OvrnVkWait::copy: waits on the writes, acquire/release barriers) and fills
	 * p.dstIndex. The GPU waits only on writes the CPU already saw finish (@p sync_state 1), so a stuck write can't
	 * stall the GPU. False if a copy failed (the frame isn't shown).
	 */
	bool
	copyLayers(Pending &p, int sync_state)
	{
		struct Item
		{
			int l, e;
			struct xrt_swapchain *xsc;
			OvrnVkWait::CopyJob job;
			uint32_t di;
			bool acquired;
			uint64_t uid;
			vr::SharedTextureHandle_t first; //!< the set's key in m_sets
		};

		std::vector<Item> items;
		for (int l = 0; l < kMaxLayers; l++) {
			p.dstIndex[l][0] = p.dstIndex[l][1] = -1;
		}
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			for (int l = 0; l < p.n; l++) {
				for (int e = 0; e < 2; e++) {
					auto it = m_handleToSet.find(p.layers[l].tex[e]);
					if (it == m_handleToSet.end() || !m_sets[it->second].copied) {
						continue;
					}
					Set &set = m_sets[it->second];
					int src_fd = -1;
					for (int i = 0; i < 3; i++) {
						if (set.handles[i] == p.layers[l].tex[e] && set.fds[i] >= 0) {
							src_fd = dup(set.fds[i]);
						}
					}
					Item item = {};
					item.l = l;
					item.e = e;
					item.uid = set.uid;
					item.first = it->second;
					xrt_swapchain_reference(&item.xsc, set.xsc);
					item.job = {p.layers[l].tex[e], src_fd, 0, -1, set.desc.nWidth, set.desc.nHeight,
					            set.desc.nFormat};
					items.push_back(item);
				}
			}
		}
		if (items.empty()) {
			return true;
		}
		bool ok = true;
		std::vector<OvrnVkWait::CopyJob> jobs;
		for (Item &it : items) {
			it.acquired = false;
			if (!ok || xrt_swapchain_acquire_image(it.xsc, &it.di) != XRT_SUCCESS) {
				ok = false;
				continue;
			}
			it.acquired = true; // released below whatever happens (audit 2: a failed wait leaked the index)
			if (xrt_swapchain_wait_image(it.xsc, m_periodNs, it.di) != XRT_SUCCESS) {
				ok = false;
				continue;
			}
			struct xrt_swapchain_native *xscn = (struct xrt_swapchain_native *)it.xsc;
			it.job.dst_key = dstKey(it.uid, it.di);
			it.job.dst_fd = dup(xscn->images[it.di].handle);
			jobs.push_back(it.job); // copy() now owns both fds
			it.job.src_fd = -1;
			it.job.dst_fd = -1;
		}
		int64_t gpu_ns = 0;
		if (ok) {
			std::vector<OvrnVkWait::CopyWait> waits;
			if (sync_state == 1) {
				for (int k = 0; k < p.nWaits; k++) {
					waits.push_back({p.waits[k].sem, p.waits[k].value});
				}
			}
			if (test_copy) {
				for (OvrnVkWait::CopyJob &j : jobs) { // tests: no GPU, the fds aren't images
					close(j.src_fd);
					close(j.dst_fd);
				}
				ok = test_copy();
			} else {
				ok = m_vk.copy(jobs, waits, (uint64_t)m_periodNs, &gpu_ns) == OvrnVkWait::kReached;
			}
		} else {
			for (OvrnVkWait::CopyJob &j : jobs) { // not handed to copy(): close both (audit 7)
				close(j.src_fd);
				close(j.dst_fd);
			}
		}
		for (Item &it : items) {
			if (it.job.src_fd >= 0) {
				close(it.job.src_fd);
			}
			if (it.acquired) {
				xrt_swapchain_release_image(it.xsc, it.di);
				if (ok) {
					p.dstIndex[it.l][it.e] = (int)it.di;
				}
			}
		}
		std::lock_guard<std::mutex> lock(m_mutex);
		for (Item &it : items) {
			auto st = m_sets.find(it.first);
			if (st == m_sets.end() || st->second.uid != it.uid) {
				// The set was destroyed during the copy: its images were re-cached under its keys (audit 4).
				std::vector<uint64_t> dst;
				for (uint32_t i = 0; i < 3; i++) {
					dst.push_back(dstKey(it.uid, i));
				}
				m_vk.forgetImages({it.job.src_key}, dst);
				ok = false;
			} else if (ok && it.l == 0 && it.e == 0) {
				m_lastDstKey = dstKey(it.uid, it.di);
				m_lastSrcKey = it.job.src_key;
			}
			std::lock_guard<std::mutex> comp_lock(m_compMutex);
			xrt_swapchain_reference(&it.xsc, NULL);
		}
		if (ok) {
			m_copyUs.push_back(gpu_ns / 1e3);
			m_leadLearner.addCopy(gpu_ns);
		}
		return ok;
	}
	static constexpr int kHist = 16;
	struct Hist
	{
		int64_t target = 0; //!< display time it was predicted for
		int64_t anchor = 0; //!< the display time the vsync it was handed out at stands for (0: unknown)
		double p[3] = {0, 0, 0};
		double q[4] = {0, 0, 0, 1};
	};
	Hist m_hist[kHist];                  //!< the last frame poses handed to SteamVR (driver space)
	int m_histPos = 0;
	std::atomic<int64_t> m_delayNs{0};   //!< SteamVR's pipeline delay, added to the pose target
	std::atomic<int64_t> m_targetNs{0};  //!< displayTarget() of the current frame
	std::atomic<int64_t> m_targetAnchorNs{0}; //!< the display time the current frame's vsync stands for
	std::atomic<int64_t> m_leadNs{12000000};  //!< the vsync lead in use (vsync_lead_ns, then learned)
	OvrnDelayLearner m_delayLearner;          //!< (frame thread, m_mutex)
	OvrnLeadLearner m_leadLearner;            //!< (m_mutex)
	int64_t m_leadUpdateNs = 0;
	int64_t m_lastDisplayNs = 0; //!< (frame thread) the last Monado display time
	int m_monadoSkips = 0;       //!< displays Monado's pacing skipped (no frame of ours for them)
	int64_t m_lastAppTarget = 0, m_lastOwnTarget = 0; //!< the last pose learned from, per source
	int m_firstImages = 0, m_labelOwn = 0;
	std::atomic<int64_t> m_gridAnchorNs{0}; //!< a recent Monado display time (its vblank grid)
	std::atomic<int64_t> m_gridPeriodNs{0}; //!< Monado's display period
	std::atomic<int64_t> m_lastVsyncNs{0};  //!< the last vsync declared to SteamVR

public:
	//! Declared vsync = Monado display time - this: SteamVR's frame must reach Monado before its compositor starts
	//! (~7 ms before display, measured 2026-11-18) after SteamVR composes (~2.2 ms after the event) and the GPU wait
	//! and copy (~2.3 ms). The start value; learned from SteamVR's arrivals (OvrnLeadLearner) unless learn_lead is off
	//! (OVRN_DIRECT_MODE_VSYNC_LEAD_MS keeps it fixed).
	int64_t vsync_lead_ns = 12000000;
	bool learn_lead = true;
	//! Wait for SteamVR's frame after Monado's wake-up until handoff_margin_ns before display (until 2026-12-03; off:
	//! taken at the wake-up, see frameLoop).
	bool handoff_wait = false;
	//! "Running start": how long before the declared vsync the pose and VsyncEvent are sent (ALVR: 2 ms).
	int64_t running_start_ns = 2000000;
	//! The hand-over thread waits for a new SteamVR frame until this long before Monado's display time.
	int64_t handoff_margin_ns = 8000000;
	//! PostPresent holds until the next declared vsync (OVRN_DIRECT_MODE_HOLD, default on).
	bool hold = true;
	//! OVRN_DIRECT_MODE_LAYERS: hand Monado only the first this many of SteamVR's layers (1: the scene only, no
	//! dashboard/overlay layer; for isolating the overlay).
	int max_layers = kMaxLayers;
	//! Tests only: delay the hand-over thread per frame.
	int64_t test_handover_delay_ns = 0;
	//! Tests only: stands in for the GPU copy into Monado's swapchains (copy mode without a GPU); returns whether the
	//! copy finished. Set before start().
	std::function<bool()> test_copy;

private:
	int m_labelFound = 0, m_labelUnknown = 0;
	std::vector<double> m_delayErrMs;
	std::vector<double> m_recentErrMs; //!< tests: the last 30 shown - pose time errors

public:

private:
	/*!
	 * Which of the last frame poses @p world is (SteamVR passes our poses through unchanged, apart from float rounding
	 * in its 3x4 matrix: ~4e-8 in the quaternion dot product), -1 if none. The closest one within float tolerance.
	 */
	int
	findHistLocked(const struct xrt_pose &world) const
	{
		int best = -1;
		double best_score = 1e30;
		for (int n = 1; n <= kHist; n++) {
			const int k = (m_histPos + kHist - n) % kHist;
			const Hist &h = m_hist[k];
			if (h.target == 0) {
				continue;
			}
			const double dot = fabs(h.q[0] * world.orientation.x + h.q[1] * world.orientation.y +
			                        h.q[2] * world.orientation.z + h.q[3] * world.orientation.w);
			const double dx = h.p[0] - world.position.x, dy = h.p[1] - world.position.y,
			             dz = h.p[2] - world.position.z;
			const double d2 = dx * dx + dy * dy + dz * dz;
			if (1.0 - dot < 1e-6 && d2 < 1e-10) {
				const double score = (1.0 - dot) + d2 * 1e4;
				if (score < best_score) {
					best_score = score;
					best = k;
				}
			}
		}
		return best;
	}

	//! vrcompositor's own images keep SteamVR's label (it draws them itself, with that pose).
	static bool
	isCompositorPid(uint32_t pid)
	{
		char path[64], comm[64] = {};
		snprintf(path, sizeof(path), "/proc/%u/comm", pid);
		FILE *f = fopen(path, "r");
		if (f == NULL) {
			return false;
		}
		const bool ok = fgets(comm, sizeof(comm), f) != NULL;
		fclose(f);
		return ok && strncmp(comm, "vrcompositor", 12) == 0;
	}
};

#endif // _WIN32
