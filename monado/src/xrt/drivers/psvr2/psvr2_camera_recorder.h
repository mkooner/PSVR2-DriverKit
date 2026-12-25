// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Opt-in recording of the PS VR2 camera image transfers, for offline work on the images (hand tracking).
 *
 * The USB thread copies a transfer into a free ring slot (or drops it when the writer is behind), a writer thread
 * appends the slots to one file, so the USB thread never waits on the disk. A drive that doesn't take a write ends the
 * recording for good; on Windows also one that falls behind, and what's written goes to the drive every few MB. What's in
 * the file until then stays readable. File format, little endian:
 *   file:   "PV2C" u32 version(1)
 *   record: u64 host_ns (arrival, os_monotonic), u32 transfer_length, u32 dropped_before, transfer bytes
 * The transfer bytes are exactly what img_xfer_cb received (256 byte header, then the images).
 * With @ref psvr2_camera_note s also <file>.head.csv, a line a record in the same order: host_ns, exposure_ns, the head
 * (px,py,pz,qx,qy,qz,qw), then the time of the record before and where the head was then as it's known by now.
 * @ingroup drv_psvr2
 */

#pragma once

#include "xrt/xrt_defines.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

struct psvr2_camera_recorder;

//! How recordings get to the drive. Only the tests change it: they put a slow or a full drive in.
struct psvr2_camera_recorder_drive
{
	size_t (*write)(const void *data, size_t size, size_t count, FILE *file);
	int (*flush)(FILE *file); //!< Returns once the drive has all of it, 0 if so. NULL: the system writes when it likes.
	size_t flush_bytes;       //!< flushed each time this much is written
	int64_t max_behind_ns;    //!< a recording further behind than this ends (0: never)
};
extern struct psvr2_camera_recorder_drive psvr2_camera_recorder_drive;

//! What a transfer's bytes don't say, for replaying it.
struct psvr2_camera_note
{
	int64_t exposure_ns;  //!< what hand tracking gets as the picture's time
	struct xrt_pose head; //!< then
	int64_t before_ns;    //!< the note before this one's exposure (0: none)
	struct xrt_pose head_before; //!< then, asked for again now: the headset corrects where it has been
};

/*!
 * Start recording to @p path, at most @p max_hz transfers per second (0: every transfer), each up to
 * @p max_transfer_bytes, and @p max_seconds of them (0: no end). NULL if the file can't be opened.
 */
struct psvr2_camera_recorder *
psvr2_camera_recorder_create(const char *path, float max_hz, size_t max_transfer_bytes, float max_seconds);

//! Offer one transfer (USB thread), @p note may be NULL. Copies it if the rate allows and a slot is free; never blocks on the disk.
//! Nothing once the recording has ended.
void
psvr2_camera_recorder_push(struct psvr2_camera_recorder *rec,
                           int64_t host_ns,
                           const uint8_t *data,
                           size_t length,
                           const struct psvr2_camera_note *note);

//! Stop, write what's queued and close the file.
void
psvr2_camera_recorder_destroy(struct psvr2_camera_recorder **rec_ptr);

#ifdef __cplusplus
}
#endif
