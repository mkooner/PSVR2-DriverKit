// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Theater feed's capture for games without an X11 window (Wayland): the monitor's pictures through the
 *         desktop's screen-cast portal and PipeWire, as GPU buffers.
 */
#pragma once

#include "theater_capture.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct tport_config
{
	/*!
	 * A PipeWire node to read directly instead of asking the portal (tests, with a compositor of their own); 0: the
	 * portal.
	 */
	uint32_t node;
	//! Ask for permission when none is remembered (the desktop shows its dialog); else only a remembered one is used.
	int may_ask;
	//! The buffer layouts (DRM format modifiers) the receiver can import.
	uint64_t modifiers[64];
	int n_modifiers;
	//! Each new picture; pic->fd belongs to the receiver.
	void (*picture)(const struct tcap_picture *pic);
	tcap_log_fn log;
};

//! Whether a permission is remembered (its content may still be refused by the desktop later).
int
tport_has_permission(void);

//! Starts the capture on its own thread; nothing when it's running. Returns whether it's running.
int
tport_start(const struct tport_config *cfg);

//! Asks the capture to end (returns at once).
void
tport_stop(void);

//! Ends the capture and waits until its thread is gone.
void
tport_join(void);

//! 0: not running, 1: starting (or waiting for the permission), 2: pictures are coming.
int
tport_state(void);

#ifdef __cplusplus
}
#endif
