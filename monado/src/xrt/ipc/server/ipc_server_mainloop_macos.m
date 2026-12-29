// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Server mainloop details on macOS.
 *
 * As the Linux one, with what a Mac needs besides: the headset's window lives on this thread, so it handles the window's
 * events here, and the headset is only ever started here.
 *
 * @ingroup ipc_server
 */

#import <AppKit/AppKit.h>

#include "xrt/xrt_config_os.h"

#include "os/os_time.h"
#include "util/u_file.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_trace_marker.h"

#include "server/ipc_server.h"
#include "shared/ipc_textures_macos.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#if !__has_feature(objc_arc)
#error "Build this file with ARC"
#endif

//! An app asked and there was no headset: how often to look for it while apps keep asking.
#define RETRY_NS (2 * (int64_t)U_TIME_1S_IN_NS)

static volatile sig_atomic_t got_shutdown_signal = 0;

//! Keeps macOS from slowing the process down because it has no window in front.
static id<NSObject> g_activity;

static void
shutdown_signal_handler(int sig)
{
	(void)sig;
	got_shutdown_signal = 1;
}

/*!
 * One service at a time, held by a lock and not by the socket file: that one stays behind after a crash.
 */
static int
listen_on(struct ipc_server_mainloop *ml, const char *socket_filename)
{
	struct sockaddr_un addr = {.sun_family = AF_UNIX};
	char lock_file[sizeof(addr.sun_path) + 8];

	const int size = u_file_get_path_in_runtime_dir(socket_filename, addr.sun_path, sizeof(addr.sun_path));
	if (size <= 0 || size >= (int)sizeof(addr.sun_path)) {
		U_LOG_E("No usable place for the socket (%d characters)", size);
		return -1;
	}
	snprintf(lock_file, sizeof(lock_file), "%s.lock", addr.sun_path);
	ml->lock_fd = open(lock_file, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	if (ml->lock_fd < 0 || flock(ml->lock_fd, LOCK_EX | LOCK_NB) < 0) {
		U_LOG_E("%s: %s", lock_file, errno == EWOULDBLOCK ? "another service is running" : strerror(errno));
		return -1;
	}
	(void)unlink(addr.sun_path);

	ml->listen_socket = socket(PF_UNIX, SOCK_STREAM, 0);
	if (ml->listen_socket < 0 || bind(ml->listen_socket, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
	    listen(ml->listen_socket, IPC_MAX_CLIENTS) < 0) {
		U_LOG_E("Can't listen on %s: %s", addr.sun_path, strerror(errno));
		return -1;
	}
	ipc_macos_socket_setup(ml->listen_socket);
	ml->socket_filename = strdup(addr.sun_path);
	return 0;
}

static void
handle_window_events(void)
{
	@autoreleasepool {
		if (NSApp == nil) {
			CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0, false);
			return;
		}
		NSEvent *event = nil;
		while ((event = [NSApp nextEventMatchingMask:NSEventMaskAny
		                                   untilDate:nil
		                                      inMode:NSDefaultRunLoopMode
		                                     dequeue:YES]) != nil) {
			[NSApp sendEvent:event];
		}
	}
}

static void
handle_listen(struct ipc_server *vs, struct ipc_server_mainloop *ml)
{
	const int fd = accept(ml->listen_socket, NULL, NULL);
	if (fd < 0) {
		U_LOG_W("accept: %s", strerror(errno)); // an app that is gone again is no reason to stop
		return;
	}
	uid_t uid = 0;
	gid_t gid = 0;
	if (getpeereid(fd, &uid, &gid) < 0 || uid != getuid()) {
		U_LOG_W("Refused an app of user %u", (unsigned)uid);
		close(fd);
		return;
	}
	ipc_macos_socket_setup(fd);
	ipc_server_handle_client_connected(vs, fd);
}

//! An app asked for a headset that wasn't there when the service started; see ipc_server_init_system_if_available_locked.
static void
start_wanted_system(struct ipc_server *vs, struct ipc_server_mainloop *ml)
{
	const int64_t now = os_monotonic_get_ns();
	if (!ml->system_wanted || now < ml->next_try_ns) {
		return;
	}
	ml->next_try_ns = now + RETRY_NS;

	os_mutex_lock(&vs->global_state.lock);
	ml->system_wanted = false;
	bool available = false;
	const xrt_result_t xret = ipc_server_init_system_if_available_locked(vs, NULL, &available);
	os_mutex_unlock(&vs->global_state.lock);
	U_LOG_I("An app asked for the headset: %s", xret != XRT_SUCCESS ? "it didn't start"
	                                            : available         ? "started"
	                                                                : "not there");
}


/*
 *
 * Exported functions.
 *
 */

void
ipc_server_mainloop_poll(struct ipc_server *vs, struct ipc_server_mainloop *ml)
{
	IPC_TRACE_MARKER();

	handle_window_events();

	if (got_shutdown_signal) {
		U_LOG_I("Got shutdown signal, shutting down.");
		ipc_server_handle_shutdown_signal(vs);
		return;
	}

	start_wanted_system(vs, ml);

	struct pollfd fds[2] = {
	    {.fd = ml->listen_socket, .events = POLLIN},
	    {.fd = ml->no_stdin ? -1 : STDIN_FILENO, .events = POLLIN}, // -1 is skipped
	};
	const int ret = poll(fds, 2, 0);
	if (ret < 0 && errno != EINTR) {
		U_LOG_E("poll: %s", strerror(errno));
		ipc_server_handle_failure(vs);
		return;
	}
	if (ret <= 0) {
		return;
	}
	// If we get data on stdin, stop.
	if (fds[1].revents != 0) {
		ipc_server_handle_shutdown_signal(vs);
		return;
	}
	if (fds[0].revents != 0) {
		handle_listen(vs, ml);
	}
}

int
ipc_server_mainloop_init(struct ipc_server_mainloop *ml, const char *socket_filename, bool no_stdin)
{
	IPC_TRACE_MARKER();

	ml->listen_socket = -1;
	ml->lock_fd = -1;
	ml->no_stdin = no_stdin;

	if (listen_on(ml, socket_filename) < 0) {
		ipc_server_mainloop_deinit(ml);
		return -1;
	}

	struct sigaction sa = {.sa_handler = shutdown_signal_handler, .sa_flags = SA_RESETHAND};
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	@autoreleasepool {
		g_activity = [NSProcessInfo.processInfo
		    beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
		                      reason:@"Draws for the headset"];
		// The headset's window, without an icon in the Dock or a menu bar.
		[NSApplication.sharedApplication setActivationPolicy:NSApplicationActivationPolicyAccessory];
		[NSApp finishLaunching];
	}

	if (!ipc_macos_textures_serve()) {
		U_LOG_W("Not started by launchd: apps can connect but get no pictures. Use macos/service.sh start");
	}
	return 0;
}

void
ipc_server_mainloop_deinit(struct ipc_server_mainloop *ml)
{
	IPC_TRACE_MARKER();

	if (ml == NULL) {
		return;
	}
	if (ml->listen_socket >= 0) {
		close(ml->listen_socket);
		ml->listen_socket = -1;
	}
	if (ml->socket_filename != NULL) {
		unlink(ml->socket_filename);
		free(ml->socket_filename);
		ml->socket_filename = NULL;
	}
	// Last: the next service may start now.
	if (ml->lock_fd >= 0) {
		close(ml->lock_fd);
		ml->lock_fd = -1;
	}
	if (g_activity != nil) {
		[NSProcessInfo.processInfo endActivity:g_activity];
		g_activity = nil;
	}
}
