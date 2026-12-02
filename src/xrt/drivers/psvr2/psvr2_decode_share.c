// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The bottom camera pair decoded once for passthrough and hand tracking.
 *
 * Both get the same transfer and each decoded it: with the room shown and hands tracked, every pair twice. The pair is
 * known by its bytes (compared in full), so nothing has to be passed along with it, and the pixels are what decoding it
 * gives, whoever did it (psvr2_pt_decode and the hand tracker's precise bcdec give the same palette for every block).
 * Alone, each decodes as before and nothing is kept. One for the process: the hand tracker can outlive the headset's
 * device, so this is never freed (3 MB, from the first time both decode).
 * @ingroup drv_psvr2
 */
#include "psvr2_decode_share.h"

#include "os/os_time.h"
#include "util/u_time.h"

#include "psvr2_passthrough_view.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define PAIR_BYTES (2 * PSVR2_PT_IMAGE_BYTES)
#define IMAGE_PIXELS (PSVR2_PT_STRIDE * PSVR2_PT_ROWS)
#define TOGETHER_NS (100 * (int64_t)U_TIME_1MS_IN_NS)

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_done = PTHREAD_COND_INITIALIZER;
static int64_t g_last_ns[2];
static uint8_t *g_pair;  //!< The compressed pair the pixels are of.
static uint8_t *g_pixels; //!< Both images.
static bool g_there;     //!< The pixels are made.
static bool g_making;    //!< Someone makes them now.

static void
decode(const uint8_t *bc4_pair, uint8_t *const out[2])
{
	for (int i = 0; i < 2; i++) {
		psvr2_pt_decode(bc4_pair + (size_t)i * PSVR2_PT_IMAGE_BYTES, out[i]);
	}
}

bool
psvr2_decode_shared(enum psvr2_decode_user who)
{
	pthread_mutex_lock(&g_lock);
	const int64_t other = g_last_ns[1 - who];
	pthread_mutex_unlock(&g_lock);
	return other != 0 && os_monotonic_get_ns() - other < TOGETHER_NS;
}

void
psvr2_decode_pair(enum psvr2_decode_user who, const uint8_t *bc4_pair, uint8_t *const out[2])
{
	const int64_t now = os_monotonic_get_ns();
	pthread_mutex_lock(&g_lock);
	g_last_ns[who] = now;
	const bool together = g_last_ns[1 - who] != 0 && now - g_last_ns[1 - who] < TOGETHER_NS;
	if (together && g_pair == NULL) {
		g_pair = malloc(PAIR_BYTES);
		g_pixels = malloc(2 * IMAGE_PIXELS);
		if (g_pair == NULL || g_pixels == NULL) {
			free(g_pair);
			free(g_pixels);
			g_pair = g_pixels = NULL;
		}
	}
	if (!together || g_pair == NULL) {
		pthread_mutex_unlock(&g_lock);
		decode(bc4_pair, out);
		return;
	}
	// The same pair is being made: waiting is shorter than making it again.
	while (g_making && memcmp(g_pair, bc4_pair, PAIR_BYTES) == 0) {
		pthread_cond_wait(&g_done, &g_lock);
	}
	if (g_there && memcmp(g_pair, bc4_pair, PAIR_BYTES) == 0) {
		for (int i = 0; i < 2; i++) {
			memcpy(out[i], g_pixels + (size_t)i * IMAGE_PIXELS, IMAGE_PIXELS);
		}
		pthread_mutex_unlock(&g_lock);
		return;
	}
	// Another pair is being made (the other is a picture behind or ahead): this one alone.
	const bool mine = !g_making;
	if (mine) {
		memcpy(g_pair, bc4_pair, PAIR_BYTES);
		g_there = false;
		g_making = true;
	}
	pthread_mutex_unlock(&g_lock);
	decode(bc4_pair, out);
	if (mine) {
		pthread_mutex_lock(&g_lock);
		for (int i = 0; i < 2; i++) {
			memcpy(g_pixels + (size_t)i * IMAGE_PIXELS, out[i], IMAGE_PIXELS);
		}
		g_there = true;
		g_making = false;
		pthread_cond_broadcast(&g_done);
		pthread_mutex_unlock(&g_lock);
	}
}
