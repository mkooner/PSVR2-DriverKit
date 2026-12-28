// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * WP-18: comp_metal_sync_macos.m alone, without the driver. The queues that fail are made up: a real one only fails when the
 * GPU has hung. Exit code: 0 all passed, 1 something failed.
 */
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include "client/comp_metal_sync_macos.h"
#include "util/u_logging.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static atomic_int errors_logged, events_gone;

// The driver's log, only counted.
void
u_log(const char *file, int line, const char *func, enum u_logging_level level, const char *format, ...)
{
	(void)file, (void)line, (void)func, (void)format;
	atomic_fetch_add(&errors_logged, level >= U_LOGGING_ERROR ? 1 : 0);
}

enum u_logging_level
u_log_get_global_level(void)
{
	return U_LOGGING_WARN;
}

static int failed;

static void
check(bool ok, const char *what)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failed |= !ok;
}

static double
now_ms(void)
{
	return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}

@interface GoesWithEvent : NSObject
@end
@implementation GoesWithEvent
- (void)dealloc
{
	atomic_fetch_add(&events_gone, 1);
	[super dealloc];
}
@end

// A command buffer that the GPU gave up on: it ends with an error, and the event in it is never signalled.
@interface LostCommands : NSObject
@property(copy) MTLCommandBufferHandler handler;
@property(copy) NSString *label;
@end
@implementation LostCommands
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value
{
	(void)event, (void)value;
}
- (void)addCompletedHandler:(MTLCommandBufferHandler)block
{
	self.handler = block;
}
- (void)commit
{
	[self retain];
	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC), dispatch_get_global_queue(0, 0), ^{
		self.handler((id<MTLCommandBuffer>)self);
		[self release];
	});
}
- (MTLCommandBufferStatus)status
{
	return MTLCommandBufferStatusError;
}
- (NSError *)error
{
	return [NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorDeviceRemoved userInfo:nil];
}
- (void)dealloc
{
	[_handler release];
	[_label release];
	[super dealloc];
}
@end

@interface LostQueue : NSObject
@property bool empty;
@end
@implementation LostQueue
- (id)commandBuffer
{
	return self.empty ? nil : [[LostCommands new] autorelease];
}
@end

// The driver's wait thread: takes its own reference, as push_semaphore_to_wait_thread does, and gives it back.
struct waiter
{
	pthread_t thread;
	struct xrt_compositor_semaphore *sync;
	int timeouts;
};

static void *
wait_thread(void *ptr)
{
	struct waiter *w = ptr;
	while (xrt_compositor_semaphore_wait(w->sync, 1, 20 * 1000 * 1000) == XRT_TIMEOUT) {
		w->timeouts++;
	}
	xrt_compositor_semaphore_reference(&w->sync, NULL);
	return NULL;
}

static struct xrt_compositor_semaphore *
make(id<MTLDevice> device)
{
	struct xrt_compositor_semaphore *sync = NULL;
	if (comp_metal_sync_create(device, &sync) != XRT_SUCCESS) {
		printf("FAIL: no semaphore\n");
		exit(1);
	}
	id event = *(id *)(sync + 1); // The only other member.
	GoesWithEvent *gone = [GoesWithEvent new];
	objc_setAssociatedObject(event, &events_gone, gone, OBJC_ASSOCIATION_RETAIN);
	[gone release];
	return sync;
}

int
main(void)
{
	id<MTLDevice> device = MTLCreateSystemDefaultDevice();
	id<MTLCommandQueue> queue = [device newCommandQueue];
	struct xrt_compositor_semaphore *sync = NULL;

	@autoreleasepool {
		sync = make(device);
		double t = now_ms();
		check(xrt_compositor_semaphore_wait(sync, 1, 0) == XRT_TIMEOUT && xrt_compositor_semaphore_wait(sync, 1, 1) == XRT_TIMEOUT,
		      "a timeout of 0 or 1 ns ends with XRT_TIMEOUT");
		check(now_ms() - t < 50, "and soon");
		t = now_ms();
		check(xrt_compositor_semaphore_wait(sync, 1, 30500000) == XRT_TIMEOUT && now_ms() - t >= 30.4, "30.5 ms aren't cut short");
		bool good = true;
		for (uint64_t value = 1; value <= 200; value++) {
			good &= comp_metal_sync_signal(sync, queue, value) == XRT_SUCCESS;
			good &= xrt_compositor_semaphore_wait(sync, value, 1000000000) == XRT_SUCCESS;
			good &= xrt_compositor_semaphore_wait(sync, value + 1, 0) == XRT_TIMEOUT;
		}
		check(good, "200 values, each reached, and never the next one");
		xrt_compositor_semaphore_reference(&sync, NULL);
	}
	usleep(100000);
	check(events_gone == 1 && errors_logged == 0, "the event goes with the semaphore, no errors");

	// An app that reserves a place in its queue and commits late. The client compositor lets go meanwhile.
	id<MTLCommandBuffer> late = nil;
	struct waiter w = {0};
	@autoreleasepool {
		sync = make(device);
		late = [[queue commandBuffer] retain];
		[late enqueue];
		double t = now_ms();
		check(comp_metal_sync_signal(sync, queue, 1) == XRT_SUCCESS && now_ms() - t < 50, "work not committed yet: the app isn't held up");
		xrt_compositor_semaphore_reference(&w.sync, sync);
		pthread_create(&w.thread, NULL, wait_thread, &w);
		xrt_compositor_semaphore_reference(&sync, NULL);
		usleep(200000);
		check(events_gone == 1, "the wait thread keeps the semaphore");
		[late commit];
		pthread_join(w.thread, NULL);
		[late release];
	}
	usleep(100000);
	check(w.timeouts >= 5 && events_gone == 2, "it is let through by the late commit, not before, and lets go");

	// Everybody lets go while the signal is still on its way.
	@autoreleasepool {
		sync = make(device);
		late = [[queue commandBuffer] retain];
		[late enqueue];
		comp_metal_sync_signal(sync, queue, 1);
		xrt_compositor_semaphore_reference(&sync, NULL);
	}
	check(events_gone == 2, "Metal keeps the event of a signal on its way");
	@autoreleasepool {
		[late commit];
		[late waitUntilCompleted];
		[late release];
	}
	usleep(100000);
	check(events_gone == 3 && errors_logged == 0, "and lets go after it");

	LostQueue *lost = [LostQueue new];
	@autoreleasepool {
		sync = make(device);
		bool good = true;
		for (uint64_t value = 1; value <= 3; value++) {
			good &= comp_metal_sync_signal(sync, lost, value) == XRT_SUCCESS;
			good &= xrt_compositor_semaphore_wait(sync, value, 1000000) == XRT_TIMEOUT;
			good &= xrt_compositor_semaphore_wait(sync, value, 1000000000) == XRT_SUCCESS;
		}
		check(good && errors_logged == 3, "a queue that failed lets the driver go on, with an error in the log each time");
		lost.empty = true;
		check(comp_metal_sync_signal(sync, lost, 4) != XRT_SUCCESS, "a queue without command buffers is an error");
		xrt_compositor_semaphore_reference(&sync, NULL);
	}
	usleep(100000);
	check(events_gone == 4, "nothing left behind");
	[lost release];
	[queue release];
	[device release];
	return failed;
}
