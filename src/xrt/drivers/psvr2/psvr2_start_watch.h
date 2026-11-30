// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: notices a headset that answers requests but sends nothing after the start, and says what to try. Plain
 *         logic (no USB), tested on its own.
 *
 * 2026-11-29 17:52: two starts in a row got at most one motion sample and no camera, SLAM or calibration data (grey screen)
 * until the headset was power-cycled. Status reports carry the wear sensor, so they come whether it's worn or not; the
 * calibration block came within 0.2 s in every good start looked at. Camera and SLAM data wait for it to be worn, so they
 * alone say nothing.
 *
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PSVR2_START_WAIT_NS (2 * 1000 * 1000 * 1000LL)
//! After a USB reset the headset takes longer.
#define PSVR2_START_WAIT_RESET_NS (3 * 1000 * 1000 * 1000LL)
//! Fewer status reports than this in a wait (normally some hundreds): silent.
#define PSVR2_START_MIN_STATUS 20

enum psvr2_start_action
{
	PSVR2_START_NOTHING = 0,
	PSVR2_START_RESTART, //!< cancel the streams, set them up and submit them again
	PSVR2_START_RESET,   //!< the same with a USB reset in between
	PSVR2_START_GIVE_UP, //!< nothing helped
	PSVR2_START_REVIVED, //!< data came after one of these
};

//! What has come from the headset since its streams were started.
struct psvr2_start_seen
{
	uint32_t status_reports;
	bool calibration; //!< the headset's own calibration block (not the saved copy)
	bool camera, slam;
};

struct psvr2_start_watch
{
	int stage; //!< 0 first wait, 1 after the restart, 2 after the reset, 3 done
	int64_t since_ns;
	uint32_t status_before;
};

static inline bool
psvr2_start_sends(const struct psvr2_start_watch *w, const struct psvr2_start_seen *s)
{
	if (s->status_reports - w->status_before < PSVR2_START_MIN_STATUS) {
		return false;
	}
	return s->calibration || s->camera || s->slam;
}

//! Call now and then from when the streams were submitted until stage 3; do what it says.
static inline enum psvr2_start_action
psvr2_start_watch_update(struct psvr2_start_watch *w, int64_t now_ns, const struct psvr2_start_seen *s)
{
	if (w->stage >= 3) {
		return PSVR2_START_NOTHING;
	}
	if (w->since_ns == 0) {
		w->since_ns = now_ns;
		w->status_before = s->status_reports;
		return PSVR2_START_NOTHING;
	}
	if (psvr2_start_sends(w, s)) {
		const bool revived = w->stage > 0;
		w->stage = 3;
		return revived ? PSVR2_START_REVIVED : PSVR2_START_NOTHING;
	}
	if (now_ns - w->since_ns < (w->stage == 2 ? PSVR2_START_WAIT_RESET_NS : PSVR2_START_WAIT_NS)) {
		return PSVR2_START_NOTHING;
	}
	w->stage++;
	w->since_ns = 0; // the next wait starts with the next call, after what is tried now
	switch (w->stage) {
	case 1: return PSVR2_START_RESTART;
	case 2: return PSVR2_START_RESET;
	default: return PSVR2_START_GIVE_UP;
	}
}

//! Whether a serial number field holds one (a headset that isn't ready answers with zeroes).
static inline bool
psvr2_serial_known(const char *field, int size)
{
	for (int i = 0; i < size && field[i] != '\0'; i++) {
		if (field[i] != ' ' && (unsigned char)field[i] != 0xff) {
			return true;
		}
	}
	return false;
}

//! Whether to go on with the start: everything there, or waited long enough for what is missing.
static inline bool
psvr2_ready_stop_waiting(bool serial, bool lens, int64_t waited_ns, int64_t since_serial_ns)
{
	if (!serial) {
		return waited_ns >= 5 * 1000 * 1000 * 1000LL;
	}
	return lens || since_serial_ns >= 1000 * 1000 * 1000LL;
}
