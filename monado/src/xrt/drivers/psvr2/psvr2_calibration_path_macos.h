// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Where the PS VR2 driver keeps its copy of a headset's calibration on macOS.
 * @ingroup drv_psvr2
 */

#pragma once

#include "util/u_file.h"

#include <CommonCrypto/CommonDigest.h>

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/*!
 * The path of the calibration copy in Monado's config folder, which is created with its parents. The name holds the
 * first 8 bytes of a SHA-256 of @p serial: the same every time, another for another headset, and never the number.
 */
static inline bool
psvr2_calibration_path_macos(const char *serial, char *out, size_t len)
{
	unsigned char digest[CC_SHA256_DIGEST_LENGTH];
	CC_SHA256(serial, (CC_LONG)strlen(serial), digest);

	char name[64];
	int n = snprintf(name, sizeof(name), "psvr2-calibration-");
	for (int i = 0; i < 8; i++) {
		n += snprintf(name + n, sizeof(name) - (size_t)n, "%02x", digest[i]);
	}
	snprintf(name + n, sizeof(name) - (size_t)n, ".bin");

	// Opening a file there creates the folder when it is missing; for reading, no file is made.
	FILE *f = u_file_open_file_in_config_dir(name, "rb");
	if (f != NULL) {
		fclose(f);
	}

	const int ret = u_file_get_path_in_config_dir(name, out, len);
	return ret > 0 && (size_t)ret < len;
}
