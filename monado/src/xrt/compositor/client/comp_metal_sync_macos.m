// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  See comp_metal_sync_macos.h, also for who owns which reference.
 * @ingroup comp_client
 */

#import <Metal/Metal.h>

#include "comp_metal_sync_macos.h"

#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"

#include <stdlib.h>

#if __has_feature(objc_arc)
#error "This file counts its references by hand, build it without ARC"
#endif

/*!
 * @implements xrt_compositor_semaphore
 */
struct metal_sync
{
	struct xrt_compositor_semaphore base;

	//! One reference held.
	id<MTLSharedEvent> event;
};

static xrt_result_t
metal_sync_wait(struct xrt_compositor_semaphore *xcsem, uint64_t value, uint64_t timeout_ns)
{
	struct metal_sync *ms = (struct metal_sync *)xcsem;

	// Whole milliseconds, rounded up; 0 would only look.
	uint64_t timeout_ms = timeout_ns / U_TIME_1MS_IN_NS + (timeout_ns % U_TIME_1MS_IN_NS != 0 ? 1 : 0);
	if (timeout_ms == 0) {
		timeout_ms = 1;
	}

	// The driver's wait thread has no pool of its own.
	@autoreleasepool {
		return [ms->event waitUntilSignaledValue:value timeoutMS:timeout_ms] ? XRT_SUCCESS : XRT_TIMEOUT;
	}
}

static void
metal_sync_destroy(struct xrt_compositor_semaphore *xcsem)
{
	struct metal_sync *ms = (struct metal_sync *)xcsem;

	@autoreleasepool {
		[ms->event release];
	}
	free(ms);
}

xrt_result_t
comp_metal_sync_create(void *device, struct xrt_compositor_semaphore **out_xcsem)
{
	@autoreleasepool {
		id<MTLSharedEvent> event = [(id<MTLDevice>)device newSharedEvent]; // The reference is ours.
		if (event == nil) {
			U_LOG_E("The Metal device gives no shared event");
			return XRT_ERROR_ALLOCATION;
		}
		[event setLabel:@"Monado: app frames done"];

		struct metal_sync *ms = U_TYPED_CALLOC(struct metal_sync);
		ms->base.reference.count = 1;
		ms->base.wait = metal_sync_wait;
		ms->base.destroy = metal_sync_destroy;
		ms->event = event;
		*out_xcsem = &ms->base;
	}
	return XRT_SUCCESS;
}

xrt_result_t
comp_metal_sync_signal(struct xrt_compositor_semaphore *xcsem, void *command_queue, uint64_t value)
{
	@autoreleasepool {
		// The block below keeps this, not the semaphore, which may be gone by then.
		id<MTLSharedEvent> event = ((struct metal_sync *)xcsem)->event;

		// Borrowed from the pool, and kept by Metal once committed.
		id<MTLCommandBuffer> commands = [(id<MTLCommandQueue>)command_queue commandBuffer];
		if (commands == nil) {
			U_LOG_E("The app's Metal command queue gives no command buffer");
			return XRT_ERROR_ALLOCATION;
		}
		[commands setLabel:@"Monado: app frame done"];
		[commands encodeSignalEvent:event value:value];
		[commands addCompletedHandler:^(id<MTLCommandBuffer> done) {
			if ([done status] == MTLCommandBufferStatusCompleted) {
				return;
			}
			U_LOG_E("The app's Metal command queue failed, its picture may be wrong: %s",
			        [[[done error] localizedDescription] UTF8String]);
			// Can't take the event back: the next value is only asked for when this one is reached.
			if ([event signaledValue] < value) {
				[event setSignaledValue:value];
			}
		}];
		[commands commit];
	}
	return XRT_SUCCESS;
}
