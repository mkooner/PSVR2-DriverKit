// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Who uses the headset's cameras, and the one camera mode that follows from it.
 *
 * The headset sends one kind of camera picture at a time. Each user says what it wants for itself; saying it again or
 * letting go twice changes nothing, and nobody can let go of another's.
 * @ingroup drv_psvr2
 */
#pragma once

#include "psvr2_protocol.h"

#include <stdbool.h>

enum psvr2_camera_user
{
	PSVR2_CAMERA_HANDS,       //!< Hand tracking.
	PSVR2_CAMERA_STEAMVR,     //!< SteamVR's camera (Room View and games).
	PSVR2_CAMERA_PASSTHROUGH, //!< monado-service's passthrough.
	PSVR2_CAMERA_USERS,
};

enum psvr2_camera_want
{
	PSVR2_CAMERA_WANT_NONE,
	PSVR2_CAMERA_WANT_BOTTOM_IF_FREE, //!< As BOTTOM, but not while anybody wants ALL (nobody sees the pictures).
	PSVR2_CAMERA_WANT_BOTTOM, //!< The bottom pair at full size (mode 0x10).
	PSVR2_CAMERA_WANT_ALL,    //!< All four cameras, 640x640 each (mode 0xa).
};

//! The camera mode for what everybody wants: the full-size bottom pair before all four, all four
//! before BOTTOM_IF_FREE. @p none: when nobody wants any.
static inline enum psvr2_camera_mode
psvr2_camera_pick(const enum psvr2_camera_want wants[PSVR2_CAMERA_USERS], enum psvr2_camera_mode none)
{
	bool bottom = false, all = false, if_free = false;
	for (int i = 0; i < PSVR2_CAMERA_USERS; i++) {
		bottom = bottom || wants[i] == PSVR2_CAMERA_WANT_BOTTOM;
		all = all || wants[i] == PSVR2_CAMERA_WANT_ALL;
		if_free = if_free || wants[i] == PSVR2_CAMERA_WANT_BOTTOM_IF_FREE;
	}
	return bottom    ? PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4
	       : all     ? PSVR2_CAMERA_MODE_10
	       : if_free ? PSVR2_CAMERA_MODE_BOTTOM_SBS_BC4
	                 : none;
}
