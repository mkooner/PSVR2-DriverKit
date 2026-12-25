// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: the vendor and product numbers in the EDID of the headset's display. SteamVR finds the display to take
 *         over by them (Prop_EdidVendorID_Int32, Prop_EdidProductID_Int32).
 *
 * Its log on Windows names a PS VR2's as "Vid=0xD94D Pid=0xC207": the EDID's bytes 8-9 and 10-11 read as little-endian
 * numbers. Windows keeps each display's EDID in the registry, also after it was unplugged. Only read here.
 * @ingroup st_ovrn
 */
#pragma once

#include "xrt/xrt_windows.h"

#include <setupapi.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ovrn::edid {

//! The PS VR2's, as SteamVR logs them.
constexpr uint16_t kVendorSony = 0xD94D; //!< "SNY"
constexpr uint16_t kProductPsvr2 = 0xC207;
constexpr uint32_t kWidth = 4000, kHeight = 2040;

struct Ids
{
	uint16_t vendor = 0, product = 0;
	bool headset_size = false; //!< one of its detailed timings has the headset's size
};

//! False: not an EDID (too short, another header, a wrong checksum).
inline bool
parse(const uint8_t *d, size_t size, Ids *out)
{
	static constexpr uint8_t kHeader[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
	constexpr size_t kBlock = 128, kTiming = 18;
	if (d == nullptr || size < kBlock) {
		return false;
	}
	uint8_t sum = 0;
	for (size_t i = 0; i < kBlock; i++) {
		sum = (uint8_t)(sum + d[i]);
		if (i < sizeof(kHeader) && d[i] != kHeader[i]) {
			return false;
		}
	}
	if (sum != 0) {
		return false;
	}
	Ids ids;
	ids.vendor = (uint16_t)(d[8] | d[9] << 8);
	ids.product = (uint16_t)(d[10] | d[11] << 8);
	auto timing = [&](const uint8_t *t) {
		const uint32_t w = t[2] | (t[4] & 0xf0u) << 4, h = t[5] | (t[7] & 0xf0u) << 4;
		if ((t[0] != 0 || t[1] != 0) && w == kWidth && h == kHeight) { // a pixel clock of 0: not a timing
			ids.headset_size = true;
		}
	};
	for (size_t at = 54; at + kTiming <= 126; at += kTiming) {
		timing(d + at);
	}
	// CTA extensions: their timings start where byte 2 says; the block's last byte is its checksum.
	for (size_t b = kBlock; b + kBlock <= size; b += kBlock) {
		if (d[b] != 0x02 || d[b + 2] < 4) {
			continue;
		}
		for (size_t at = d[b + 2]; at + kTiming <= kBlock - 1; at += kTiming) {
			timing(d + b + at);
		}
	}
	*out = ids;
	return true;
}

//! How sure it is that this is the headset: 2 its own numbers, 1 a Sony display of its size, 0 another display.
inline int
match(const Ids &i)
{
	return i.vendor != kVendorSony ? 0 : i.product == kProductPsvr2 ? 2 : i.headset_size ? 1 : 0;
}

//! Every display's EDID Windows has: @p present only those connected now.
inline std::vector<std::vector<uint8_t>>
readAll(bool present)
{
	static constexpr GUID kMonitors = {
	    0x4d36e96e, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}}; // GUID_DEVCLASS_MONITOR
	std::vector<std::vector<uint8_t>> out;
	const HDEVINFO set = SetupDiGetClassDevsA(&kMonitors, nullptr, nullptr, present ? DIGCF_PRESENT : 0);
	if (set == INVALID_HANDLE_VALUE) {
		return out;
	}
	SP_DEVINFO_DATA dev = {};
	dev.cbSize = sizeof(dev);
	for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); i++) {
		const HKEY key = SetupDiOpenDevRegKey(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
		if (key == INVALID_HANDLE_VALUE) {
			continue;
		}
		std::vector<uint8_t> d(4096);
		DWORD size = (DWORD)d.size(), type = 0;
		if (RegQueryValueExA(key, "EDID", nullptr, &type, d.data(), &size) == ERROR_SUCCESS && type == REG_BINARY) {
			d.resize(size);
			out.push_back(std::move(d));
		}
		RegCloseKey(key);
	}
	SetupDiDestroyDeviceInfoList(set);
	return out;
}

//! The headset's among @p edids; false: it isn't there.
inline bool
pick(const std::vector<std::vector<uint8_t>> &edids, Ids *out)
{
	int best = 0;
	for (const std::vector<uint8_t> &d : edids) {
		Ids ids;
		if (parse(d.data(), d.size(), &ids) && match(ids) > best) {
			best = match(ids);
			*out = ids;
		}
	}
	return best > 0;
}

/*!
 * The headset display's numbers: from its EDID when Windows has it (connected now, else from earlier), else the known
 * ones. SteamVR and the GPU's driver may have hidden the display from Windows, so not finding it isn't a failure.
 */
inline Ids
headset(std::string *source)
{
	Ids ids;
	if (pick(readAll(true), &ids)) {
		*source = "from the connected display's EDID";
	} else if (pick(readAll(false), &ids)) {
		*source = "from the EDID Windows kept of the display, which it doesn't list as connected now";
	} else {
		ids = {kVendorSony, kProductPsvr2, false};
		*source = "the known ones: Windows has no EDID of a PS VR2";
	}
	return ids;
}

} // namespace ovrn::edid
