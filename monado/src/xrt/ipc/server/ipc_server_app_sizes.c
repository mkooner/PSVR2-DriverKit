// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A render size of its own for an app, and the apps seen so far.
 * @ingroup ipc_server
 */

#include "ipc_server_app_sizes.h"

#include "math/m_api.h"
#include "util/u_file.h"
#include "util/u_json.h"
#include "util/u_logging.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

bool
ipc_app_sizes_get(const char *name, uint32_t *out_percent)
{
	if (name[0] == '\0') {
		return false;
	}

	cJSON *root = read_json(IPC_APP_SIZES_FILE);
	if (root == NULL) {
		return false;
	}

	bool found = false;
	const cJSON *entry = NULL;
	cJSON_ArrayForEach(entry, cJSON_GetObjectItemCaseSensitive(root, "apps"))
	{
		const char *n = entry_name(entry);
		if (n == NULL || strcmp(n, name) != 0) {
			continue;
		}
		const cJSON *percent = cJSON_GetObjectItemCaseSensitive(entry, "percent");
		if (cJSON_IsNumber(percent) && percent->valuedouble >= XRT_RENDER_SCALE_PERCENT_MIN &&
		    percent->valuedouble <= XRT_RENDER_SCALE_PERCENT_MAX) {
			*out_percent = (uint32_t)percent->valuedouble;
			found = true;
		} else {
			U_LOG_W("%s: the size of '%s' isn't %d to %d percent, ignored", IPC_APP_SIZES_FILE, name,
			        XRT_RENDER_SCALE_PERCENT_MIN, XRT_RENDER_SCALE_PERCENT_MAX);
		}
		break;
	}
	cJSON_Delete(root);

	return found;
}

bool
ipc_app_sizes_apply(const char *name,
                    const struct xrt_device *head,
                    struct xrt_view_config *view_config,
                    uint32_t *out_percent)
{
	uint32_t percent = 0;
	if (head == NULL || head->hmd == NULL || !ipc_app_sizes_get(name, &percent)) {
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
		if (!ok || rename(tmp, path) != 0) {
			U_LOG_W("Can't write %s", path);
			(void)remove(tmp);
		}
	}
	cJSON_free(text);
}
