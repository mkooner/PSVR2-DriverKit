// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The bottom camera pair as monado-service's passthrough (xrt_passthrough_source).
 * @ingroup drv_psvr2
 */

#pragma once

#include "xrt/xrt_device.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct psvr2_passthrough;

//! NULL on failure. @p head is the PS VR2.
struct psvr2_passthrough *
psvr2_passthrough_create(struct xrt_device *head);

struct xrt_passthrough_source *
psvr2_passthrough_source(struct psvr2_passthrough *pt);

//! USB thread: two BC4 images (the transfer after its header). Copied if pictures are wanted.
void
psvr2_passthrough_push(struct psvr2_passthrough *pt, const uint8_t *bc4_pair, size_t size, int64_t exposure_mono_ns);

//! USB thread: the function button's state, every status report.
void
psvr2_passthrough_button(struct psvr2_passthrough *pt, bool pressed, int64_t now_ns);

//! Stops its thread (it uses the headset, so before that goes); push and button may still be called.
void
psvr2_passthrough_stop(struct psvr2_passthrough *pt);

//! Once nothing calls push and button any more.
void
psvr2_passthrough_destroy(struct psvr2_passthrough **pt_ptr);

#ifdef __cplusplus
}
#endif
