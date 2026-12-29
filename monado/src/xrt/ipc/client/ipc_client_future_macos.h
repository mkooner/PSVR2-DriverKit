// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS: included before ipc_client_future.c, whose own wait() clashes with the one that <stdlib.h> declares there.
 * @ingroup ipc_client
 */

#pragma once

#include <stdlib.h>
#include <sys/wait.h>

#define wait ipc_client_future_wait
