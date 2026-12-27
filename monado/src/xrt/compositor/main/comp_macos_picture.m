// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  See comp_macos_picture.h.
 * @ingroup comp_main
 */

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>

#include "comp_macos_picture.h"

#include "util/u_debug.h"
#include "util/u_logging.h"

#include <stdio.h>

DEBUG_GET_ONCE_OPTION(picture_dir, "XRT_MACOS_PICTURE_DIR", NULL)
DEBUG_GET_ONCE_NUM_OPTION(picture_at, "XRT_MACOS_PICTURE_AT", 0)

static void
save_png(NSString *path, id<MTLBuffer> pixels, size_t width, size_t height)
{
	CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
	CGContextRef context = CGBitmapContextCreate([pixels contents], width, height, 8, width * 4, srgb,
	                                             (CGBitmapInfo)kCGImageAlphaNoneSkipLast);
	CGImageRef image = context != NULL ? CGBitmapContextCreateImage(context) : NULL;
	CGImageDestinationRef file = CGImageDestinationCreateWithURL((CFURLRef)[NSURL fileURLWithPath:path],
	                                                             CFSTR("public.png"), 1, NULL);
	if (image != NULL && file != NULL) {
		CGImageDestinationAddImage(file, image, NULL);
		if (!CGImageDestinationFinalize(file)) {
			U_LOG_E("Could not write %s", [path UTF8String]);
		}
	}
	if (file != NULL) {
		CFRelease(file);
	}
	CGImageRelease(image);
	CGContextRelease(context);
	CGColorSpaceRelease(srgb);
}

static void
save(NSString *dir, id<MTLTexture> texture)
{
	MTLPixelFormat format = [texture pixelFormat];
	if (format != MTLPixelFormatRGBA8Unorm && format != MTLPixelFormatRGBA8Unorm_sRGB) {
		U_LOG_E("Can't save a picture with Metal pixel format %lu", (unsigned long)format);
		return;
	}
	NSUInteger width = [texture width], height = [texture height];
	id<MTLCommandQueue> queue = [[texture device] newCommandQueue];
	id<MTLBuffer> pixels = [[texture device] newBufferWithLength:width * height * 4
	                                                     options:MTLResourceStorageModeShared];
	id<MTLCommandBuffer> commands = [queue commandBuffer];
	id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
	[blit copyFromTexture:texture
	                 sourceSlice:0
	                 sourceLevel:0
	                sourceOrigin:MTLOriginMake(0, 0, 0)
	                  sourceSize:MTLSizeMake(width, height, 1)
	                    toBuffer:pixels
	           destinationOffset:0
	      destinationBytesPerRow:width * 4
	    destinationBytesPerImage:width * height * 4];
	[blit endEncoding];
	[commands commit];
	[commands waitUntilCompleted];
	if ([commands status] == MTLCommandBufferStatusCompleted) {
		NSData *raw = [NSData dataWithBytesNoCopy:[pixels contents] length:[pixels length] freeWhenDone:NO];
		BOOL ok = [raw writeToFile:[dir stringByAppendingPathComponent:@"picture.rgba"] atomically:YES];
		save_png([dir stringByAppendingPathComponent:@"picture.png"], pixels, width, height);
		U_LOG_W("Picture %lux%lu %s in %s", (unsigned long)width, (unsigned long)height,
		        ok ? "saved" : "NOT saved", [dir UTF8String]);
	} else {
		U_LOG_E("The GPU could not copy the picture");
	}
	[pixels release];
	[queue release];
}

void
comp_macos_picture_frame(void *texture, int64_t frame_id, int64_t gpu_start_ns, int64_t gpu_end_ns)
{
	const char *dir = debug_get_option_picture_dir();
	if (dir == NULL || dir[0] == '\0') {
		return;
	}
	@autoreleasepool {
		// Only the compositor's own thread comes here.
		static FILE *times = NULL;
		NSString *folder = [NSString stringWithUTF8String:dir];
		if (times == NULL) {
			times = fopen([[folder stringByAppendingPathComponent:@"gpu.csv"] UTF8String], "w");
		}
		if (times != NULL) {
			fprintf(times, "%lld,%lld,%lld\n", (long long)frame_id, (long long)gpu_start_ns,
			        (long long)gpu_end_ns);
		}
		static int64_t frames = 0;
		if (++frames == debug_get_num_option_picture_at() && texture != NULL) {
			save(folder, (id<MTLTexture>)texture);
		}
	}
}
