// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * Made-up headset packets, written through the driver's own structs (psvr2_protocol.h), so the decoder is tested against the
 * driver's layout and not against its own idea of it.
 */
#pragma once

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "psvr2_protocol.h"

//! A status report with @p n IMU records. The clock moves as the headset's: two records share each millisecond.
static inline size_t
make_status(uint8_t *out, uint8_t dprx, int n, uint32_t first_sample, uint32_t vts_start, uint16_t frame, uint16_t line)
{
	struct status_record_hdr h = {.dprx_status = dprx, .prox_sensor_flag = 1, .ipd_dial_mm = 64};
	memcpy(out, &h, sizeof(h));
	for (int i = 0; i < n; i++) {
		struct imu_usb_record r = {0};
		const uint32_t sample = first_sample + (uint32_t)i;
		r.vts_us = __cpu_to_le32(vts_start + sample / 2 * 1000);
		r.accel[2] = __cpu_to_le16(8192); // 1 g at 4 g full scale
		r.dp_frame_cnt = __cpu_to_le16(frame);
		r.dp_line_cnt = __cpu_to_le16(line);
		r.imu_ts_us = __cpu_to_le16((uint16_t)(sample * 500));
		memcpy(out + sizeof(h) + (size_t)i * sizeof(r), &r, sizeof(r));
	}
	return sizeof(h) + (size_t)n * sizeof(struct imu_usb_record);
}

static inline size_t
make_slam(uint8_t *out, uint32_t vts, uint8_t state)
{
	struct slam_usb_record r = {.SLAhdr = {'S', 'L', 'A'}, .const1 = 1};
	r.pkt_size = __cpu_to_le32(512);
	r.vts_ts_us = __cpu_to_le32(vts);
	r.state[0] = state;
	r.orient[0] = __cpu_to_lef32(1.0f);
	memcpy(out, &r, sizeof(r));
	return sizeof(r);
}
