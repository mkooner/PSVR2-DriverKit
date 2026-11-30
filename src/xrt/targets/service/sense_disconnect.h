// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Turns the Sense controllers off when monado-service has stopped, as SteamVR's driver does when SteamVR closes.
 * @ingroup ipc
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define SENSE_ADDRESS_SIZE 18

/*!
 * Disconnects the controllers with these Bluetooth addresses (anything else is skipped); they turn themselves off then.
 * Once nothing reads them any more. Takes 2 s, up to about 8 s if the Bluetooth service doesn't do it at once.
 */
void
sense_disconnect(const char addresses[][SENSE_ADDRESS_SIZE], int count);

#ifdef __cplusplus
}
#endif
