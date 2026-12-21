// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Theater feed's capture: each new picture of the game's window as a GPU buffer, on its own thread.
 *
 * Where a game's picture is (Xwayland): Proton gives a Vulkan game a window of its own inside the game's toplevel, and
 * a presented frame reaches it by copy or by flip (the game's buffer becomes that window's picture, another one each
 * frame), so the toplevel's own picture may get nothing. Nothing is changed on the game's windows: redirecting them is
 * the X server's, the window manager's and Wine's business (Wine and Xwayland switch it on the inner window as the game
 * changes size). Instead:
 *  - Damage on the toplevel and the windows inside it tells when the game drew;
 *  - then the X server copies the toplevel with everything in it (CopyArea, IncludeInferiors: Xwayland brings a flipped
 *    inner window's picture along for exactly this) into a buffer of ours, made in a layout both the X server and the
 *    GPU driver support (the X server's own window buffers may be in one that can't be imported);
 *  - reading one pixel of the copy back waits until it's done. All on this thread.
 *
 * A game that has had no X11 window for 5 s while its theater screen is up draws straight to Wayland: then the
 * monitor's pictures are taken through the desktop's portal (theater_portal.c), with a permission given beforehand;
 * without one, nothing is captured and Steam's own picture stays.
 *
 * The X11 libraries are opened here with dlopen, only when the capture starts, so no other program the layer is loaded
 * into sees them. The thread waits on the X connection; nothing in the compositor waits on the X server.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE // memmem, pthread_setname_np
#endif
#include "theater_capture.h"
#include "theater_portal.h"

#ifndef TF_CAPTURE // no X11 headers at build time (libxcb-dri3-dev, libxcb-damage0-dev): Steam's own picture stays

void
tcap_start(const char *target, tcap_log_fn log)
{
	(void)target;
	(void)log;
}

void
tcap_stop(void)
{}

void
tcap_set_screen(const char *key, int64_t seen_ns)
{
	(void)key;
	(void)seen_ns;
}

void
tcap_set_layouts(const uint64_t *modifiers, int n)
{
	(void)modifiers;
	(void)n;
}

int
tcap_wanted(struct tcap_want *out)
{
	(void)out;
	return 0;
}

void
tcap_give(uint32_t gen, const int *fds, uint64_t modifier, uint32_t stride, uint32_t offset)
{
	(void)gen;
	(void)fds;
	(void)modifier;
	(void)stride;
	(void)offset;
}

void
tcap_release(uint32_t gen, int own)
{
	(void)gen;
	(void)own;
}

int
tcap_take(uint64_t after, struct tcap_picture *out)
{
	(void)after;
	(void)out;
	return 0;
}

uint64_t
tcap_seq(void)
{
	return 0;
}

int64_t
tcap_last_draw_ns(void)
{
	return 0;
}

int
tcap_has_window(void)
{
	return 0;
}

uint32_t
tcap_drawn_take(void)
{
	return 0;
}

#else

#include <xcb/xcb.h>
#include <xcb/damage.h>
#include <xcb/dri3.h>

#include <dirent.h>
#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CANDS 32
#define MIN_W 320
#define MIN_H 200
#define DRAWING_NS 500000000 //!< a window that drew within this counts as drawing
#define LOOK_NS 500000000    //!< the game's windows looked up this often
#define SCREEN_NS 3000000000LL    //!< a theater screen without a picture for this long is gone
#define COPY_NS 4000000LL          //!< copied at most this often: twice the fastest headset rate, whatever the game draws
#define X_RETRY_NS 3000000000LL    //!< a lost X server is tried again this often
#define NO_WINDOW_NS 5000000000LL //!< a game without an X11 window for this long is a Wayland one

struct xlib
{
	xcb_connection_t *(*connect)(const char *, int *);
	int (*has_error)(xcb_connection_t *);
	void (*disconnect)(xcb_connection_t *);
	xcb_connection_t *(*connect_auth)(const char *, xcb_auth_info_t *, int *);
	int (*fd)(xcb_connection_t *);
	const xcb_setup_t *(*get_setup)(xcb_connection_t *);
	xcb_screen_iterator_t (*roots)(const xcb_setup_t *);
	uint32_t (*generate_id)(xcb_connection_t *);
	int (*flush)(xcb_connection_t *);
	xcb_generic_event_t *(*poll_event)(xcb_connection_t *);
	xcb_generic_event_t *(*queued_event)(xcb_connection_t *);
	const xcb_query_extension_reply_t *(*get_extension_data)(xcb_connection_t *, xcb_extension_t *);
	xcb_intern_atom_cookie_t (*intern_atom)(xcb_connection_t *, uint8_t, uint16_t, const char *);
	xcb_intern_atom_reply_t *(*intern_atom_reply)(xcb_connection_t *, xcb_intern_atom_cookie_t, xcb_generic_error_t **);
	xcb_get_property_cookie_t (*get_property)(xcb_connection_t *, uint8_t, xcb_window_t, xcb_atom_t, xcb_atom_t,
	                                          uint32_t, uint32_t);
	xcb_get_property_reply_t *(*get_property_reply)(xcb_connection_t *, xcb_get_property_cookie_t,
	                                                xcb_generic_error_t **);
	void *(*property_value)(const xcb_get_property_reply_t *);
	int (*property_value_length)(const xcb_get_property_reply_t *);
	xcb_get_geometry_cookie_t (*get_geometry)(xcb_connection_t *, xcb_drawable_t);
	xcb_get_geometry_reply_t *(*get_geometry_reply)(xcb_connection_t *, xcb_get_geometry_cookie_t,
	                                                xcb_generic_error_t **);
	xcb_get_window_attributes_cookie_t (*get_attributes)(xcb_connection_t *, xcb_window_t);
	xcb_get_window_attributes_reply_t *(*get_attributes_reply)(xcb_connection_t *, xcb_get_window_attributes_cookie_t,
	                                                            xcb_generic_error_t **);
	xcb_query_tree_cookie_t (*query_tree)(xcb_connection_t *, xcb_window_t);
	xcb_query_tree_reply_t *(*query_tree_reply)(xcb_connection_t *, xcb_query_tree_cookie_t, xcb_generic_error_t **);
	xcb_window_t *(*query_tree_children)(const xcb_query_tree_reply_t *);
	int (*query_tree_children_length)(const xcb_query_tree_reply_t *);
	xcb_void_cookie_t (*free_pixmap)(xcb_connection_t *, xcb_pixmap_t);
	xcb_void_cookie_t (*create_gc)(xcb_connection_t *, xcb_gcontext_t, xcb_drawable_t, uint32_t, const void *);
	xcb_void_cookie_t (*free_gc)(xcb_connection_t *, xcb_gcontext_t);
	xcb_void_cookie_t (*copy_area)(xcb_connection_t *, xcb_drawable_t, xcb_drawable_t, xcb_gcontext_t, int16_t, int16_t,
	                               int16_t, int16_t, uint16_t, uint16_t);
	xcb_get_image_cookie_t (*get_image)(xcb_connection_t *, uint8_t, xcb_drawable_t, int16_t, int16_t, uint16_t,
	                                    uint16_t, uint32_t);
	xcb_get_image_reply_t *(*get_image_reply)(xcb_connection_t *, xcb_get_image_cookie_t, xcb_generic_error_t **);
	xcb_generic_error_t *(*request_check)(xcb_connection_t *, xcb_void_cookie_t);
	xcb_dri3_query_version_cookie_t (*dri3_version)(xcb_connection_t *, uint32_t, uint32_t);
	xcb_dri3_query_version_reply_t *(*dri3_version_reply)(xcb_connection_t *, xcb_dri3_query_version_cookie_t,
	                                                      xcb_generic_error_t **);
	xcb_dri3_get_supported_modifiers_cookie_t (*layouts)(xcb_connection_t *, uint32_t, uint8_t, uint8_t);
	xcb_dri3_get_supported_modifiers_reply_t *(*layouts_reply)(xcb_connection_t *,
	                                                           xcb_dri3_get_supported_modifiers_cookie_t,
	                                                           xcb_generic_error_t **);
	uint64_t *(*layouts_screen)(const xcb_dri3_get_supported_modifiers_reply_t *);
	int (*layouts_screen_length)(const xcb_dri3_get_supported_modifiers_reply_t *);
	xcb_void_cookie_t (*pixmap_from_buffers)(xcb_connection_t *, xcb_pixmap_t, xcb_window_t, uint8_t, uint16_t, uint16_t,
	                                         uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
	                                         uint32_t, uint8_t, uint8_t, uint64_t, const int32_t *);
	xcb_extension_t *damage_ext;
	xcb_damage_query_version_cookie_t (*damage_version)(xcb_connection_t *, uint32_t, uint32_t);
	xcb_damage_query_version_reply_t *(*damage_version_reply)(xcb_connection_t *, xcb_damage_query_version_cookie_t,
	                                                          xcb_generic_error_t **);
	xcb_void_cookie_t (*damage_create)(xcb_connection_t *, xcb_damage_damage_t, xcb_drawable_t, uint8_t);
	xcb_void_cookie_t (*damage_destroy)(xcb_connection_t *, xcb_damage_damage_t);
	xcb_void_cookie_t (*damage_subtract)(xcb_connection_t *, xcb_damage_damage_t, uint32_t, uint32_t);
};

struct cand
{
	xcb_window_t win;
	xcb_damage_damage_t damage;
	uint32_t w, h;
	int64_t last_draw_ns;
	xcb_window_t top; //!< the game's toplevel it is (in)
	int fresh;        //!< drew since the last copy
	int seen;
};

// The thread's own.
static struct xlib g_f;
static xcb_connection_t *g_c;
static xcb_window_t g_root;
static xcb_atom_t g_client_list, g_wm_class, g_steam_game, g_net_wm_name, g_net_wm_pid;
static uint8_t g_damage_event, g_damage_error;
static struct cand g_cand[CANDS];
static int g_ncand;
static xcb_window_t g_captured; //!< the toplevel copied
static uint8_t g_depth;        //!< its depth
static xcb_pixmap_t g_pix[TCAP_BUFS]; //!< the receiver's buffers as X pixmaps
static xcb_gcontext_t g_gc;
static uint32_t g_pix_gen, g_pix_w, g_pix_h;
static int g_ntops; //!< the game's toplevels at the last look

// Shared, under g_lock.
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_started;
static char g_target[128];
static char g_screen[128];
static tcap_log_fn g_log;
static struct tcap_picture g_latest; //!< fd -1: none, or taken over by a newer one
static uint64_t g_seq;
static int64_t g_last_draw;
static uint32_t g_drawn;
static int64_t g_screen_seen;
static uint64_t g_layouts[64];
static int g_nlayouts;
static struct tcap_want g_want;
static uint32_t g_gen; //!< the last set's number
static pthread_t g_thread;
static int g_quit; //!< the threads are to end
static int g_has_window; //!< the game has a window
static int g_want_open; //!< asked for, not answered
static int g_got;       //!< answered, not taken by the thread: 1 buffers, -1 none
static int g_fds[TCAP_BUFS];
static uint64_t g_got_mod;
static uint32_t g_got_stride, g_got_offset;
static int g_busy[TCAP_BUFS + 1]; //!< by own number: published or being read by the receiver

static int64_t
now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void
say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void
say(const char *fmt, ...)
{
	char line[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	pthread_mutex_lock(&g_lock);
	tcap_log_fn log = g_log;
	pthread_mutex_unlock(&g_lock);
	if (log != NULL) {
		log(line);
	}
}

/*!
 * GNOME's Xwayland wants its own authority file (/run/user/<uid>/.mutter-Xwaylandauth.*); a process started outside the
 * session doesn't know it. Its cookie, handed over directly: the compositor's environment isn't ours to change (setenv
 * isn't safe with its other threads). NULL when there's none.
 */
static xcb_connection_t *
connect_with_session_auth(const char *display)
{
	char dir[64], path[400] = "";
	snprintf(dir, sizeof(dir), "/run/user/%u", (unsigned)getuid());
	DIR *dd = opendir(dir);
	struct dirent *e;
	while (dd != NULL && (e = readdir(dd)) != NULL) {
		if (strncmp(e->d_name, ".mutter-Xwaylandauth.", 21) == 0) {
			snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
			break;
		}
	}
	if (dd != NULL) {
		closedir(dd);
	}
	FILE *f = path[0] != '\0' ? fopen(path, "rb") : NULL;
	if (f == NULL) {
		return NULL;
	}
	uint8_t buf[4096];
	const size_t n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	// Entries: family, then address, number, name and data, each with its length first (16 bit, big-endian).
	xcb_connection_t *c = NULL;
	size_t o = 0;
	while (c == NULL && o + 2 < n) {
		o += 2;
		uint8_t *part[4] = {NULL};
		size_t len[4] = {0};
		int whole = 1;
		for (int i = 0; i < 4 && whole; i++) {
			whole = o + 2 <= n;
			len[i] = whole ? (size_t)buf[o] << 8 | buf[o + 1] : 0;
			whole = whole && o + 2 + len[i] <= n;
			part[i] = buf + o + 2;
			o += 2 + len[i];
		}
		if (!whole) {
			break;
		}
		if (len[2] == 18 && memcmp(part[2], "MIT-MAGIC-COOKIE-1", 18) == 0) {
			xcb_auth_info_t a = {(int)len[2], (char *)part[2], (int)len[3], (char *)part[3]};
			c = g_f.connect_auth(display, &a, NULL);
			if (c != NULL && g_f.has_error(c)) {
				g_f.disconnect(c);
				c = NULL;
			}
		}
	}
	return c;
}

static int
x_open(void)
{
	static void *x = NULL, *xd = NULL, *xg = NULL; // opened once, also when the X server is tried again
	x = x != NULL ? x : dlopen("libxcb.so.1", RTLD_NOW | RTLD_LOCAL);
	xd = xd != NULL ? xd : dlopen("libxcb-dri3.so.0", RTLD_NOW | RTLD_LOCAL);
	xg = xg != NULL ? xg : dlopen("libxcb-damage.so.0", RTLD_NOW | RTLD_LOCAL);
	if (x == NULL || xd == NULL || xg == NULL) {
		say("tf capture: X11 libraries missing (xcb %d dri3 %d damage %d)", x != NULL, xd != NULL, xg != NULL);
		return 0;
	}
	int ok = 1;
#define X(lib, field, sym) ok &= (*(void **)&g_f.field = dlsym(lib, sym)) != NULL
	X(x, connect, "xcb_connect");
	X(x, has_error, "xcb_connection_has_error");
	X(x, disconnect, "xcb_disconnect");
	X(x, connect_auth, "xcb_connect_to_display_with_auth_info");
	X(x, fd, "xcb_get_file_descriptor");
	X(x, get_setup, "xcb_get_setup");
	X(x, roots, "xcb_setup_roots_iterator");
	X(x, generate_id, "xcb_generate_id");
	X(x, flush, "xcb_flush");
	X(x, poll_event, "xcb_poll_for_event");
	X(x, queued_event, "xcb_poll_for_queued_event");
	X(x, get_extension_data, "xcb_get_extension_data");
	X(x, intern_atom, "xcb_intern_atom");
	X(x, intern_atom_reply, "xcb_intern_atom_reply");
	X(x, get_property, "xcb_get_property");
	X(x, get_property_reply, "xcb_get_property_reply");
	X(x, property_value, "xcb_get_property_value");
	X(x, property_value_length, "xcb_get_property_value_length");
	X(x, get_geometry, "xcb_get_geometry");
	X(x, get_geometry_reply, "xcb_get_geometry_reply");
	X(x, get_attributes, "xcb_get_window_attributes");
	X(x, get_attributes_reply, "xcb_get_window_attributes_reply");
	X(x, query_tree, "xcb_query_tree");
	X(x, query_tree_reply, "xcb_query_tree_reply");
	X(x, query_tree_children, "xcb_query_tree_children");
	X(x, query_tree_children_length, "xcb_query_tree_children_length");
	X(x, free_pixmap, "xcb_free_pixmap");
	X(x, create_gc, "xcb_create_gc");
	X(x, free_gc, "xcb_free_gc");
	X(x, copy_area, "xcb_copy_area");
	X(x, get_image, "xcb_get_image");
	X(x, get_image_reply, "xcb_get_image_reply");
	X(x, request_check, "xcb_request_check");
	X(xd, dri3_version, "xcb_dri3_query_version");
	X(xd, dri3_version_reply, "xcb_dri3_query_version_reply");
	X(xd, layouts, "xcb_dri3_get_supported_modifiers");
	X(xd, layouts_reply, "xcb_dri3_get_supported_modifiers_reply");
	X(xd, layouts_screen, "xcb_dri3_get_supported_modifiers_screen_modifiers");
	X(xd, layouts_screen_length, "xcb_dri3_get_supported_modifiers_screen_modifiers_length");
	X(xd, pixmap_from_buffers, "xcb_dri3_pixmap_from_buffers_checked");
	X(xg, damage_ext, "xcb_damage_id");
	X(xg, damage_version, "xcb_damage_query_version");
	X(xg, damage_version_reply, "xcb_damage_query_version_reply");
	X(xg, damage_create, "xcb_damage_create");
	X(xg, damage_destroy, "xcb_damage_destroy");
	X(xg, damage_subtract, "xcb_damage_subtract");
#undef X
	if (!ok) {
		say("tf capture: X11 functions missing");
		return 0;
	}
	const char *disp = getenv("DISPLAY");
	const char *display = disp != NULL ? disp : ":0";
	g_c = NULL;
	if (getenv("XAUTHORITY") == NULL) {
		g_c = connect_with_session_auth(display);
	}
	if (g_c == NULL) {
		g_c = g_f.connect(display, NULL);
	}
	if (g_c == NULL || g_f.has_error(g_c)) {
		static int told = 0;
		if (!told) {
			told = 1;
			say("tf capture: no X11 connection (DISPLAY %s)", disp != NULL ? disp : "unset, tried :0");
		}
		return 0;
	}
	g_root = g_f.roots(g_f.get_setup(g_c)).data->root;
	free(g_f.damage_version_reply(g_c, g_f.damage_version(g_c, 1, 1), NULL));
	const xcb_query_extension_reply_t *ext = g_f.get_extension_data(g_c, g_f.damage_ext);
	xcb_dri3_query_version_reply_t *dv = g_f.dri3_version_reply(g_c, g_f.dri3_version(g_c, 1, 2), NULL);
	const int dri3 = dv != NULL && (dv->major_version > 1 || dv->minor_version >= 2);
	free(dv);
	if (ext == NULL || !ext->present || !dri3) {
		say("tf capture: X server without Damage or DRI3 1.2");
		return 0;
	}
	g_damage_event = ext->first_event;
	g_damage_error = ext->first_error;
	const char *names[5] = {"_NET_CLIENT_LIST", "WM_CLASS", "STEAM_GAME", "_NET_WM_NAME", "_NET_WM_PID"};
	xcb_atom_t *out[5] = {&g_client_list, &g_wm_class, &g_steam_game, &g_net_wm_name, &g_net_wm_pid};
	for (int i = 0; i < 5; i++) {
		xcb_intern_atom_reply_t *r =
		    g_f.intern_atom_reply(g_c, g_f.intern_atom(g_c, 0, (uint16_t)strlen(names[i]), names[i]), NULL);
		*out[i] = r != NULL ? r->atom : XCB_ATOM_NONE;
		free(r);
	}
	say("tf capture: X11 connected (%s)", disp != NULL ? disp : ":0");
	return 1;
}

static int
prop_u32(xcb_window_t win, xcb_atom_t atom, uint32_t *out)
{
	int ok = 0;
	xcb_get_property_reply_t *r =
	    g_f.get_property_reply(g_c, g_f.get_property(g_c, 0, win, atom, XCB_ATOM_ANY, 0, 1), NULL);
	if (r != NULL && g_f.property_value_length(r) >= 4) {
		*out = *(const uint32_t *)g_f.property_value(r);
		ok = 1;
	}
	free(r);
	return ok;
}

//! Whether process @p pid was started by Steam for app @p appid.
static int
process_of_app(uint32_t pid, unsigned long appid)
{
	char path[64], a[48], b[48];
	snprintf(path, sizeof(path), "/proc/%u/environ", pid);
	snprintf(a, sizeof(a), "SteamAppId=%lu", appid);
	snprintf(b, sizeof(b), "SteamGameId=%lu", appid);
	FILE *f = fopen(path, "r");
	if (f == NULL) {
		return 0;
	}
	static char env[131072];
	const size_t got = fread(env, 1, sizeof(env) - 1, f);
	fclose(f);
	env[got] = '\0';
	for (size_t o = 0; o < got; o += strlen(env + o) + 1) {
		if (strcmp(env + o, a) == 0 || strcmp(env + o, b) == 0) {
			return 1;
		}
	}
	return 0;
}

//! The game's toplevels (see tcap_start).
static int
match_toplevels(xcb_window_t *out, int max)
{
	char target[128], screen[128];
	pthread_mutex_lock(&g_lock);
	memcpy(target, g_target, sizeof(target));
	memcpy(screen, g_screen, sizeof(screen));
	pthread_mutex_unlock(&g_lock);
	const int by_name = strncmp(target, "name=", 5) == 0;
	const char *want = strncmp(target, "class=", 6) == 0 ? target + 6 : by_name ? target + 5 : NULL;
	const char *dot = strrchr(screen, '.');
	const char *id = strncmp(target, "steam=", 6) == 0 ? target + 6 : dot != NULL ? dot + 1 : "";
	const unsigned long appid = strtoul(id, NULL, 10);
	if (want == NULL && appid == 0) {
		return 0;
	}
	xcb_get_property_reply_t *list = g_f.get_property_reply(
	    g_c, g_f.get_property(g_c, 0, g_root, g_client_list, XCB_ATOM_WINDOW, 0, 4096), NULL);
	if (list == NULL) {
		return 0;
	}
	const xcb_window_t *wins = (const xcb_window_t *)g_f.property_value(list);
	const int n = g_f.property_value_length(list) / 4;
	int found = 0;
	for (int i = 0; i < n && found < max; i++) {
		int hit = 0;
		uint32_t v = 0;
		if (want != NULL) {
			xcb_get_property_reply_t *r = g_f.get_property_reply(
			    g_c, g_f.get_property(g_c, 0, wins[i], by_name ? g_net_wm_name : g_wm_class, XCB_ATOM_ANY, 0, 64), NULL);
			const int len = r != NULL ? g_f.property_value_length(r) : 0;
			const char *s = r != NULL ? (const char *)g_f.property_value(r) : "";
			for (int j = 0; j < len && !hit; j += (int)strnlen(s + j, (size_t)(len - j)) + 1) {
				hit = memmem(s + j, strnlen(s + j, (size_t)(len - j)), want, strlen(want)) != NULL;
			}
			free(r);
		} else {
			hit = prop_u32(wins[i], g_steam_game, &v) && v == appid;
		}
		if (hit) {
			out[found++] = wins[i];
		}
	}
	for (int i = 0; found == 0 && want == NULL && i < n; i++) {
		uint32_t pid = 0;
		if (prop_u32(wins[i], g_net_wm_pid, &pid) && process_of_app(pid, appid) && found < max) {
			out[found++] = wins[i];
			for (int k = i + 1; k < n && found < max; k++) {
				if (prop_u32(wins[k], g_net_wm_pid, &pid) && process_of_app(pid, appid)) {
					out[found++] = wins[k];
				}
			}
			break;
		}
	}
	free(list);
	return found;
}

//! Watches @p win when it's visible and large enough, then the windows inside it.
static void
watch(xcb_window_t win, xcb_window_t top, int depth)
{
	xcb_get_window_attributes_reply_t *at = g_f.get_attributes_reply(g_c, g_f.get_attributes(g_c, win), NULL);
	// (An InputOnly window has no picture: Damage refuses it.)
	const int viewable = at != NULL && at->map_state == XCB_MAP_STATE_VIEWABLE && at->_class != XCB_WINDOW_CLASS_INPUT_ONLY;
	free(at);
	xcb_get_geometry_reply_t *geo = g_f.get_geometry_reply(g_c, g_f.get_geometry(g_c, win), NULL);
	const uint32_t w = geo != NULL ? geo->width : 0, h = geo != NULL ? geo->height : 0;
	free(geo);
	if (viewable && w >= MIN_W && h >= MIN_H) {
		struct cand *c = NULL;
		for (int i = 0; i < g_ncand && c == NULL; i++) {
			c = g_cand[i].win == win ? &g_cand[i] : NULL;
		}
		if (c == NULL && g_ncand < CANDS) {
			c = &g_cand[g_ncand++];
			memset(c, 0, sizeof(*c));
			c->win = win;
			c->damage = g_f.generate_id(g_c);
			g_f.damage_create(g_c, c->damage, win, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
		}
		if (c != NULL) {
			c->top = top;
			c->w = w;
			c->h = h;
			c->seen = 1;
		}
	}
	xcb_query_tree_reply_t *tr = depth < 4 ? g_f.query_tree_reply(g_c, g_f.query_tree(g_c, win), NULL) : NULL;
	if (tr != NULL) {
		const xcb_window_t *ch = g_f.query_tree_children(tr);
		const int n = g_f.query_tree_children_length(tr);
		for (int i = 0; i < n; i++) {
			watch(ch[i], top, depth + 1);
		}
		free(tr);
	}
}

static void
look(void)
{
	static int told_tops = -1, told_cands = -1;
	xcb_window_t tops[16];
	const int n = match_toplevels(tops, 16);
	g_ntops = n;
	pthread_mutex_lock(&g_lock);
	g_has_window = n > 0;
	pthread_mutex_unlock(&g_lock);
	for (int i = 0; i < g_ncand; i++) {
		g_cand[i].seen = 0;
	}
	for (int i = 0; i < n; i++) {
		watch(tops[i], tops[i], 0);
	}
	for (int i = 0; i < g_ncand;) {
		if (g_cand[i].seen) {
			i++;
			continue;
		}
		g_f.damage_destroy(g_c, g_cand[i].damage);
		g_cand[i] = g_cand[--g_ncand];
	}
	if (n != told_tops || g_ncand != told_cands) {
		told_tops = n;
		told_cands = g_ncand;
		char list[300] = "";
		size_t u = 0;
		for (int i = 0; i < g_ncand && i < 8 && u < sizeof(list); i++) {
			u += (size_t)snprintf(list + u, sizeof(list) - u, " %#x %ux%u", g_cand[i].win, g_cand[i].w, g_cand[i].h);
		}
		say("tf capture: %d game windows, %d watched (the windows inside them too):%s", n, g_ncand, list);
	}
	g_f.flush(g_c);
}

static void
pixmaps_free(void)
{
	for (int i = 0; i < TCAP_BUFS; i++) {
		if (g_pix[i] != 0) {
			g_f.free_pixmap(g_c, g_pix[i]);
			g_pix[i] = 0;
		}
	}
	if (g_gc != 0) {
		g_f.free_gc(g_c, g_gc);
		g_gc = 0;
	}
	g_pix_gen = 0;
}

//! The set of buffers isn't needed any more, or the X server that had it is gone: the receiver lets go of it too.
static void
set_drop(void)
{
	pthread_mutex_lock(&g_lock);
	if (g_got > 0) {
		for (int i = 0; i < TCAP_BUFS; i++) {
			close(g_fds[i]);
		}
	}
	memset(&g_want, 0, sizeof(g_want));
	g_want.gen = ++g_gen;
	g_want_open = 1;
	g_got = -1;
	g_latest.own = 0;
	memset(g_busy, 0, sizeof(g_busy));
	pthread_mutex_unlock(&g_lock);
}

/*!
 * Our pixmaps for a window of this size and depth: 1 when they're there. Else they're asked for (the receiver makes the
 * buffers) or taken over; a later picture finds them.
 */
static int
pixmaps_for(xcb_window_t win, uint32_t w, uint32_t h, uint8_t depth)
{
	if (g_pix_gen != 0 && g_pix_w == w && g_pix_h == h && g_depth == depth) {
		return 1;
	}
	pthread_mutex_lock(&g_lock);
	const int same = g_want.gen != 0 && g_want.w == w && g_want.h == h && g_depth == depth;
	const int got = same ? g_got : 0;
	const int waiting = same && g_got == 0;
	int fds[TCAP_BUFS];
	memcpy(fds, g_fds, sizeof(fds));
	const uint64_t mod = g_got_mod;
	const uint32_t stride = g_got_stride, offset = g_got_offset, given = g_want.gen;
	if (got > 0) {
		g_got = -1; // taken over
	}
	pthread_mutex_unlock(&g_lock);
	if (waiting || got < 0) {
		return 0;
	}
	if (got > 0) {
		pixmaps_free();
		int ok = 1;
		for (int i = 0; i < TCAP_BUFS; i++) {
			const xcb_pixmap_t p = g_f.generate_id(g_c);
			const int32_t fd = fds[i]; // xcb closes it once sent
			xcb_generic_error_t *e = g_f.request_check(
			    g_c, g_f.pixmap_from_buffers(g_c, p, g_root, 1, (uint16_t)w, (uint16_t)h, stride, offset, 0, 0, 0, 0, 0, 0,
			                                 depth, 32, mod, &fd));
			ok = ok && e == NULL;
			if (e == NULL) {
				g_pix[i] = p;
			}
			free(e);
		}
		if (!ok) {
			say("tf capture: the X server doesn't take our buffers (%ux%u, layout %#llx)", w, h, (unsigned long long)mod);
			pixmaps_free();
			return 0;
		}
		g_gc = g_f.generate_id(g_c);
		const uint32_t gcv[2] = {XCB_SUBWINDOW_MODE_INCLUDE_INFERIORS, 0};
		g_f.create_gc(g_c, g_gc, g_pix[0], XCB_GC_SUBWINDOW_MODE | XCB_GC_GRAPHICS_EXPOSURES, gcv);
		g_pix_gen = given;
		g_pix_w = w;
		g_pix_h = h;
		say("tf capture: window %#x %ux%u copied into our buffers (layout %#llx)", win, w, h, (unsigned long long)mod);
		return 1;
	}
	pixmaps_free();
	// The layouts both sides support.
	struct tcap_want want;
	memset(&want, 0, sizeof(want));
	xcb_dri3_get_supported_modifiers_reply_t *r =
	    g_f.layouts_reply(g_c, g_f.layouts(g_c, g_root, depth, 32), NULL);
	const int n = r != NULL ? g_f.layouts_screen_length(r) : 0;
	const uint64_t *m = r != NULL ? g_f.layouts_screen(r) : NULL;
	pthread_mutex_lock(&g_lock);
	for (int i = 0; i < g_nlayouts; i++) {
		for (int k = 0; k < n; k++) {
			if (g_layouts[i] == m[k] && want.n_modifiers < 64) {
				want.modifiers[want.n_modifiers++] = m[k];
				break;
			}
		}
	}
	if (g_got > 0) { // a set for an older size, never taken
		for (int i = 0; i < TCAP_BUFS; i++) {
			close(g_fds[i]);
		}
	}
	want.gen = ++g_gen;
	want.w = w;
	want.h = h;
	g_want = want;
	g_depth = depth;
	g_want_open = want.n_modifiers > 0;
	g_got = want.n_modifiers > 0 ? 0 : -1;
	memset(g_busy, 0, sizeof(g_busy));
	pthread_mutex_unlock(&g_lock);
	if (want.n_modifiers == 0) {
		say("tf capture: no buffer layout both the X server (%d) and the GPU driver (%d) support", n, g_nlayouts);
	}
	free(r);
	return 0;
}

//! The game's toplevel @p c is (in), as it looks now, copied into a free buffer of ours. 1 when done.
static int
copy_picture(const struct cand *c, struct tcap_picture *out)
{
	xcb_get_geometry_reply_t *geo = g_f.get_geometry_reply(g_c, g_f.get_geometry(g_c, c->top), NULL);
	const uint32_t w = geo != NULL ? geo->width : 0, h = geo != NULL ? geo->height : 0;
	const uint8_t depth = geo != NULL ? geo->depth : 0;
	free(geo);
	if (w == 0 || h == 0 || !pixmaps_for(c->top, w, h, depth)) {
		return 0;
	}
	int own = 0;
	pthread_mutex_lock(&g_lock);
	for (int i = 1; i <= TCAP_BUFS && own == 0; i++) {
		own = g_busy[i] ? 0 : i;
	}
	pthread_mutex_unlock(&g_lock);
	if (own == 0) {
		return 0; // the receiver is behind: this one is skipped
	}
	const xcb_pixmap_t p = g_pix[own - 1];
	g_f.copy_area(g_c, c->top, p, g_gc, 0, 0, 0, 0, (uint16_t)w, (uint16_t)h);
	xcb_get_image_reply_t *px =
	    g_f.get_image_reply(g_c, g_f.get_image(g_c, XCB_IMAGE_FORMAT_Z_PIXMAP, p, 0, 0, 1, 1, ~0u), NULL);
	if (px == NULL) {
		return 0;
	}
	free(px);
	memset(out, 0, sizeof(*out));
	out->fd = -1;
	out->own = own;
	out->gen = g_pix_gen;
	out->w = w;
	out->h = h;
	out->win = c->top;
	return 1;
}

//! A new picture for the receiver, in place of one it hasn't taken.
static void
publish(const struct tcap_picture *pic)
{
	pthread_mutex_lock(&g_lock);
	if (g_latest.fd >= 0) {
		close(g_latest.fd);
	}
	if (g_latest.own > 0 && g_latest.gen == g_want.gen) {
		g_busy[g_latest.own] = 0; // never taken: free again
	}
	g_latest = *pic;
	if (pic->own > 0) {
		g_busy[pic->own] = 1;
	}
	g_latest.seq = ++g_seq;
	g_last_draw = now_ns();
	g_drawn++;
	pthread_mutex_unlock(&g_lock);
}

/*!
 * The monitor's pictures while the theater screen is up and its game has no X11 window; ended when either changes.
 * Refused or ended by the user: not tried again for this screen.
 */
static char g_tried[128];        //!< the screen the monitor capture was tried for
static int64_t g_none_since = 0; //!< the game without an X11 window since
static int g_desktop_on = 0;        //!< the monitor capture was started

static void
desktop_when_needed(void)
{
	struct tport_config cfg;
	memset(&cfg, 0, sizeof(cfg));
	char screen[128];
	pthread_mutex_lock(&g_lock);
	memcpy(screen, g_screen, sizeof(screen));
	const int64_t t = now_ns();
	const int up = g_screen_seen != 0 && t - g_screen_seen < SCREEN_NS;
	const int by_node = strncmp(g_target, "node=", 5) == 0;
	const int by_window = strncmp(g_target, "class=", 6) == 0 || strncmp(g_target, "name=", 5) == 0;
	cfg.node = by_node ? (uint32_t)strtoul(g_target + 5, NULL, 10) : 0;
	cfg.log = g_log;
	cfg.n_modifiers = g_nlayouts;
	memcpy(cfg.modifiers, g_layouts, sizeof(cfg.modifiers));
	pthread_mutex_unlock(&g_lock);
	cfg.picture = publish;
	if (!up || g_ntops > 0 || by_window) {
		if (g_desktop_on) {
			tport_stop();
			g_desktop_on = 0;
		}
		if (!up) {
			g_tried[0] = '\0'; // the next game's screen may try
		}
		g_none_since = 0;
		return;
	}
	if (g_none_since == 0) {
		g_none_since = t;
	}
	if ((!by_node && t - g_none_since < NO_WINDOW_NS) || tport_state() != 0 || strcmp(g_tried, screen) == 0) {
		return;
	}
	snprintf(g_tried, sizeof(g_tried), "%s", screen);
	if (!by_node && !tport_has_permission()) {
		say("tf capture: %s has no X11 window (Wayland), and the desktop's picture isn't allowed yet: Steam's picture stays",
		    screen);
		return;
	}
	say("tf capture: %s has no X11 window: the monitor's picture instead", screen);
	g_desktop_on = tport_start(&cfg);
}

static int
quitting(void)
{
	pthread_mutex_lock(&g_lock);
	const int q = g_quit;
	pthread_mutex_unlock(&g_lock);
	return q;
}

//! Our side of the X11 connection, and with it everything of ours in the X server.
static void
x_close(void)
{
	if (g_c != NULL) {
		if (!g_f.has_error(g_c)) {
			pixmaps_free();
			g_f.flush(g_c);
		}
		g_f.disconnect(g_c);
		set_drop();
	}
	g_c = NULL;
	memset(g_pix, 0, sizeof(g_pix));
	g_gc = 0;
	g_pix_gen = 0;
	g_ncand = 0;
	g_ntops = 0;
	pthread_mutex_lock(&g_lock);
	g_has_window = 0;
	pthread_mutex_unlock(&g_lock);
	g_captured = 0;
}

/*!
 * One event or error of the X server's: a window that drew is marked (and its Damage re-armed). Requests aren't checked one
 * by one (that would wait for the server each time); their errors come here. A window that went away while we asked about
 * it is ordinary (BadWindow, BadDrawable, and BadDamage: the server drops a window's Damage with it).
 */
static void
handle_event(const xcb_generic_event_t *e, int64_t t)
{
	if (e->response_type == 0) {
		static int told = 0;
		const xcb_generic_error_t *er = (const xcb_generic_error_t *)e;
		const int gone = er->error_code == XCB_WINDOW || er->error_code == XCB_DRAWABLE ||
		                 er->error_code == g_damage_error + XCB_DAMAGE_BAD_DAMAGE;
		if (!gone && told < 8) {
			told++;
			say("tf capture: X11 error %u (request %u.%u, resource %#x)", er->error_code, er->major_code, er->minor_code,
			    er->resource_id);
		}
		return;
	}
	if ((e->response_type & 0x7f) != g_damage_event + XCB_DAMAGE_NOTIFY) {
		return;
	}
	const xcb_damage_notify_event_t *dn = (const xcb_damage_notify_event_t *)e;
	for (int i = 0; i < g_ncand; i++) {
		if (g_cand[i].damage == dn->damage) {
			g_cand[i].last_draw_ns = t;
			g_cand[i].fresh = 1;
			g_f.damage_subtract(g_c, dn->damage, XCB_NONE, XCB_NONE); // re-armed
		}
	}
}

//! The largest window drawing now, when anything in its toplevel drew since the last copy; NULL: nothing to copy.
static const struct cand *
drawn_window(int64_t t)
{
	const struct cand *best = NULL;
	for (int i = 0; i < g_ncand; i++) {
		const struct cand *w = &g_cand[i];
		if (w->last_draw_ns != 0 && t - w->last_draw_ns < DRAWING_NS &&
		    (best == NULL || (uint64_t)w->w * w->h > (uint64_t)best->w * best->h)) {
			best = w;
		}
	}
	for (int i = 0; best != NULL && i < g_ncand; i++) {
		if (g_cand[i].top == best->top && g_cand[i].fresh) {
			return best;
		}
	}
	return NULL;
}

//! Captures from the X server until it's gone (returns 1) or the capture is to end (0).
static int
capture_x(void)
{
	int64_t next_look = 0, had_window = now_ns(), last_copy = 0;
	for (;;) {
		g_f.flush(g_c);
		// Events that came in while a reply was waited for are already in xcb's queue: they don't wake poll().
		xcb_generic_event_t *e = g_f.queued_event(g_c);
		if (e == NULL) {
			const int64_t now = now_ns();
			int64_t wait = 100000000;
			if (drawn_window(now) != NULL) { // drawn, but copied a moment ago
				wait = last_copy + COPY_NS - now;
			}
			if (wait > 0) {
				struct pollfd p = {g_f.fd(g_c), POLLIN, 0};
				poll(&p, 1, (int)((wait + 999999) / 1000000));
			}
			e = g_f.poll_event(g_c);
		}
		if (quitting()) {
			free(e);
			return 0;
		}
		if (g_f.has_error(g_c)) {
			free(e);
			say("tf capture: X11 connection lost");
			return 1;
		}
		const int64_t t = now_ns();
		for (; e != NULL; e = g_f.poll_event(g_c)) {
			handle_event(e, t);
			free(e);
		}
		if (t >= next_look) {
			next_look = t + LOOK_NS;
			look();
			if (g_ntops > 0) {
				had_window = t;
			}
			if (g_pix_gen != 0 && t - had_window > NO_WINDOW_NS) {
				pixmaps_free();
				set_drop();
				g_captured = 0;
			}
			desktop_when_needed();
		}
		const struct cand *best = drawn_window(t);
		if (best == NULL || t - last_copy < COPY_NS) {
			continue;
		}
		last_copy = t;
		const xcb_window_t win = best->win, top = best->top;
		const uint32_t w = best->w, h = best->h;
		int was_fresh[CANDS];
		for (int i = 0; i < g_ncand; i++) {
			was_fresh[i] = g_cand[i].fresh;
			g_cand[i].fresh = 0; // what it draws from here on is a later picture
		}
		struct tcap_picture pic;
		if (!copy_picture(best, &pic)) { // no buffer yet or free: this picture again, shortly
			for (int i = 0; i < g_ncand; i++) {
				g_cand[i].fresh |= was_fresh[i];
			}
			continue;
		}
		if (top != g_captured) {
			g_captured = top;
			say("tf capture: the game draws into window %#x %ux%u (in %#x)", win, w, h, top);
		}
		publish(&pic);
	}
}

static void *
run(void *arg)
{
	(void)arg;
	for (int64_t next = 0; !quitting();) {
		if (now_ns() >= next) { // again after a while: the X server may start later, or come back
			const int up = x_open();
			const int lost = up && capture_x();
			x_close();
			if (up && !lost) {
				break;
			}
			next = now_ns() + X_RETRY_NS;
		}
		desktop_when_needed(); // no X11: only Wayland games
		usleep(100000);
	}
	return NULL;
}

void
tcap_start(const char *target, tcap_log_fn log)
{
	pthread_mutex_lock(&g_lock);
	const int first = !g_started;
	g_started = 1;
	if (first) {
		g_latest.fd = -1;
		g_log = log;
		snprintf(g_target, sizeof(g_target), "%s", target != NULL ? target : "");
	}
	pthread_mutex_unlock(&g_lock);
	if (first) {
		if (pthread_create(&g_thread, NULL, run, NULL) == 0) {
			pthread_setname_np(g_thread, "theater-capture");
		} else {
			pthread_mutex_lock(&g_lock);
			g_started = 0;
			pthread_mutex_unlock(&g_lock);
		}
	}
}

void
tcap_set_layouts(const uint64_t *modifiers, int n)
{
	pthread_mutex_lock(&g_lock);
	g_nlayouts = n > 64 ? 64 : n;
	memcpy(g_layouts, modifiers, sizeof(g_layouts[0]) * (size_t)g_nlayouts);
	pthread_mutex_unlock(&g_lock);
}

void
tcap_set_screen(const char *key, int64_t seen_ns)
{
	pthread_mutex_lock(&g_lock);
	g_screen_seen = seen_ns;
	if (key != NULL && strcmp(g_screen, key) != 0) {
		snprintf(g_screen, sizeof(g_screen), "%s", key);
	}
	pthread_mutex_unlock(&g_lock);
}

int
tcap_take(uint64_t after, struct tcap_picture *out)
{
	int got = 0;
	pthread_mutex_lock(&g_lock);
	if ((g_latest.fd >= 0 || g_latest.own > 0) && g_latest.seq > after) {
		*out = g_latest;
		g_latest.fd = -1; // the receiver's now (its own buffer until tcap_release)
		g_latest.own = 0;
		got = 1;
	}
	pthread_mutex_unlock(&g_lock);
	return got;
}

int
tcap_wanted(struct tcap_want *out)
{
	pthread_mutex_lock(&g_lock);
	const int open = g_want_open;
	if (open) {
		*out = g_want;
	}
	pthread_mutex_unlock(&g_lock);
	return open;
}

void
tcap_give(uint32_t gen, const int *fds, uint64_t modifier, uint32_t stride, uint32_t offset)
{
	pthread_mutex_lock(&g_lock);
	const int current = g_want_open && g_want.gen == gen;
	if (current) {
		g_want_open = 0;
		g_got = fds != NULL ? 1 : -1;
		g_got_mod = modifier;
		g_got_stride = stride;
		g_got_offset = offset;
	}
	for (int i = 0; fds != NULL && i < TCAP_BUFS; i++) {
		if (current) {
			g_fds[i] = fds[i];
		} else {
			close(fds[i]);
		}
	}
	pthread_mutex_unlock(&g_lock);
}

void
tcap_stop(void)
{
	pthread_mutex_lock(&g_lock);
	const int started = g_started;
	g_quit = 1;
	pthread_mutex_unlock(&g_lock);
	if (started) {
		pthread_join(g_thread, NULL);
		tport_join();
	}
	pthread_mutex_lock(&g_lock);
	if (g_latest.fd >= 0 && started) {
		close(g_latest.fd);
	}
	for (int i = 0; g_got > 0 && i < TCAP_BUFS; i++) {
		close(g_fds[i]);
	}
	memset(&g_latest, 0, sizeof(g_latest));
	g_latest.fd = -1;
	memset(&g_want, 0, sizeof(g_want));
	memset(g_busy, 0, sizeof(g_busy));
	g_want_open = g_got = 0;
	g_seq = 0;
	g_last_draw = 0;
	g_screen_seen = 0;
	g_started = g_quit = 0;
	pthread_mutex_unlock(&g_lock);
}

void
tcap_release(uint32_t gen, int own)
{
	pthread_mutex_lock(&g_lock);
	if (gen == g_want.gen && own > 0 && own <= TCAP_BUFS) {
		g_busy[own] = 0;
	}
	pthread_mutex_unlock(&g_lock);
}

uint64_t
tcap_seq(void)
{
	pthread_mutex_lock(&g_lock);
	const uint64_t n = g_seq;
	pthread_mutex_unlock(&g_lock);
	return n;
}

int64_t
tcap_last_draw_ns(void)
{
	pthread_mutex_lock(&g_lock);
	const int64_t t = g_last_draw;
	pthread_mutex_unlock(&g_lock);
	return t;
}

int
tcap_has_window(void)
{
	pthread_mutex_lock(&g_lock);
	const int has = g_has_window;
	pthread_mutex_unlock(&g_lock);
	return has;
}

uint32_t
tcap_drawn_take(void)
{
	pthread_mutex_lock(&g_lock);
	const uint32_t n = g_drawn;
	g_drawn = 0;
	pthread_mutex_unlock(&g_lock);
	return n;
}

#endif // TF_CAPTURE
