// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Room recognition from the PS VR2's RelocPre packets (see ovrn_reloc.hpp).
 * @ingroup st_ovrn
 */

#include "ovrn_reloc.hpp"
#include "ovrn_floor.hpp"
#include "ovrn_room_log.hpp"
#include "os/os_rename.h"

#include <opencv2/calib3d.hpp>
#include <opencv2/core.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

#ifndef _WIN32
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include <pthread.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

// The replay tool (no SteamVR) builds with OVRN_RELOC_LOG_STDERR.
#ifdef OVRN_RELOC_LOG_STDERR
#define RLOG(...) fprintf(stderr, __VA_ARGS__)
#else
#define RLOG(...) ovrd_log(__VA_ARGS__)
#endif

namespace ovrn {
namespace {

using M3 = cv::Matx33d;
using M4 = cv::Matx44d;
using V3 = cv::Vec3d;

/*
 * RelocPre transfer layout (Sony's driver's copy of it and recordings, 2026-12-02): a 0x2C byte header, then the
 * packet; at packet + 0x36E68 the 640x640 picture, at packet + 0x9AE68 the camera: i32 camera id, then floats (index
 * from there) 2..10 the pinhole matrix K, 60..62 pose B's position, 63..71 its rotation (row major, reference -> world).
 */
constexpr size_t kHeader = 0x2c;
constexpr size_t kImage = 0x36e68;
constexpr int kSide = 640;
constexpr size_t kTail = 0x9ae68;
constexpr size_t kNeeded = kHeader + kTail + 72 * 4;

/*
 * Each camera's mount on pose B's reference (camera -> reference, OpenCV camera axes), fitted to the 2026-12-02 19:14
 * session's packet pairs (rotation 1.8 deg on the other session; cameras 0 and 1 7.9 cm apart as the factory's stereo
 * baseline). Measured on one headset (serial ...976): to come from the factory calibration later.
 */
struct Mount
{
	double r[9];
	double t[3];
};
constexpr Mount kMount[4] = {
    {{0.999570, -0.019882, 0.021533, 0.019908, 0.999801, -0.001013, -0.021509, 0.001441, 0.999768}, {0.0168, -0.0024, 0.0141}},
    {{0.999426, -0.013967, 0.030871, 0.013901, 0.999901, 0.002342, -0.030901, -0.001911, 0.999521}, {0.0972, 0.0002, 0.0066}},
    {{0.459100, -0.305318, -0.834271, 0.193062, 0.950933, -0.241771, 0.867153, -0.050069, 0.495519}, {-0.0042, -0.0589, -0.0036}},
    {{0.428803, 0.215283, 0.877372, -0.095337, 0.976551, -0.193025, -0.898353, -0.000876, 0.439273}, {0.0816, -0.0777, 0.0514}},
};
/*
 * L's rotation (pose B's reference -> head) in H = S * B * L: the same in both 2026-12-02 sessions to 0.08 deg. Its
 * position (a few cm) is fitted each session with S.
 */
constexpr double kL[9] = {0.999592, 0.000320, 0.028574, -0.007005, -0.966682, 0.255885, 0.027703, -0.255980, -0.966285};
//! A packet's pose belongs to the head pose this long before it arrived (fitted: 90 ms in both sessions).
constexpr int64_t kLagNs = 90 * 1000 * 1000;
//! Faster head turns blur the pictures: pose error 0.7 deg below 20 deg/s, 2.6 deg above 100 deg/s.
constexpr double kSlowDegPerS = 50.0;
#ifndef OVRN_RELOC_NEED_LOCATED
#define OVRN_RELOC_NEED_LOCATED 12
#endif
constexpr int kNeedLocated = OVRN_RELOC_NEED_LOCATED;
/*!
 * Fewer packets will do when they agree more tightly: 8 within 2 deg. A desk session (2026-12-02 21:41) against a map
 * with desk views located 10 within 1.5 deg in its 42 s, and that answer agreed to 0.6 deg with the turn measured
 * directly between two desk sessions' pictures; a session's scattered matches against a map without its views
 * (17-35 deg) stay far from 2 deg.
 */
constexpr int kNeedLocatedTight = 8;
//! Below this many located packets the answer is their median, not the joint fit (see try_recognise).
constexpr size_t kJointFitPackets = 20;
constexpr double kTightSpreadDeg = 2.0;
constexpr size_t kMaxPoints = 120000;
//! The saved map with every session's points added (oldest dropped past this).
constexpr size_t kMaxMapPoints = 250000;
/*!
 * A session's points join the saved map only if its recognition met the bar the room is placed with (a wrong one would
 * spoil the map). 30 / 2.0 deg refused both 2026-12-02 replays against a map built while drawing (20 and 28 located):
 * that map matched in ~50 s, one from looking around in 10 s, so the map has to grow.
 */
constexpr size_t kMergeLocated = (size_t)kNeedLocated;
constexpr double kMergeSpreadDeg = 2.5;
constexpr int kRecent = 10;
/*!
 * The headset pose link must have this many packets (5 s) before the room is placed. With the plain fit 50 put it 7 cm
 * off in height; the robust fit (fit_S) got within 2 cm from 50 (2026-12-02 replay), and refinement corrects more than
 * 2 deg / 5 cm afterwards. 150 (15 s) made the user wait 20 s for the room (20:46 headset run).
 */
constexpr size_t kNeedPairs = 50;
//! After the first answer, refit with every this many more located packets; hand over again when it moves this much.
constexpr int kRefitEvery = 20;
constexpr double kMoveDeg = 2.0, kMoveM = 0.05; // below: the scatter (1-1.5 deg), not a correction
//! No more than this many located packets (the refit's cost grows with them).
constexpr size_t kMaxLocated = 300;
/*!
 * A fit worse than this (median reprojection) isn't handed over. About 8.5 px is this method's normal level (offline 9 px
 * with the two directions agreeing to 0.2 deg, 2026-12-02): the per-packet poses scatter by a degree or two.
 */
constexpr double kMaxReprojPx = 12.0;
//! While mapping only (recognised or nothing to recognise): at most this many packets a second, it's a background job.
#ifndef OVRN_RELOC_MAP_RATE
#define OVRN_RELOC_MAP_RATE 6.0
#endif
constexpr double kMapRate = OVRN_RELOC_MAP_RATE;
/*!
 * Views already dealt with. A head that stays in one place keeps sending the same few pictures, and each one cost its
 * SIFT and matching all session long, for points the map has or a search that had just failed (2026-12-11: 42% of a
 * core without a saved map, 66% with one that doesn't match; 97% live on 2026-12-06). A view is a camera place and
 * direction, the same within kViewM and kViewDeg:
 * - the map takes kMapPerView pictures of each (points need two pictures 4 cm apart, the neighbouring views give more);
 * - searched without finding the room kFailsPerView times, it is tried again every kRetryNs (the light changes, or
 *   somebody moves);
 * - once the room is recognised, kLocatedPerView pictures of a view refine the answer, more of the same don't.
 */
#ifndef OVRN_RELOC_MAP_PER_VIEW
#define OVRN_RELOC_MAP_PER_VIEW 6
#endif
constexpr double kViewM = 0.10, kViewDeg = 10.0;
constexpr int kMapPerView = OVRN_RELOC_MAP_PER_VIEW;
constexpr int kFailsPerView = 3;
constexpr int kLocatedPerView = 10;
constexpr int64_t kRetryNs = 10LL * 1000 * 1000 * 1000;
/*!
 * Pose B is the headset's own tracking frame, which restarts when the headset's tracking resets (the driver carries the
 * head pose over those, so games and the pose link's head side don't jump; pose B does). A step of B faster than a head
 * moves is a new frame: this session's map points and the pose link start over, or they mix the two frames. 2026-12-04
 * 00:57: five resets in the first 14 s (0.34-0.73 m steps, the headset lying unworn) put the session's map together
 * across them; the pose link went from 0.4 cm (good) to 46 cm, and that map, saved with the playspace drawn then,
 * replaced the working one (250,000 points, located in most sessions) with 96,780 points nothing located against in
 * any session after it.
 */
constexpr double kFrameResetM = 0.25, kFrameResetMps = 2.5;
/*!
 * How much contrast makes a feature. OpenCV's 0.04 is for daylight pictures: in the user's dark room (a middle brightness of 29
 * of 255, 2026-12-25 14:17) it left 2 features in a picture without the monitor, this 295, and 88% of the pictures were then
 * located without it (the recording's second half in a map of its first). A bright room has more than enough either way: the
 * clearest OVRN_RELOC_FEATURES are kept.
 */
constexpr double kContrast = 0.006;
//! Map points this close together are one spot of the room; so many of the nearest are looked at for another one.
constexpr double kSpotM = 0.10;
constexpr int kSpotLooks = 20;
//! Map files: version 1 raw SIFT descriptors, version 2 RootSIFT (x255).
constexpr char kMagic1[8] = {'O', 'V', 'R', 'N', 'M', 'A', 'P', '1'};
constexpr char kMagic[8] = {'O', 'V', 'R', 'N', 'M', 'A', 'P', '2'};
#ifndef OVRN_RELOC_FEATURES
#define OVRN_RELOC_FEATURES 3000
#endif
#ifndef OVRN_RELOC_QUERY_RATIO
#define OVRN_RELOC_QUERY_RATIO 0.8
#endif
#ifndef OVRN_RELOC_MIN_INLIERS
#define OVRN_RELOC_MIN_INLIERS 15
#endif

/*!
 * RootSIFT (Arandjelovic & Zisserman 2012): each SIFT descriptor L1-normalised, square-rooted, x255 so it still fits a
 * byte. Euclidean distance on it is the Hellinger kernel on SIFT, which matches better across changes of viewpoint;
 * the user's seated sessions didn't match a map built standing (2026-12-02 21:16-21:41).
 */
void
root_sift(cv::Mat &d)
{
	for (int r = 0; r < d.rows; r++) {
		float *p = d.ptr<float>(r);
		double sum = 0;
		for (int c = 0; c < d.cols; c++) {
			sum += std::abs(p[c]);
		}
		const double k = sum > 0 ? 1.0 / sum : 0.0;
		for (int c = 0; c < d.cols; c++) {
			p[c] = (float)(255.0 * std::sqrt(std::abs(p[c]) * k));
		}
	}
}

/*!
 * Leaves out what is on something lit by itself, a screen or a lamp: its content isn't the room's. In a dark room the monitor
 * had most of the clear points, the saved map was mostly its text, and with other text on it no picture was located any more
 * (the user's map of 2026-12-24 against 171 pictures of 2026-12-25: none). The same limit as psvr2_room_hold.cpp's: brighter
 * than so many times the picture's middle brightness, and so much more, anywhere in what the feature is made from.
 */
void
leave_out_lit(const cv::Mat &img, std::vector<cv::KeyPoint> &kps)
{
	constexpr float kLit = 3.0f, kLitMore = 12.0f;
	constexpr float kLeastReach = 12.0f; // px
	std::vector<uint8_t> px(img.datastart, img.dataend);
	std::nth_element(px.begin(), px.begin() + (long)px.size() / 2, px.end());
	const double limit = kLit * px[px.size() / 2] + kLitMore;
	cv::Mat soft;
	cv::blur(img, soft, cv::Size(3, 3)); // one bright pixel is noise
	const cv::Rect all(0, 0, img.cols, img.rows);
	kps.erase(std::remove_if(kps.begin(), kps.end(),
	                         [&](const cv::KeyPoint &kp) {
		                         const int r = (int)std::max(kLeastReach, kp.size);
		                         const cv::Rect at((int)kp.pt.x - r, (int)kp.pt.y - r, 2 * r + 1, 2 * r + 1);
		                         double most = 0;
		                         cv::minMaxLoc(soft(at & all), nullptr, &most);
		                         return most > limit;
	                         }),
	          kps.end());
}

M4
make(const M3 &R, const V3 &t)
{
	M4 T = M4::eye();
	for (int r = 0; r < 3; r++) {
		for (int c = 0; c < 3; c++) {
			T(r, c) = R(r, c);
		}
		T(r, 3) = t[r];
	}
	return T;
}
M3
rot(const M4 &T)
{
	return M3(T(0, 0), T(0, 1), T(0, 2), T(1, 0), T(1, 1), T(1, 2), T(2, 0), T(2, 1), T(2, 2));
}
V3
pos(const M4 &T)
{
	return V3(T(0, 3), T(1, 3), T(2, 3));
}
M4
inv(const M4 &T)
{
	const M3 Rt = rot(T).t();
	return make(Rt, -(Rt * pos(T)));
}
V3
apply(const M4 &T, const V3 &p)
{
	return rot(T) * p + pos(T);
}
double
angle_deg(const M3 &R)
{
	return std::acos(std::clamp((cv::trace(R) - 1.0) / 2.0, -1.0, 1.0)) * 180.0 / M_PI;
}
//! Rotation about +Y (positive turns left), as ovrd_room_quat_from_yaw.
M3
yaw_mat(double a)
{
	const double c = std::cos(a), s = std::sin(a);
	return M3(c, 0, s, 0, 1, 0, -s, 0, c);
}
double
yaw_of(const M3 &R)
{
	return std::atan2(R(0, 2), R(2, 2));
}
M4
mount(int cam)
{
	const Mount &m = kMount[cam];
	return make(M3(m.r), V3(m.t[0], m.t[1], m.t[2]));
}
M4
from_pose(const xrt_pose &p)
{
	const double x = p.orientation.x, y = p.orientation.y, z = p.orientation.z, w = p.orientation.w;
	const M3 R(1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 2 * (x * y + z * w),
	           1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 2 * (x * z - y * w), 2 * (y * z + x * w),
	           1 - 2 * (x * x + y * y));
	return make(R, V3(p.position.x, p.position.y, p.position.z));
}
double
median(std::vector<double> v)
{
	if (v.empty()) {
		return 0;
	}
	std::nth_element(v.begin(), v.begin() + (long)v.size() / 2, v.end());
	return v[v.size() / 2];
}

struct Packet
{
	int cam = -1;
	uint32_t ts = 0;
	int64_t host_ns = 0;
	M3 K;
	M4 B;
	std::vector<uint8_t> img;
	uint32_t frame = 0; //!< pose B's frame (see kFrameResetM): packets of different frames don't mix
};

struct Key
{
	M4 C; //!< camera -> session (pose B's) frame
	M3 K;
	std::vector<cv::Point2f> kp;
	cv::Mat desc;
};

//! A camera place and direction this session has had pictures from (see kViewM).
struct View
{
	M4 C; //!< camera -> session (pose B's) frame, of its first picture
	int mapped = 0, failed = 0, located = 0;
	int64_t failed_ns = 0; //!< the latest search from here that didn't locate it
};

//! One located packet: what's needed to refit with all of them.
struct Located
{
	M4 C_B; //!< camera -> this session's B frame
	M3 K;
	std::vector<cv::Point2f> uv;
	std::vector<cv::Point3f> X; //!< saved frame
	M4 W;                        //!< saved frame -> camera (PnP)
};

class Impl final : public RoomRecognition
{
public:
	Impl(std::string path, HeadAt head, Recognised done, Restarts restarts, Floor floor)
	    : m_path(std::move(path)), m_head(std::move(head)), m_done(std::move(done)), m_restarts(std::move(restarts)),
	      m_floor(std::move(floor))
	{
		/*
		 * OpenCV single-threaded in the SteamVR server. Its parallel loops (TBB here) spread each picture's SIFT over a
		 * worker per core: 23 threads at normal priority (the worker's nice +10 doesn't reach them) that spin between
		 * the many small loops. Measured 2026-12-06: SIFT(3000) on a 640x640 picture took 21.6 ms but 289 ms of CPU
		 * with OpenCV's default threads, 55.6 ms / 55 ms single-threaded; live, room recognition looking for the room
		 * (10 pictures a second, all session when it doesn't match) cost vrserver 250% of a core and ~90,000 forced
		 * thread switches a second, beside the game. 55.6 ms still keeps up with the pictures (the worker takes the
		 * newest). OpenCV's thread count is the process's (its TBB arena ignores the caller's), so this covers the
		 * hand tracking too: replayed (camera-20261128-233422), it processed all 1652 of 1652 frames either way, tracked
		 * the same and used 3.72 instead of 3.79 cores (its work is in its own inference threads, not OpenCV's loops).
		 */
		cv::setNumThreads(1);
		m_sift = cv::SIFT::create(OVRN_RELOC_FEATURES, 3, kContrast);
#if !defined(OVRN_RELOC_LOG_STDERR) && !defined(OVRN_LOG_SERVICE)
		// ovrd_log's handle is per file (static in ovrn_room_log.hpp): this file's own, or its lines go nowhere.
		ovrd_log_init(vr::VRDriverLog());
#endif
		load();
		m_thread = std::thread([this] { run(); });
	}

	~Impl() override
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_stop = true;
		}
		m_cv.notify_all();
		if (m_thread.joinable()) {
			m_thread.join();
		}
	}

	void
	push(const uint8_t *packet, size_t size, int64_t host_ns) override
	{
		if (size < kNeeded) {
			return;
		}
		Packet p;
		const uint8_t *d = packet + kHeader;
		memcpy(&p.ts, d, 4);
		int32_t cam = -1;
		memcpy(&cam, d + kTail, 4);
		if (cam < 0 || cam > 3) {
			return;
		}
		p.cam = cam;
		p.host_ns = host_ns;
		float t[72];
		memcpy(t, d + kTail, sizeof(t));
		p.K = M3(t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10]);
		p.B = make(M3(t[63], t[64], t[65], t[66], t[67], t[68], t[69], t[70], t[71]), V3(t[60], t[61], t[62]));
		if (std::abs(p.K(0, 0)) < 1 || !std::isfinite(p.B(0, 0))) {
			return;
		}
		// Every packet comes through here in order (the worker takes only the newest): a reset of pose B's frame.
		if (m_push_have_prev && host_ns > m_push_prev_ns) {
			const double dt = (double)(host_ns - m_push_prev_ns) / 1e9;
			const double step = cv::norm(pos(p.B) - pos(m_push_prev_B));
			if (dt < 0.5 && step > kFrameResetM && step / dt > kFrameResetMps) {
				std::lock_guard<std::mutex> lock(m_pairs_mutex);
				m_pairs.clear();
				m_frame.fetch_add(1);
				RLOG("Room recognition: the headset's tracking frame reset (pose B moved %.2f m in %.0f ms): this "
				     "session's map and headset pose link start over\n",
				     step, dt * 1000);
			}
		}
		/*
		 * The headset's world moved and the head pose went on from where the head was: the same new frame, whatever the
		 * step and however long the tracking was away. Told by the step alone, one of 0.9 m after 0.52 s went unseen
		 * (2026-12-30 22:15:00) and so did those under 25 cm: the pose link mixed them (26 cm off), the room wasn't
		 * recognised all session and its map not saved.
		 */
		if (m_restarts) {
			const uint32_t n = m_restarts();
			if (m_push_have_restarts && n != m_push_restarts) {
				std::lock_guard<std::mutex> lock(m_pairs_mutex);
				m_pairs.clear();
				m_frame.fetch_add(1);
			}
			m_push_have_restarts = true;
			m_push_restarts = n;
		}
		m_push_have_prev = true;
		m_push_prev_B = p.B;
		m_push_prev_ns = host_ns;
		p.frame = m_frame.load();
		// The head pose now, while it's in the history (the worker may be busy for a while).
		xrt_pose h;
		if (m_head && m_head(host_ns - kLagNs, &h)) {
			std::lock_guard<std::mutex> lock(m_pairs_mutex);
			if (m_pairs.size() < 4000) {
				m_pairs.push_back({p.B, from_pose(h)});
			}
		}
		p.img.assign(d + kImage, d + kImage + (size_t)kSide * kSide);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_queue.push_back(std::move(p));
			while (m_queue.size() > 2) {
				m_queue.pop_front(); // the worker takes the newest
			}
		}
		m_cv.notify_one();
	}

	void
	save(const ovrd_room_transform &raw_from_saved) override
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_save_due = true;
		m_saved_once = true;
		m_raw_from_saved = raw_from_saved;
		m_cv.notify_one();
	}

	bool
	has_map() const override
	{
		return m_map_loaded;
	}

	bool
	busy() override
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_working || !m_queue.empty() || m_save_due;
	}

private:
	std::string m_path;
	HeadAt m_head;
	Recognised m_done;
	Restarts m_restarts;
	Floor m_floor;
	// The floor (worker thread).
	FloorMeasure m_measure;
	int64_t m_measure_ns = 0, m_measure_answer_ns = 0, m_measure_log_ns = 0;
	double m_floor_told = NAN;
	cv::Ptr<cv::SIFT> m_sift;

	std::mutex m_mutex;
	std::condition_variable m_cv;
	std::deque<Packet> m_queue;
	bool m_stop = false;
	bool m_working = false; //!< the worker is handling something (busy())
	bool m_save_due = false, m_saved_once = false;
	ovrd_room_transform m_raw_from_saved = ovrd_room_transform_identity();
	std::thread m_thread;

	std::mutex m_pairs_mutex;
	std::vector<std::pair<M4, M4>> m_pairs; //!< (B, head) for S
	std::atomic<uint32_t> m_frame{0}; //!< pose B's frame, counted up at each reset

	// push() only (the caller's thread).
	bool m_push_have_prev = false;
	M4 m_push_prev_B;
	int64_t m_push_prev_ns = 0;
	bool m_push_have_restarts = false;
	uint32_t m_push_restarts = 0;

	// Worker thread only.
	bool m_have_prev = false;
	M4 m_prev_B;
	uint32_t m_prev_ts = 0;
	int64_t m_last_map_ns = 0;
	std::deque<Key> m_recent;
	std::vector<View> m_views; //!< worker thread; this pose B frame's
	std::vector<cv::Point3f> m_points; //!< this session's map, B frame
	cv::Mat m_point_desc;              //!< CV_32F, one row a point
	/*!
	 * This session's points from the pose B frames before this one, in SteamVR's tracking frame, which goes on over the
	 * headset's restarts: a restart doesn't cost the map.
	 */
	std::vector<cv::Point3f> m_placed;
	cv::Mat m_placed_desc;
	bool m_S_ok = false;
	bool m_S_last_ok = false; //!< the latest fit's verdict (m_S_ok stays once it was good)
	uint32_t m_worker_frame = 0;
	size_t m_S_pairs = 0;
	bool m_have_answer = false;
	double m_answer_spread = 99;          //!< yaw spread (deg) of the packets behind the answer
	int64_t m_progress_ns = 0;            //!< last "looking for the room" line
	size_t m_listed = 0;                  //!< located packets last listed
	double m_answer[4] = {0, 0, 0, 0};
	size_t m_located_at_fit = 0;
	M4 m_S;
	size_t m_pairs_at_fit = 0;
	bool m_map_loaded = false, m_recognised = false;
	bool m_old_map_there = false; //!< the file is still the loaded one, not this session's
	std::vector<cv::Point3f> m_map;
	cv::Mat m_map_desc;
	std::unique_ptr<cv::FlannBasedMatcher> m_map_matcher;
	std::vector<Located> m_located;
	int m_tried = 0;

	void
	run()
	{
		pthread_setname_np(pthread_self(), "Room recog");
#ifdef _WIN32
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); // below the pose and frame threads
#else
		setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10); // below the pose and frame threads
#endif
		while (true) {
			Packet p;
			bool save_now = false, have = false;
			ovrd_room_transform rfs;
			{
				std::unique_lock<std::mutex> lock(m_mutex);
				m_cv.wait(lock, [this] { return m_stop || m_save_due || !m_queue.empty(); });
				m_working = true;
				if (m_save_due) {
					m_save_due = false;
					save_now = true;
					rfs = m_raw_from_saved;
				} else if (!m_queue.empty()) {
					p = std::move(m_queue.back());
					m_queue.clear();
					have = true;
				} else if (m_stop) {
					break;
				}
			}
			if (save_now) {
				fit_S(true);
				write_map(rfs, false, true);
				continue;
			}
			if (have) {
				handle(p);
			}
			std::lock_guard<std::mutex> lock(m_mutex);
			m_working = false;
		}
		// The session ends: a map saved this session gets everything seen since.
		bool again;
		ovrd_room_transform rfs;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			again = m_saved_once;
			rfs = m_raw_from_saved;
		}
		if (again) {
			fit_S(true);
			write_map(rfs, false, false);
		} else if (m_have_answer) {
			if (m_located.size() >= kMergeLocated && m_answer_spread <= kMergeSpreadDeg) {
				// Recognised and nothing drawn: this session's points join the saved map (the room's coverage grows).
				fit_S(true);
				ovrd_room_transform T;
				T.rotation = ovrd_room_quat_from_yaw((float)m_answer[0]);
				T.translation = {(float)m_answer[1], (float)m_answer[2], (float)m_answer[3]};
				write_map(T, true, false);
			} else {
				RLOG("Room recognition: this session's points NOT added to the saved map (%zu packets located, yaw "
				     "spread %.1f deg: needs %zu and %.1f)\n",
				     m_located.size(), m_answer_spread, kMergeLocated, kMergeSpreadDeg);
			}
		}
	}

	/*!
	 * The floor under the headset, from this picture and earlier ones (ovrn_floor.hpp), in pose B's frame; the link to
	 * SteamVR's tracking frame (fit_S) only turns and shifts it. A few times a second, about 3 ms each.
	 */
	void
	measure_floor(const Packet &p, const M4 &C_B)
	{
		if (!m_floor || p.host_ns - m_measure_ns < (std::isnan(m_floor_told) ? 40 : 400) * 1000000LL) {
			return;
		}
		m_measure_ns = p.host_ns;
		FloorMeasure::Picture f;
		f.cam = p.cam;
		f.data = p.img.data();
		f.width = f.height = f.stride = kSide;
		f.fx = p.K(0, 0), f.fy = p.K(1, 1), f.cx = p.K(0, 2), f.cy = p.K(1, 2);
		for (int r = 0; r < 3; r++) {
			for (int c = 0; c < 3; c++) {
				f.R[r * 3 + c] = C_B(r, c);
			}
			f.p[r] = C_B(r, 3);
		}
		m_measure.add(f);
		if (!m_S_last_ok || p.host_ns - m_measure_answer_ns < 1000000000LL) {
			return;
		}
		m_measure_answer_ns = p.host_ns;
		FloorMeasure::Answer a;
		if (!m_measure.answer(a)) {
			if (std::isnan(m_floor_told) && p.host_ns - m_measure_log_ns > 10000000000LL) {
				m_measure_log_ns = p.host_ns;
				RLOG("Floor: not measured yet: %zu points from %d pairs of pictures (needs %d on one level surface, "
				     "and to see the floor from different places)\n",
				     m_measure.votes(), m_measure.pairs(), FloorMeasure::kVotes);
			}
			return;
		}
		const double y = m_S(1, 3) + a.y;
		if (std::abs(y - m_floor_told) < 0.01) {
			return;
		}
		m_floor_told = y;
		char text[160];
		snprintf(text, sizeof(text), "%d points on %d spots, middle half within %.1f cm, tilt %.1f deg, camera %.2f m above",
		         a.votes, a.spots, a.spread * 100, a.tilt_deg, C_B(1, 3) - a.y);
		m_floor(y, text);
	}

	void
	handle(const Packet &p)
	{
		if (p.frame != m_worker_frame) {
			// A new pose B frame (see kFrameResetM): what this session built in the old one doesn't fit the new one.
			m_worker_frame = p.frame;
			m_measure.restart();
			keep_points();
			m_points.clear();
			m_point_desc.release();
			m_recent.clear();
			m_views.clear();
			m_located.clear();
			m_S_ok = false;
			m_S_last_ok = false;
			m_pairs_at_fit = 0;
			m_have_prev = false;
		}
		fit_S(false);
		bool slow = false;
		if (m_have_prev) {
			const double dt = (double)(uint32_t)(p.ts - m_prev_ts) / 1e6;
			if (dt > 0 && dt < 0.3) {
				slow = angle_deg(rot(m_prev_B).t() * rot(p.B)) / dt < kSlowDegPerS;
			}
		}
		m_have_prev = true;
		m_prev_B = p.B;
		m_prev_ts = p.ts;
		if (!slow) {
			return;
		}
		const M4 C_B = p.B * mount(p.cam);
		measure_floor(p, C_B);
		View &view = view_of(C_B);
		const bool querying = m_map_loaded && m_located.size() < kMaxLocated &&
		                      (view.failed < kFailsPerView || p.host_ns - view.failed_ns >= kRetryNs) &&
		                      (!m_have_answer || view.located < kLocatedPerView);
		const bool mapping = m_points.size() + m_placed.size() < kMaxPoints && view.mapped < kMapPerView;
		if (!querying && (!mapping || (p.host_ns - m_last_map_ns) < (int64_t)(1e9 / kMapRate))) {
			return; // nothing new to see from here, or mapping only: a background job, a few times a second
		}
		m_last_map_ns = p.host_ns;
		const cv::Mat img(kSide, kSide, CV_8UC1, (void *)p.img.data());
		std::vector<cv::KeyPoint> kps;
		Key k;
		m_sift->detect(img, kps);
		leave_out_lit(img, kps);
		if (!kps.empty()) {
			m_sift->compute(img, kps, k.desc);
		}
		if (!k.desc.empty()) {
			root_sift(k.desc);
		}
		if (kps.size() < 20 || k.desc.empty()) {
			// A bare wall or the dark: counted, or it would be looked at again and again.
			view.mapped++;
			view.failed++;
			view.failed_ns = p.host_ns;
			return;
		}
		for (const cv::KeyPoint &kp : kps) {
			k.kp.push_back(kp.pt);
		}
		k.K = p.K;
		k.C = C_B;
		if (querying) {
			const size_t before = m_located.size();
			locate(k, C_B);
			if (m_located.size() > before) {
				view.located++;
				view.failed = 0;
			} else {
				view.failed++;
				view.failed_ns = p.host_ns;
			}
		}
		if (!mapping) {
			return;
		}
		view.mapped++;
		triangulate(k);
		m_recent.push_back(std::move(k));
		while ((int)m_recent.size() > kRecent) {
			m_recent.pop_front();
		}
	}

	//! Before a new pose B frame: the points of this one, where its pose link (if good) puts them in the tracking frame.
	void
	keep_points()
	{
		if (!m_S_last_ok || m_points.empty() || m_placed.size() >= kMaxPoints) {
			return;
		}
		for (const cv::Point3f &p : m_points) {
			const V3 X = apply(m_S, V3(p.x, p.y, p.z));
			m_placed.emplace_back((float)X[0], (float)X[1], (float)X[2]);
		}
		if (m_placed_desc.empty()) {
			m_placed_desc = m_point_desc.clone();
		} else {
			cv::vconcat(m_placed_desc, m_point_desc, m_placed_desc);
		}
	}

	//! The view this camera pose belongs to: the nearest in direction among those within reach, or a new one.
	View &
	view_of(const M4 &C)
	{
		View *best = nullptr;
		double best_deg = kViewDeg;
		for (View &v : m_views) {
			if (cv::norm(pos(v.C) - pos(C)) > kViewM) {
				continue;
			}
			const double deg = angle_deg(rot(v.C).t() * rot(C));
			if (deg <= best_deg) {
				best_deg = deg;
				best = &v;
			}
		}
		if (best == nullptr) {
			View v;
			v.C = C;
			m_views.push_back(v);
			best = &m_views.back();
		}
		return *best;
	}

	//! @p b empty: against the matcher's trained set.
	static std::vector<cv::DMatch>
	ratio_matches(cv::DescriptorMatcher &m, const cv::Mat &a, const cv::Mat &b, double r)
	{
		std::vector<std::vector<cv::DMatch>> knn;
		if (b.empty()) {
			m.knnMatch(a, knn, 2);
		} else {
			m.knnMatch(a, b, knn, 2);
		}
		std::vector<cv::DMatch> out;
		for (const auto &v : knn) {
			if (v.size() == 2 && v[0].distance < r * v[1].distance) {
				out.push_back(v[0]);
			}
		}
		return out;
	}

	/*!
	 * A picture's features in the saved map. The map has one spot of the room many times over (from each pair of pictures that
	 * saw it, and from each session): the second best match has to be another spot to put the best one in doubt. With the plain
	 * test the same spot stood against itself, and half of the good matches went (the user's map of 2026-12-24: 38% kept
	 * instead of 69%; the recording of 2026-12-25 14:17 against a map of its own: 49 instead of 213 in a picture).
	 */
	std::vector<cv::DMatch>
	map_matches(const cv::Mat &desc)
	{
		std::vector<std::vector<cv::DMatch>> knn;
		m_map_matcher->knnMatch(desc, knn, kSpotLooks);
		std::vector<cv::DMatch> out;
		for (const auto &v : knn) {
			size_t other = 1;
			while (other < v.size() && cv::norm(m_map[v[other].trainIdx] - m_map[v[0].trainIdx]) < kSpotM) {
				other++;
			}
			// All of them one spot: nothing else in the map looks like it.
			if (v.size() >= 2 && (other == v.size() || v[0].distance < OVRN_RELOC_QUERY_RATIO * v[other].distance)) {
				out.push_back(v[0]);
			}
		}
		return out;
	}

	void
	triangulate(const Key &k)
	{
		// One search index of this picture for all the recent ones: it was built again for each (up to kRecent times).
		cv::FlannBasedMatcher fm;
		fm.add(std::vector<cv::Mat>{k.desc});
		const M4 Wj = inv(k.C);
		for (const Key &o : m_recent) {
			if (cv::norm(pos(o.C) - pos(k.C)) < 0.04) {
				continue;
			}
			const std::vector<cv::DMatch> ms = ratio_matches(fm, o.desc, cv::Mat(), 0.75);
			if (ms.size() < 15) {
				continue;
			}
			std::vector<cv::Point2f> ua, ub;
			for (const cv::DMatch &m : ms) {
				ua.push_back(o.kp[m.queryIdx]);
				ub.push_back(k.kp[m.trainIdx]);
			}
			const M4 Wi = inv(o.C);
			cv::Matx34d Pi, Pj;
			for (int r = 0; r < 3; r++) {
				for (int c = 0; c < 4; c++) {
					Pi(r, c) = Wi(r, c);
					Pj(r, c) = Wj(r, c);
				}
			}
			cv::Mat Xh;
			cv::triangulatePoints(cv::Mat(o.K * Pi), cv::Mat(k.K * Pj), ua, ub, Xh);
			Xh.convertTo(Xh, CV_64F);
			for (int n = 0; n < Xh.cols; n++) {
				const double w = Xh.at<double>(3, n);
				if (std::abs(w) < 1e-9) {
					continue;
				}
				const V3 X(Xh.at<double>(0, n) / w, Xh.at<double>(1, n) / w, Xh.at<double>(2, n) / w);
				bool ok = true;
				for (int view = 0; view < 2 && ok; view++) {
					const M4 &W = view == 0 ? Wi : Wj;
					const M3 &K = view == 0 ? o.K : k.K;
					const cv::Point2f uv = view == 0 ? ua[n] : ub[n];
					const V3 Xc = apply(W, X);
					if (Xc[2] < 0.2 || Xc[2] > 6.0) {
						ok = false;
						break;
					}
					const V3 pr = K * Xc;
					ok = std::hypot(pr[0] / pr[2] - uv.x, pr[1] / pr[2] - uv.y) < 1.5;
				}
				if (!ok) {
					continue;
				}
				const V3 ri = X - pos(o.C), rj = X - pos(k.C);
				const double ang = std::acos(std::clamp(ri.dot(rj) / cv::norm(ri) / cv::norm(rj), -1.0, 1.0));
				if (ang < 2.0 * M_PI / 180.0) {
					continue;
				}
				m_points.emplace_back((float)X[0], (float)X[1], (float)X[2]);
				m_point_desc.push_back(o.desc.row(ms[n].queryIdx));
			}
		}
	}

	/*!
	 * S (pose B's frame -> SteamVR's tracking frame) from (B, head) pairs: H = S B L, S a yaw and a shift (both frames
	 * gravity aligned), L's rotation fixed (kL), its position fitted with S's (linear least squares).
	 */
	void
	fit_S(bool force)
	{
		std::vector<std::pair<M4, M4>> pairs;
		{
			std::lock_guard<std::mutex> lock(m_pairs_mutex);
			if (m_pairs.size() < 40 || (!force && m_pairs.size() < m_pairs_at_fit + 50)) {
				return;
			}
			pairs = m_pairs;
		}
		m_pairs_at_fit = pairs.size();
		m_S_pairs = pairs.size();
		const M3 L(kL);
		double sx = 0, sy = 0;
		for (const auto &pr : pairs) {
			const double a = yaw_of(rot(pr.second) * L.t() * rot(pr.first).t());
			sx += std::cos(a);
			sy += std::sin(a);
		}
		const double yaw = std::atan2(sy, sx);
		const M3 SR = yaw_mat(yaw);
		std::vector<double> err;
		for (const auto &pr : pairs) {
			err.push_back(angle_deg(SR * rot(pr.first) * L * rot(pr.second).t()));
		}
		/*
		 * The positions, robustly: fit, drop pairs more than 3x the median error (min 2 cm) off, fit again. The start
		 * of a session (the headset's tracking settling) put the plain fit 7 cm off in height (2026-12-02 19:16 replay,
		 * against the head-height difference between the sessions).
		 */
		cv::Vec6d x = cv::Vec6d::all(0);
		std::vector<double> perr(pairs.size(), 0.0);
		double cut = 1e9;
		for (int pass = 0; pass < 3; pass++) {
			cv::Matx66d AtA = cv::Matx66d::zeros();
			cv::Vec6d Atb = cv::Vec6d::all(0);
			for (size_t i = 0; i < pairs.size(); i++) {
				if (perr[i] > cut) {
					continue;
				}
				const auto &pr = pairs[i];
				const M3 SB = SR * rot(pr.first);
				const V3 y = pos(pr.second) - SR * pos(pr.first);
				cv::Matx<double, 3, 6> A;
				for (int r = 0; r < 3; r++) {
					for (int c = 0; c < 3; c++) {
						A(r, c) = r == c ? 1.0 : 0.0;
						A(r, 3 + c) = SB(r, c);
					}
				}
				AtA += A.t() * A;
				Atb += A.t() * y;
			}
			cv::solve(AtA, Atb, x, cv::DECOMP_SVD);
			for (size_t i = 0; i < pairs.size(); i++) {
				const auto &pr = pairs[i];
				const V3 h = SR * (pos(pr.first) + rot(pr.first) * V3(x[3], x[4], x[5])) + V3(x[0], x[1], x[2]);
				perr[i] = cv::norm(h - pos(pr.second));
			}
			cut = std::max(0.02, 3.0 * median(perr));
		}
		size_t used = 0;
		for (double e : perr) {
			used += e <= cut ? 1 : 0;
		}
		const double re = median(err), pe = median(perr);
		const bool ok = re < 1.0 && pe < 0.03;
		if (ok != m_S_ok || force) {
			RLOG("Room recognition: headset pose link from %zu packets (%zu kept): rotation %.2f deg, position %.1f cm "
			     "median, %s\n",
			     pairs.size(), used, re, pe * 100, ok ? "good" : "NOT good enough yet");
		}
		if (ok) {
			m_S = make(SR, V3(x[0], x[1], x[2]));
		}
		m_S_ok = ok || m_S_ok;
		m_S_last_ok = ok;
	}

	void
	locate(const Key &k, const M4 &C_B)
	{
		if (!m_map_matcher || m_map.empty()) {
			return;
		}
		m_tried++;
		const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
		                        std::chrono::steady_clock::now().time_since_epoch())
		                        .count();
		if (!m_have_answer && now - m_progress_ns > 5000000000LL) {
			m_progress_ns = now;
			RLOG("Room recognition: looking for the room: %d packets tried, %zu located (needs %d agreeing), headset "
			     "pose link %s (%zu packets, needs %zu)\n",
			     m_tried, m_located.size(), kNeedLocated, m_S_ok ? "good" : "not yet", m_S_pairs, kNeedPairs);
		}
		const std::vector<cv::DMatch> ms = map_matches(k.desc);
		if (ms.size() < 12) {
			return;
		}
		std::vector<cv::Point3f> X;
		std::vector<cv::Point2f> uv;
		for (const cv::DMatch &m : ms) {
			X.push_back(m_map[m.trainIdx]);
			uv.push_back(k.kp[m.queryIdx]);
		}
		cv::Mat rvec, tvec;
		std::vector<int> inl;
		if (!cv::solvePnPRansac(X, uv, cv::Mat(k.K), cv::noArray(), rvec, tvec, false, 1000, 3.0f, 0.999, inl) ||
		    inl.size() < (size_t)OVRN_RELOC_MIN_INLIERS) {
			return;
		}
		cv::Mat Rm;
		cv::Rodrigues(rvec, Rm);
		Located l;
		l.C_B = C_B;
		l.K = k.K;
		l.W = make(M3((double *)Rm.ptr<double>()), V3(tvec.at<double>(0), tvec.at<double>(1), tvec.at<double>(2)));
		for (int i : inl) {
			l.X.push_back(X[i]);
			l.uv.push_back(uv[i]);
		}
		m_located.push_back(std::move(l));
		if (!m_have_answer && m_S_ok) {
			const M4 T = candidate(m_located.back());
			RLOG("Room recognition: packet %zu located (%zu inliers): turn %.1f deg, shift %.2f %.2f %.2f m\n",
			     m_located.size(), m_located.back().X.size(), yaw_of(rot(T)) * 180 / M_PI, T(0, 3), T(1, 3), T(2, 3));
		}
		try_recognise();
	}

	//! saved frame -> tracking frame from one located packet.
	M4
	candidate(const Located &l) const
	{
		return m_S * l.C_B * l.W;
	}

	void
	try_recognise()
	{
		if (m_S_ok && m_S_pairs >= kNeedPairs && !m_have_answer && (int)m_located.size() < kNeedLocated &&
		    m_located.size() != m_listed) {
			m_listed = m_located.size();
			std::string turns;
			for (const Located &l : m_located) {
				char b[16];
				snprintf(b, sizeof(b), " %.1f", yaw_of(rot(candidate(l))) * 180 / M_PI);
				turns += b;
			}
			RLOG("Room recognition: %zu located so far, their turns (deg):%s\n", m_located.size(), turns.c_str());
		}
		if (!m_S_ok || m_S_pairs < kNeedPairs || (int)m_located.size() < kNeedLocatedTight) {
			return;
		}
		if (m_have_answer && m_located.size() < m_located_at_fit + kRefitEvery) {
			return; // refined with every kRefitEvery more (before the first answer: with every new one)
		}
		m_located_at_fit = m_located.size();
		std::vector<double> yaws, xs, ys, zs;
		for (const Located &l : m_located) {
			const M4 T = candidate(l);
			yaws.push_back(yaw_of(rot(T)));
			xs.push_back(T(0, 3));
			ys.push_back(T(1, 3));
			zs.push_back(T(2, 3));
		}
		// Circular median around the first estimate.
		double ref = yaws[0];
		for (double &a : yaws) {
			a = ref + std::remainder(a - ref, 2 * M_PI);
		}
		const double yaw0 = median(yaws);
		std::vector<double> dev;
		for (double a : yaws) {
			dev.push_back(std::abs(a - yaw0) * 180 / M_PI);
		}
		const double mad = median(dev);
		if ((int)m_located.size() < kNeedLocated && mad > kTightSpreadDeg) {
			return; // fewer than kNeedLocated: only if they agree tightly
		}
		if (mad > 2.5) {
			if (m_located.size() % 10 == 0) {
				RLOG("Room recognition: %zu packets located, they don't agree yet (yaw spread %.1f deg)\n",
				         m_located.size(), mad);
			}
			return;
		}
		// One transform for all of them: yaw and shift, robust reprojection (Gauss-Newton, numeric Jacobian).
		double p[4] = {yaw0, median(xs), median(ys), median(zs)};
		std::vector<std::pair<const Located *, int>> obs;
		for (const Located &l : m_located) {
			if (dev[&l - m_located.data()] > 3 * std::max(mad, 0.5)) {
				continue; // a packet far off the others
			}
			for (size_t i = 0; i < l.X.size(); i++) {
				obs.push_back({&l, (int)i});
			}
		}
		auto residuals = [&](const double *q, std::vector<double> &r) {
			const M4 T = make(yaw_mat(q[0]), V3(q[1], q[2], q[3]));
			r.resize(obs.size() * 2);
			const Located *last = nullptr;
			M4 W;
			for (size_t n = 0; n < obs.size(); n++) {
				const Located &l = *obs[n].first;
				if (&l != last) {
					W = inv(m_S * l.C_B) * T; // saved frame -> camera
					last = &l;
				}
				const cv::Point3f &X = l.X[obs[n].second];
				const V3 Xc = apply(W, V3(X.x, X.y, X.z));
				const V3 pr = l.K * Xc;
				const double z = std::max(pr[2], 1e-3);
				r[2 * n] = pr[0] / z - l.uv[obs[n].second].x;
				r[2 * n + 1] = pr[1] / z - l.uv[obs[n].second].y;
			}
		};
		std::vector<double> r0, r1;
		for (int it = 0; it < 12; it++) {
			residuals(p, r0);
			std::vector<double> w(r0.size() / 2);
			for (size_t n = 0; n < w.size(); n++) {
				const double e = std::hypot(r0[2 * n], r0[2 * n + 1]);
				w[n] = e < 2.0 ? 1.0 : 2.0 / e; // Huber
			}
			cv::Matx44d JtJ = cv::Matx44d::zeros();
			cv::Vec4d Jtr = cv::Vec4d::all(0);
			const double h[4] = {1e-5, 1e-5, 1e-5, 1e-5};
			std::vector<std::vector<double>> J(4);
			for (int k = 0; k < 4; k++) {
				double q[4] = {p[0], p[1], p[2], p[3]};
				q[k] += h[k];
				residuals(q, r1);
				J[k].resize(r0.size());
				for (size_t n = 0; n < r0.size(); n++) {
					J[k][n] = (r1[n] - r0[n]) / h[k];
				}
			}
			for (size_t n = 0; n < r0.size(); n++) {
				const double wn = w[n / 2];
				for (int a = 0; a < 4; a++) {
					Jtr[a] += wn * J[a][n] * r0[n];
					for (int b = 0; b < 4; b++) {
						JtJ(a, b) += wn * J[a][n] * J[b][n];
					}
				}
			}
			cv::Vec4d dx;
			cv::solve(JtJ, -Jtr, dx, cv::DECOMP_SVD);
			for (int k = 0; k < 4; k++) {
				p[k] += dx[k];
			}
			if (cv::norm(dx) < 1e-7) {
				break;
			}
		}
		/*
		 * With few packets the joint fit can be pulled off by a couple with many points (2026-12-02 21:41 replay: 9
		 * packets, joint fit 40.2 deg, the packets 45-46 deg, the session's placement from 22 packets 47.1 deg): below
		 * kJointFitPackets, or when it strays from the packets by more than 2 deg, the median of their own answers.
		 */
		{
			std::vector<double> cy, cx, cyy, cz;
			for (size_t i = 0; i < m_located.size(); i++) {
				if (dev[i] > 3 * std::max(mad, 0.5)) {
					continue;
				}
				const M4 T = candidate(m_located[i]);
				cy.push_back(yaws[i]);
				cx.push_back(T(0, 3));
				cyy.push_back(T(1, 3));
				cz.push_back(T(2, 3));
			}
			const double ym = median(cy);
			const double stray = std::abs(std::remainder(p[0] - ym, 2 * M_PI)) * 180 / M_PI;
			if (m_located.size() < kJointFitPackets || stray > 2.0) {
				if (stray > 2.0 && m_located.size() >= kJointFitPackets) {
					RLOG("Room recognition: the joint fit strays %.1f deg from the packets: their median used\n", stray);
				}
				p[0] = ym;
				p[1] = median(cx);
				p[2] = median(cyy);
				p[3] = median(cz);
			}
		}
		residuals(p, r0);
		std::vector<double> e;
		for (size_t n = 0; n < r0.size() / 2; n++) {
			e.push_back(std::hypot(r0[2 * n], r0[2 * n + 1]));
		}
		const double reproj = median(e);
		if (reproj > kMaxReprojPx) {
			if (m_located.size() % 5 == 0) {
				RLOG("Room recognition: %zu packets located, the fit isn't good enough yet (%.1f px median)\n",
				     m_located.size(), reproj);
			}
			return;
		}
		if (m_have_answer) {
			const double dyaw = std::abs(std::remainder(p[0] - m_answer[0], 2 * M_PI)) * 180 / M_PI;
			const double dpos = std::sqrt((p[1] - m_answer[1]) * (p[1] - m_answer[1]) +
			                              (p[2] - m_answer[2]) * (p[2] - m_answer[2]) +
			                              (p[3] - m_answer[3]) * (p[3] - m_answer[3]));
			if (dyaw < kMoveDeg && dpos < kMoveM) {
				return; // the same place: nothing to hand over
			}
			RLOG("Room recognition: refined with %zu packets: moved %.1f deg, %.1f cm\n", m_located.size(), dyaw,
			     dpos * 100);
		}
		m_have_answer = true;
		m_answer_spread = mad;
		for (int k = 0; k < 4; k++) {
			m_answer[k] = p[k];
		}
		m_recognised = true;
		ovrd_room_transform T;
		T.rotation = ovrd_room_quat_from_yaw((float)p[0]);
		T.translation = {(float)p[1], (float)p[2], (float)p[3]};
		char summary[256];
		snprintf(summary, sizeof(summary),
		         "%zu of %d packets located (yaw spread %.1f deg), turn %.1f deg, shift %.3f %.3f %.3f m, reprojection "
		         "%.1f px median",
		         m_located.size(), m_tried, mad, p[0] * 180 / M_PI, p[1], p[2], p[3], reproj);
		RLOG("Room recognition: the room is recognised: %s\n", summary);
		if (m_done) {
			m_done(T, summary);
		}
	}

	void
	load()
	{
		FILE *f = fopen(m_path.c_str(), "rb");
		if (f == nullptr) {
			RLOG("Room recognition: no saved room map yet (%s): it's saved with the next playspace\n", m_path.c_str());
			return;
		}
		char magic[8];
		uint32_t n = 0;
		bool ok = fread(magic, 1, 8, f) == 8 && (memcmp(magic, kMagic, 8) == 0 || memcmp(magic, kMagic1, 8) == 0) &&
		          fread(&n, 4, 1, f) == 1 && n > 0 &&
		          n <= 4 * kMaxPoints;
		if (ok) {
			m_map.resize(n);
			std::vector<uint8_t> d((size_t)n * 128);
			ok = fread(m_map.data(), sizeof(cv::Point3f), n, f) == n && fread(d.data(), 1, d.size(), f) == d.size();
			if (ok) {
				cv::Mat(n, 128, CV_8UC1, d.data()).convertTo(m_map_desc, CV_32F);
				if (memcmp(magic, kMagic1, 8) == 0) {
					root_sift(m_map_desc); // a version 1 map (raw SIFT): converted on loading
				}
			}
		}
		fclose(f);
		if (!ok) {
			m_map.clear();
			RLOG("Room recognition: the saved room map %s is unreadable: ignored\n", m_path.c_str());
			return;
		}
		m_map_matcher = std::make_unique<cv::FlannBasedMatcher>(cv::makePtr<cv::flann::KDTreeIndexParams>(4),
		                                                        cv::makePtr<cv::flann::SearchParams>(32));
		m_map_matcher->add(std::vector<cv::Mat>{m_map_desc});
		m_map_matcher->train();
		m_map_loaded = true;
		m_old_map_there = true;
		RLOG("Room recognition: saved room map loaded (%u points): looking for the room\n", n);
	}

	/*!
	 * @p merge: the saved map's points (already in the saved frame) first, this session's added. @p new_playspace: a
	 * playspace was just drawn (Playspace Setup's commit), not the end of a session rewriting a map saved earlier in it.
	 */
	void
	write_map(const ovrd_room_transform &raw_from_saved, bool merge, bool new_playspace)
	{
		/*
		 * The latest fit, not whether it was ever good: the points are placed with S, and a link gone bad since (46 cm
		 * at the 2026-12-04 00:57 save) leaves them where they weren't.
		 */
		const bool linked = m_S_last_ok && !m_points.empty();
		if (!linked && m_placed.empty()) {
			RLOG("Room recognition: room map NOT saved (%s)\n",
			         !m_S_last_ok ? "the headset pose link isn't good" : "no map points yet: look around the room");
			/*
			 * Only for a new playspace: the old map's frame isn't its frame, it would misplace it. Not at the end of a
			 * session: the map there is the one this session saved with its playspace, and nothing new to add (no
			 * points after a tracking reset, 2026-12-06 23:32:56) is no reason to lose it; moving it aside then left
			 * the next session (23:43) without a map.
			 */
			if (new_playspace && m_old_map_there) {
				m_old_map_there = false;
				const std::string stale = m_path + ".stale";
				const bool moved = XRT_RENAME(m_path.c_str(), stale.c_str()) == 0;
				RLOG("Room recognition: the old room map %s (it doesn't belong to the new playspace) %s\n",
				     moved ? "moved aside to" : "could NOT be moved aside to", stale.c_str());
			}
			return;
		}
		// B frame -> tracking frame (S) -> saved frame (inverse of raw_from_saved).
		const float a = 2.0f * std::atan2(raw_from_saved.rotation.y, raw_from_saved.rotation.w);
		const M4 R = make(yaw_mat(a), V3(raw_from_saved.translation.x, raw_from_saved.translation.y,
		                                   raw_from_saved.translation.z));
		const M4 saved_from_tracking = inv(R), to_saved = saved_from_tracking * m_S;
		std::vector<cv::Point3f> out;
		cv::Mat desc;
		if (merge && !m_map.empty()) {
			// The oldest saved points go first when the map is full.
			const size_t added = m_points.size() + m_placed.size();
			const size_t keep = std::min(m_map.size(), kMaxMapPoints > added ? kMaxMapPoints - added : 0);
			const size_t from = m_map.size() - keep;
			out.assign(m_map.begin() + (long)from, m_map.end());
			desc = m_map_desc.rowRange((int)from, (int)m_map.size()).clone();
		}
		auto add = [&](const std::vector<cv::Point3f> &points, const cv::Mat &descriptors, const M4 &T) {
			if (points.empty()) {
				return;
			}
			for (const cv::Point3f &p : points) {
				const V3 X = apply(T, V3(p.x, p.y, p.z));
				out.emplace_back((float)X[0], (float)X[1], (float)X[2]);
			}
			if (desc.empty()) {
				desc = descriptors;
			} else {
				cv::vconcat(desc, descriptors, desc);
			}
		};
		add(m_placed, m_placed_desc, saved_from_tracking);
		if (linked) {
			add(m_points, m_point_desc, to_saved);
		}
		cv::Mat d8;
		desc.convertTo(d8, CV_8U);
		const std::string tmp = m_path + ".tmp";
		FILE *f = fopen(tmp.c_str(), "wb");
		const uint32_t n = (uint32_t)out.size();
		bool ok = f != nullptr && fwrite(kMagic, 1, 8, f) == 8 && fwrite(&n, 4, 1, f) == 1 &&
		          fwrite(out.data(), sizeof(cv::Point3f), n, f) == n &&
		          fwrite(d8.data, 1, (size_t)n * 128, f) == (size_t)n * 128;
		if (f != nullptr) {
			ok = (fclose(f) == 0) && ok;
		}
		ok = ok && XRT_RENAME(tmp.c_str(), m_path.c_str()) == 0;
		if (ok && !merge) {
			m_old_map_there = false;
		}
		RLOG("Room recognition: room map %s (%u points%s) %s\n", ok ? "saved" : "saving FAILED", n,
		     merge ? ", this session's added to the saved ones" : "", m_path.c_str());
	}
};

} // namespace

std::unique_ptr<RoomRecognition>
RoomRecognition::create(
    const std::string &map_path, HeadAt head, Recognised done, Restarts restarts, Floor floor)
{
	return std::make_unique<Impl>(map_path, std::move(head), std::move(done), std::move(restarts), std::move(floor));
}

} // namespace ovrn
