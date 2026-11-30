// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Turns the Sense controllers off when monado-service has stopped, as SteamVR's driver does when SteamVR closes.
 * @ingroup ipc
 */

#include "sense_disconnect.h"

#include "ovrn_bluetooth.hpp"
#include "util/u_logging.h"

#include <string>
#include <thread>
#include <vector>

void
sense_disconnect(const char addresses[][SENSE_ADDRESS_SIZE], int count)
{
	// Both at once: each waits up to a second for the Bluetooth service, and who stopped us doesn't wait for ever.
	std::vector<std::thread> threads;
	for (int i = 0; i < count; i++) {
		const std::string address = addresses[i];
		if (!ovrn::is_bluetooth_address(address)) {
			continue; // never used in this session, or on a cable without one
		}
		threads.emplace_back([address] {
			std::string why;
			if (ovrn::bluetooth_disconnect(address, &why)) {
				U_LOG_I("Sense controller %s disconnected (monado-service stopped)", address.c_str());
			} else {
				U_LOG_W("Sense controller %s not disconnected: %s", address.c_str(), why.c_str());
			}
		});
	}
	for (std::thread &t : threads) {
		t.join();
	}
}
