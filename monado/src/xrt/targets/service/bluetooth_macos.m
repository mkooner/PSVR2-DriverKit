// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Disconnects a Bluetooth device on macOS, for ovrn_bluetooth.cpp. It stays paired.
 * @ingroup ipc
 */

#import <Foundation/Foundation.h>
#import <IOBluetooth/IOBluetooth.h>

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>

bool
ovrn_bluetooth_macos_disconnect(const char *address, char *why, size_t why_size);

bool
ovrn_bluetooth_macos_disconnect(const char *address, char *why, size_t why_size)
{
	// Both controllers are asked for at once, and Apple doesn't say that these calls can be.
	static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
	bool done = false;
	pthread_mutex_lock(&mutex);
	@autoreleasepool {
		IOBluetoothDevice *device = [IOBluetoothDevice deviceWithAddressString:@(address)];
		IOReturn error = kIOReturnSuccess;
		done = device == nil || ![device isConnected];
		for (int attempt = 0; attempt < 2 && !done; attempt++) {
			error = [device closeConnection];
			// 2 s at most for each: launchd ends the service 15 s after it was told to stop.
			for (int i = 0; i < 20 && !done; i++) {
				done = ![device isConnected];
				if (!done) {
					usleep(100 * 1000);
				}
			}
		}
		if (!done) {
			snprintf(why, why_size, "macOS was asked twice, it's still connected (0x%08x)", (unsigned)error);
		}
	}
	pthread_mutex_unlock(&mutex);
	return done;
}
