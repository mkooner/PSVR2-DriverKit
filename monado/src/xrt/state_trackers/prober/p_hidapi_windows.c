// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Prober code listing Bluetooth HID devices with hidapi, on Windows.
 * @ingroup st_prober
 */

#include "util/u_misc.h"
#include "p_prober.h"

#include <stdio.h>
#include <hidapi.h>


/*!
 * The devices to look for. Unlike udev, not every Bluetooth HID device: hidapi can only filter by these IDs, and for
 * each device it lists it asks for the strings, so listing all is slow (USB ones included) and this runs every 2 s.
 */
static const struct
{
	uint16_t vendor_id;
	uint16_t product_id;
	const char *name; //!< Used if Windows gives none, drivers may need one.
} bluetooth_devices[] = {
    {0x054c, 0x0e45, "PlayStation VR2 Sense Controller (L)"},
    {0x054c, 0x0e46, "PlayStation VR2 Sense Controller (R)"},
};

//! The address in a Bluetooth device's serial number (12 hex digits), or like the udev code 0 if there is none.
static uint64_t
parse_bluetooth_id(const wchar_t *serial)
{
	uint64_t id = 0;
	int digits = 0;

	for (; serial != NULL && *serial != L'\0'; serial++) {
		wchar_t c = *serial;
		uint64_t digit = 0;

		if (c >= L'0' && c <= L'9') {
			digit = c - L'0';
		} else if (c >= L'a' && c <= L'f') {
			digit = c - L'a' + 10;
		} else if (c >= L'A' && c <= L'F') {
			digit = c - L'A' + 10;
		} else if (c == L':' || c == L'-') {
			continue;
		} else {
			return 0;
		}

		if (++digits > 12) {
			return 0;
		}
		id = id << 4 | digit;
	}

	return digits == 12 ? id : 0;
}

static void
get_product_name(const struct hid_device_info *info,
                 const char *fallback,
                 char (*out_name)[P_PROBER_BLUETOOTH_PRODUCT_COUNT])
{
	if (info->product_string == NULL || info->product_string[0] == L'\0') {
		snprintf(*out_name, sizeof(*out_name), "%s", fallback);
		return;
	}

	size_t i = 0;
	for (; info->product_string[i] != L'\0' && i < sizeof(*out_name) - 1; i++) {
		// Like libusb, '?' for every non-ASCII character.
		wchar_t c = info->product_string[i];
		(*out_name)[i] = c < 0x80 ? (char)c : '?';
	}
	(*out_name)[i] = '\0';
}

bool
p_hidapi_windows_is_bluetooth_dev(const struct prober_device *pdev, const struct hid_device_info *info)
{
	return info->bus_type == HID_API_BUS_BLUETOOTH && parse_bluetooth_id(info->serial_number) == pdev->bluetooth.id;
}

void
p_hidapi_windows_probe(struct prober *p)
{
	for (size_t i = 0; i < ARRAY_SIZE(bluetooth_devices); i++) {
		// NULL is also what no such device gives, so not an error.
		struct hid_device_info *infos =
		    hid_enumerate(bluetooth_devices[i].vendor_id, bluetooth_devices[i].product_id);

		for (struct hid_device_info *info = infos; info != NULL; info = info->next) {
			// Those on USB are listed by libusb.
			if (info->bus_type != HID_API_BUS_BLUETOOTH) {
				continue;
			}

			struct prober_device *pdev = NULL;
			uint64_t id = parse_bluetooth_id(info->serial_number);
			char product_name[P_PROBER_BLUETOOTH_PRODUCT_COUNT];
			get_product_name(info, bluetooth_devices[i].name, &product_name);

			int ret =
			    p_dev_get_bluetooth_dev(p, id, info->vendor_id, info->product_id, product_name, &pdev);

			P_TRACE(p,
			        "hidapi\n"
			        "\t\tptr:          %p (%i)\n"
			        "\t\tpath:         '%s'\n"
			        "\t\tvendor_id:    %04x\n"
			        "\t\tproduct_id:   %04x\n"
			        "\t\tproduct_name: '%s'\n"
			        "\t\tbluetooth_id: %012" PRIx64,
			        (void *)pdev, ret, info->path, info->vendor_id, info->product_id, product_name, id);

			if (ret != 0) {
				P_ERROR(p, "p_dev_get_bluetooth_dev failed!");
			}
		}

		hid_free_enumeration(infos);
	}
}
