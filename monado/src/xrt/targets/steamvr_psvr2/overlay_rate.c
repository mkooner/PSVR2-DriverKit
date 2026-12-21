// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  How many new pictures a second each screen in SteamVR gets, counted in vrcompositor.
 *
 * SteamVR's compositor makes the mipmaps of a screen (an overlay: a flat game's screen, the dashboard) again each time
 * the screen gets a new picture, and only then; it logs that only as a total of all screens, at 5, 10, 20, 40, 80 s
 * after the start ("Overlay mips (Ns): N built (N changed …)"). Each of those passes is labelled for debugging tools,
 * "MIP Gen (<screen>)" (vkCmdBeginDebugUtilsLabelEXT; SteamVR 2.19 has debug utils on). Here those labels are counted by
 * screen, per second, and every second one line gives each screen's count: a flat game's screen then
 * shows its new pictures a second within seconds. (Image blits and copies don't show it: on 2026-12-20 SteamVR
 * rebuilt about 120 screen pictures a second while the only level-0 copy it made was another image's, every frame.)
 *
 * Only inside vrcompositor, and only while ~/.local/state/psvr2-driverkit/present-rate exists (a measurement); everywhere else the layer hands the calls through untouched.
 */

#include "overlay_rate.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define OFR_SECONDS 1 //!< seconds per line (one count per screen each second)
#define OFR_NAMES 24  //!< screens followed at once
#define OFR_NAME 96   //!< longest screen name kept
#define OFR_DEVICES 8 //!< devices

struct ofr_screen
{
	char name[OFR_NAME];
	uint32_t count[OFR_SECONDS];
};

struct ofr_dev
{
	void *key;
	PFN_vkQueuePresentKHR present;
	PFN_vkCmdBeginDebugUtilsLabelEXT begin;
	PFN_vkCmdInsertDebugUtilsLabelEXT insert;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_compositor = -1;
static struct ofr_dev g_dev[OFR_DEVICES];
static struct ofr_screen g_screens[OFR_NAMES];
static int64_t g_window_ns = 0; // start of the current 5 s
static ofr_log_fn g_log = NULL;
static int64_t g_test_now_ns = 0;
//! Game side (not vrcompositor, trigger file only): frames presented each second of the current window.
static int g_present_on = -1;
static uint32_t g_presents[OFR_SECONDS];
static int64_t g_present_window_ns = 0;
static char g_comm[64];
//! The next functions when the compositor got the label calls through vkGetInstanceProcAddr (not per device).
static PFN_vkCmdBeginDebugUtilsLabelEXT g_begin_any = NULL;
static PFN_vkCmdInsertDebugUtilsLabelEXT g_insert_any = NULL;
//! Every label seen in the current window, and the first few distinct ones (reported for the first windows only).
static uint32_t g_labels = 0;
static char g_seen[4][48];
static int g_reports = 0;

void
ofr_set_time_for_tests(int64_t now_ns)
{
	g_test_now_ns = now_ns;
}

static int64_t
now_ns(void)
{
	if (g_test_now_ns != 0) {
		return g_test_now_ns;
	}
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

//! Whether ~/.local/state/psvr2-driverkit/<name> exists.
static int
trigger(const char *name)
{
	const char *home = getenv("HOME");
	char path[512];
	if (home == NULL) {
		return 0;
	}
	snprintf(path, sizeof(path), "%s/.local/state/psvr2-driverkit/%s", home, name);
	return access(path, F_OK) == 0;
}

static int
in_compositor(void)
{
	if (g_compositor >= 0) {
		return g_compositor;
	}
	char comm[64] = {0};
	FILE *f = fopen("/proc/self/comm", "r");
	if (f != NULL) {
		if (fgets(comm, sizeof(comm), f) == NULL) {
			comm[0] = '\0';
		}
		fclose(f);
	}
	comm[strcspn(comm, "\n")] = '\0';
	g_compositor = strcmp(comm, "vrcompositor") == 0 && trigger("present-rate");
	return g_compositor;
}

static void *
key_of(const void *dispatchable)
{
	return *(void *const *)dispatchable;
}

static struct ofr_dev *
dev_for(void *key, int add)
{
	for (int i = 0; i < OFR_DEVICES; i++) {
		if (g_dev[i].key == key) {
			return &g_dev[i];
		}
	}
	if (!add) {
		return NULL;
	}
	for (int i = 0; i < OFR_DEVICES; i++) {
		if (g_dev[i].key == NULL) {
			g_dev[i].key = key;
			return &g_dev[i];
		}
	}
	return NULL;
}

static uint32_t
total(const struct ofr_screen *s)
{
	uint32_t t = 0;
	for (int k = 0; k < OFR_SECONDS; k++) {
		t += s->count[k];
	}
	return t;
}

//! The line for the 5 s that just ended (screens by their total, most first, at most 6), then a new window. Lock held.
static void
flush(char *out, size_t size)
{
	out[0] = '\0';
	int order[OFR_NAMES], n = 0;
	for (int i = 0; i < OFR_NAMES; i++) {
		if (g_screens[i].name[0] != '\0') {
			order[n++] = i;
		}
	}
	for (int i = 1; i < n; i++) {
		for (int j = i; j > 0 && total(&g_screens[order[j]]) > total(&g_screens[order[j - 1]]); j--) {
			const int t = order[j];
			order[j] = order[j - 1];
			order[j - 1] = t;
		}
	}
	size_t used = 0;
	if (g_reports < 3) {
		g_reports++;
		used = (size_t)snprintf(out, size, "debug labels in %d s: %u (%s|%s|%s|%s)%s", OFR_SECONDS, g_labels, g_seen[0],
		                        g_seen[1], g_seen[2], g_seen[3], n > 0 ? "; " : "");
	}
	g_labels = 0;
	memset(g_seen, 0, sizeof(g_seen));
	if (n > 0 && used < size) {
		used += (size_t)snprintf(out + used, size - used, "new pictures a second by screen (%d s):", OFR_SECONDS);
		for (int i = 0; i < n && i < 6 && used < size; i++) {
			const struct ofr_screen *z = &g_screens[order[i]];
			used += (size_t)snprintf(out + used, size - used, "%s %s", i == 0 ? "" : ";", z->name);
			for (int k = 0; k < OFR_SECONDS && used < size; k++) {
				used += (size_t)snprintf(out + used, size - used, " %u", z->count[k]);
			}
		}
	}
	memset(g_screens, 0, sizeof(g_screens));
}

/*!
 * A debug label: if it's a screen's mipmap pass ("MIP Gen (<screen>)" or "MIP Gen (<screen>) <more>"), one new picture
 * for that screen. Logs the 5 s that ended, if one did.
 */
static void
note_label(const char *label)
{
	if (label == NULL) {
		return;
	}
	static const char prefix[] = "MIP Gen (";
	const int screen = strncmp(label, prefix, sizeof(prefix) - 1) == 0;
	// "MIP Gen (<filter>) <screen>": the screen after the filter's name (Wronski in SteamVR 2.19), else the filter.
	const char *name = label + (screen ? sizeof(prefix) - 1 : 0);
	const char *end = strchr(name, ')');
	size_t len = end != NULL ? (size_t)(end - name) : strlen(name);
	if (screen && end != NULL && end[1] == ' ' && end[2] != '\0') {
		name = end + 2;
		len = strlen(name);
	}
	if (len >= OFR_NAME) {
		len = OFR_NAME - 1;
	}
	char line[1024] = "";
	ofr_log_fn log = NULL;
	pthread_mutex_lock(&g_lock);
	const int64_t t = now_ns();
	if (g_window_ns == 0) {
		g_window_ns = t;
	}
	const int64_t window = (int64_t)OFR_SECONDS * 1000000000;
	if (t - g_window_ns >= window) {
		flush(line, sizeof(line));
		log = g_log;
		g_window_ns += ((t - g_window_ns) / window) * window; // whole windows: a gap without labels skips them
	}
	// Any label: counted, the first few names kept (the first windows' report says what the compositor labels).
	g_labels++;
	for (int i = 0; i < 4; i++) {
		if (strncmp(g_seen[i], label, sizeof(g_seen[i]) - 1) == 0) {
			break;
		}
		if (g_seen[i][0] == '\0') {
			snprintf(g_seen[i], sizeof(g_seen[i]), "%s", label);
			break;
		}
	}
	const int sec = (int)((t - g_window_ns) / 1000000000);
	int slot = -1;
	for (int i = 0; screen && i < OFR_NAMES; i++) {
		if (g_screens[i].name[0] != '\0' && strlen(g_screens[i].name) == len &&
		    strncmp(g_screens[i].name, name, len) == 0) {
			slot = i;
			break;
		}
		if (slot < 0 && g_screens[i].name[0] == '\0') {
			slot = i;
		}
	}
	if (slot >= 0 && sec >= 0 && sec < OFR_SECONDS) {
		if (g_screens[slot].name[0] == '\0') {
			memcpy(g_screens[slot].name, name, len);
			g_screens[slot].name[len] = '\0';
		}
		g_screens[slot].count[sec]++;
	}
	pthread_mutex_unlock(&g_lock);
	if (log != NULL && line[0] != '\0') {
		log(line);
	}
}

static VKAPI_ATTR void VKAPI_CALL
ofr_CmdBeginDebugUtilsLabelEXT(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT *info)
{
	pthread_mutex_lock(&g_lock);
	const struct ofr_dev *d = dev_for(key_of(cmd), 0);
	PFN_vkCmdBeginDebugUtilsLabelEXT next = d != NULL && d->begin != NULL ? d->begin : g_begin_any;
	pthread_mutex_unlock(&g_lock);
	note_label(info != NULL ? info->pLabelName : NULL);
	if (next != NULL) {
		next(cmd, info);
	}
}

static VKAPI_ATTR void VKAPI_CALL
ofr_CmdInsertDebugUtilsLabelEXT(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT *info)
{
	pthread_mutex_lock(&g_lock);
	const struct ofr_dev *d = dev_for(key_of(cmd), 0);
	PFN_vkCmdInsertDebugUtilsLabelEXT next = d != NULL && d->insert != NULL ? d->insert : g_insert_any;
	pthread_mutex_unlock(&g_lock);
	note_label(info != NULL ? info->pLabelName : NULL);
	if (next != NULL) {
		next(cmd, info);
	}
}

/*!
 * Whether this (non-compositor) process counts its presented frames: only while the trigger file exists,
 * ~/.local/state/psvr2-driverkit/present-rate (a measurement; every other run hands vkQueuePresentKHR through).
 */
static int
present_counting(void)
{
	if (g_present_on >= 0) {
		return g_present_on;
	}
	g_present_on = 0;
	const char *home = getenv("HOME");
	if (home == NULL || home[0] != '/') {
		return 0;
	}
	char path[512];
	snprintf(path, sizeof(path), "%s/.local/state/psvr2-driverkit/present-rate", home);
	FILE *f = fopen(path, "r");
	if (f != NULL) {
		fclose(f);
		g_present_on = 1;
		f = fopen("/proc/self/comm", "r");
		if (f != NULL) {
			if (fgets(g_comm, sizeof(g_comm), f) == NULL) {
				g_comm[0] = '\0';
			}
			fclose(f);
		}
		g_comm[strcspn(g_comm, "\n")] = '\0';
	}
	return g_present_on;
}

static VKAPI_ATTR VkResult VKAPI_CALL
ofr_QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR *info)
{
	char line[256] = "";
	ofr_log_fn log = NULL;
	pthread_mutex_lock(&g_lock);
	const struct ofr_dev *d = dev_for(key_of(queue), 0);
	PFN_vkQueuePresentKHR next = d != NULL ? d->present : NULL;
	for (int i = 0; next == NULL && i < OFR_DEVICES; i++) { // a queue whose device isn't matched: any device's present
		next = g_dev[i].present;
	}
	const int64_t t = now_ns();
	const int64_t window = (int64_t)OFR_SECONDS * 1000000000;
	if (g_present_window_ns == 0) {
		g_present_window_ns = t;
	}
	if (t - g_present_window_ns >= window) {
		size_t used = (size_t)snprintf(line, sizeof(line), "frames presented a second by %s (pid %d, %d s):", g_comm,
		                               (int)getpid(), OFR_SECONDS);
		for (int k = 0; k < OFR_SECONDS && used < sizeof(line); k++) {
			used += (size_t)snprintf(line + used, sizeof(line) - used, " %u", g_presents[k]);
		}
		memset(g_presents, 0, sizeof(g_presents));
		log = g_log;
		g_present_window_ns += ((t - g_present_window_ns) / window) * window;
	}
	const int sec = (int)((t - g_present_window_ns) / 1000000000);
	if (sec >= 0 && sec < OFR_SECONDS) {
		g_presents[sec]++;
	}
	pthread_mutex_unlock(&g_lock);
	if (log != NULL && line[0] != '\0') {
		log(line);
	}
	return next != NULL ? next(queue, info) : VK_ERROR_DEVICE_LOST;
}

PFN_vkVoidFunction
ofr_device_proc(VkDevice device, const char *name, PFN_vkVoidFunction inner, ofr_log_fn log)
{
	if (inner == NULL || device == VK_NULL_HANDLE || name == NULL) {
		return inner;
	}
	if (!in_compositor()) {
		if (strcmp(name, "vkQueuePresentKHR") != 0 || !present_counting()) {
			return inner;
		}
		pthread_mutex_lock(&g_lock);
		if (log != NULL) {
			g_log = log;
		}
		struct ofr_dev *d = dev_for(key_of(device), 1);
		if (d != NULL) {
			d->present = (PFN_vkQueuePresentKHR)inner;
		}
		pthread_mutex_unlock(&g_lock);
		return d != NULL ? (PFN_vkVoidFunction)ofr_QueuePresentKHR : inner;
	}
	PFN_vkVoidFunction ours = NULL;
	pthread_mutex_lock(&g_lock);
	if (log != NULL) {
		g_log = log;
	}
	struct ofr_dev *d = dev_for(key_of(device), 1);
	if (d != NULL) {
		if (strcmp(name, "vkCmdBeginDebugUtilsLabelEXT") == 0) {
			d->begin = (PFN_vkCmdBeginDebugUtilsLabelEXT)inner;
			ours = (PFN_vkVoidFunction)ofr_CmdBeginDebugUtilsLabelEXT;
		} else if (strcmp(name, "vkCmdInsertDebugUtilsLabelEXT") == 0) {
			d->insert = (PFN_vkCmdInsertDebugUtilsLabelEXT)inner;
			ours = (PFN_vkVoidFunction)ofr_CmdInsertDebugUtilsLabelEXT;
		}
	}
	pthread_mutex_unlock(&g_lock);
	return ours != NULL ? ours : inner;
}

PFN_vkVoidFunction
ofr_instance_proc(const char *name, PFN_vkVoidFunction inner, ofr_log_fn log)
{
	if (inner == NULL || name == NULL || !in_compositor()) {
		return inner;
	}
	PFN_vkVoidFunction ours = NULL;
	pthread_mutex_lock(&g_lock);
	if (log != NULL) {
		g_log = log;
	}
	if (strcmp(name, "vkCmdBeginDebugUtilsLabelEXT") == 0) {
		g_begin_any = (PFN_vkCmdBeginDebugUtilsLabelEXT)inner;
		ours = (PFN_vkVoidFunction)ofr_CmdBeginDebugUtilsLabelEXT;
	} else if (strcmp(name, "vkCmdInsertDebugUtilsLabelEXT") == 0) {
		g_insert_any = (PFN_vkCmdInsertDebugUtilsLabelEXT)inner;
		ours = (PFN_vkVoidFunction)ofr_CmdInsertDebugUtilsLabelEXT;
	}
	pthread_mutex_unlock(&g_lock);
	return ours != NULL ? ours : inner;
}

void
ofr_reset_for_tests(void)
{
	pthread_mutex_lock(&g_lock);
	g_begin_any = NULL;
	g_present_on = -1;
	memset(g_presents, 0, sizeof(g_presents));
	g_present_window_ns = 0;
	g_comm[0] = '\0';
	g_insert_any = NULL;
	g_labels = 0;
	memset(g_seen, 0, sizeof(g_seen));
	g_reports = 3; // tests: only the screens line
	g_compositor = -1;
	memset(g_dev, 0, sizeof(g_dev));
	memset(g_screens, 0, sizeof(g_screens));
	g_window_ns = 0;
	g_log = NULL;
	g_test_now_ns = 0;
	pthread_mutex_unlock(&g_lock);
}
