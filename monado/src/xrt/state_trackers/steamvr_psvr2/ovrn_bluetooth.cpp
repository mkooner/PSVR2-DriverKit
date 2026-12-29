// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Disconnect a Bluetooth device through BlueZ over the system D-Bus, see ovrn_bluetooth.hpp.
 * @ingroup st_ovrn
 */

#include "ovrn_bluetooth.hpp"

#include "xrt/xrt_config_have.h"

#include <cctype>
#include <chrono>
#include <cstdio>

#ifdef XRT_HAVE_DBUS
#include <dbus/dbus.h>
#endif

#if defined(_WIN32) && !defined(XRT_HAVE_DBUS)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <bluetoothapis.h>
#include <bthioctl.h>
#include <thread>
#endif

#if defined(__APPLE__) && defined(OVRN_BLUETOOTH_MACOS) // monado-service
extern "C" bool
ovrn_bluetooth_macos_disconnect(const char *address, char *why, size_t why_size);
#endif

namespace ovrn {

bool
is_bluetooth_address(const std::string &s)
{
	if (s.size() != 17) {
		return false;
	}
	for (size_t i = 0; i < s.size(); i++) {
		if (i % 3 == 2 ? s[i] != ':' : !std::isxdigit((unsigned char)s[i])) {
			return false;
		}
	}
	return true;
}

#ifdef XRT_HAVE_DBUS
//! BlueZ's name of a device: "dev_88_03_4C_C1_17_6F". The prefix is in small letters (it was in capitals until
//! 2026-11-30: no such device, so nothing was ever disconnected here).
static std::string
device_name(const std::string &address)
{
	std::string name = address;
	for (char &c : name) {
		c = c == ':' ? '_' : (char)std::toupper((unsigned char)c);
	}
	return "dev_" + name;
}
#endif

bool
bluetooth_disconnect(const std::string &address, std::string *why)
{
	if (!is_bluetooth_address(address)) {
		*why = "not a Bluetooth address";
		return false;
	}
#ifndef XRT_HAVE_DBUS
#ifdef _WIN32
	*why = "not available on Windows yet, it stays connected";
#else
	*why = "built without D-Bus support";
#endif
	return false;
#else
	DBusError err;
	dbus_error_init(&err);
	// A private connection: closed again here, never shared with anything else in vrserver.
	DBusConnection *conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
	if (conn == nullptr) {
		*why = std::string("no system D-Bus: ") + (err.message != nullptr ? err.message : "?");
		dbus_error_free(&err);
		return false;
	}
	dbus_connection_set_exit_on_disconnect(conn, FALSE);

	/*
	 * BlueZ names a device /org/bluez/hciN/dev_XX_XX_XX_XX_XX_XX. The call goes to every adapter at once and the
	 * answers are awaited for at most 1 s in all: this runs in SteamVR's shutdown, which it aborts after 10 s
	 * (and the next start is then in safe mode without our driver). Trying the adapters in turn with 3 s each could
	 * take 24 s for two controllers when BlueZ was slow to answer.
	 */
	const std::string dev = device_name(address);
	const int adapters = 4;
	DBusPendingCall *pending[adapters] = {};
	for (int adapter = 0; adapter < adapters; adapter++) {
		char path[96];
		snprintf(path, sizeof(path), "/org/bluez/hci%d/%s", adapter, dev.c_str());
		DBusMessage *msg = dbus_message_new_method_call("org.bluez", path, "org.bluez.Device1", "Disconnect");
		if (msg == nullptr) {
			continue;
		}
		if (!dbus_connection_send_with_reply(conn, msg, &pending[adapter], 1000)) {
			pending[adapter] = nullptr;
		}
		dbus_message_unref(msg);
	}
	dbus_connection_flush(conn);

	bool done = false;
	std::string last = "no adapter has it";
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
	for (;;) {
		bool waiting = false;
		for (int adapter = 0; adapter < adapters; adapter++) {
			if (pending[adapter] == nullptr) {
				continue;
			}
			if (!dbus_pending_call_get_completed(pending[adapter])) {
				waiting = true;
				continue;
			}
			DBusMessage *reply = dbus_pending_call_steal_reply(pending[adapter]);
			if (reply != nullptr) {
				if (dbus_message_get_type(reply) == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
					done = true;
				} else if (dbus_set_error_from_message(&err, reply)) {
					last = err.message != nullptr ? err.message : "?";
					dbus_error_free(&err);
				}
				dbus_message_unref(reply);
			}
			dbus_pending_call_unref(pending[adapter]);
			pending[adapter] = nullptr;
		}
		if (done || !waiting || std::chrono::steady_clock::now() >= deadline) {
			break;
		}
		// Dispatched too: an answer only counts as one then.
		dbus_connection_read_write_dispatch(conn, 50);
	}
	for (int adapter = 0; adapter < adapters; adapter++) {
		if (pending[adapter] != nullptr) {
			// No answer in time: the call was sent, BlueZ may still carry it out.
			dbus_pending_call_cancel(pending[adapter]);
			dbus_pending_call_unref(pending[adapter]);
			if (!done) {
				last = "BlueZ didn't answer within 1 s (disconnect requested)";
			}
		}
	}
	dbus_connection_close(conn);
	dbus_connection_unref(conn);
	if (!done) {
		*why = last;
	}
	return done;
#endif
}

#ifdef XRT_HAVE_DBUS

//! Calls @p method and waits. NULL with the reason in @p why if it failed.
static DBusMessage *
call(DBusConnection *conn, DBusMessage *msg, int timeout_ms, std::string *why)
{
	if (msg == nullptr) {
		*why = "out of memory";
		return nullptr;
	}
	DBusError err;
	dbus_error_init(&err);
	DBusMessage *reply = dbus_connection_send_with_reply_and_block(conn, msg, timeout_ms, &err);
	dbus_message_unref(msg);
	if (reply == nullptr) {
		*why = err.message != nullptr ? err.message : "?";
		dbus_error_free(&err);
	}
	return reply;
}

//! 1: connected, 0: not, -1: that adapter doesn't have the device.
static int
is_connected(DBusConnection *conn, const char *path, std::string *why)
{
	const char *interface = "org.bluez.Device1", *property = "Connected";
	DBusMessage *msg = dbus_message_new_method_call("org.bluez", path, "org.freedesktop.DBus.Properties", "Get");
	if (msg != nullptr) {
		dbus_message_append_args(msg, DBUS_TYPE_STRING, &interface, DBUS_TYPE_STRING, &property, DBUS_TYPE_INVALID);
	}
	DBusMessage *reply = call(conn, msg, 1000, why);
	if (reply == nullptr) {
		return -1;
	}
	int result = -1;
	DBusMessageIter it, value;
	if (dbus_message_iter_init(reply, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
		dbus_message_iter_recurse(&it, &value);
		if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_BOOLEAN) {
			dbus_bool_t b = FALSE;
			dbus_message_iter_get_basic(&value, &b);
			result = b ? 1 : 0;
		}
	}
	dbus_message_unref(reply);
	return result;
}

#endif

#if defined(_WIN32) && !defined(XRT_HAVE_DBUS)
//! Runs @p f on every Bluetooth adapter until it says true. False if none did, or there is none.
template <typename F>
static bool
on_any_adapter(F f)
{
	BLUETOOTH_FIND_RADIO_PARAMS params = {sizeof(params)};
	HANDLE radio = NULL;
	HBLUETOOTH_RADIO_FIND find = BluetoothFindFirstRadio(&params, &radio);
	if (find == NULL) {
		return false;
	}
	bool done = false;
	do {
		done = f(radio);
		CloseHandle(radio);
	} while (!done && BluetoothFindNextRadio(find, &radio));
	BluetoothFindRadioClose(find);
	return done;
}

static bool
is_connected(BTH_ADDR address)
{
	return on_any_adapter([address](HANDLE radio) {
		BLUETOOTH_DEVICE_INFO info = {};
		info.dwSize = sizeof(info);
		info.Address.ullLong = address;
		return BluetoothGetDeviceInfo(radio, &info) == ERROR_SUCCESS && info.fConnected;
	});
}

//! The device stays paired. Windows answers before the device is gone, so this looks until it is, and asks once more.
static bool
disconnect_and_wait(const std::string &text, std::string *why)
{
	BTH_ADDR address = 0;
	for (char c : text) {
		if (c != ':') {
			address = address << 4 | (BTH_ADDR)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
		}
	}
	DWORD error = ERROR_SUCCESS;
	for (int attempt = 0; attempt < 2; attempt++) {
		if (!is_connected(address)) {
			return true;
		}
		on_any_adapter([address, &error](HANDLE radio) {
			BTH_ADDR a = address;
			DWORD got = 0;
			const bool ok = DeviceIoControl(radio, IOCTL_BTH_DISCONNECT_DEVICE, &a, sizeof(a), NULL, 0, &got, NULL);
			error = ok ? ERROR_SUCCESS : GetLastError();
			return ok;
		});
		for (int i = 0; i < 30; i++) {
			if (!is_connected(address)) {
				return true;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}
	*why = error != ERROR_SUCCESS ? "Windows' error " + std::to_string(error) : "Windows was asked twice, it's still connected";
	return false;
}
#endif

bool
bluetooth_disconnect_and_wait(const std::string &address, std::string *why)
{
	if (!is_bluetooth_address(address)) {
		*why = "not a Bluetooth address";
		return false;
	}
#if defined(__APPLE__) && defined(OVRN_BLUETOOTH_MACOS)
	char reason[128] = "";
	const bool done = ovrn_bluetooth_macos_disconnect(address.c_str(), reason, sizeof(reason));
	*why = reason;
	return done;
#endif
#ifndef XRT_HAVE_DBUS
#ifdef _WIN32
	return disconnect_and_wait(address, why);
#else
	*why = "built without D-Bus support";
	return false;
#endif
#else
	dbus_threads_init_default(); // both controllers at once
	DBusError err;
	dbus_error_init(&err);
	DBusConnection *conn = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
	if (conn == nullptr) {
		*why = std::string("no system D-Bus: ") + (err.message != nullptr ? err.message : "?");
		dbus_error_free(&err);
		return false;
	}
	dbus_connection_set_exit_on_disconnect(conn, FALSE);

	const std::string dev = device_name(address);
	bool found = false, connected = false;
	*why = "no adapter has it";
	for (int adapter = 0; adapter < 4; adapter++) {
		char path[96];
		snprintf(path, sizeof(path), "/org/bluez/hci%d/%s", adapter, dev.c_str());
		std::string reason;
		int state = is_connected(conn, path, &reason);
		found = found || state >= 0;
		for (int attempt = 0; state == 1 && attempt < 2; attempt++) {
			DBusMessage *reply =
			    call(conn, dbus_message_new_method_call("org.bluez", path, "org.bluez.Device1", "Disconnect"), 3500, &reason);
			if (reply != nullptr) {
				dbus_message_unref(reply);
			}
			// What counts is whether it's gone, with or without an answer.
			std::string other;
			state = is_connected(conn, path, &other);
			if (state == 1) {
				*why = reply != nullptr ? "BlueZ says it did, but it's still connected" : reason;
			}
		}
		connected = connected || state == 1;
	}
	dbus_connection_close(conn);
	dbus_connection_unref(conn);
	return found && !connected;
#endif
}

} // namespace ovrn
