// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*
 * Plays NVIDIA's library for the tests. Knows the same ids, keeps its state in a file, so that the program and its
 * watcher see the same, and notes every call. Has nothing to do with the real one beyond our notes.
 *
 *   HV_STANDIN_FOLDER   where "state" (1 = hidden, 0 = visible) and "calls" are
 *   HV_STANDIN_PLAY     what it plays, see plays() below; "good" without it
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <share.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static bool initialized;

/* By this the test build knows it. */
__declspec(dllexport) const int headset_visibility_stand_in = 1;

static bool
plays(const char *what)
{
	char play[32] = "good";
	GetEnvironmentVariableA("HV_STANDIN_PLAY", play, sizeof(play));
	return strcmp(play, what) == 0;
}

static FILE *
open_file(const char *name, const char *mode)
{
	char path[MAX_PATH + 16];
	const DWORD length = GetEnvironmentVariableA("HV_STANDIN_FOLDER", path, MAX_PATH);
	snprintf(path + length, sizeof(path) - length, "\\%s", name);
	return _fsopen(path, mode, _SH_DENYNO);
}

static void
note(const char *format, uint32_t a, uint32_t b)
{
	FILE *file = open_file("calls", "a");
	if (file != NULL) {
		fprintf(file, "%lu ", GetCurrentProcessId());
		fprintf(file, format, a, b);
		fputc('\n', file);
		fclose(file);
	}
}

/* How often a call was noted, by all processes. */
static int
count_noted(const char *name)
{
	char line[128];
	int count = 0;
	FILE *file = open_file("calls", "r");
	while (file != NULL && fgets(line, sizeof(line), file) != NULL) {
		const char *word = strchr(line, ' ');
		count += word != NULL && strncmp(word + 1, name, strlen(name)) == 0;
	}
	if (file != NULL) {
		fclose(file);
	}
	return count;
}

static bool
is_hidden(void)
{
	FILE *file = open_file("state", "r");
	const int state = file == NULL ? '1' : fgetc(file);
	if (file != NULL) {
		fclose(file);
	}
	return state != '0';
}

static void
set_hidden(bool hidden)
{
	FILE *file = open_file("state", "w");
	if (file != NULL) {
		fputc(hidden ? '1' : '0', file);
		fclose(file);
	}
}

static void
crash(void)
{
	*(volatile int *)NULL = 1;
}

static int32_t __cdecl
initialize(void)
{
	note("initialize", 0, 0);
	if (plays("init-error") || (plays("watcher-init-error") && count_noted("initialize") == 2)) {
		return -6;
	}
	initialized = true;
	return 0;
}

static int32_t __cdecl
error_message(int32_t status, char text[64])
{
	note("error text", 0, 0);
	const char *name = status == 0      ? "NVAPI_OK"
	                   : status == -1   ? "NVAPI_ERROR"
	                   : status == -6   ? "NVAPI_NVIDIA_DEVICE_NOT_FOUND"
	                   : status == -174 ? "NVAPI_INSUFFICIENT_BUFFER"
	                   : status == -210 ? "NVAPI_NVIDIA_DISPLAY_NOT_FOUND"
	                   : status == -212 ? "NVAPI_INCORRECT_VENDOR"
	                                    : "another one";
	strcpy_s(text, 64, name);
	return 0;
}

static int32_t __cdecl
list(uint32_t maker, uint32_t *count, uint8_t (*records)[16], uint32_t kind)
{
	note("list kind=%u room=%u", kind, *count);
	if (!initialized) {
		return -4;
	}
	if (maker != 0xD94D || kind > 1 || records == NULL) {
		return -5;
	}
	for (uint32_t i = 0; i < *count * 16; i++) {
		if (records[0][i] != 0) {
			return -5; /* has to come zeroed */
		}
	}
	if (plays("vendor")) {
		return -212;
	}
	if (kind == 0 && plays("kind0-refused")) {
		return -212;
	}
	if (kind == 0 && plays("kind0-error")) {
		return -210;
	}
	if (plays("hang-list")) {
		Sleep(INFINITE);
	}
	if (plays("crash-list")) {
		crash();
	}
	uint32_t total = is_hidden() == (kind == 1) ? 1 : 0;
	if (kind == 1) {
		total = plays("many") || plays("always-too-small") ? 20 : plays("two") ? 2 : plays("none") ? 0 : total;
	}
	if (plays("always-too-small")) {
		*count += 1;
		return -174;
	}
	if (total > *count) {
		*count = total;
		return -174;
	}
	for (uint32_t i = 0; i < total; i++) {
		memset(records[i], 0xA0 + (int)i, 16);
	}
	if (plays("writes-too-far")) {
		memset(records[*count], 0xFF, 16);
	}
	*count = total;
	return 0;
}

static int32_t __cdecl
off(uint32_t maker, uint32_t zero)
{
	note("off maker=%X second=%u", maker, zero);
	if (!initialized || maker != 0xD94D || zero != 0) {
		return -5;
	}
	if (plays("off-refused")) {
		return -212;
	}
	if (plays("off-error")) {
		return -1;
	}
	if (!plays("no-effect")) {
		set_hidden(false); /* also before a hang or a crash: the worst case */
	}
	if (plays("hang-off")) {
		Sleep(INFINITE);
	}
	if (plays("crash-off")) {
		crash();
	}
	return 0;
}

static int32_t __cdecl
on(uint32_t maker, uint32_t zero)
{
	note("on maker=%X second=%u", maker, zero);
	if (!initialized || maker != 0xD94D || zero != 0) {
		return -5;
	}
	if (plays("hang-on-once") && count_noted("on ") == 1) {
		Sleep(INFINITE);
	}
	if (plays("hang-on")) {
		Sleep(INFINITE);
	}
	if (plays("crash-on-once") && count_noted("on ") == 1) {
		crash();
	}
	if (plays("on-error")) {
		return -1;
	}
	set_hidden(true);
	return 0;
}

__declspec(dllexport) void *__cdecl
nvapi_QueryInterface(uint32_t id)
{
	switch (id) {
	case 0x0150e828: return (void *)initialize;
	case 0x6c2d048c: return (void *)error_message;
	case 0x602F60D8: note("asked for list", 0, 0); return plays("no-function") ? NULL : (void *)list;
	case 0x7951E57C: note("asked for off", 0, 0); return (void *)off;
	case 0x1AC2B1E7: note("asked for on", 0, 0); return (void *)on;
	default: note("asked for unknown 0x%08X", id, 0); return NULL;
	}
}
