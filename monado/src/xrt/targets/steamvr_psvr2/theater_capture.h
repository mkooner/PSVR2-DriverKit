// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Theater feed's capture: each new picture of the game as a GPU buffer, on its own thread in vrcompositor: its
 *         X11 window (Composite, Damage, DRI3), or for a game without one (Wayland) the monitor (theater_portal.h).
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*tcap_log_fn)(const char *line);

#define TCAP_BUFS 4 //!< the receiver's buffers the X server copies the game's window into

/*!
 * One picture of the game. From its X11 window: @ref own, complete, in one of the receiver's buffers (1.. TCAP_BUFS),
 * its until tcap_release. From the monitor: the desktop's GPU buffer (@ref fd, a dmabuf, the receiver's to close).
 */
struct tcap_picture
{
	int own;      //!< 0: not one of the receiver's buffers
	uint32_t gen; //!< the set of buffers @ref own is in
	int fd;
	uint64_t inode; //!< the buffer's identity (games cycle through a few)
	uint32_t w, h, stride, offset;
	uint64_t modifier;
	uint64_t seq; //!< 1, 2, 3 ...: one per picture
	uint32_t win; //!< the X11 window it came from; 0: the monitor
};

/*!
 * Starts the capture thread (once). @p target picks the game's windows: "class=<part>" (WM_CLASS), "name=<part>"
 * (title), "steam=<appid>" or empty (the app ID at the end of the screen key, see tcap_set_screen). Matched by Steam's
 * STEAM_GAME property, else by SteamAppId/SteamGameId in the environment of the window's process. "node=<id>": a
 * PipeWire stream instead (tests).
 */
void
tcap_start(const char *target, tcap_log_fn log);

/*!
 * The theater screen's overlay key (valve.steam.desktopgame.<appid>), the app ID to look for when the target is empty,
 * and when the screen last got a picture (CLOCK_MONOTONIC, ns): a game without an X11 window is captured only while
 * its screen is there.
 */
void
tcap_set_screen(const char *key, int64_t seen_ns);

//! The buffer layouts (DRM format modifiers) the receiver can import; before tcap_start.
void
tcap_set_layouts(const uint64_t *modifiers, int n);

//! The buffers the capture needs from the receiver: a set of TCAP_BUFS, of this size, in one of these layouts.
struct tcap_want
{
	uint32_t gen; //!< the set's number; 0: none wanted
	uint32_t w, h;
	uint64_t modifiers[64];
	int n_modifiers;
};

//! The set wanted and not given yet. 1 when there's one. Width 0: none any more, the last set is to be let go.
int
tcap_wanted(struct tcap_want *out);

//! Set @p gen: a dmabuf each (taken over), all with the same layout. NULL: they can't be made.
void
tcap_give(uint32_t gen, const int *fds, uint64_t modifier, uint32_t stride, uint32_t offset);

/*!
 * Ends the capture and waits until its threads are gone, before the receiver's device (its buffers) and this code can be.
 * tcap_start starts it again.
 */
void
tcap_stop(void);

//! The receiver has read its buffer @p own of set @p gen: it may be written again.
void
tcap_release(uint32_t gen, int own);

/*!
 * The newest picture after @p after (its seq); 0 when there is none newer. The caller owns out->fd.
 */
int
tcap_take(uint64_t after, struct tcap_picture *out);

//! The newest picture's seq (0: none yet), without taking it.
uint64_t
tcap_seq(void);

//! When the captured window last drew (CLOCK_MONOTONIC, ns; 0: never).
int64_t
tcap_last_draw_ns(void);

//! Whether the game has a window on the X server now (looked up twice a second).
int
tcap_has_window(void);

//! The pictures the captured window drew since the last call.
uint32_t
tcap_drawn_take(void);

#ifdef __cplusplus
}
#endif
