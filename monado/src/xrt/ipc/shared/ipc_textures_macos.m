// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS: hands the service's pictures (Metal textures) to an app, and starts the service when an app needs it.
 * @ingroup ipc_shared
 */

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "shared/ipc_textures_macos.h"

#include "util/u_logging.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#if !__has_feature(objc_arc)
#error "Build this file with ARC"
#endif

//! An app that never fetches what it was offered: forgotten after this.
#define KEEP_SECONDS 60.0
//! Starting the service includes loading Vulkan.
#define WAKE_SECONDS 15
#define FETCH_SECONDS 5


/*
 *
 * What goes over XPC.
 *
 */

@protocol IPCMacosTextures
//! Answered once the service listens on its socket.
- (void)readyWithReply:(void (^)(BOOL ready))reply;
- (void)textureForToken:(uint64_t)token
                  index:(uint32_t)index
                  reply:(void (^)(MTLSharedTextureHandle *_Nullable handle))reply;
@end


/*
 *
 * Service.
 *
 */

@interface IPCMacosOffer : NSObject
@property(nonatomic) NSMutableArray *textures; // NSNull when fetched
@property(nonatomic) pid_t pid;
@property(nonatomic) NSTimeInterval at;
@end
@implementation IPCMacosOffer
@end

@interface IPCMacosServer : NSObject <NSXPCListenerDelegate>
@property(nonatomic) NSXPCListener *listener;
@property(nonatomic) NSMutableDictionary<NSNumber *, IPCMacosOffer *> *offers; // locked by self
@end

//! One for every connection: whom it talks to is not something the app gets to say.
@interface IPCMacosPeer : NSObject <IPCMacosTextures>
@property(nonatomic, weak) IPCMacosServer *server;
@property(nonatomic) pid_t pid;
@end

@implementation IPCMacosPeer

- (void)readyWithReply:(void (^)(BOOL))reply
{
	reply(YES);
}

- (void)textureForToken:(uint64_t)token index:(uint32_t)index reply:(void (^)(MTLSharedTextureHandle *))reply
{
	IPCMacosServer *server = self.server;
	id texture = nil;
	@synchronized(server) {
		IPCMacosOffer *offer = server.offers[@(token)];
		if (offer != nil && offer.pid == self.pid && index < offer.textures.count) {
			texture = offer.textures[index];
			offer.textures[index] = [NSNull null];
			if ([offer.textures indexOfObjectPassingTest:^BOOL(id t, NSUInteger i, BOOL *stop) {
				    return t != [NSNull null];
			    }] == NSNotFound) {
				[server.offers removeObjectForKey:@(token)];
			}
		}
	}
	if (texture == nil || texture == [NSNull null]) {
		U_LOG_W("Process %d asked for a picture that isn't offered to it", self.pid);
		reply(nil);
		return;
	}
	reply([(id<MTLTexture>)texture newSharedTextureHandle]);
}

@end

@implementation IPCMacosServer

- (BOOL)listener:(NSXPCListener *)listener shouldAcceptNewConnection:(NSXPCConnection *)connection
{
	if (connection.effectiveUserIdentifier != getuid()) {
		U_LOG_W("Refused an app of user %u", connection.effectiveUserIdentifier);
		return NO;
	}
	IPCMacosPeer *peer = [IPCMacosPeer new];
	peer.server = self;
	peer.pid = connection.processIdentifier;
	connection.exportedInterface = [NSXPCInterface interfaceWithProtocol:@protocol(IPCMacosTextures)];
	connection.exportedObject = peer;
	[connection resume];
	return YES;
}

@end

static IPCMacosServer *g_server;

bool
ipc_macos_textures_serve(void)
{
	@autoreleasepool {
		const char *name = getenv("XPC_SERVICE_NAME"); // set by launchd
		if (name == NULL || strcmp(name, IPC_MACOS_SERVICE_NAME) != 0) {
			return false;
		}
		g_server = [IPCMacosServer new];
		g_server.offers = [NSMutableDictionary new];
		g_server.listener = [[NSXPCListener alloc] initWithMachServiceName:@IPC_MACOS_SERVICE_NAME];
		g_server.listener.delegate = g_server;
		[g_server.listener resume];
		return true;
	}
}

xrt_result_t
ipc_macos_textures_offer(void *const *textures, uint32_t count, pid_t pid, uint64_t *out_token)
{
	if (g_server == nil) {
		U_LOG_E("Can't give an app its pictures: this service wasn't started by launchd. Use macos/service.sh start");
		return XRT_ERROR_IPC_FAILURE;
	}
	@autoreleasepool {
		IPCMacosOffer *offer = [IPCMacosOffer new];
		offer.pid = pid;
		offer.at = NSProcessInfo.processInfo.systemUptime;
		offer.textures = [NSMutableArray new];
		for (uint32_t i = 0; i < count; i++) {
			id<MTLTexture> texture = (__bridge id<MTLTexture>)textures[i];
			if (texture == nil || !texture.isShareable) {
				U_LOG_E("Picture %u of %u can't be shared with another process", i, count);
				return XRT_ERROR_IPC_FAILURE;
			}
			[offer.textures addObject:texture];
		}
		uint64_t token = 0;
		@synchronized(g_server) {
			for (NSNumber *old in g_server.offers.allKeys) {
				if (offer.at - g_server.offers[old].at > KEEP_SECONDS) {
					[g_server.offers removeObjectForKey:old];
				}
			}
			do {
				arc4random_buf(&token, sizeof(token));
			} while (token == 0 || g_server.offers[@(token)] != nil);
			g_server.offers[@(token)] = offer;
		}
		*out_token = token;
		return XRT_SUCCESS;
	}
}


/*
 *
 * App.
 *
 */

/*!
 * Runs @p call on a new connection to the service, until it signals or the time is up. Returns whether it signalled; what
 * it captures has to stay valid when it comes too late.
 */
static bool
call_service(int64_t seconds, void (^call)(id<IPCMacosTextures> service, dispatch_semaphore_t done))
{
	NSXPCConnection *connection = [[NSXPCConnection alloc] initWithMachServiceName:@IPC_MACOS_SERVICE_NAME options:0];
	connection.remoteObjectInterface = [NSXPCInterface interfaceWithProtocol:@protocol(IPCMacosTextures)];
	[connection resume];
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	id<IPCMacosTextures> service = [connection remoteObjectProxyWithErrorHandler:^(NSError *error) {
	  U_LOG_D("XPC: %s", error.localizedDescription.UTF8String);
	  dispatch_semaphore_signal(done);
	}];
	call(service, done);
	const bool in_time =
	    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, seconds * (int64_t)NSEC_PER_SEC)) == 0;
	[connection invalidate];
	return in_time;
}

xrt_result_t
ipc_macos_textures_fetch(uint64_t token, uint32_t count, void **out_textures)
{
	@autoreleasepool {
		id<MTLDevice> device = MTLCreateSystemDefaultDevice();
		NSMutableArray *textures = [NSMutableArray new];
		for (uint32_t i = 0; i < count; i++) {
			__block MTLSharedTextureHandle *handle = nil;
			call_service(FETCH_SECONDS, ^(id<IPCMacosTextures> service, dispatch_semaphore_t done) {
			  [service textureForToken:token
			                     index:i
			                     reply:^(MTLSharedTextureHandle *h) {
				               handle = h;
				               dispatch_semaphore_signal(done);
			                     }];
			});
			id<MTLTexture> texture = handle == nil ? nil : [device newSharedTextureWithHandle:handle];
			if (texture == nil) {
				U_LOG_E("Didn't get picture %u of %u from the service", i, count);
				return XRT_ERROR_IPC_FAILURE;
			}
			[textures addObject:texture];
		}
		for (uint32_t i = 0; i < count; i++) {
			out_textures[i] = (__bridge_retained void *)textures[i];
		}
		return XRT_SUCCESS;
	}
}

int
ipc_macos_wake_and_connect(int *inout_socket, const struct sockaddr_un *addr)
{
	const int before = errno;
	@autoreleasepool {
		__block BOOL ready = NO;
		call_service(WAKE_SECONDS, ^(id<IPCMacosTextures> service, dispatch_semaphore_t done) {
		  [service readyWithReply:^(BOOL yes) {
			ready = yes;
			dispatch_semaphore_signal(done);
		  }];
		});
		if (!ready) {
			errno = before;
			return -1;
		}
	}
	const int fresh = socket(PF_UNIX, SOCK_STREAM, 0);
	if (fresh < 0) {
		return -1;
	}
	close(*inout_socket);
	*inout_socket = fresh;
	return connect(fresh, (const struct sockaddr *)addr, sizeof(*addr));
}

void
ipc_macos_socket_setup(int socket)
{
	const int on = 1;
	(void)setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
	(void)fcntl(socket, F_SETFD, FD_CLOEXEC);
}
