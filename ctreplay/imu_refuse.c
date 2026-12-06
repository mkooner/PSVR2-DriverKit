// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
//
// Re-runs a Sense controller's 3DoF fusion from its IMU recording (PSSENSE_RECORD_FILE sense-*-L/R.csv) with the
// driver's own code (m_imu_3dof, pssense_imu_rest.h, pssense_optical_tilt.h), optionally with an extra gyro bias, and
// writes the same CSV with the recomputed orientation, for ct_replay. Lines starting with '#' are copied.
//
// Usage: imu_refuse in.csv out.csv [--bias X Y Z deg/s] [--bias-ramp DPS_PER_MIN] [--fixes F.csv DEVICE] [--report]
//   --fixes: ct_replay's out.csv.fixes and this IMU file's device index there: every optical pose (the newest per
//            timestamp, as the driver takes them) turns the fusion's tilt toward it (pssense_optical_tilt.h). Reports
//            how far the fusion's up was from each pose's (what the tracker's IMU up checks see).
//   --bias-ramp: the extra bias grows by this much per minute on the bias axes (a bias moving as the controller warms)
#include "math/m_api.h"
#include "math/m_imu_3dof.h"
#include "math/m_vec3.h"
#include "pssense/pssense_imu_rest.h"
#include "pssense/pssense_optical_tilt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
cmp(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y;
}

int
main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: imu_refuse in.csv out.csv [--bias X Y Z] [--bias-ramp R] [--fixes F.csv DEVICE] [--report]\n");
		return 1;
	}
	struct xrt_vec3 extra = {0, 0, 0};
	float ramp = 0.0f;
	bool report = false, no_rest = false;
	const char *fixes_path = NULL;
	int fixes_dev = -1;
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
		} else if (!strcmp(argv[i], "--fixes") && i + 2 < argc) {
			fixes_path = argv[i + 1];
			fixes_dev = atoi(argv[i + 2]);
			i += 2;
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
	struct pssense_optical_tilt ot;
	memset(&ot, 0, sizeof(ot));
	// The optical poses (host time, orientation), newest per timestamp, in time order.
	long long *fx_t = NULL;
	struct xrt_quat *fx_q = NULL;
	size_t fx_n = 0, fx_cap = 0, fx_i = 0;
	if (fixes_path != NULL) {
		FILE *ff = fopen(fixes_path, "r");
		if (!ff) {
			perror("fixes");
			return 1;
		}
		char fl[512];
		while (fgets(fl, sizeof(fl), ff)) {
			int d;
			long long t;
			unsigned cam;
			float x, y, z, qx, qy, qz, qw;
			if (sscanf(fl, "%d,%lld,%u,%f,%f,%f,%f,%f,%f,%f", &d, &t, &cam, &x, &y, &z, &qx, &qy, &qz, &qw) != 10 ||
			    d != fixes_dev) {
				continue;
			}
			if (fx_n > 0 && t <= fx_t[fx_n - 1]) {
				continue; // the driver takes only a newer timestamp
			}
			if (fx_n == fx_cap) {
				fx_cap = fx_cap ? fx_cap * 2 : 4096;
				fx_t = realloc(fx_t, fx_cap * sizeof(*fx_t));
				fx_q = realloc(fx_q, fx_cap * sizeof(*fx_q));
			}
			fx_t[fx_n] = t;
			fx_q[fx_n] = (struct xrt_quat){qx, qy, qz, qw};
			fx_n++;
		}
		fclose(ff);
		fprintf(stderr, "%zu optical poses for device %d\n", fx_n, fixes_dev);
	}
	// What the tracker's IMU up checks see at each optical pose: the fusion's up vs the pose's, before correcting.
	long up_n = 0, up_over35 = 0;
	double up_sum = 0, up_max = 0;
	double *up_all = NULL;
	size_t up_cap = 0;
	char line[1024];
	long rows = 0;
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
		// Optical poses up to this sample's host time.
		while (fx_i < fx_n && fx_t[fx_i] <= host_ns) {
			struct xrt_quat inv;
			math_quat_invert(&fx_q[fx_i], &inv);
			struct xrt_vec3 up = {0, 1, 0}, up_opt, up_fus;
			math_quat_rotate_vec3(&inv, &up, &up_opt);
			struct xrt_quat finv;
			math_quat_invert(&f.rot, &finv);
			math_quat_rotate_vec3(&finv, &up, &up_fus);
			double dd = up_opt.x * up_fus.x + up_opt.y * up_fus.y + up_opt.z * up_fus.z;
			double ang = acos(dd > 1 ? 1 : dd < -1 ? -1 : dd) * 180.0 / M_PI;
			if ((size_t)up_n == up_cap) {
				up_cap = up_cap ? up_cap * 2 : 4096;
				up_all = realloc(up_all, up_cap * sizeof(*up_all));
			}
			up_all[up_n++] = ang;
			up_sum += ang;
			up_over35 += ang > 35.0;
			up_max = ang > up_max ? ang : up_max;
			if (getenv("OPTICAL_TILT_OFF") == NULL) {
				pssense_optical_tilt_correct(&ot, host_ns, &fx_q[fx_i], &f.rot, &f.rot);
			}
			fx_i++;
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
		fprintf(stderr, "%ld samples; recomputed vs recorded orientation: mean %.2f deg, max %.2f deg; leveled by rest: %s\n",
		        rows, sum_diff / (rows ? rows : 1), max_diff, rest.leveled ? "yes" : "no");
		if (up_n > 0) {

			qsort(up_all, up_n, sizeof(double), cmp);
			fprintf(stderr, "fusion up vs optical up at %ld poses: median %.1f deg, p90 %.1f, max %.1f; over 35 deg (the "
			        "tracker's gate): %ld (%.1f%%)\n",
			        up_n, up_all[up_n / 2], up_all[up_n * 9 / 10], up_max, up_over35, 100.0 * up_over35 / up_n);
		}
	}
	fclose(in);
	fclose(out);
	return 0;
}
