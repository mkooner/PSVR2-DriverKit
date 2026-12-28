// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*
 * Looks at the pictures that the compositor made for the headset (4000x2040, raw RGBA, see comp_macos_picture.h).
 *
 *   compare colours PICTURE        the picture is metal_picture's: four known colours in each eye, the right way up
 *   compare same PICTURE PICTURE   the two are equal, within 2 of 255
 *
 * colours leaves out MARGIN pixels at the border between two colours and at the eye's own border, where they mix.
 * same counts every pixel. hello_xr has thin edges that two GPU programs may round to different sides of a pixel: a pixel
 * passes too if its value lies within 2 of the range that the other picture has in the 3x3 pixels around it, both ways.
 * How many needed that is printed, and more than 1 in 1000 is a failure.
 *
 * Exit code: 0 passed, 1 not, 2 can't read.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 4000
#define H 2040
#define EYE (W / 2)
#define MARGIN 24
#define NEAR 2

// [eye][top left, top right, bottom left, bottom right], as metal_picture.m draws them.
static const int colours[2][4][3] = {
    {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {128, 128, 128}},
    {{0, 255, 255}, {255, 0, 255}, {255, 255, 0}, {255, 128, 0}},
};

static unsigned char *
load(const char *path)
{
	unsigned char *data = malloc((size_t)W * H * 4);
	FILE *f = fopen(path, "rb");
	if (f == NULL || fread(data, 1, (size_t)W * H * 4, f) != (size_t)W * H * 4 || fgetc(f) != EOF) {
		fprintf(stderr, "%s isn't a %dx%d picture\n", path, W, H);
		exit(2);
	}
	fclose(f);
	return data;
}

static bool
check_colours(const unsigned char *p)
{
	bool ok = true;
	for (int eye = 0; eye < 2; eye++) {
		for (int part = 0; part < 4; part++) {
			const int x0 = eye * EYE + (part % 2) * (EYE / 2), y0 = (part / 2) * (H / 2);
			const int *want = colours[eye][part];
			int worst = 0;
			for (int y = y0 + MARGIN; y < y0 + H / 2 - MARGIN; y++) {
				for (int x = x0 + MARGIN; x < x0 + EYE / 2 - MARGIN; x++) {
					for (int k = 0; k < 3; k++) {
						int d = abs(p[4 * ((size_t)y * W + x) + k] - want[k]);
						worst = d > worst ? d : worst;
					}
				}
			}
			const unsigned char *mid = p + 4 * ((size_t)(y0 + H / 4) * W + x0 + EYE / 4);
			printf("%s eye, %-12s wanted %3d %3d %3d, middle is %3d %3d %3d, worst pixel off by %d%s\n",
			       eye == 0 ? "left " : "right",
			       (const char *[]){"top left", "top right", "bottom left", "bottom right"}[part], want[0], want[1],
			       want[2], mid[0], mid[1], mid[2], worst, worst <= NEAR ? "" : "  WRONG");
			ok &= worst <= NEAR;
		}
	}
	return ok;
}

// Is the value of a at (x, y) within NEAR of what b has in the 3x3 pixels around it?
static bool
near_neighbours(const unsigned char *a, const unsigned char *b, int x, int y, int k)
{
	int low = 255, high = 0;
	for (int v = y > 0 ? y - 1 : 0; v <= y + 1 && v < H; v++) {
		for (int u = x > 0 ? x - 1 : 0; u <= x + 1 && u < W; u++) {
			int s = b[4 * ((size_t)v * W + u) + k];
			low = s < low ? s : low;
			high = s > high ? s : high;
		}
	}
	int s = a[4 * ((size_t)y * W + x) + k];
	return s >= low - NEAR && s <= high + NEAR;
}

static bool
check_same(const unsigned char *a, const unsigned char *b)
{
	long differ = 0, edge = 0, wrong = 0;
	int worst = 0;
	long lit = 0;
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			int most = 0;
			bool excused = true;
			for (int k = 0; k < 3; k++) {
				int s = a[4 * ((size_t)y * W + x) + k], d = abs(s - b[4 * ((size_t)y * W + x) + k]);
				most = d > most ? d : most;
				lit += s;
				if (d > NEAR) {
					excused &= near_neighbours(a, b, x, y, k) && near_neighbours(b, a, x, y, k);
				}
			}
			worst = most > worst ? most : worst;
			differ += most > 0;
			edge += most > NEAR && excused;
			wrong += most > NEAR && !excused;
		}
	}
	printf("%ld of %ld pixels differ at all, the most by %d of 255; off by more than %d: %ld on an edge, %ld elsewhere\n",
	       differ, (long)W * H, worst, NEAR, edge, wrong);
	if (lit == 0) {
		printf("both pictures are black\n");
	}
	return wrong == 0 && edge <= (long)W * H / 1000 && lit > 0;
}

int
main(int argc, char **argv)
{
	bool ok;
	if (argc == 3 && strcmp(argv[1], "colours") == 0) {
		ok = check_colours(load(argv[2]));
	} else if (argc == 4 && strcmp(argv[1], "same") == 0) {
		ok = check_same(load(argv[2]), load(argv[3]));
	} else {
		fprintf(stderr, "usage: compare colours PICTURE | compare same PICTURE PICTURE\n");
		return 2;
	}
	return ok ? 0 : 1;
}
