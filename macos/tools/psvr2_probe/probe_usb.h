// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * One run with the headset: open, listen, put everything back. The only file that talks to USB.
 */
#pragma once

#include "probe_decode.h"

enum probe_exit
{
	PROBE_EXIT_OK = 0,
	PROBE_EXIT_ERROR = 1,
	PROBE_EXIT_NO_HEADSET = 2,
	PROBE_EXIT_REFUSED = 3, //!< the headset is there, but couldn't be used
	PROBE_EXIT_LOST = 4,    //!< unplugged, or its streams stopped, during the run
};

struct probe_usb_result
{
	bool started; //!< the headset was opened and at least one interface with it: there is something to sum up
	struct probe_info info;
	struct probe_stats stats;
	struct probe_end end;
};

//! Ctrl-C and the like. Safe to call from a signal handler.
void
probe_usb_stop(void);

/*!
 * Listens for @p duration_ms and says what goes on in @p log. With @p record_path the packets are written there too; the file
 * is only made once a headset is open. Returns an enum probe_exit.
 */
int
probe_usb_run(uint32_t duration_ms, const char *record_path, FILE *log, struct probe_usb_result *out);
