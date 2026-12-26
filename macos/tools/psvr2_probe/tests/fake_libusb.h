// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * Stands in for libusb: a made-up headset whose behaviour the tests choose, and a log of every call that would have reached
 * a real one. Errors are the ones libusb 1.0.30 gives on macOS (its os/darwin_usb.c).
 */
#pragma once

#include <libusb.h>
#include <stdbool.h>

struct fake
{
	// What the headset and macOS do:
	bool present;
	int open_error;
	int claim_error[16]; //!< by interface
	int alt_error;       //!< for setting a non-zero alternate setting
	int control_error;
	int submit_error_at;    //!< the n-th submit fails, 1 = first
	bool slam_silent, status_silent;
	int unplug_after;       //!< event rounds until it is unplugged, 0 = never
	bool unplug_no_event;   //!< streams fail, but no "left" event comes
	int stall_status_after; //!< the status stream alone ends with a stall
	int stop_after;         //!< event rounds until the user presses Ctrl-C
	bool cancel_ignored;    //!< cancelled transfers never come back
	int events_error;

	// What happened:
	char log[8192];
	int submits, rounds, in_flight, transfers, lists, open_handles, contexts;
	int alt[16];
	bool claimed[16];
	int bad; //!< calls no careful program makes, e.g. freeing a transfer that is still in use
};
extern struct fake fake;

void
fake_reset(void);
