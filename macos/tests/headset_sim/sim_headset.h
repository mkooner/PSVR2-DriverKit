// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  SIMULATED headset harness for WP-10 (head motion from simulated USB data).
 *
 * SIMULATED DATA ONLY — there is no headset here, and nothing in this file talks to USB. It builds the
 * PSVR2's own USB packet shapes (a status report carrying 2 kHz IMU records, and the 512 byte SLAM record,
 * both from psvr2_protocol.h) from a known synthetic head motion, feeds them into the driver's own
 * decoding — psvr2.c's process_status_report() and process_slam_record(), reached through the two
 * macOS-guarded seams psvr2_sim_process_status_report()/psvr2_sim_process_slam_record() — and lets the
 * tests compare the decoded pose against the motion that was encoded.
 *
 * The fake headset (struct sim_headset) is a struct psvr2_hmd initialised the way psvr2_hmd_create()
 * does, minus everything that needs a real device (USB, calibration, the u_var GUI); the line numbers of
 * the mirrored setup are cited at each step. The decode path under test is the driver's real code:
 * byte order, the SLAM/IMU axis mappings, timestamp accumulation across the counters' wraps, the
 * quaternion continuity fix, re-centering, the tracking latch, the pose filter and its prediction.
 *
 * Evidence level: unit tested / simulated. Never hardware. Whether the driver's axis mappings match the
 * physical headset is a confirm-on-hardware item (the mappings come from the original driver's recorded
 * sessions, not from anything measured on this Mac).
 */
#pragma once

// The C++ standard headers FIRST, before psvr2.h: psvr2.h wraps everything it includes in
// extern "C" (psvr2.h:26-28), and its math headers pull in <cmath> (m_mathinclude.h:19, under
// __cplusplus) — C++ templates cannot have C linkage. Having <cmath> (and friends) included
// already makes those transitive includes no-ops (include guards), so psvr2.h stays C-only and
// includable from C++. This test is the first C++ translation unit to include psvr2.h.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "psvr2.h"
// psvr2_constellation_tracking.h carries no extern "C" guard of its own (the driver includes it
// from C only); wrapping it here gives the declarations C linkage, matching libdrv_psvr2.a. Its
// transitive includes are all C headers (psvr2.h is already guarded; the rest are xrt/tracking).
#ifdef __cplusplus
extern "C" {
#endif
#include "psvr2_constellation_tracking.h"
#ifdef __cplusplus
}
#endif
#include "util/u_device.h"
#include "util/u_time.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The driver's own decode entry points, defined in psvr2.c. The two psvr2_sim_* wrappers exist only on
 * macOS (XRT_OS_OSX-guarded, purely additive — see the block after process_slam_record in psvr2.c);
 * process_status_report() and process_slam_record() are static there and have no other entry point.
 * The tests declare and call them through sim_feed_status()/sim_feed_slam() below.
 */
void psvr2_sim_process_status_report(struct psvr2_hmd *hmd, uint8_t *buf, int bytes_read, timepoint_ns received_ns);
void psvr2_sim_process_slam_record(struct psvr2_hmd *hmd, uint8_t *buf, int bytes_read);

#ifdef __cplusplus
}
#endif

namespace sim {

/*
 * Constants mirrored from the driver, each with the line it comes from. If the driver's value changes,
 * these must follow (the tests' ground truth is built from them).
 */

//! psvr2.c:97 SLAM_POSE_CORRECTION: the driver's startup value is a 90 degree turn about z.
inline xrt_quat driver_slam_correction()
{
	return {0.0f, 0.0f, sqrtf(2.0f) / 2.0f, sqrtf(2.0f) / 2.0f}; // x, y, z, w
}

//! psvr2.c:3442 T_imu_head.
inline xrt_pose driver_t_imu_head()
{
	struct xrt_pose p;
	p.position = {.x = 0.000247f, .y = -0.000273f, .z = 0.104826f};
	p.orientation = XRT_QUAT_IDENTITY;
	return p;
}

//! The pose filter's pivot offset at the shipped default: 10 cm in front of the neck pivot (psvr2.c:155, 3454).
inline xrt_vec3 pivot_offset()
{
	return {0.0f, 0.0f, -0.10f};
}

//! The specific force of a still head, in the Monado head frame: 1 g up (m/s^2).
inline xrt_vec3 gravity()
{
	return {0.0f, (float)MATH_GRAVITY_M_S2, 0.0f};
}

/*
 * Ground-truth motion helpers. The Monado head frame is OpenXR's: x right, y up, looking along -z.
 * A positive yaw about +y therefore turns the head to the LEFT (the forward vector (0,0,-1) moves
 * towards -x): that is the convention the turning cases assert.
 */

//! The rotation of @p deg degrees about +y (positive = turning left).
inline xrt_quat yaw_q(double deg)
{
	double h = deg * M_PI / 360.0;
	xrt_quat q = {0.0f, (float)sin(h), 0.0f, (float)cos(h)};
	return q;
}

//! The angle between two orientations, in radians (double-cover safe).
//
// The dot is divided by both norms: the driver's float32 quaternions are unit to within a
// rounding (~1e-7), and acos() amplifies that defect into hundredths of a degree for nearly
// identical orientations — an exact decode would otherwise measure as a small fake error.
inline double angle_between(const xrt_quat &a, const xrt_quat &b)
{
	double na = sqrt((double)a.x * a.x + (double)a.y * a.y + (double)a.z * a.z + (double)a.w * a.w);
	double nb = sqrt((double)b.x * b.x + (double)b.y * b.y + (double)b.z * b.z + (double)b.w * b.w);
	double d = fabs((double)a.x * b.x + (double)a.y * b.y + (double)a.z * b.z + (double)a.w * b.w);
	d = na > 0.0 && nb > 0.0 ? d / (na * nb) : d;
	return 2.0 * acos(d > 1.0 ? 1.0 : d);
}

//! The largest component difference between two orientations (0 is identical, sqrt(2) is opposite).
inline double quat_component_distance(const xrt_quat &a, const xrt_quat &b)
{
	double d = fabs((double)a.x - (double)b.x);
	d = fmax(d, fabs((double)a.y - (double)b.y));
	d = fmax(d, fabs((double)a.z - (double)b.z));
	d = fmax(d, fabs((double)a.w - (double)b.w));
	return d;
}

//! The head point (10 cm in front of the neck) of a head yawing by @p deg about a fixed neck pivot.
inline xrt_vec3 head_point_about_neck(const xrt_vec3 &neck, double deg)
{
	xrt_quat q = yaw_q(deg);
	xrt_vec3 offset = pivot_offset(); // named: C++ will not take the address of a temporary
	xrt_vec3 lever;
	math_quat_rotate_vec3(&q, &offset, &lever);
	return m_vec3_add(neck, lever);
}

//! A deterministic +-10 micrometre per-record wiggle for a "still" head's SLAM positions.
//
// A real headset never repeats a position byte for byte while worn (15372 poses in four recordings never had
// it twice -- psvr2_slam_watch.h:26), and the driver's stuck detector treats six identical positions in a row
// as "not tracking" on purpose. A test that holds the position exactly still would trip that detector by
// design; this wiggle stands in for the sensor noise a real still head has, so the stuck detector stays
// quiet and the case checks what it means to check. It is far below every tolerance in the tests.
inline float record_jitter(int64_t k, int axis)
{
	uint32_t h = (uint32_t)(k * 2654435761u + (uint32_t)axis * 40503u + 12345u);
	h ^= h >> 13;
	h *= 0x5bd1e995u;
	h ^= h >> 15;
	return ((float)(int32_t)(h % 2001) - 1000.0f) * 1e-8f;
}

//! The still-head position of sample @p k: @p p0 with the per-record wiggle on it.
inline xrt_vec3 still_position(const xrt_vec3 &p0, int64_t k)
{
	return {p0.x + record_jitter(k, 0), p0.y + record_jitter(k, 1), p0.z + record_jitter(k, 2)};
}

/*
 * The packet encodings: the inverse of the driver's mappings, written out from the driver's own lines so
 * the test encodes a packet the way the headset would have to for a given Monado-frame motion. Feed such
 * a packet and the driver must decode it back to the motion that was encoded — that is the axis check.
 */

//! Inverse of the SLAM position mapping (psvr2.c:1192-1194: x=pos[2], y=pos[1], z=-pos[0]).
inline void encode_slam_pos(const xrt_vec3 &p_monado, float pos[3])
{
	pos[0] = -p_monado.z;
	pos[1] = p_monado.y;
	pos[2] = p_monado.x;
}

//! Inverse of the SLAM orientation mapping (psvr2.c:1195-1198: w=orient[0], x=-orient[2], y=-orient[1], z=orient[3]).
inline void encode_slam_orient(const xrt_quat &q_monado, float orient[4])
{
	orient[0] = q_monado.w;
	orient[1] = -q_monado.y;
	orient[2] = -q_monado.x;
	orient[3] = q_monado.z;
}

//! The raw gyro LSBs the driver decodes to the body-frame rate @p w (rad/s) (psvr2.c:528-530:
//! x=-g1*S, y=+g2*S, z=-g0*S, S=GYRO_SCALE deg per LSB). Quantised to whole LSBs, like the real sensor.
inline void encode_gyro(const xrt_vec3 &w, int16_t raw[3])
{
	raw[0] = (int16_t)lrint(-RAD_TO_DEG(w.z) / GYRO_SCALE);
	raw[1] = (int16_t)lrint(-RAD_TO_DEG(w.x) / GYRO_SCALE);
	raw[2] = (int16_t)lrint(RAD_TO_DEG(w.y) / GYRO_SCALE);
}

//! The driver's gyro mapping (psvr2.c:528-530), for the effective (quantised) rate of encoded raw values.
inline xrt_vec3 decode_gyro(const int16_t raw[3])
{
	// (float) casts: the driver's macros are doubles, and C++ will not narrow them in a braced init.
	return {(float)-DEG_TO_RAD(raw[1] * GYRO_SCALE), (float)DEG_TO_RAD(raw[2] * GYRO_SCALE),
	        (float)-DEG_TO_RAD(raw[0] * GYRO_SCALE)};
}

//! The raw accel LSBs the driver decodes to the body-frame specific force @p a (m/s^2) (psvr2.c:532-534:
//! x=-a1*S, y=+a2*S, z=-a0*S, S=ACCEL_SCALE). Quantised to whole LSBs, like the real sensor.
inline void encode_accel(const xrt_vec3 &a, int16_t raw[3])
{
	raw[0] = (int16_t)lrint(-a.z / ACCEL_SCALE);
	raw[1] = (int16_t)lrint(-a.x / ACCEL_SCALE);
	raw[2] = (int16_t)lrint(a.y / ACCEL_SCALE);
}

//! The driver's accel mapping (psvr2.c:532-534), for the effective (quantised) value of encoded raw ones.
inline xrt_vec3 decode_accel(const int16_t raw[3])
{
	// (float) casts: as in decode_gyro.
	return {(float)(-raw[1] * ACCEL_SCALE), (float)(raw[2] * ACCEL_SCALE), (float)(-raw[0] * ACCEL_SCALE)};
}

/*
 * The synthetic headset clock. The headset's timestamps are the counters that wrap: the VTS microseconds
 * in a u32 (wraps every 4295 s) on both streams, and the IMU record's own microseconds in a u16 (wraps
 * every 65.536 ms, i.e. every 131 samples at 2 kHz). The harness tracks time as an unbounded int64 and
 * hands out the wrapped packet fields; the tests' expected values are built from the int64 side, so the
 * driver's wrap-safe unsigned accumulation is checked against an independent clock, not against itself.
 */
struct Clock
{
	int64_t vts_us0;     //!< The VTS microseconds at sample 0 (the packet field is its low 32 bits).
	int64_t imu_ts0;     //!< The IMU record's u16 timestamp field at sample 0.
	int64_t host_off_ns; //!< The (constant) offset: host monotonic ns = VTS ns + host_off_ns.

	//! The VTS microseconds of sample @p k, unbounded (the packet field wraps at 2^32).
	int64_t vts_us(int64_t k) const
	{
		return vts_us0 + k * 500;
	}
	//! The VTS nanoseconds of sample @p k.
	int64_t vts_ns(int64_t k) const
	{
		return vts_us(k) * 1000;
	}
	//! The u32 VTS field the headset would put in a packet at sample @p k (wraps like the real counter).
	uint32_t vts_field(int64_t k) const
	{
		return (uint32_t)vts_us(k);
	}
	//! The absolute (unbounded) u16 IMU timestamp of sample @p k.
	int64_t imu_ts_abs(int64_t k) const
	{
		return imu_ts0 + k * 500;
	}
	//! The u16 IMU timestamp field at sample @p k (wraps like the real counter).
	uint16_t imu_ts_field(int64_t k) const
	{
		return (uint16_t)imu_ts_abs(k);
	}
	//! The host monotonic ns the status report carrying sample @p k's records is said to arrive at.
	int64_t host_ns(int64_t k) const
	{
		return vts_ns(k) + host_off_ns;
	}
};

/*
 * The fake headset: a struct psvr2_hmd initialised the way psvr2_hmd_create() does, minus everything
 * that needs a real device. The decode path (process_status_report -> process_imu_record,
 * process_slam_record) uses exactly these parts; every other field stays zero, which is what the real
 * driver's "off" state looks like (no recorder, no basalt, no room hold, no passthrough, no hand tracking).
 */
struct Headset
{
	struct psvr2_hmd *hmd;

	explicit Headset(bool recenter = false)
	{
		// The same allocation the driver makes (psvr2.c:3368); zeroed, with the input/output/HMD parts.
		hmd = U_DEVICE_ALLOCATE(struct psvr2_hmd,
		                         (enum u_device_alloc_flags)(U_DEVICE_ALLOC_HMD | U_DEVICE_ALLOC_TRACKING_NONE),
		                         PSVR2_HMD_INPUT_COUNT, 1);
		// The one mutex the decode path takes (psvr2.c:3393).
		if (os_mutex_init(&hmd->data_lock) != 0) {
			abort();
		}
		// The subsystems the decode path uses unconditionally, created as psvr2_hmd_create() creates them:
		m_relation_history_create(&hmd->slam_relation_history);                       // psvr2.c:3412
		m_ff_vec3_f32_alloc(&hmd->ff_gyro, 1024);                                     // psvr2.c:3447
		m_ff_vec3_f32_alloc(&hmd->ff_accel, 1024);                                    // psvr2.c:3448
		// process_slam_record pushes into the constellation source unconditionally (psvr2.c:1358); the real
		// driver creates it before the USB streams can deliver anything (psvr2.c:3421 before :3648).
		psvr2_constellation_tracking_source_create(hmd, &hmd->constellation_origin_source);

		// The pose filter with the driver's setup at the shipped defaults (psvr2.c:3450-3471; the env-var
		// defaults are the values named at each line).
		struct psvr2_pose_filter_params params;
		psvr2_pose_filter_default_params(&params);
		params.orient_tau_s = 0.15f;                         // PSVR2_POSE_ORIENT_TAU (psvr2.c:109)
		params.pos_tau_s = 0.03f;                            // PSVR2_POSE_POS_TAU (psvr2.c:110)
		params.pivot_offset.z = -0.10f;                      // PSVR2_HEAD_PIVOT_M (psvr2.c:155)
		params.pos_blend_ns = 100 * U_TIME_1MS_IN_NS;        // PSVR2_POSE_BLEND_MS (psvr2.c:145)
		params.corr_smooth_tau_s = 0.03f;                    // PSVR2_SMOOTH_CORRECTION_MS (psvr2.c:153)
		params.accel_enable = true;                          // PSVR2_ACCEL_FUSION (psvr2.c:122)
		params.gyro_bias_tau_s = 0.0f;                       // PSVR2_GYRO_BIAS_TAU (psvr2.c:127)
		params.accel_gravity_pause_rad_s = DEG_TO_RAD(30.0); // PSVR2_GRAVITY_PAUSE_DEG (psvr2.c:132)
		psvr2_pose_filter_init(&hmd->pose_filter, &params);
		hmd->use_pose_filter = true;                         // PSVR2_POSE_FILTER (psvr2.c:108)

		// The SLAM->head correction starts at identity here so the axis assertions are exact; the driver
		// starts at SLAM_POSE_CORRECTION, a 90 degree turn about z (psvr2.c:97, 3549-3550).
		// (Lead addendum at merge, WP-10 review B: NO test case here sets a non-identity correction —
		// the composition of the driver's 90-degree value with the decoded motion is NOT re-checked by
		// this suite. `driver_slam_correction()` above is currently unused; a composition case is a
		// Check-later item for WP-11/headset day.)
		hmd->slam_correction_pose = XRT_POSE_IDENTITY;
		hmd->recenter_enabled = recenter; // PSVR2_RECENTER defaults to true (psvr2.c:116); the cases that
		                                  // want absolute ground truth run with it off, one checks it on.
		hmd->T_imu_head = driver_t_imu_head();
		hmd->ipd_mm = 65;                 // psvr2.c:3527
		hmd->log_level = U_LOGGING_WARN;  // keep the output to the warnings that are evidence themselves
		snprintf(hmd->base.str, sizeof(hmd->base.str), "SIMULATED PSVR2 (WP-10 headset_sim)");
		// A headset that has been streaming for a moment: before that the driver leaves out every head position.
		hmd->timestamp_samples = TIMESTAMP_SAMPLES;
	}

	~Headset()
	{
		psvr2_constellation_tracking_source_destroy(&hmd->constellation_origin_source);
		m_relation_history_destroy(&hmd->slam_relation_history);
		m_ff_vec3_f32_free(&hmd->ff_gyro);
		m_ff_vec3_f32_free(&hmd->ff_accel);
		os_mutex_destroy(&hmd->data_lock);
		u_device_free(&hmd->base);
	}

	Headset(const Headset &) = delete;
	Headset &operator=(const Headset &) = delete;
};

/*
 * The packet builders: they fill the driver's own protocol structs (psvr2_protocol.h) with the headset's
 * byte order, exactly as the headset would send them.
 */

//! One SLAM record's settable fields; everything else in the 512 bytes stays zero, as on a quiet headset.
struct SlamFields
{
	uint32_t vts_us;      //!< The record's VTS timestamp field (u32, wraps).
	uint8_t state[4];     //!< Bytes 0x0C-0x0F: 3 0 0 0 while tracking (psvr2_slam_tracked).
	uint8_t restarts;     //!< Byte 0x1E0: counts the headset's tracking restarts.
	uint8_t six_dof;      //!< Byte 0x1E1: 0 = no position tracking.
	float pos[3];         //!< The position, in the headset's packet space (see encode_slam_pos).
	float orient[4];      //!< The orientation quaternion, w first, in the headset's packet space.
	const uint8_t *map;   //!< Bytes 0x1E4-0x1E7, or NULL for zero.
};

//! Fills @p buf (USB_SLAM_XFER_SIZE bytes) with one SLAM record.
inline void make_slam(uint8_t *buf, const SlamFields &f)
{
	memset(buf, 0, USB_SLAM_XFER_SIZE);
	struct slam_usb_record *s = (struct slam_usb_record *)buf; // packed, exactly 512 bytes
	memcpy(s->SLAhdr, "SLA", 3);
	s->const1 = 0x01; // the record version's high byte: 0x0141 on firmware 06000102 (psvr2_slam_watch.h:31)
	s->pkt_size = __cpu_to_le32(0x0200);
	s->vts_ts_us = __cpu_to_le32(f.vts_us);
	memcpy(s->state, f.state, sizeof(s->state));
	for (int i = 0; i < 3; i++) {
		s->pos[i] = __cpu_to_lef32(f.pos[i]);
	}
	for (int i = 0; i < 4; i++) {
		s->orient[i] = __cpu_to_lef32(f.orient[i]);
	}
	// The restarts/six_dof/map bytes live in the record's remainder (the struct names only up to
	// cam0orient); psvr2_slam_state_read reads them by offset (psvr2_slam_watch.h:57-60), so the
	// harness writes them by offset too: 0x1E0 restarts, 0x1E1 six_dof, 0x1E4-0x1E7 map.
	buf[0x1E0] = f.restarts;
	buf[0x1E1] = f.six_dof;
	if (f.map != NULL) {
		memcpy(buf + 0x1E4, f.map, 4);
	}
	// cam0offset/cam0orient stay zero: identity on hardware over a whole session (psvr2.c:1347-1351).
}

//! One IMU record's settable fields.
struct ImuFields
{
	uint32_t vts_us;   //!< The record's VTS timestamp field (u32, wraps).
	int16_t accel[3];  //!< Raw accelerometer LSBs.
	int16_t gyro[3];   //!< Raw gyroscope LSBs.
	uint16_t imu_ts;   //!< The record's own u16 timestamp field (wraps every 65.536 ms).
	uint16_t dp_frame; //!< The display frame counter carried by every IMU sample.
	uint16_t dp_line;  //!< The display scan line.
};

//! Fills @p buf (at least sizeof(struct status_record_hdr) + n*sizeof(struct imu_usb_record) bytes).
inline int make_status(uint8_t *buf,
                       uint8_t dprx_status,
                       uint8_t prox_sensor,
                       uint8_t function_button,
                       uint8_t ipd_mm,
                       const ImuFields *imu,
                       size_t n)
{
	struct status_record_hdr *hdr = (struct status_record_hdr *)buf;
	memset(buf, 0, sizeof(*hdr));
	hdr->dprx_status = dprx_status;
	hdr->prox_sensor_flag = prox_sensor;
	hdr->function_button = function_button;
	hdr->ipd_dial_mm = ipd_mm;
	uint8_t *cur = buf + sizeof(*hdr);
	for (size_t i = 0; i < n; i++) {
		struct imu_usb_record *u = (struct imu_usb_record *)cur;
		u->vts_us = __cpu_to_le32(imu[i].vts_us);
		for (int j = 0; j < 3; j++) {
			u->accel[j] = __cpu_to_le16((uint16_t)imu[i].accel[j]);
			u->gyro[j] = __cpu_to_le16((uint16_t)imu[i].gyro[j]);
		}
		u->dp_frame_cnt = __cpu_to_le16(imu[i].dp_frame);
		u->dp_line_cnt = __cpu_to_le16(imu[i].dp_line);
		u->imu_ts_us = __cpu_to_le16(imu[i].imu_ts);
		u->status = __cpu_to_le16(0);
		cur += sizeof(*u);
	}
	return (int)(cur - buf);
}

/*
 * The feed helpers: they call the driver's decode exactly the way the USB callbacks do.
 */

//! One status transfer, the way status_xfer_cb does it: under data_lock (psvr2.c:745-751).
inline void feed_status(struct psvr2_hmd *hmd, const uint8_t *buf, int len, timepoint_ns received_ns)
{
	os_mutex_lock(&hmd->data_lock);
	psvr2_sim_process_status_report(hmd, (uint8_t *)buf, len, received_ns);
	os_mutex_unlock(&hmd->data_lock);
}

//! As after a motion sample at sample 0, for the cases that send a head position first: it needs a clock to be compared with.
inline void set_clock(struct psvr2_hmd *hmd, const Clock &clk)
{
	hmd->checks.imu.have = true;
	hmd->checks.imu.last = {clk.vts_field(0), clk.host_ns(0), 0};
	hmd->last_imu_vts_us = clk.vts_field(0);
	hmd->last_imu_vts_ns = clk.vts_ns(0);
}

//! One 512 byte SLAM transfer, the way slam_xfer_cb does it: process_slam_record takes data_lock itself
//! (psvr2.c:1617-1618, 1177), and the callback only processes a transfer whose actual_length is exactly one
//! record (psvr2.c:1638).
inline void feed_slam(struct psvr2_hmd *hmd, const uint8_t *buf)
{
	// The driver compares a record with the PC's clock at this moment. The simulated time runs by itself, so for this call the last
	// motion sample is one made just now (as it is on the real headset, give or take a report).
	const int64_t host_ns = hmd->checks.imu.last.host_ns;
	hmd->checks.imu.last.host_ns = (int64_t)os_monotonic_get_ns() + hmd->checks.imu.last.late_ns;
	psvr2_sim_process_slam_record(hmd, (uint8_t *)buf, (int)sizeof(struct slam_usb_record));
	hmd->checks.imu.last.host_ns = host_ns;
}

} // namespace sim