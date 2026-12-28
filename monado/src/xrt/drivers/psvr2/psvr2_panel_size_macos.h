// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The picture sizes the PS VR2 driver can be set to on macOS, for a Mac whose port can't send 4000x2040 (WP-24).
 * @ingroup drv_psvr2
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

//! Both eyes side by side. All have the same shape, so the field of view and the lens correction stay as they are.
struct psvr2_panel_size
{
	const char *name;
	uint32_t w, h;
	uint32_t v_total; //!< Lines with the blanking; for the smaller sizes from docs/macos-port/audit/vr-modes-on-macos.md.
};

static const struct psvr2_panel_size psvr2_panel_sizes[] = {
    {"4000x2040", 4000, 2040, 2200}, // the headset's own, and the default
    {"3200x1632", 3200, 1632, 1703},
    {"2000x1020", 2000, 1020, 1065},
};

//! The size called @p name; NULL if there is none.
static inline const struct psvr2_panel_size *
psvr2_panel_size_find(const char *name)
{
	for (size_t i = 0; i < sizeof(psvr2_panel_sizes) / sizeof(psvr2_panel_sizes[0]); i++) {
		if (strcmp(name, psvr2_panel_sizes[i].name) == 0) {
			return &psvr2_panel_sizes[i];
		}
	}
	return NULL;
}
