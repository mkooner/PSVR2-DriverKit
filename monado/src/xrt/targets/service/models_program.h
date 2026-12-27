// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-xr-models (hands and controllers over WayVR), started and stopped with monado-service.
 * @ingroup ipc
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

//! With PSVR2_CONTROLLER_MODELS=1; on Windows unless that's 0. Its process, or -1. It waits for the service and WayVR itself.
int
models_program_start(void);

//! Nothing if @p pid is -1.
void
models_program_stop(int pid);

#ifdef __cplusplus
}
#endif
