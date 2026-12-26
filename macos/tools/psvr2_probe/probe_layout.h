// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * Where things are in the PS VR2 headset's USB packets.
 *
 * Offsets, not packed structs: a packet is read byte by byte, so its length, alignment and content can't hurt. Everything
 * comes from our driver (P = monado/src/xrt/drivers/psvr2). tests/test_decode.c compares each number with P/psvr2_protocol.h
 * when it is compiled, so a change there breaks the tests here instead of the readings.
 */
#pragma once

#define PROBE_VID 0x054C // P/psvr2_interface.h:34
#define PROBE_PID 0x0CDE // P/psvr2_interface.h:35

#define PROBE_SLAM_INTERFACE 3      // P/psvr2_protocol.h, PSVR2_SLAM_INTERFACE
#define PROBE_SLAM_ENDPOINT 0x83    // PSVR2_SLAM_ENDPOINT with the "in" bit, as in P/psvr2.c:2792
#define PROBE_STATUS_INTERFACE 7    // PSVR2_STATUS_INTERFACE
#define PROBE_STATUS_ENDPOINT 0x88  // PSVR2_STATUS_ENDPOINT with the "in" bit, as in P/psvr2.c:2725
#define PROBE_XFER_SIZE 1024        // USB_STATUS_XFER_SIZE and USB_SLAM_XFER_SIZE

// struct status_record_hdr, then any number of struct imu_usb_record.
#define STATUS_HDR_SIZE 32
#define STATUS_DPRX 0
#define STATUS_PROX 1
#define STATUS_IPD 5

#define IMU_SIZE 24
#define IMU_VTS_US 0
#define IMU_ACCEL 4
#define IMU_FRAME_CNT 16
#define IMU_LINE_CNT 18

// struct slam_usb_record. The driver takes a packet of exactly this size and no other (P/psvr2.c:1620).
#define SLAM_SIZE 512
#define SLAM_PKT_SIZE 4
#define SLAM_VTS_US 8
#define SLAM_STATE 12

// struct pkt_firmware_info, the answer to report 0x81. It also holds a serial number, which is never read here.
#define FIRMWARE_SIZE 84
#define FIRMWARE_VERSION 0

#define IMU_PERIOD_US 500   // 2 kHz, P/psvr2_imu_time.h
#define SLAM_PERIOD_US 16667 // "60 a second", P/psvr2_slam_watch.h
/*
 * Longer than this between two readings, on the headset's clock, is a gap. The IMU's clock only moves every 499 to 999 us
 * (P/psvr2_imu_time.h), so one reading lost alone doesn't show as a gap; it shows in the rate.
 */
#define IMU_GAP_US 1500
#define SLAM_GAP_US 25000

#define ACCEL_M_S2 (4.0 * 9.8066 / 32767.0) // ACCEL_SCALE
