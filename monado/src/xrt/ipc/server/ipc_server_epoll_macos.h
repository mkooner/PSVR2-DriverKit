// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  What ipc_server_per_client_thread.c needs on macOS: the little of epoll that it uses, on kqueue, and
 *         an autorelease pool.
 * @ingroup ipc_server
 */

#pragma once

#include <errno.h>
#include <stdint.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>

#define EPOLL_CLOEXEC 0 // a kqueue is never inherited by a child
#define EPOLL_CTL_ADD 1
#define EPOLLIN 0x001u
#define EPOLLHUP 0x010u

/*!
 * Metal leaves objects, whole pictures among them, for the thread's autorelease pool to let go. A plain thread has none, so
 * they would stay until the app disconnects: one around every command. In Apple's runtime since macOS 10.7, what ARC uses.
 */
void *
objc_autoreleasePoolPush(void);
void
objc_autoreleasePoolPop(void *pool);

struct epoll_event
{
	uint32_t events;
	union {
		int fd;
	} data;
};

static inline int
epoll_create1(int flags)
{
	(void)flags;
	return kqueue();
}

static inline int
epoll_ctl(int epoll_fd, int op, int fd, struct epoll_event *event)
{
	(void)op;
	(void)event;
	struct kevent change;
	EV_SET(&change, fd, EVFILT_READ, EV_ADD, 0, 0, NULL);
	return kevent(epoll_fd, &change, 1, NULL, 0, NULL);
}

static inline int
epoll_wait(int epoll_fd, struct epoll_event *events, int max_events, int timeout_ms)
{
	(void)max_events; // always one here
	const struct timespec timeout = {timeout_ms / 1000, (timeout_ms % 1000) * 1000000L};
	struct kevent event;
	const int ret = kevent(epoll_fd, NULL, 0, &event, 1, &timeout);
	if (ret <= 0) {
		return ret;
	}
	if ((event.flags & EV_ERROR) != 0) {
		errno = (int)event.data;
		return -1;
	}
	events[0].data.fd = (int)event.ident;
	// Closed by the app, and nothing left to read from before that.
	events[0].events = (event.flags & EV_EOF) != 0 && event.data == 0 ? EPOLLHUP : EPOLLIN;
	return 1;
}
