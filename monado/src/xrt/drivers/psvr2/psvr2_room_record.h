// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: a short recording of what the room correction works from (psvr2_room_hold.h), to check it afterwards.
 *
 * Opt-in (PSVR2_RECORD_ROOM). The headset's raw records with its tracking state, the motion sensors and the bottom cameras'
 * room pictures together, about 2.2 MB/s for at most a minute. Written steadily through a small buffer; when the drive can't
 * keep up it stops for good instead of waiting or piling up.
 *
 * File: "PV2R" u32 version(1), then records: u32 kind, u32 bytes, i64 host_ns, the bytes.
 * @ingroup drv_psvr2
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum psvr2_room_record_kind
{
	PSVR2_ROOM_RECORD_SLAM = 1,    //!< the headset's 512 byte record, then @ref psvr2_room_record_pose
	PSVR2_ROOM_RECORD_IMU = 2,     //!< i64 headset clock ns, gyro xyz (rad/s), accelerometer xyz (m/s2) as float
	PSVR2_ROOM_RECORD_PICTURE = 3, //!< the packet's 72 u32 of camera, matrix and pose, then its u32 timestamp, then 640x640
	PSVR2_ROOM_RECORD_LOOK = 4,    //!< what a picture gave: i64 its time, struct psvr2_room_hold_info
};

struct psvr2_room_record_pose
{
	int64_t vts_ns;
	float pose[7];  //!< passed on: position, orientation xyzw
	float added[3]; //!< of it, the room correction
	int32_t worn;
};

struct psvr2_room_record;

//! NULL if the file can't be made. Stops by itself after @p seconds from the first picture.
struct psvr2_room_record *
psvr2_room_record_create(const char *path, float seconds);

//! Two parts one after the other (@p b may be NULL). Never waits. False once it has stopped. NULL @p r: nothing.
bool
psvr2_room_record_push(struct psvr2_room_record *r,
                       enum psvr2_room_record_kind kind,
                       int64_t host_ns,
                       const void *a,
                       size_t a_size,
                       const void *b,
                       size_t b_size);

void
psvr2_room_record_destroy(struct psvr2_room_record **r);

#ifdef __cplusplus
}
#endif
