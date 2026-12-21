// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Theater feed's capture for Wayland games: screen-cast portal and PipeWire.
 *
 * A Wayland window can't be read by other programs; the desktop hands out pictures through the ScreenCast portal, once
 * the user allows it. The whole monitor is asked for, not one window: one permission covers every game. The permission
 * is remembered (persist_mode 2, the restore token in ~/.local/state/psvr2-driverkit/theater-screencast-token), under
 * DriverKit's own app ID (host portal Registry), so the program that asks on the desktop and the compositor that
 * captures later share it.
 *
 * The desktop sends a picture whenever the monitor changes, at most at the rate asked for here (up to the monitor's).
 * Pictures come as GPU buffers (dmabuf), a few in rotation; one is given back once two newer ones have come, so the
 * receiver's copy is done with it.
 *
 * GPU buffers come with explicit sync where the desktop has it (GNOME on NVIDIA gives them only to receivers that take
 * it, shared memory to the others): each buffer carries a timeline with a point for "drawn", waited for here before the
 * picture is passed on, and one for "read", signalled when the buffer goes back.
 *
 * libdbus and libpipewire are opened with dlopen when the capture starts; without their headers at build time
 * (TF_PORTAL not defined) there's no such capture and Wayland games keep Steam's own picture.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "theater_portal.h"

#ifndef TF_PORTAL

int
tport_has_permission(void)
{
	return 0;
}

int
tport_start(const struct tport_config *cfg)
{
	(void)cfg;
	return 0;
}

void
tport_stop(void)
{}

void
tport_join(void)
{}

int
tport_state(void)
{
	return 0;
}

#else

#include <dbus/dbus.h>
#include <drm/drm.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/dynamic.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define SCREENCAST "org.freedesktop.portal.ScreenCast"
#define APP_ID "PSVR2-DriverKit" //!< DriverKit's desktop entry
#define HELD 2                   //!< newest buffers kept back from the desktop (the receiver may still copy them)

struct dbusf
{
	DBusConnection *(*get_private)(DBusBusType, DBusError *);
	DBusConnection *(*open_private)(const char *, DBusError *);
	dbus_bool_t (*bus_register)(DBusConnection *, DBusError *);
	const char *(*unique_name)(DBusConnection *);
	void (*add_match)(DBusConnection *, const char *, DBusError *);
	void (*exit_on_disconnect)(DBusConnection *, dbus_bool_t);
	void (*close)(DBusConnection *);
	void (*unref)(DBusConnection *);
	dbus_bool_t (*read_write)(DBusConnection *, int);
	DBusMessage *(*pop)(DBusConnection *);
	DBusMessage *(*call)(DBusConnection *, DBusMessage *, int, DBusError *);
	DBusMessage *(*new_call)(const char *, const char *, const char *, const char *);
	void (*msg_unref)(DBusMessage *);
	dbus_bool_t (*is_signal)(DBusMessage *, const char *, const char *);
	const char *(*path)(DBusMessage *);
	void (*iter_init_append)(DBusMessage *, DBusMessageIter *);
	dbus_bool_t (*iter_init)(DBusMessage *, DBusMessageIter *);
	dbus_bool_t (*append)(DBusMessageIter *, int, const void *);
	dbus_bool_t (*open)(DBusMessageIter *, int, const char *, DBusMessageIter *);
	dbus_bool_t (*close_c)(DBusMessageIter *, DBusMessageIter *);
	int (*type)(DBusMessageIter *);
	void (*get)(DBusMessageIter *, void *);
	void (*recurse)(DBusMessageIter *, DBusMessageIter *);
	dbus_bool_t (*next)(DBusMessageIter *);
	void (*err_init)(DBusError *);
	void (*err_free)(DBusError *);
};

struct pwf
{
	void (*init)(int *, char ***);
	struct pw_loop *(*loop_new)(const struct spa_dict *);
	void (*loop_destroy)(struct pw_loop *);
	struct pw_context *(*context_new)(struct pw_loop *, struct pw_properties *, size_t);
	void (*context_destroy)(struct pw_context *);
	struct pw_core *(*connect_fd)(struct pw_context *, int, struct pw_properties *, size_t);
	struct pw_core *(*connect)(struct pw_context *, struct pw_properties *, size_t);
	int (*core_disconnect)(struct pw_core *);
	struct pw_properties *(*props_new)(const char *, ...);
	struct pw_stream *(*stream_new)(struct pw_core *, const char *, struct pw_properties *);
	void (*stream_destroy)(struct pw_stream *);
	void (*add_listener)(struct pw_stream *, struct spa_hook *, const struct pw_stream_events *, void *);
	int (*stream_connect)(struct pw_stream *, enum pw_direction, uint32_t, enum pw_stream_flags, const struct spa_pod **,
	                      uint32_t);
	int (*update_params)(struct pw_stream *, const struct spa_pod **, uint32_t);
	struct pw_buffer *(*dequeue)(struct pw_stream *);
	int (*queue)(struct pw_stream *, struct pw_buffer *);
};

static struct dbusf D;
static struct pwf P;
static struct tport_config g_cfg;
static atomic_int g_state; //!< see tport_state
static atomic_int g_stop;
static pthread_t g_thread;
static int g_have_thread; //!< to be joined (start, stop and join are the X11 capture thread's, or after its end)

// The capture thread's own.
static DBusConnection *g_bus;
static struct pw_stream *g_stream;
static struct spa_video_info_raw g_format;
static int g_have_format;
static struct pw_buffer *g_held[HELD];
static int g_drm = -1; //!< a render node, for the timelines
static int g_failed;   //!< the stream ended by itself
static char g_why[200];

static void
say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void
say(const char *fmt, ...)
{
	char line[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (g_cfg.log != NULL) {
		g_cfg.log(line);
	}
}

// --- the remembered permission ---------------------------------------------------------------------------------------

static int
token_path(char *out, size_t size)
{
	const char *home = getenv("HOME");
	if (home == NULL || home[0] != '/') {
		return 0;
	}
	return snprintf(out, size, "%s/.local/state/psvr2-driverkit/theater-screencast-token", home) < (int)size;
}

static int
token_read(char *out, size_t size)
{
	char path[512];
	out[0] = '\0';
	FILE *f = token_path(path, sizeof(path)) ? fopen(path, "r") : NULL;
	if (f == NULL) {
		return 0;
	}
	if (fgets(out, (int)size, f) == NULL) {
		out[0] = '\0';
	}
	fclose(f);
	out[strcspn(out, "\r\n")] = '\0';
	return out[0] != '\0';
}

static void
token_write(const char *token)
{
	char path[512], tmp[540];
	if (!token_path(path, sizeof(path))) {
		return;
	}
	snprintf(tmp, sizeof(tmp), "%s.new", path);
	const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) {
		return;
	}
	const size_t n = strlen(token);
	const int ok = write(fd, token, n) == (ssize_t)n;
	close(fd);
	if (!ok || rename(tmp, path) != 0) {
		unlink(tmp);
	}
}

int
tport_has_permission(void)
{
	char t[256];
	return token_read(t, sizeof(t));
}

// --- the portal ------------------------------------------------------------------------------------------------------

static void
opt_string(DBusMessageIter *dict, const char *key, const char *value)
{
	DBusMessageIter e, v;
	D.open(dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
	D.append(&e, DBUS_TYPE_STRING, &key);
	D.open(&e, DBUS_TYPE_VARIANT, "s", &v);
	D.append(&v, DBUS_TYPE_STRING, &value);
	D.close_c(&e, &v);
	D.close_c(dict, &e);
}

static void
opt_u32(DBusMessageIter *dict, const char *key, dbus_uint32_t value)
{
	DBusMessageIter e, v;
	D.open(dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
	D.append(&e, DBUS_TYPE_STRING, &key);
	D.open(&e, DBUS_TYPE_VARIANT, "u", &v);
	D.append(&v, DBUS_TYPE_UINT32, &value);
	D.close_c(&e, &v);
	D.close_c(dict, &e);
}

//! Whether the portal ended our session (the user stopped the sharing). Drops everything else that came.
static int
session_closed(void)
{
	int closed = !D.read_write(g_bus, 0);
	DBusMessage *m;
	while ((m = D.pop(g_bus)) != NULL) {
		closed |= D.is_signal(m, "org.freedesktop.portal.Session", "Closed");
		D.msg_unref(m);
	}
	return closed;
}

/*!
 * Sends a portal request (@p m, its options with handle_token @p token already in) and waits for its Response, at most
 * @p seconds. Returns the response message (results after the code) when the user agreed, else NULL. Takes @p m.
 */
static DBusMessage *
request(DBusMessage *m, const char *token, int seconds, const char *what)
{
	char path[300];
	const char *me = D.unique_name(g_bus);
	snprintf(path, sizeof(path), "/org/freedesktop/portal/desktop/request/%s/%s", me[0] == ':' ? me + 1 : me, token);
	for (char *c = path + strlen("/org/freedesktop/portal/desktop/request/"); *c != '\0'; c++) {
		if (*c == '.') {
			*c = '_';
		}
	}
	DBusError err;
	D.err_init(&err);
	DBusMessage *r = D.call(g_bus, m, 10000, &err);
	D.msg_unref(m);
	if (r == NULL) {
		snprintf(g_why, sizeof(g_why), "%s: %s", what, err.message != NULL ? err.message : "no answer");
		D.err_free(&err);
		return NULL;
	}
	D.msg_unref(r);
	for (int i = 0; i < seconds * 10 && !atomic_load(&g_stop); i++) {
		DBusMessage *s = D.pop(g_bus);
		if (s == NULL) {
			if (!D.read_write(g_bus, 100)) {
				break;
			}
			s = D.pop(g_bus);
		}
		if (s == NULL) {
			continue;
		}
		const char *p = D.path(s);
		if (D.is_signal(s, "org.freedesktop.portal.Request", "Response") && p != NULL && strcmp(p, path) == 0) {
			DBusMessageIter it;
			dbus_uint32_t code = 2;
			if (D.iter_init(s, &it) && D.type(&it) == DBUS_TYPE_UINT32) {
				D.get(&it, &code);
			}
			if (code == 0) {
				return s;
			}
			snprintf(g_why, sizeof(g_why), "%s: %s", what, code == 1 ? "not allowed" : "ended by the desktop");
			D.msg_unref(s);
			return NULL;
		}
		D.msg_unref(s);
	}
	snprintf(g_why, sizeof(g_why), "%s: no answer in time", what);
	return NULL;
}

//! The value of @p key in the results of response @p m (a(sv) after the code), into @p out. 1 when there.
static int
result(DBusMessage *m, const char *key, DBusMessageIter *out)
{
	DBusMessageIter it, dict;
	if (!D.iter_init(m, &it) || !D.next(&it) || D.type(&it) != DBUS_TYPE_ARRAY) {
		return 0;
	}
	for (D.recurse(&it, &dict); D.type(&dict) == DBUS_TYPE_DICT_ENTRY; D.next(&dict)) {
		DBusMessageIter e;
		const char *k = NULL;
		D.recurse(&dict, &e);
		D.get(&e, &k);
		if (k != NULL && strcmp(k, key) == 0 && D.next(&e) && D.type(&e) == DBUS_TYPE_VARIANT) {
			D.recurse(&e, out);
			return 1;
		}
	}
	return 0;
}

//! The monitor's stream through the portal: its PipeWire connection (*fd) and node. 1 when allowed.
static int
portal_open(int *fd, uint32_t *node)
{
	char token[256], session[300] = "", t[64];
	const int remembered = token_read(token, sizeof(token));
	if (!remembered && !g_cfg.may_ask) {
		snprintf(g_why, sizeof(g_why), "no permission yet for the desktop's picture");
		return 0;
	}
	DBusError err;
	D.err_init(&err);
	if (getenv("DBUS_SESSION_BUS_ADDRESS") != NULL) {
		g_bus = D.get_private(DBUS_BUS_SESSION, &err);
	} else {
		// Started outside the session's environment: the user's bus at its usual place.
		char addr[100];
		snprintf(addr, sizeof(addr), "unix:path=/run/user/%u/bus", (unsigned)getuid());
		g_bus = D.open_private(addr, &err);
		if (g_bus != NULL && !D.bus_register(g_bus, &err)) {
			D.close(g_bus);
			D.unref(g_bus);
			g_bus = NULL;
		}
	}
	if (g_bus == NULL) {
		snprintf(g_why, sizeof(g_why), "no session bus: %s", err.message != NULL ? err.message : "?");
		D.err_free(&err);
		return 0;
	}
	D.exit_on_disconnect(g_bus, FALSE);

	// DriverKit's app ID for this connection (portals without the registry take the program's own).
	DBusMessage *m = D.new_call(PORTAL, PORTAL_PATH, "org.freedesktop.host.portal.Registry", "Register");
	DBusMessageIter it, dict;
	const char *app = APP_ID;
	D.iter_init_append(m, &it);
	D.append(&it, DBUS_TYPE_STRING, &app);
	D.open(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	D.close_c(&it, &dict);
	DBusMessage *r = D.call(g_bus, m, 5000, &err);
	D.msg_unref(m);
	if (r != NULL) {
		D.msg_unref(r);
	} else {
		say("tf capture: portal app ID not taken (%s)", err.message != NULL ? err.message : "?");
		D.err_free(&err);
		D.err_init(&err);
	}
	D.add_match(g_bus, "type='signal',sender='" PORTAL "',interface='org.freedesktop.portal.Request'", NULL);
	D.add_match(g_bus, "type='signal',sender='" PORTAL "',interface='org.freedesktop.portal.Session'", NULL);

	snprintf(t, sizeof(t), "psvr2_%u_create", (unsigned)getpid());
	m = D.new_call(PORTAL, PORTAL_PATH, SCREENCAST, "CreateSession");
	D.iter_init_append(m, &it);
	D.open(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	opt_string(&dict, "handle_token", t);
	opt_string(&dict, "session_handle_token", "psvr2_theater");
	D.close_c(&it, &dict);
	DBusMessage *s = request(m, t, 10, "screen-cast session");
	if (s == NULL) {
		return 0;
	}
	DBusMessageIter v;
	if (result(s, "session_handle", &v)) {
		const char *h = NULL;
		D.get(&v, &h);
		snprintf(session, sizeof(session), "%s", h != NULL ? h : "");
	}
	D.msg_unref(s);
	const char *sp = session;

	snprintf(t, sizeof(t), "psvr2_%u_select", (unsigned)getpid());
	m = D.new_call(PORTAL, PORTAL_PATH, SCREENCAST, "SelectSources");
	D.iter_init_append(m, &it);
	D.append(&it, DBUS_TYPE_OBJECT_PATH, &sp);
	D.open(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	opt_string(&dict, "handle_token", t);
	opt_u32(&dict, "types", 1);        // a monitor
	opt_u32(&dict, "cursor_mode", 2);  // the pointer drawn into the picture
	opt_u32(&dict, "persist_mode", 2); // until revoked
	if (remembered) {
		opt_string(&dict, "restore_token", token);
	}
	D.close_c(&it, &dict);
	s = request(m, t, 10, "choosing the monitor");
	if (s == NULL) {
		return 0;
	}
	D.msg_unref(s);

	snprintf(t, sizeof(t), "psvr2_%u_start", (unsigned)getpid());
	const char *parent = "";
	m = D.new_call(PORTAL, PORTAL_PATH, SCREENCAST, "Start");
	D.iter_init_append(m, &it);
	D.append(&it, DBUS_TYPE_OBJECT_PATH, &sp);
	D.append(&it, DBUS_TYPE_STRING, &parent);
	D.open(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	opt_string(&dict, "handle_token", t);
	D.close_c(&it, &dict);
	s = request(m, t, 180, "permission for the desktop's picture");
	if (s == NULL) {
		return 0;
	}
	// The token is good for one use; the next one comes with each start.
	if (result(s, "restore_token", &v) && D.type(&v) == DBUS_TYPE_STRING) {
		const char *n = NULL;
		D.get(&v, &n);
		if (n != NULL) {
			token_write(n);
		}
	}
	int found = 0;
	if (result(s, "streams", &v) && D.type(&v) == DBUS_TYPE_ARRAY) {
		DBusMessageIter arr, st;
		D.recurse(&v, &arr);
		if (D.type(&arr) == DBUS_TYPE_STRUCT) {
			dbus_uint32_t n = 0;
			D.recurse(&arr, &st);
			D.get(&st, &n);
			*node = n;
			found = 1;
		}
	}
	D.msg_unref(s);
	if (!found) {
		snprintf(g_why, sizeof(g_why), "the desktop gave no stream");
		return 0;
	}

	m = D.new_call(PORTAL, PORTAL_PATH, SCREENCAST, "OpenPipeWireRemote");
	D.iter_init_append(m, &it);
	D.append(&it, DBUS_TYPE_OBJECT_PATH, &sp);
	D.open(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
	D.close_c(&it, &dict);
	r = D.call(g_bus, m, 10000, &err);
	D.msg_unref(m);
	if (r == NULL) {
		snprintf(g_why, sizeof(g_why), "PipeWire connection: %s", err.message != NULL ? err.message : "?");
		D.err_free(&err);
		return 0;
	}
	*fd = -1;
	if (D.iter_init(r, &it) && D.type(&it) == DBUS_TYPE_UNIX_FD) {
		D.get(&it, fd);
	}
	D.msg_unref(r);
	return *fd >= 0;
}

// --- explicit sync ---------------------------------------------------------------------------------------------------

//! The timeline in @p fd (a DRM syncobj) as a handle on our render node (opened on first use); 0: not possible.
static uint32_t
timeline(int fd)
{
	struct drm_syncobj_handle h;
	for (int i = 128; g_drm < 0 && i < 136; i++) {
		char path[40];
		snprintf(path, sizeof(path), "/dev/dri/renderD%d", i);
		const int n = open(path, O_RDWR | O_CLOEXEC);
		memset(&h, 0, sizeof(h));
		h.fd = fd;
		if (n >= 0 && ioctl(n, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &h) == 0) {
			g_drm = n;
			return h.handle;
		}
		if (n >= 0) {
			close(n);
		}
	}
	memset(&h, 0, sizeof(h));
	h.fd = fd;
	return g_drm >= 0 && ioctl(g_drm, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &h) == 0 ? h.handle : 0;
}

static void
timeline_drop(uint32_t handle)
{
	struct drm_syncobj_destroy d = {handle, 0};
	ioctl(g_drm, DRM_IOCTL_SYNCOBJ_DESTROY, &d);
}

//! @p b's timeline: its points, and the two fds beside the picture's (drawn, read); NULL without explicit sync.
static struct spa_meta_sync_timeline *
sync_of(struct pw_buffer *b)
{
	struct spa_buffer *sb = b->buffer;
	struct spa_meta_sync_timeline *t =
	    (struct spa_meta_sync_timeline *)spa_buffer_find_meta_data(sb, SPA_META_SyncTimeline, sizeof(*t));
	return t != NULL && sb->n_datas >= 3 && sb->datas[1].type == SPA_DATA_SyncObj && sb->datas[2].type == SPA_DATA_SyncObj
	           ? t
	           : NULL;
}

//! Waits until the desktop has drawn @p b's picture (at most 50 ms). 1 when it's complete.
static int
wait_drawn(struct pw_buffer *b)
{
	const struct spa_meta_sync_timeline *t = sync_of(b);
	if (t == NULL) {
		return 1; // the receiver waits for the buffer's own fence
	}
	const uint32_t h = timeline((int)b->buffer->datas[1].fd);
	if (h == 0) {
		return 0;
	}
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	const uint64_t point = t->acquire_point;
	struct drm_syncobj_timeline_wait w;
	memset(&w, 0, sizeof(w));
	w.handles = (uint64_t)(uintptr_t)&h;
	w.points = (uint64_t)(uintptr_t)&point;
	w.timeout_nsec = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec + 50000000;
	w.count_handles = 1;
	w.flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT;
	const int ok = ioctl(g_drm, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &w) == 0;
	timeline_drop(h);
	return ok;
}

//! Back to the desktop, read: its "read" point signalled first (else it's never drawn into again).
static void
give_back(struct pw_buffer *b)
{
	const struct spa_meta_sync_timeline *t = sync_of(b);
	const uint32_t h = t != NULL ? timeline((int)b->buffer->datas[2].fd) : 0;
	if (h != 0) {
		const uint64_t point = t->release_point;
		struct drm_syncobj_timeline_array a;
		memset(&a, 0, sizeof(a));
		a.handles = (uint64_t)(uintptr_t)&h;
		a.points = (uint64_t)(uintptr_t)&point;
		a.count_handles = 1;
		ioctl(g_drm, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &a);
		timeline_drop(h);
	}
	P.queue(g_stream, b);
}

// --- PipeWire --------------------------------------------------------------------------------------------------------

static void
on_state(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
	(void)data;
	(void)old;
	if (state == PW_STREAM_STATE_ERROR || state == PW_STREAM_STATE_UNCONNECTED) {
		if (!g_failed) {
			snprintf(g_why, sizeof(g_why), "stream ended%s%s", error != NULL ? ": " : "", error != NULL ? error : "");
		}
		g_failed = 1;
	}
}

static void
on_param(void *data, uint32_t id, const struct spa_pod *param)
{
	(void)data;
	if (id != SPA_PARAM_Format || param == NULL) {
		return;
	}
	const int had = g_have_format;
	const struct spa_video_info_raw was = g_format;
	if (spa_format_video_raw_parse(param, &g_format) < 0) {
		return;
	}
	g_have_format = 1;
	if (!had || was.size.width != g_format.size.width || was.size.height != g_format.size.height ||
	    was.modifier != g_format.modifier) {
		say("tf capture: desktop picture %ux%u, up to %.2f a second, format %d modifier %#llx", g_format.size.width,
		    g_format.size.height,
		    g_format.max_framerate.denom != 0 ? (double)g_format.max_framerate.num / g_format.max_framerate.denom : 0.0,
		    (int)g_format.format, (unsigned long long)g_format.modifier);
	}
	uint8_t buf[2048];
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
	struct spa_pod_frame f;
	const struct spa_pod *params[4];
	// With explicit sync (picture, "drawn", "read"), else the picture's buffer alone.
	spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers);
	spa_pod_builder_add(&b, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(6, 4, 8), SPA_PARAM_BUFFERS_blocks,
	                    SPA_POD_Int(3), SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_DmaBuf), 0);
	spa_pod_builder_prop(&b, SPA_PARAM_BUFFERS_metaType, SPA_POD_PROP_FLAG_MANDATORY);
	spa_pod_builder_int(&b, 1 << SPA_META_SyncTimeline);
	params[0] = spa_pod_builder_pop(&b, &f);
	params[1] = spa_pod_builder_add_object(
	    &b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(6, 4, 8),
	    SPA_PARAM_BUFFERS_blocks, SPA_POD_Int(1), SPA_PARAM_BUFFERS_dataType,
	    SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_DmaBuf));
	params[2] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
	                                       SPA_POD_Id(SPA_META_SyncTimeline), SPA_PARAM_META_size,
	                                       SPA_POD_Int(sizeof(struct spa_meta_sync_timeline)));
	params[3] = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
	                                       SPA_POD_Id(SPA_META_Header), SPA_PARAM_META_size,
	                                       SPA_POD_Int(sizeof(struct spa_meta_header)));
	P.update_params(g_stream, params, 4);
}

static void
on_remove_buffer(void *data, struct pw_buffer *buf)
{
	(void)data;
	for (int i = 0; i < HELD; i++) {
		if (g_held[i] == buf) {
			g_held[i] = NULL;
		}
	}
}

static void
on_process(void *data)
{
	(void)data;
	struct pw_buffer *b, *newest = NULL;
	while ((b = P.dequeue(g_stream)) != NULL) {
		const struct spa_data *d = &b->buffer->datas[0];
		// Pointer-only updates and spoiled pictures carry nothing new to show.
		const int good = b->buffer->n_datas > 0 && d->type == SPA_DATA_DmaBuf && d->fd >= 0 && d->chunk != NULL &&
		                 d->chunk->size != 0 && !(d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED);
		if (!good) {
			give_back(b);
			continue;
		}
		if (newest != NULL) {
			give_back(newest);
		}
		newest = b;
	}
	if (newest != NULL && !wait_drawn(newest)) {
		give_back(newest);
		return;
	}
	if (newest == NULL || !g_have_format) {
		if (newest != NULL) {
			give_back(newest);
		}
		return;
	}
	const struct spa_data *d = &newest->buffer->datas[0];
	struct stat st;
	struct tcap_picture pic;
	memset(&pic, 0, sizeof(pic));
	pic.fd = fcntl((int)d->fd, F_DUPFD_CLOEXEC, 3);
	pic.inode = fstat((int)d->fd, &st) == 0 ? (uint64_t)st.st_ino : 0;
	pic.w = g_format.size.width;
	pic.h = g_format.size.height;
	pic.stride = (uint32_t)d->chunk->stride;
	pic.offset = d->chunk->offset;
	pic.modifier = g_format.modifier;
	if (pic.fd >= 0) {
		atomic_store(&g_state, 2);
		g_cfg.picture(&pic);
	}
	if (g_held[HELD - 1] != NULL) {
		give_back(g_held[HELD - 1]);
	}
	memmove(&g_held[1], &g_held[0], sizeof(g_held[0]) * (HELD - 1));
	g_held[0] = newest;
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = on_state,
    .param_changed = on_param,
    .remove_buffer = on_remove_buffer,
    .process = on_process,
};

//! What we take: BGRx/BGRA GPU buffers in the receiver's layouts, any size, as many pictures as the desktop makes.
static const struct spa_pod *
offer(struct spa_pod_builder *b, uint32_t format)
{
	struct spa_pod_frame f[2];
	spa_pod_builder_push_object(b, &f[0], SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
	spa_pod_builder_add(b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
	                    SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format, SPA_POD_Id(format), 0);
	spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_modifier, SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
	spa_pod_builder_push_choice(b, &f[1], SPA_CHOICE_Enum, 0);
	spa_pod_builder_long(b, (int64_t)g_cfg.modifiers[0]); // the default, then all
	for (int i = 0; i < g_cfg.n_modifiers; i++) {
		spa_pod_builder_long(b, (int64_t)g_cfg.modifiers[i]);
	}
	spa_pod_builder_pop(b, &f[1]);
	spa_pod_builder_add(
	    b, SPA_FORMAT_VIDEO_size,
	    SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(16384, 16384)),
	    SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&SPA_FRACTION(0, 1)), SPA_FORMAT_VIDEO_maxFramerate,
	    SPA_POD_CHOICE_RANGE_Fraction(&SPA_FRACTION(1000, 1), &SPA_FRACTION(0, 1), &SPA_FRACTION(1000, 1)), 0);
	return spa_pod_builder_pop(b, &f[0]);
}

static void
stream_run(int fd, uint32_t node)
{
	struct spa_hook listener;
	memset(&listener, 0, sizeof(listener));
	memset(g_held, 0, sizeof(g_held));
	g_have_format = 0;
	g_failed = 0;
	P.init(NULL, NULL);
	struct pw_loop *loop = P.loop_new(NULL);
	struct pw_context *ctx = loop != NULL ? P.context_new(loop, NULL, 0) : NULL;
	struct pw_core *core = NULL;
	if (ctx != NULL) {
		core = fd >= 0 ? P.connect_fd(ctx, fd, NULL, 0) : P.connect(ctx, NULL, 0); // takes the fd
	}
	if (core == NULL) {
		snprintf(g_why, sizeof(g_why), "no PipeWire connection");
	} else {
		g_stream = P.stream_new(core, "PSVR2-DriverKit theater",
		                        P.props_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
		                                    PW_KEY_MEDIA_ROLE, "Screen", NULL));
	}
	if (g_stream != NULL) {
		P.add_listener(g_stream, &listener, &stream_events, NULL);
		uint8_t buf[8192];
		struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buf, sizeof(buf));
		const struct spa_pod *params[2] = {offer(&b, SPA_VIDEO_FORMAT_BGRx), offer(&b, SPA_VIDEO_FORMAT_BGRA)};
		if (P.stream_connect(g_stream, PW_DIRECTION_INPUT, node, PW_STREAM_FLAG_AUTOCONNECT, params, 2) < 0) {
			snprintf(g_why, sizeof(g_why), "PipeWire refused the stream");
			g_failed = 1;
		}
		pw_loop_enter(loop);
		while (!atomic_load(&g_stop) && !g_failed) {
			if (pw_loop_iterate(loop, 100) < 0) {
				break;
			}
			if (g_bus != NULL && session_closed()) {
				snprintf(g_why, sizeof(g_why), "sharing stopped on the desktop");
				break;
			}
		}
		pw_loop_leave(loop);
		P.stream_destroy(g_stream);
		g_stream = NULL;
	}
	if (core != NULL) {
		P.core_disconnect(core);
	}
	if (ctx != NULL) {
		P.context_destroy(ctx);
	}
	if (loop != NULL) {
		P.loop_destroy(loop);
	}
}

static int
libs_open(void)
{
	static int done = 0;
	if (done != 0) {
		return done > 0;
	}
	void *d = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
	void *p = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
	int ok = d != NULL && p != NULL;
#define F(lib, field, sym) ok = ok && (*(void **)&field = dlsym(lib, sym)) != NULL
	F(d, D.get_private, "dbus_bus_get_private");
	F(d, D.open_private, "dbus_connection_open_private");
	F(d, D.bus_register, "dbus_bus_register");
	F(d, D.unique_name, "dbus_bus_get_unique_name");
	F(d, D.add_match, "dbus_bus_add_match");
	F(d, D.exit_on_disconnect, "dbus_connection_set_exit_on_disconnect");
	F(d, D.close, "dbus_connection_close");
	F(d, D.unref, "dbus_connection_unref");
	F(d, D.read_write, "dbus_connection_read_write");
	F(d, D.pop, "dbus_connection_pop_message");
	F(d, D.call, "dbus_connection_send_with_reply_and_block");
	F(d, D.new_call, "dbus_message_new_method_call");
	F(d, D.msg_unref, "dbus_message_unref");
	F(d, D.is_signal, "dbus_message_is_signal");
	F(d, D.path, "dbus_message_get_path");
	F(d, D.iter_init_append, "dbus_message_iter_init_append");
	F(d, D.iter_init, "dbus_message_iter_init");
	F(d, D.append, "dbus_message_iter_append_basic");
	F(d, D.open, "dbus_message_iter_open_container");
	F(d, D.close_c, "dbus_message_iter_close_container");
	F(d, D.type, "dbus_message_iter_get_arg_type");
	F(d, D.get, "dbus_message_iter_get_basic");
	F(d, D.recurse, "dbus_message_iter_recurse");
	F(d, D.next, "dbus_message_iter_next");
	F(d, D.err_init, "dbus_error_init");
	F(d, D.err_free, "dbus_error_free");
	F(p, P.init, "pw_init");
	F(p, P.loop_new, "pw_loop_new");
	F(p, P.loop_destroy, "pw_loop_destroy");
	F(p, P.context_new, "pw_context_new");
	F(p, P.context_destroy, "pw_context_destroy");
	F(p, P.connect_fd, "pw_context_connect_fd");
	F(p, P.connect, "pw_context_connect");
	F(p, P.core_disconnect, "pw_core_disconnect");
	F(p, P.props_new, "pw_properties_new");
	F(p, P.stream_new, "pw_stream_new");
	F(p, P.stream_destroy, "pw_stream_destroy");
	F(p, P.add_listener, "pw_stream_add_listener");
	F(p, P.stream_connect, "pw_stream_connect");
	F(p, P.update_params, "pw_stream_update_params");
	F(p, P.dequeue, "pw_stream_dequeue_buffer");
	F(p, P.queue, "pw_stream_queue_buffer");
#undef F
	done = ok ? 1 : -1;
	return ok;
}

static void *
run(void *arg)
{
	(void)arg;
	g_why[0] = '\0';
	int fd = -1;
	uint32_t node = g_cfg.node;
	if (!libs_open()) {
		say("tf capture: no libdbus or libpipewire: a Wayland game keeps Steam's picture");
	} else if (node != 0 || portal_open(&fd, &node)) {
		stream_run(fd, node);
		say("tf capture: desktop picture ended%s%s", g_why[0] ? ": " : "", g_why);
	} else {
		say("tf capture: no desktop picture (%s)", g_why);
	}
	if (g_bus != NULL) {
		D.close(g_bus); // ends the portal's session too
		D.unref(g_bus);
		g_bus = NULL;
	}
	if (g_drm >= 0) {
		close(g_drm);
		g_drm = -1;
	}
	atomic_store(&g_state, 0);
	return NULL;
}

int
tport_start(const struct tport_config *cfg)
{
	int idle = 0;
	if (cfg->n_modifiers <= 0 || cfg->picture == NULL) {
		return 0;
	}
	if (!atomic_compare_exchange_strong(&g_state, &idle, 1)) {
		return 1;
	}
	if (g_have_thread) { // the last one, at its end
		pthread_join(g_thread, NULL);
		g_have_thread = 0;
	}
	g_cfg = *cfg;
	atomic_store(&g_stop, 0);
	if (pthread_create(&g_thread, NULL, run, NULL) != 0) {
		atomic_store(&g_state, 0);
		return 0;
	}
	g_have_thread = 1;
	pthread_setname_np(g_thread, "theater-portal");
	return 1;
}

void
tport_stop(void)
{
	atomic_store(&g_stop, 1);
}

void
tport_join(void)
{
	atomic_store(&g_stop, 1);
	if (g_have_thread) {
		pthread_join(g_thread, NULL);
		g_have_thread = 0;
	}
}

int
tport_state(void)
{
	return atomic_load(&g_state);
}

#endif
