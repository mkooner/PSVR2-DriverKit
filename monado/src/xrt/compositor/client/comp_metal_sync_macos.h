// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tells the driver when the GPU has finished a Metal app's frame, macOS only (WP-18).
 *
 * Only used with XRT_MACOS_METAL_CPU_WAIT=0, see comp_metal_client_macos.m.
 *
 * An xrt_compositor_semaphore on top of an MTLSharedEvent. xrEndFrame puts a signal behind everything the app has
 * committed to its queue and returns; the multi compositor's wait thread waits for that signal, on the CPU, before the
 * frame may be shown. So the app's thread doesn't wait for the frame it ends, but a thread of the driver does: this isn't a
 * wait on the GPU. The next xrEndFrame still waits until the driver is done waiting for this one.
 *
 * Only inside one process: a compositor in another process (IPC) couldn't use this semaphore.
 *
 * Who owns what (built without ARC, every reference is counted by hand):
 *
 *  - The semaphore holds one reference to its id<MTLSharedEvent>, from creation until its own count reaches zero.
 *  - The semaphore's count: one for the client compositor, one for the wait thread while it has a frame to wait for (it
 *    takes that itself). Whoever lets go last destroys it; the wait thread may outlive the client compositor.
 *  - A committed signal: Metal keeps the command buffer until it is done, and that keeps the queue, the event and the
 *    completion handler. The handler holds the event and nothing of ours, so it may run after the session is gone.
 *
 * @ingroup comp_client
 */

#pragma once

#include "xrt/xrt_compositor.h"

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * @param device     The id<MTLDevice> of the app's queue, borrowed.
 * @param out_xcsem  Gets the only reference; has to be NULL before.
 */
xrt_result_t
comp_metal_sync_create(void *device, struct xrt_compositor_semaphore **out_xcsem);

/*!
 * Has @p xcsem reach @p value when all work committed to the queue so far is done. Doesn't wait. If the GPU gives up on
 * the signal itself, the value is reached all the same, with an error in the log: nobody may wait for ever.
 *
 * @param xcsem          From @ref comp_metal_sync_create.
 * @param command_queue  The app's id<MTLCommandQueue>, borrowed.
 * @param value          Larger than every value before. The one before has to be reached already; the multi compositor sees
 *                       to that, it takes a new frame only when it is done waiting for the last.
 */
xrt_result_t
comp_metal_sync_signal(struct xrt_compositor_semaphore *xcsem, void *command_queue, uint64_t value);

#ifdef __cplusplus
}
#endif
