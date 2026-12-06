// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//
// Re-runs a Sense controller's 3DoF fusion from its IMU recording (PSSENSE_RECORD_FILE sense-*-L/R.csv) with the
// driver's own code (m_imu_3dof, pssense_imu_rest.h, pssense_tilt_guard.h), optionally with an extra gyro bias, and
// writes the same CSV with the recomputed orientation, for ct_replay. Lines starting with '#' are copied.
//
// Usage: imu_refuse in.csv out.csv [--bias X Y Z deg/s] [--bias-ramp DPS_PER_MIN] [--guard] [--report]
//   --bias-ramp: the extra bias grows by this much per minute on the bias axes (a bias moving as the controller warms)
#include "math/m_api.h"
#include "math/m_imu_3dof.h"
#include "math/m_vec3.h"
#include "pssense/pssense_imu_rest.h"
#include "pssense/pssense_tilt_guard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: imu_refuse in.csv out.csv [--bias X Y Z] [--bias-ramp R] [--guard] [--report]\n");
		return 1;
	}
	struct xrt_vec3 extra = {0, 0, 0};
	float ramp = 0.0f;
	bool guard_on = false, report = false, no_rest = false;
	// --kick DEG T: at T s turn the fusion DEG about the world X axis once (an up error), then report how long until
	// its up is within 5 deg of the recorded orientation's again.
	double kick_deg = 0, kick_s = -1, kick_done_s = -1, kick_back_s = -1, tilt_max_after = 0;
	for (int i = 3; i < argc; i++) {
		if (!strcmp(argv[i], "--bias") && i + 3 < argc) {
			extra.x = atof(argv[i + 1]) * (float)M_PI / 180.0f;
			extra.y = atof(argv[i + 2]) * (float)M_PI / 180.0f;
			extra.z = atof(argv[i + 3]) * (float)M_PI / 180.0f;
			i += 3;
		} else if (!strcmp(argv[i], "--bias-ramp") && i + 1 < argc) {
			ramp = atof(argv[++i]);
		} else if (!strcmp(argv[i], "--guard")) {
			guard_on = true;
		} else if (!strcmp(argv[i], "--no-rest")) {
			no_rest = true; // after the start-up levelling: as if the controller never rests again
		} else if (!strcmp(argv[i], "--kick") && i + 2 < argc) {
			kick_deg = atof(argv[i + 1]);
			kick_s = atof(argv[i + 2]);
			i += 2;
		} else if (!strcmp(argv[i], "--report")) {
			report = true;
		}
	}
	FILE *in = fopen(argv[1], "r"), *out = fopen(argv[2], "w");
	if (!in || !out) {
		perror("open");
		return 1;
	}
	struct m_imu_3dof f;
	m_imu_3dof_init(&f, M_IMU_3DOF_USE_GRAVITY_DUR_20MS);
	struct pssense_imu_rest rest;
	memset(&rest, 0, sizeof(rest));
	struct pssense_tilt_guard guard;
	memset(&guard, 0, sizeof(guard));
	char line[1024];
	long rows = 0, active_rows = 0;
	double first_on_s = -1;
	double sum_diff = 0, max_diff = 0;
	int64_t first_ns = 0;
	float ext_len = m_vec3_len(extra);
	while (fgets(line, sizeof(line), in)) {
		if (line[0] == '#' || line[0] == 'h') {
			fputs(line, out);
			continue;
		}
		long long host_ns, imu_ns;
		float g[3], a[3], q[4];
		if (sscanf(line, "%lld,%lld,%f,%f,%f,%f,%f,%f,%f,%f,%f,%f", &host_ns, &imu_ns, &g[0], &g[1], &g[2], &a[0],
		           &a[1], &a[2], &q[0], &q[1], &q[2], &q[3]) != 12) {
			fputs(line, out);
			continue;
		}
		if (first_ns == 0) {
			first_ns = imu_ns;
		}
		float k = 1.0f;
		if (ramp != 0.0f && ext_len > 0.0f) {
			const float mins = (float)(imu_ns - first_ns) / 60e9f;
			k = 1.0f + ramp * mins / (ext_len * 180.0f / (float)M_PI);
		}
		// With --no-rest the extra bias starts after the start-up levelling: a bias that moved after it was measured.
		const float on = (!no_rest || rest.leveled) ? 1.0f : 0.0f;
		struct xrt_vec3 gyro = {g[0] + extra.x * k * on, g[1] + extra.y * k * on, g[2] + extra.z * k * on};
		struct xrt_vec3 accel = {a[0], a[1], a[2]};
		if (!(no_rest && rest.leveled)) {
			pssense_imu_rest_push(&rest, &f, imu_ns, &gyro, &accel);
		}
		m_imu_3dof_update(&f, (uint64_t)imu_ns, &accel, &gyro);
		if (kick_s >= 0 && kick_done_s < 0 && (imu_ns - first_ns) / 1e9 >= kick_s) {
			struct xrt_vec3 ax = {1, 0, 0};
			struct xrt_quat kq, o2;
			math_quat_from_angle_vector((float)(kick_deg * M_PI / 180.0), &ax, &kq);
			math_quat_rotate(&kq, &f.rot, &o2);
			f.rot = o2;
			kick_done_s = (imu_ns - first_ns) / 1e9;
		}
		if (guard_on && rest.leveled) { // the start-up levelling stays the rest logic's
			struct xrt_vec3 gu = m_vec3_sub(gyro, f.gyro_bias.value);
			bool on = pssense_tilt_guard_push(&guard, imu_ns, &accel, &gu, &f.rot);
			active_rows += guard.active ? 1 : 0;
			if (on && first_on_s < 0) first_on_s = (imu_ns - first_ns) / 1e9;
			if (on && report) {
				fprintf(stderr, "guard on at %.1f s (error %.1f deg)\n", (imu_ns - first_ns) / 1e9, guard.error_deg);
			}
		}
		// Fidelity against the recorded orientation.
		struct xrt_quat rq = {q[0], q[1], q[2], q[3]};
		float d = fabsf(rq.x * f.rot.x + rq.y * f.rot.y + rq.z * f.rot.z + rq.w * f.rot.w);
		double ang = 2.0 * acos(d > 1.0f ? 1.0 : d) * 180.0 / M_PI;
		if (kick_done_s >= 0) {
			// Up error only (yaw left out): world up seen in each orientation's body frame.
			struct xrt_vec3 up = {0, 1, 0}, b1, b2;
			struct xrt_quat c1 = f.rot, c2 = rq;
			math_quat_invert(&c1, &c1);
			math_quat_invert(&c2, &c2);
			math_quat_rotate_vec3(&c1, &up, &b1);
			math_quat_rotate_vec3(&c2, &up, &b2);
			double dt = b1.x * b2.x + b1.y * b2.y + b1.z * b2.z;
			double tilt = acos(dt > 1 ? 1 : dt < -1 ? -1 : dt) * 180.0 / M_PI;
			double t = (imu_ns - first_ns) / 1e9;
			if (t - kick_done_s > 0.5 && tilt < 5.0 && kick_back_s < 0) {
				kick_back_s = t - kick_done_s;
			}
			if (kick_back_s < 0 && tilt > tilt_max_after) {
				tilt_max_after = tilt;
			}
		}
		sum_diff += ang;
		max_diff = ang > max_diff ? ang : max_diff;
		rows++;
		fprintf(out, "%lld,%lld,%.6f,%.6f,%.6f,%.5f,%.5f,%.5f,%.7f,%.7f,%.7f,%.7f\n", host_ns, imu_ns, gyro.x, gyro.y,
		        gyro.z, accel.x, accel.y, accel.z, f.rot.x, f.rot.y, f.rot.z, f.rot.w);
	}
	if (kick_done_s >= 0) {
		fprintf(stderr, "kick %.0f deg at %.1f s: up within 5 deg again after %.1f s (largest up error %.1f deg)\n",
		        kick_deg, kick_done_s, kick_back_s, tilt_max_after);
	}
	if (report) {
		fprintf(stderr, "%ld samples; recomputed vs recorded orientation: mean %.2f deg, max %.2f deg; guard engaged %u x, "
		        "active %.0f%% of samples, first at %.1f s, leveled by rest: %s; largest window error %.1f deg\n",
		        rows, sum_diff / (rows ? rows : 1), max_diff, guard.engaged, 100.0 * active_rows / (rows ? rows : 1),
		        first_on_s, rest.leveled ? "yes" : "no", guard.max_error_deg);
	}
	fclose(in);
	fclose(out);
	return 0;
}
