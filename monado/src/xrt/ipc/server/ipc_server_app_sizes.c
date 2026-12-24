// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A render size of its own for an app, and the apps seen so far.
 * @ingroup ipc_server
 */

#include "ipc_server_app_sizes.h"

#include "xrt/xrt_config_os.h"
#include "xrt/xrt_windows.h" // Windows.h (MoveFileExA); expands to nothing on the other OSes

#include "math/m_api.h"
#include "util/u_file.h"
#include "util/u_json.h"
#include "util/u_logging.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef XRT_OS_LINUX
#include <sys/stat.h>
#endif

#if defined(XRT_OS_WINDOWS) && !defined(XRT_ENV_MINGW)
#define PATH_MAX 4096 // as in u_file.c
#endif

#ifdef XRT_OS_WINDOWS
// Windows' rename() refuses to replace an existing destination (MS's rename() doc:
// EACCES when the new name exists; CERT FIO10-C), but writing to a .new file and
// renaming it into place needs replace. MoveFileEx with MOVEFILE_REPLACE_EXISTING
// replaces; the ternary maps its nonzero-for-success BOOL onto rename()'s
// zero-for-success, so the write below reads the same on both platforms.
#define XRT_RENAME(from, to) ((MoveFileExA((from), (to), MOVEFILE_REPLACE_EXISTING)) ? 0 : -1)
#else
// POSIX rename() replaces the destination atomically.
#define XRT_RENAME(from, to) rename(from, to)
#endif

//! The file's JSON, NULL if there is none or it isn't JSON. The caller deletes it.
static cJSON *
read_json(const char *filename)
{
	char path[PATH_MAX];
	const int n = u_file_get_path_in_config_dir(filename, path, sizeof(path));
	if (n <= 0 || n >= (int)sizeof(path)) {
		return NULL;
	}

	// Not u_file_open_file_in_config_dir: that makes the folder, reading shouldn't.
	FILE *file = fopen(path, "rb");
	if (file == NULL) {
		return NULL;
	}
	size_t size = 0;
	char *text = u_file_read_content(file, &size);
	fclose(file);
	if (text == NULL) {
		return NULL;
	}

	cJSON *root = cJSON_ParseWithLength(text, size);
	free(text);
	if (root == NULL && size > 0) {
		U_LOG_W("%s isn't valid JSON, ignored", path);
	}

	return root;
}

static const char *
entry_name(const cJSON *entry)
{
	const cJSON *name = cJSON_GetObjectItemCaseSensitive(entry, "name");
	return cJSON_IsString(name) ? name->valuestring : NULL;
}

//! Is it text any program can read back from the file (valid UTF-8, no control characters)?
static bool
is_clean_name(const char *name)
{
	const unsigned char *c = (const unsigned char *)name;
	if (*c == '\0') {
		return false;
	}
	while (*c != '\0') {
		int more = 0;
		uint32_t low = 0, code = 0;
		if (*c < 0x20 || *c == 0x7f) {
			return false;
		} else if (*c < 0x80) {
			c++;
			continue;
		} else if ((*c & 0xe0) == 0xc0) {
			more = 1, low = 0x80, code = *c & 0x1f;
		} else if ((*c & 0xf0) == 0xe0) {
			more = 2, low = 0x800, code = *c & 0x0f;
		} else if ((*c & 0xf8) == 0xf0) {
			more = 3, low = 0x10000, code = *c & 0x07;
		} else {
			return false;
		}
		c++;
		for (; more > 0; more--, c++) {
			if ((*c & 0xc0) != 0x80) {
				return false;
			}
			code = (code << 6) | (*c & 0x3f);
		}
		if (code < low || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) {
			return false;
		}
	}
	return true;
}

//! The entry's size, false if it hasn't got a valid one.
static bool
entry_percent(const cJSON *entry, const char *what, uint32_t *out_percent)
{
	const cJSON *percent = cJSON_GetObjectItemCaseSensitive(entry, "percent");
	if (!cJSON_IsNumber(percent) || !(percent->valuedouble >= XRT_RENDER_SCALE_PERCENT_MIN) ||
	    !(percent->valuedouble <= XRT_RENDER_SCALE_PERCENT_MAX)) {
		U_LOG_W("%s: the size of '%s' isn't %d to %d percent, ignored", IPC_APP_SIZES_FILE, what,
		        XRT_RENDER_SCALE_PERCENT_MIN, XRT_RENDER_SCALE_PERCENT_MAX);
		return false;
	}
	*out_percent = (uint32_t)percent->valuedouble;

	return true;
}

#ifdef XRT_OS_LINUX

/*
 *
 * Which file a process runs.
 *
 */

//! So many processes are looked at from the app's up (a launcher, Proton, Steam...), and so many of their arguments.
#define MAX_PARENTS 16
#define MAX_ARGS 32

//! /proc/<pid>/<what>, NUL separated strings with one more NUL at the end. The caller frees it.
static char *
read_proc(int64_t pid, const char *what)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/%" PRId64 "/%s", pid, what);
	FILE *file = fopen(path, "rb");
	if (file == NULL) {
		return NULL;
	}
	// Files here have no size to ask for.
	const size_t most = 256 * 1024;
	char *text = calloc(1, most + 2);
	if (text != NULL) {
		(void)!fread(text, 1, most, file);
	}
	fclose(file);

	return text;
}

static int64_t
parent_of(int64_t pid)
{
	char *stat_line = read_proc(pid, "stat");
	if (stat_line == NULL) {
		return 0;
	}
	// "pid (name) state ppid ...": the name can have anything in it.
	const char *c = strrchr(stat_line, ')');
	long long ppid = 0;
	if (c == NULL || sscanf(c + 1, " %*c %lld", &ppid) != 1) {
		ppid = 0;
	}
	free(stat_line);

	return ppid;
}

//! A variable in what read_proc() gave for "environ".
static const char *
get_env(const char *environ_text, const char *key)
{
	const size_t n = strlen(key);
	for (const char *e = environ_text; e != NULL && *e != '\0'; e += strlen(e) + 1) {
		if (strncmp(e, key, n) == 0 && e[n] == '=') {
			return e + n + 1;
		}
	}
	return NULL;
}

static bool
is_file(const char *path, const struct stat *wanted)
{
	struct stat st;
	return stat(path, &st) == 0 && st.st_dev == wanted->st_dev && st.st_ino == wanted->st_ino;
}

//! Is argument number @p index of process @p pid the wanted file?
static bool
is_arg_file(int64_t pid, int index, const char *arg, const char *environ_text, const struct stat *wanted)
{
	char path[PATH_MAX];
	int n = 0;

	if (arg[0] == '/') {
		return is_file(arg, wanted);
	}

	const bool letter = (arg[0] >= 'a' && arg[0] <= 'z') || (arg[0] >= 'A' && arg[0] <= 'Z');
	if (letter && arg[1] == ':' && (arg[2] == '\\' || arg[2] == '/')) {
		// As Wine shows its programs: Z: is the whole system, the other drives are links in the prefix.
		const char drive = (char)(arg[0] | 0x20);
		const char *prefix = get_env(environ_text, "WINEPREFIX");
		if (drive == 'z') {
			n = snprintf(path, sizeof(path), "/%s", arg + 3);
		} else if (prefix != NULL) {
			n = snprintf(path, sizeof(path), "%s/dosdevices/%c:/%s", prefix, drive, arg + 3);
		}
		if (n <= 0 || n >= (int)sizeof(path)) {
			return false;
		}
		for (char *c = path + n - (int)strlen(arg + 3); *c != '\0'; c++) {
			*c = *c == '\\' ? '/' : *c;
		}
		return is_file(path, wanted);
	}

	// ./game, or a script its interpreter was given.
	if (index <= 1 && strchr(arg, '/') != NULL) {
		n = snprintf(path, sizeof(path), "/proc/%" PRId64 "/cwd/%s", pid, arg);
		return n > 0 && n < (int)sizeof(path) && is_file(path, wanted);
	}

	return false;
}

//! Is the wanted file what process @p pid runs?
static bool
runs_file(int64_t pid, const char *cmdline, const char *environ_text, const struct stat *wanted)
{
	char exe[64];
	snprintf(exe, sizeof(exe), "/proc/%" PRId64 "/exe", pid);
	if (is_file(exe, wanted)) {
		return true;
	}

	// The program in an AppImage runs from where that is mounted.
	const char *appimage = get_env(environ_text, "APPIMAGE");
	if (appimage != NULL && is_file(appimage, wanted)) {
		return true;
	}

	int index = 0;
	for (const char *arg = cmdline; arg != NULL && *arg != '\0' && index < MAX_ARGS; arg += strlen(arg) + 1, index++) {
		if (is_arg_file(pid, index, arg, environ_text, wanted)) {
			return true;
		}
	}

	return false;
}

//! The entry with the file that process @p pid runs, or else the nearest process above it.
static const cJSON *
find_by_file(const cJSON *apps, int64_t pid)
{
	for (int level = 0; level < MAX_PARENTS && pid > 1; level++, pid = parent_of(pid)) {
		char *cmdline = read_proc(pid, "cmdline");
		char *environ_text = read_proc(pid, "environ");
		const cJSON *found = NULL;
		const cJSON *entry = NULL;
		cJSON_ArrayForEach(entry, apps)
		{
			const cJSON *path = cJSON_GetObjectItemCaseSensitive(entry, "path");
			struct stat wanted;
			if (!cJSON_IsString(path) || stat(path->valuestring, &wanted) != 0 || !S_ISREG(wanted.st_mode)) {
				continue;
			}
			if (runs_file(pid, cmdline, environ_text, &wanted)) {
				found = entry;
				break;
			}
		}
		free(cmdline);
		free(environ_text);
		if (found != NULL) {
			return found;
		}
	}

	return NULL;
}

#endif // XRT_OS_LINUX

bool
ipc_app_sizes_get(const char *name, int64_t pid, uint32_t *out_percent)
{
	cJSON *root = read_json(IPC_APP_SIZES_FILE);
	if (root == NULL) {
		return false;
	}

	const cJSON *apps = cJSON_GetObjectItemCaseSensitive(root, "apps");
	const cJSON *found = NULL;
	const cJSON *entry = NULL;
	cJSON_ArrayForEach(entry, apps)
	{
		const char *n = entry_name(entry);
		if (n != NULL && name[0] != '\0' && strcmp(n, name) == 0) {
			found = entry;
			break;
		}
	}
#ifdef XRT_OS_LINUX
	if (found == NULL) {
		found = find_by_file(apps, pid);
	}
#else
	(void)pid;
#endif

	const bool ret = found != NULL && entry_percent(found, name, out_percent);
	cJSON_Delete(root);

	return ret;
}

bool
ipc_app_sizes_apply(const char *name,
                    int64_t pid,
                    const struct xrt_device *head,
                    struct xrt_view_config *view_config,
                    uint32_t *out_percent)
{
	uint32_t percent = 0;
	if (head == NULL || head->hmd == NULL || !ipc_app_sizes_get(name, pid, &percent)) {
		return false;
	}

	// Exact, as the compositor's own (comp_compositor.c): the same percent is the same size.
	for (uint32_t i = 0; i < view_config->view_count && i < head->hmd->view_count; i++) {
		struct xrt_view_config_properties *view = &view_config->views[i];
		const uint32_t w = head->hmd->views[i].display.w_pixels * percent / 100;
		const uint32_t h = head->hmd->views[i].display.h_pixels * percent / 100;
		view->recommended.width_pixels = MIN(w, view->max.width_pixels);
		view->recommended.height_pixels = MIN(h, view->max.height_pixels);
	}
	*out_percent = percent;

	return true;
}

void
ipc_app_sizes_note_seen(const char *name, int64_t unix_time_s)
{
	if (!is_clean_name(name)) {
		return;
	}

	// Only we write it: anything that isn't our list is replaced.
	cJSON *old = read_json(IPC_APPS_SEEN_FILE);
	cJSON *root = cJSON_CreateObject();
	cJSON_AddNumberToObject(root, "version", 1);
	cJSON *apps = cJSON_AddArrayToObject(root, "apps");

	// The latest first.
	cJSON *now = cJSON_CreateObject();
	cJSON_AddStringToObject(now, "name", name);
	cJSON_AddNumberToObject(now, "last_seen", (double)unix_time_s);
	cJSON_AddItemToArray(apps, now);

	int count = 1;
	const cJSON *entry = NULL;
	cJSON_ArrayForEach(entry, cJSON_GetObjectItemCaseSensitive(old, "apps"))
	{
		const char *n = entry_name(entry);
		if (n == NULL || strcmp(n, name) == 0) {
			continue;
		}
		if (count++ >= IPC_APPS_SEEN_MAX) {
			break;
		}
		cJSON_AddItemToArray(apps, cJSON_Duplicate(entry, true));
	}
	char *text = cJSON_Print(root);
	cJSON_Delete(old);
	cJSON_Delete(root);
	if (text == NULL) {
		return;
	}

	// Written beside it, then put in its place: who reads it never gets half of it.
	char path[PATH_MAX], tmp[PATH_MAX];
	const int a = u_file_get_path_in_config_dir(IPC_APPS_SEEN_FILE, path, sizeof(path));
	const int b = u_file_get_path_in_config_dir(IPC_APPS_SEEN_FILE ".new", tmp, sizeof(tmp));
	FILE *file = NULL;
	if (a > 0 && a < (int)sizeof(path) && b > 0 && b < (int)sizeof(tmp)) {
		file = u_file_open_file_in_config_dir(IPC_APPS_SEEN_FILE ".new", "wb");
	}
	if (file != NULL) {
		bool ok = fprintf(file, "%s\n", text) > 0;
		ok = fclose(file) == 0 && ok;
		if (!ok || XRT_RENAME(tmp, path) != 0) {
			U_LOG_W("Can't write %s", path);
			(void)remove(tmp);
		}
	}
	cJSON_free(text);
}
