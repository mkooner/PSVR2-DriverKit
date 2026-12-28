// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Makes a thread that draws frames wake up on time, macOS only (KI-23).
 * @ingroup aux_util
 */

#pragma once

#include "util/u_logging.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * Gives the calling thread the time constraint policy, as audio threads have. For a thread that sleeps until a point in time
 * and then works for a short while. Needs no special rights.
 *
 * macOS lets ordinary threads oversleep by up to about half of the time they asked for, to save power: 1.5 ms in the middle case
 * and up to 4 ms were measured for the compositor, of the 8.3 ms a frame has at 120 Hz. Threads with this policy are left out.
 */
bool
u_macos_try_to_set_realtime_priority_on_thread(enum u_logging_level log_level, const char *name);

#ifdef __cplusplus
}
#endif
