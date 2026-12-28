// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
#include "../edid.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); bad = 1; } } while (0)
static int bad;
static void fix(uint8_t *b) { uint8_t s = 0; for (int i = 0; i < 127; i++) s += b[i]; b[127] = (uint8_t)-s; }
int main(void)
{
	// The headset's identity and own 1080p timing; no serial number.
	uint8_t e[384] = {0, 255, 255, 255, 255, 255, 255, 0, 0x4d, 0xd9, 0x07, 0xc2}, before[384];
	const uint8_t own[18] = {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0, 0x20, 0xc2, 0x31, 0, 0, 0x1e};
	memcpy(e + 54, own, 18); e[75] = 0x10; e[126] = 2; fix(e); e[128] = 2; fix(e + 128); e[256] = 0x70; fix(e + 256);
	memcpy(before, e, 384);
	CHECK(edid_is_psvr2(e, 384));
	for (size_t i = 0; i < sizeof(vr_modes) / sizeof(vr_modes[0]); i++) { // each one replaces the one before
		const struct vr_mode *m = &vr_modes[i];
		CHECK(edid_add_mode(e, 384, m));
		CHECK(edid_is_psvr2(e, 384));
		const uint8_t *d = e + 72; // read back as a screen would
		uint32_t w = d[2] | (d[4] >> 4) << 8, hb = d[3] | (d[4] & 15) << 8, h = d[5] | (d[7] >> 4) << 8, vb = d[6] | (d[7] & 15) << 8;
		double hz = (d[0] | d[1] << 8) * 10000.0 / ((w + hb) * (h + vb));
		CHECK(w == m->w && h == m->h && hb == m->h_front + m->h_sync + m->h_back && vb == m->v_front + m->v_sync + m->v_back && fabs(hz - atof(m->hz)) < 0.01);
		CHECK((d[8] | (d[11] >> 6) << 8) == (int)m->h_front && (d[9] | (d[11] >> 4 & 3) << 8) == (int)m->h_sync);
		CHECK((uint32_t)(d[10] >> 4 | (d[11] >> 2 & 3) << 4) == m->v_front && (uint32_t)((d[10] & 15) | (d[11] & 3) << 4) == m->v_sync);
		CHECK(d[17] == (m->v_positive ? 0x1e : 0x1a));
		CHECK(memcmp(e, before, 72) == 0 && memcmp(e + 90, before + 90, 37) == 0 && memcmp(e + 128, before + 128, 256) == 0);
	}
	// The half rate one: the headset's totals (4500x2200) and half of its 890.11 MHz.
	const struct vr_mode *half = &vr_modes[3];
	CHECK(strcmp(half->name, "4000half") == 0 && half->v_positive && abs((int)half->clock_10khz * 2 - 89011) <= 1);
	CHECK(half->w + half->h_front + half->h_sync + half->h_back == 4500 && half->h + half->v_front + half->v_sync + half->v_back == 2200);
	const struct vr_mode *third = &vr_modes[4]; // the same totals and a third of 1186.81 MHz
	CHECK(strcmp(third->name, "4000third") == 0 && third->v_positive && abs((int)third->clock_10khz * 3 - 118681) <= 1);
	CHECK(third->w + third->h_front + third->h_sync + third->h_back == 4500 && third->h + third->v_front + third->v_sync + third->v_back == 2200);
	memcpy(e, before, 384); e[10] = 8; fix(e); CHECK(!edid_add_mode(e, 384, vr_modes)); // another monitor
	memcpy(e, before, 384); e[200] ^= 1; CHECK(!edid_add_mode(e, 384, vr_modes)); // damaged
	memcpy(e, before, 384); CHECK(!edid_add_mode(e, 256, vr_modes)); // cut off
	memcpy(e, before, 384); e[72] = 1; fix(e); CHECK(!edid_add_mode(e, 384, vr_modes)); // the place is taken
	puts(bad ? "FAILED" : "PASS");
	return bad;
}
