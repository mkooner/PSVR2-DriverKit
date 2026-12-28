// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
//
// A virtual screen, 1280x720, for real-removal.sh: virtual_display SECONDS prints its ID and takes it away again.
// Uses private CoreGraphics classes (the interface as in Halliday, .refs/halliday): for tests only, never in the driver.
// virtual_display --windows PID: how many windows of that process are on screen now.
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

@interface CGVirtualDisplayDescriptor : NSObject
@property(retain) dispatch_queue_t queue;
@property(retain) NSString *name;
@property unsigned int maxPixelsWide, maxPixelsHigh, productID, vendorID, serialNum;
@property CGSize sizeInMillimeters;
@end
@interface CGVirtualDisplayMode : NSObject
- (id)initWithWidth:(unsigned)w height:(unsigned)h refreshRate:(double)r;
@end
@interface CGVirtualDisplaySettings : NSObject
@property(retain) NSArray *modes;
@end
@interface CGVirtualDisplay : NSObject
@property(readonly) unsigned int displayID;
- (id)initWithDescriptor:(id)d;
- (BOOL)applySettings:(id)s;
@end

int
main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc == 3) {
			int n = 0;
			NSArray *all = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID));
			for (NSDictionary *w in all) {
				n += [w[(id)kCGWindowOwnerPID] intValue] == atoi(argv[2]);
			}
			printf("%d\n", n);
			return 0;
		}
		if (argc != 2) {
			return 2;
		}
		CGVirtualDisplayDescriptor *d = [NSClassFromString(@"CGVirtualDisplayDescriptor") new];
		d.queue = dispatch_get_global_queue(0, 0);
		d.name = @"DriverKit test screen";
		d.maxPixelsWide = 1280;
		d.maxPixelsHigh = 720;
		d.vendorID = 0x3456;
		d.productID = 0x1234;
		d.serialNum = 1;
		d.sizeInMillimeters = CGSizeMake(300, 170);
		CGVirtualDisplay *screen = [[NSClassFromString(@"CGVirtualDisplay") alloc] initWithDescriptor:d];
		CGVirtualDisplaySettings *s = [NSClassFromString(@"CGVirtualDisplaySettings") new];
		s.modes = @[ [[NSClassFromString(@"CGVirtualDisplayMode") alloc] initWithWidth:1280 height:720 refreshRate:60] ];
		if (screen == nil || ![screen applySettings:s]) {
			fprintf(stderr, "macOS made no virtual screen\n");
			return 1;
		}
		printf("%u\n", screen.displayID);
		fflush(stdout);
		[NSThread sleepForTimeInterval:atof(argv[1])];
	}
	return 0;
}
