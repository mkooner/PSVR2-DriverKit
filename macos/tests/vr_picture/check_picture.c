// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*
 * Compares two pictures of the same still scene, as the compositor made them for the headset (raw RGBA): one with the lens
 * correction and one without. Every pixel of the corrected one has to be the uncorrected one, taken where the
 * driver's own formula (psvr2_distortion.c, built in here) says, for each eye and each colour.
 *
 *   check_picture WxH corrected.rgba plain.rgba [full.rgba]
 *
 * full.rgba: the corrected picture in 4000x2040. The corrected one has to be that one scaled down, for each eye and colour:
 * off by at most 0.5 of 255 on average, and at most 1 % of the values by more than 16.
 *
 * To show that the check can fail, it also compares with the eyes swapped, upside down, with red and blue swapped and without
 * any correction: each has to fit much worse. Exit code: 0 fits, 1 doesn't, 2 can't read.
 */
#include "xrt/xrt_defines.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FULL_W 4000
#define FULL_H 2040

static int W, H; // of the picture for both eyes
#define EYE (W / 2)

void
psvr2_compute_distortion_asymmetric(float *calibration, struct xrt_uv_triplet *out, int eye, float u, float v);

enum wrong { RIGHT, SWAPPED_EYES, UPSIDE_DOWN, SWAPPED_COLOURS, NO_LENS, WRONGS };
static const char *names[WRONGS] = {"as it should be", "eyes swapped", "upside down", "red and blue swapped", "no lens correction"};

static unsigned char *
load(const char *path, int w, int h)
{
	unsigned char *data = malloc((size_t)w * h * 4);
	FILE *f = fopen(path, "rb");
	if (f == NULL || fread(data, 1, (size_t)w * h * 4, f) != (size_t)w * h * 4 || fgetc(f) != EOF) {
		fprintf(stderr, "%s isn't a %dx%d picture\n", path, w, h);
		exit(2);
	}
	fclose(f);
	return data;
}

// As psvr2_hmd's calibration for the made-up lens values in fake_libusb.c; see distortion_calibration in psvr2.c.
static void
calibration(float c[8])
{
	const double p[7] = {0.51f, 0.49f, 0.50f, 0.52f, 0.30f, -0.20f, 0.01f};
	c[0] = (((-p[0] - p[6]) * 29.9 + 14.95) / 1000.0 - 3.22) / 32.46199;
	c[1] = (((-p[1] * 29.9) + 14.95) / 1000.0) / 32.46199;
	c[2] = (((p[6] - p[2]) * 29.9 + 14.95) / 1000.0 + 3.22) / 32.46199;
	c[3] = (((-p[3] * 29.9) + 14.95) / 1000.0) / 32.46199;
	c[4] = cosf(-p[4] * M_PI / 180.0);
	c[5] = sinf(-p[4] * M_PI / 180.0);
	c[6] = cosf(-p[5] * M_PI / 180.0);
	c[7] = sinf(-p[5] * M_PI / 180.0);
}

// The value at (u, v) of one eye's half, between the pixels; -1 when it is off the picture or too near its edge.
static double
sample(const unsigned char *plain, int eye, double u, double v, int colour)
{
	double x = u * EYE - 0.5, y = v * H - 0.5;
	if (!(x >= 2 && y >= 2 && x < EYE - 3 && y < H - 3)) {
		return -1;
	}
	int xi = (int)x, yi = (int)y;
	double fx = x - xi, fy = y - yi;
	const unsigned char *a = plain + 4 * ((size_t)yi * W + eye * EYE + xi) + colour, *b = a + 4 * W;
	return (1 - fy) * ((1 - fx) * a[0] + fx * a[4]) + fy * ((1 - fx) * b[0] + fx * b[4]);
}

// The average of the part of the full picture that pixel (x, y) of one eye's half covers.
static double
scaled(const unsigned char *full, int eye, int x, int y, int colour)
{
	const double step = (double)FULL_W / W, left = x * step, top = y * step;
	double sum = 0;
	for (int fy = (int)top; fy < top + step - 1e-9; fy++) {
		const double high = fmin(fy + 1, top + step) - fmax(fy, top);
		for (int fx = (int)left; fx < left + step - 1e-9; fx++) {
			const double wide = fmin(fx + 1, left + step) - fmax(fx, left);
			sum += high * wide * full[4 * ((size_t)fy * FULL_W + eye * (FULL_W / 2) + fx) + colour];
		}
	}
	return sum / (step * step);
}

// Is `is` the full picture scaled down? Returns 1 if not. The same wrong pictures as in main have to fit worse.
static int
compare_scaled(const unsigned char *is, const unsigned char *plain, const unsigned char *full)
{
	int bad = 0;
	for (int eye = 0; eye < 2; eye++) {
		double off[WRONGS] = {0};
		for (int w = 0; w < WRONGS; w++) {
			const unsigned char *from = w == NO_LENS ? plain : is;
			const int half = w == SWAPPED_EYES ? !eye : eye;
			double sum = 0;
			long far = 0;
			for (int y = 0; y < H; y++) {
				for (int x = 0; x < EYE; x++) {
					const int row = w == UPSIDE_DOWN ? H - 1 - y : y;
					const unsigned char *p = from + 4 * ((size_t)row * W + half * EYE + x);
					for (int k = 0; k < 3; k++) {
						double d = fabs(scaled(full, eye, x, y, k) - p[w == SWAPPED_COLOURS ? 2 - k : k]);
						sum += d;
						far += d > 16;
					}
				}
			}
			const double n = 3.0 * EYE * H;
			off[w] = sum / n;
			printf("%s eye, against 4000x2040 scaled down, %-22s off by %6.3f of 255 on average, %5.2f %% by more than 16\n",
			       eye == 0 ? "left " : "right", names[w], off[w], 100.0 * far / n);
			bad |= w == RIGHT && (off[w] > 0.5 || far > 0.01 * n);
			bad |= w != RIGHT && off[w] < 2 * off[RIGHT];
		}
	}
	return bad;
}

int
main(int argc, char **argv)
{
	if ((argc != 4 && argc != 5) || sscanf(argv[1], "%dx%d", &W, &H) != 2 || W < 8 || H < 8 || W * FULL_H != H * FULL_W) {
		fprintf(stderr, "usage: check_picture WxH corrected.rgba plain.rgba [full.rgba]\n");
		return 2;
	}
	const unsigned char *lens = load(argv[2], W, H), *plain = load(argv[3], W, H);
	float c[8];
	calibration(c);
	int bad = argc == 5 ? compare_scaled(lens, plain, load(argv[4], FULL_W, FULL_H)) : 0;
	for (int eye = 0; eye < 2; eye++) {
		double off[WRONGS] = {0};
		for (int w = 0; w < WRONGS; w++) {
			double sum = 0;
			long n = 0, far = 0;
			for (int y = 0; y < H; y++) {
				for (int x = 0; x < EYE; x++) {
					float u = (x + 0.5f) / EYE, v = (y + 0.5f) / H;
					struct xrt_uv_triplet t;
					psvr2_compute_distortion_asymmetric(c, &t, w == SWAPPED_EYES ? !eye : eye, u, v);
					const struct xrt_vec2 *uv = (const struct xrt_vec2 *)&t;
					const unsigned char *is = lens + 4 * ((size_t)y * W + eye * EYE + x);
					for (int k = 0; k < 3; k++) {
						struct xrt_vec2 at = uv[w == SWAPPED_COLOURS ? 2 - k : k];
						if (w == NO_LENS) {
							at = (struct xrt_vec2){u, v};
						}
						double s = sample(plain, eye, at.x, w == UPSIDE_DOWN ? 1 - at.y : at.y, k);
						if (s >= 0) {
							double d = fabs(s - is[k]);
							sum += d;
							far += d > 16;
							n++;
						}
					}
				}
			}
			off[w] = n > 0 ? sum / n : 1e9;
			printf("%s eye, %-22s off by %6.3f of 255 on average, %5.2f %% of values off by more than 16\n",
			       eye == 0 ? "left " : "right", names[w], off[w], n > 0 ? 100.0 * far / n : 100.0);
		}
		// The wrong ones say whether the picture has enough in it to tell.
		bad |= off[RIGHT] > 1.0;
		for (int w = 1; w < WRONGS; w++) {
			bad |= off[w] < 2 * off[RIGHT];
		}
	}
	// Two different pictures, not one twice.
	double sum = 0;
	for (size_t y = 0; y < (size_t)H; y++) {
		for (size_t x = 0; x < (size_t)EYE; x++) {
			sum += abs(plain[4 * (y * W + x) + 1] - plain[4 * (y * W + EYE + x) + 1]);
		}
	}
	printf("left and right eye differ by %.2f of 255 on average\n", sum / ((double)EYE * H));
	bad |= sum == 0;
	printf(bad ? "FAILED\n" : "passed\n");
	return bad;
}
