// Our own clean-room implementation: it calls functions of NVIDIA's driver that NVIDIA doesn't document, with values found by testing.
// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Lets Windows see the PS VR2's display on an NVIDIA card while monado-service runs, and hides it again afterwards.
 *
 * NVIDIA's driver keeps the headset's display from Windows. "Off" shows it to Windows, so that monado-service can take it,
 * "on" hides it again. The DriverKit app runs this (launcher-gui/src/win/headset.rs):
 *
 *   headset-visibility.exe hold --log <file>   shows the headset for as long as stdin stays open
 *   headset-visibility.exe hide                hides it again, by hand
 *
 * What "hold" says on stdout, one line each. Everything else is in the log.
 *
 *   shown                     Windows can have the display now
 *   refused <number> <name>   the driver doesn't let this program do it. Nothing was switched, nothing more is tried
 *   error <number> <name>     the driver answered with an error
 *   no-headset                the driver knows no PS VR2: it is off, or not on the NVIDIA card
 *   not-hidden                the driver says that it doesn't hide the headset
 *   several                   more than one Sony display is hidden
 *   running <program>         that one has to be closed first
 *   busy                      another one of these still runs, or is still switching back
 *   failed <words>            anything else, before something was switched
 *   closing <why>             asked, service, steamvr, watcher, broken: monado-service has to end now, then comes "on"
 *   trying                    hidden as before; now the driver is asked for the display. One of the next three follows
 *   hidden                    as before, and the driver gave the display when it was asked as SteamVR asks for it
 *   unchecked <why>           hidden, but that couldn't be tried
 *   taken <why>               hidden, but the driver doesn't give the display: SteamVR would get no picture
 *   visible                   hiding it again didn't work
 *
 * A second process, the watcher, calls "on" if this one ends in any other way.
 *
 * The functions that NVIDIA doesn't document are a clean-room implementation of our own: the values they use weren't known and
 * were found by testing. Our own notes hold the results (their numbers, arguments and answers); the others are in NVIDIA's
 * public nvapi.h, nvapi_lite_common.h and nvapi_interface.h. What the notes don't say is marked "OPEN" here, with the choice
 * made. Tested with a PS VR2 on an NVIDIA card, driver 621.01, on 2026-12-25: showing the headset and hiding it again both
 * worked. No code of NVIDIA's or Valve's is in here.
 */

#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <tlhelp32.h>

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifndef _WIN64
#error "64 bit only: there is just one calling convention there, and nvapi64.dll is the 64-bit library"
#endif

/* The build for the tests loads only headset-stand-in.dll beside itself, and only if that says it is one. NVIDIA's library
 * isn't even named in it, and it doesn't ask Windows about the graphics card. Its seconds are short. */
#ifdef HEADSET_VISIBILITY_TEST
#define SECOND 200ull
#define ONLY_ONE L"Local\\headset-visibility-test"
#define BOX_TITLE L"PSVR2-DriverKit TEST"
#else
#define SECOND 1000ull
#define ONLY_ONE L"Local\\headset-visibility"
#define BOX_TITLE L"PSVR2-DriverKit: the headset"
#endif

#define MAKER 0xD94Du /* EDID bytes 8 and 9, low byte first. For all of Sony's displays, not only the PS VR2 */
#define OLDEST_DRIVER 36175u

#define ANSWER_LIMIT (15 * SECOND)  /* for one call, then the program says that there is no answer */
#define WATCHER_LIMIT (20 * SECOND) /* for one call, then the watcher takes over */
#define SERVICE_LIMIT (30 * SECOND) /* for monado-service to end before "on" */
#define LOOK_EVERY (SECOND / 4)     /* at the running programs, while the headset is visible */
#define TRIES 5                     /* SECOND apart: for the driver to have the display ready after "on" */
#define BUSY_LIMIT (5 * SECOND)     /* for a watcher of the last time to end */
#define POLL_MS 50                  /* the watcher's looks */
#define BEAT_LIMIT (30 * SECOND / POLL_MS) /* looks without a sign of life, then the watcher takes over */

enum exit_code
{
	EXIT_GOOD = 0,
	EXIT_STOPPED = 1,          /* stopped, nothing was left switched */
	EXIT_LOOK = 2,             /* the headset may still be visible to Windows: undo */
	EXIT_WRONG_COMMAND = 3,    /* nothing was done */
	EXIT_WATCHER_ACTS = 4,     /* the log says whether the watcher could switch back */
};


/*
 * What is asked of NVIDIA's library.
 */

/* Public: nvapi_interface.h */
#define ID_INITIALIZE 0x0150e828u
#define ID_GET_ERROR_MESSAGE 0x6c2d048cu
/* Not public: our notes */
#define ID_LIST 0x602F60D8u
#define ID_ON 0x1AC2B1E7u  /* hides the headset from Windows */
#define ID_OFF 0x7951E57Cu /* shows it */

#define ID_MODES 0x79C3FE22u
#define ID_TAKE 0xC4E4EFDAu /* the display for this program alone */
#define ID_GIVE 0x2523CAB6u /* and back */

#define KIND_ON 1u  /* the displays that are hidden */
#define KIND_OFF 0u /* the displays that aren't */

/* NvAPI_Status, nvapi_lite_common.h */
#define NV_OK 0
#define NV_INCOMPATIBLE_STRUCT_VERSION (-9)
#define NV_INVALID_USER_PRIVILEGE (-137)
#define NV_INSUFFICIENT_BUFFER (-174)
#define NV_ACCESS_DENIED (-175)
#define NV_LICENSE_CALLER_AUTHENTICATION_FAILED (-201)
#define NV_HDCP_DISABLED (-208)
#define NV_PRIV_SEC_VIOLATION (-211)
#define NV_INCORRECT_VENDOR (-212)
#define NV_NOT_PERMITTED (-240)

/* OPEN: The notes don't name the calling convention. __cdecl as in our other code; in 64 bit there is only one anyway. */
typedef void *(__cdecl *query_fn)(uint32_t id);
typedef int32_t(__cdecl *initialize_fn)(void);
typedef int32_t(__cdecl *error_message_fn)(int32_t status, char text[64]);
typedef int32_t(__cdecl *list_fn)(uint32_t maker, uint32_t *count, void *records, uint32_t kind);
typedef int32_t(__cdecl *switch_fn)(uint32_t maker, uint32_t zero);
typedef int32_t(__cdecl *modes_fn)(void *record, uint32_t *count, void *modes, uint32_t zero);
typedef int32_t(__cdecl *take_fn)(uint32_t maker, IDXGIDevice *device, void *record);
typedef int32_t(__cdecl *give_fn)(uint32_t maker, void *record);

/* OPEN: what the 16 bytes mean. They are handed over zeroed, as the notes say, and only printed. */
struct record
{
	uint8_t bytes[16];
};
_Static_assert(sizeof(struct record) == 16, "16 bytes for each display");

/* What a mode begins with. The version has the size in it: 48 bytes, older drivers have 32. */
#define MODE_VERSION 0x20030u
#define OLD_MODE_VERSION 0x10020u
struct mode
{
	uint32_t version, width, height;
};

/* OPEN: The notes don't say what the count holds at the first call. Here: how many records there is room for. */
#define FIRST_ROOM 16u
#define MOST_RECORDS 1024u
#define SPARE 16u /* more records than the driver is told, to notice if it writes further than expected */

struct listing
{
	int32_t status; /* only for kind 0 it may be an error */
	uint32_t count;
	struct record *records;
};

static struct
{
	query_fn query;
	error_message_fn error_message;
	list_fn list;
	switch_fn on;
	switch_fn off;
} nv;


/*
 * What the program and its watcher both know.
 */

enum phase
{
	PHASE_BEFORE, /* nothing was switched */
	PHASE_OFF,    /* "off" was called and hasn't answered */
	PHASE_WAIT,   /* "off" has answered */
	PHASE_CLOSE,  /* the wait is over, monado-service may have to be closed first */
	PHASE_ON,     /* "on" was called and hasn't answered */
	PHASE_AFTER,  /* "on" has answered */
};

struct shared
{
	volatile LONG64 since; /* when the phase began, GetTickCount64: the same clock in both processes */
	volatile LONG phase;
	volatile LONG beats;   /* while the headset is visible: counts on as long as the program works */
	volatile LONG watcher; /* its process number */
	wchar_t log[MAX_PATH];
};

static struct shared *shared;
static bool is_watcher;
static bool trying;         /* the display, as SteamVR takes it. Nothing is switched any more */
static bool switches_alone; /* typed in a window: "on" without a watcher, and the words go there */
static HANDLE stop_event;
static HANDLE finished_event;

static void
enter(enum phase phase)
{
	/* The time first: the watcher must never see a new phase with an old time. */
	InterlockedExchange64(&shared->since, (LONG64)GetTickCount64());
	InterlockedExchange(&shared->phase, phase);
}

static bool
is_switched(void)
{
	return shared != NULL && shared->phase != PHASE_BEFORE && shared->phase != PHASE_AFTER;
}

/* For an end in the middle of a call. */
static UINT
bad_end(void)
{
	if (is_watcher || switches_alone) {
		return EXIT_LOOK;
	}
	return is_switched() ? EXIT_WATCHER_ACTS : EXIT_STOPPED;
}


/*
 * Words, in the window and in the log.
 */

static HANDLE log_file = INVALID_HANDLE_VALUE;

static void
open_log(const wchar_t *path)
{
	/* FILE_APPEND_DATA alone: each line goes to the end as a whole, also when the watcher writes too. */
	log_file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
	                       FILE_ATTRIBUTE_NORMAL, NULL);
}

static void
print(const char *line, int length)
{
	DWORD written;
	const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
	if (out != NULL && out != INVALID_HANDLE_VALUE) {
		WriteFile(out, line, (DWORD)length, &written, NULL);
	}
}

/* For the log. */
static void
say(const char *format, ...)
{
	char text[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);

	char line[1200];
	DWORD written;
	SYSTEMTIME t;
	GetLocalTime(&t);
	int length = snprintf(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u.%03u %s %lu  %s\r\n", t.wYear, t.wMonth,
	                      t.wDay, t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, is_watcher ? "watcher" : "program",
	                      GetCurrentProcessId(), text);
	if (log_file != INVALID_HANDLE_VALUE) {
		WriteFile(log_file, line, (DWORD)length, &written, NULL);
	}
	if (switches_alone) {
		length = snprintf(line, sizeof(line), "%s\r\n", text);
		print(line, length);
	}
}

/* For the app: one of the lines at the top of this file. */
static void
tell(const char *format, ...)
{
	if (is_watcher || switches_alone) {
		return;
	}
	char line[256];
	va_list args;
	va_start(args, format);
	vsnprintf(line, sizeof(line) - 1, format, args);
	va_end(args);
	say("Told the app: %s", line);
	strcat_s(line, sizeof(line), "\n");
	print(line, (int)strlen(line));
}

/* UTF-8, for the log. */
static const char *
narrow(const wchar_t *text)
{
	static char out[4 * MAX_PATH];
	return WideCharToMultiByte(CP_UTF8, 0, text, -1, out, sizeof(out), NULL, NULL) > 0 ? out : "?";
}

static void
say_undo(void)
{
	wchar_t exe[MAX_PATH] = L"headset-visibility.exe";
	GetModuleFileNameW(NULL, exe, MAX_PATH - 1);

	say("THE HEADSET MAY STILL BE VISIBLE TO WINDOWS. Undo, one after the other until it is gone from Windows' screens:");
	say("  1. Close monado-service, then in a PowerShell window:  & \"%s\" hide", narrow(exe));
	say("  2. Start SteamVR and close it again.   3. Pull the headset's cable.   4. Restart the PC.");
	tell("visible");
	if (!is_watcher) {
		return;
	}
	/* The program is gone or stuck, and perhaps the app with it: nobody else can say it. Stays until the user closes it. */
	wchar_t text[1024];
	swprintf_s(text, ARRAYSIZE(text),
	           L"The PS VR2 may still be visible to Windows, as another screen: hiding it again didn't work.\n\nDo this, one "
	           L"after the other, until it is gone:\n\n1. Stop Monado OpenXR, then in a PowerShell window:\n"
	           L"& \"%ls\" hide\n\n2. Start SteamVR and close it again.\n\n3. Pull the headset's cable.\n\n4. Restart the PC.",
	           exe);
	MessageBoxW(NULL, text, BOX_TITLE, MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
}


/*
 * Calls that don't come back.
 */

static volatile LONG64 call_since; /* 0: no call is running */
static const char *volatile call_name = "nothing";

static void
begin_call(const char *name)
{
	call_name = name;
	InterlockedExchange64(&call_since, (LONG64)GetTickCount64());
}

static void
end_call(void)
{
	InterlockedExchange64(&call_since, 0);
	call_name = "nothing";
}

static DWORD WINAPI
guard_calls(void *unused)
{
	(void)unused;
	LONG64 told = 0;
	for (;;) {
		Sleep(50);
		const LONG64 since = call_since;
		if (since == 0 || since == told || GetTickCount64() - (ULONGLONG)since < ANSWER_LIMIT) {
			continue;
		}
		told = since;
		if (!is_watcher && is_switched()) {
			say("NVIDIA's driver doesn't answer (%s). The watcher will end this program and switch back.",
			    call_name);
			continue;
		}
		say("STOP. NVIDIA's driver doesn't answer (%s).", call_name);
		if (trying) {
			tell("taken NVIDIA's driver doesn't answer");
		} else if (bad_end() == EXIT_LOOK) {
			say_undo();
		} else {
			tell("failed NVIDIA's driver doesn't answer");
		}
		TerminateProcess(GetCurrentProcess(), bad_end());
	}
}

static LONG WINAPI
on_crash(EXCEPTION_POINTERS *info)
{
	say("CRASH 0x%08lx (running call: %s).%s", info->ExceptionRecord->ExceptionCode, call_name,
	    !is_watcher && is_switched() ? " The watcher switches back." : "");
	if (trying) {
		tell("taken the check crashed");
	} else if (bad_end() == EXIT_LOOK) {
		say_undo();
	}
	TerminateProcess(GetCurrentProcess(), bad_end());
	return EXCEPTION_EXECUTE_HANDLER;
}


/*
 * What has to be right before NVIDIA's driver is asked anything.
 */

enum program
{
	PROGRAM_STEAMVR = 1, /* must not run at the start; starts it later, then "on" at once */
	PROGRAM_SERVICE = 2, /* must not run at the start; starts later, and has to end before "on" */
	PROGRAM_APP = 4,     /* must not run at the start */
};

static const struct
{
	const wchar_t *exe;
	enum program program;
} programs[] = {
#ifdef HEADSET_VISIBILITY_TEST
    {L"hv-steamvr.exe", PROGRAM_STEAMVR},
    {L"hv-app.exe", PROGRAM_APP},
#else
    {L"vrserver.exe", PROGRAM_STEAMVR},       {L"vrmonitor.exe", PROGRAM_STEAMVR},
    {L"vrcompositor.exe", PROGRAM_STEAMVR},   {L"monado-service.exe", PROGRAM_SERVICE},
    {L"PlayStationVR2App.exe", PROGRAM_APP},
#endif
};

#ifdef HEADSET_VISIBILITY_TEST
static bool
is_test_service(const wchar_t *exe)
{
	wchar_t name[64];
	const DWORD length = GetEnvironmentVariableW(L"HV_TEST_SERVICE", name, ARRAYSIZE(name));
	return length > 0 && length < ARRAYSIZE(name) && _wcsicmp(exe, name) == 0;
}
#endif

/* Which of them run, as bits of enum program. Only looks, never ends one. False: Windows doesn't say. */
static bool
find_programs(uint32_t *running, bool say_stops)
{
	*running = 0;
	const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snapshot == INVALID_HANDLE_VALUE) {
		return false;
	}
	PROCESSENTRY32W entry = {.dwSize = sizeof(entry)};
	BOOL more = Process32FirstW(snapshot, &entry);
	const bool good = more;
	for (; more; more = Process32NextW(snapshot, &entry)) {
		for (size_t i = 0; i < ARRAYSIZE(programs); i++) {
			if (_wcsicmp(entry.szExeFile, programs[i].exe) == 0) {
				*running |= programs[i].program;
				if (say_stops) {
					say("STOP. %s is running. Close it first.", narrow(entry.szExeFile));
					tell("running %s", narrow(entry.szExeFile));
				}
			}
		}
#ifdef HEADSET_VISIBILITY_TEST
		*running |= is_test_service(entry.szExeFile) ? PROGRAM_SERVICE : 0;
#endif
	}
	CloseHandle(snapshot);
	return good;
}

static bool
check_programs(void)
{
	uint32_t running;
	if (!find_programs(&running, true)) {
		say("STOP. Windows doesn't say which programs run (error %lu).", GetLastError());
		tell("failed Windows doesn't say which programs run");
		return false;
	}
	return running == 0;
}

enum service
{
	SERVICE_GONE,
	SERVICE_STAYS,
	SERVICE_STEAMVR, /* started meanwhile: no more waiting */
};

/* Before "on": gives monado-service time to end. The app ends it, or its own stdin does when the app is gone. */
static enum service
wait_for_service(ULONGLONG end)
{
	for (bool told = false;; told = true) {
		uint32_t running;
		if (!find_programs(&running, false) || (running & PROGRAM_SERVICE) == 0) {
			return SERVICE_GONE;
		}
		if ((running & PROGRAM_STEAMVR) != 0) {
			return SERVICE_STEAMVR;
		}
		if (GetTickCount64() >= end) {
			return SERVICE_STAYS;
		}
		if (!told) {
			say("Waiting up to 30 s for monado-service to end, then \"on\" comes anyway.");
		}
		Sleep((DWORD)LOOK_EVERY);
	}
}

/* After "on". */
static void
say_service(enum service service)
{
	if (service == SERVICE_STAYS) {
		say("monado-service was still running after 30 s. \"On\" was called all the same.");
	} else if (service == SERVICE_STEAMVR) {
		say("SteamVR was started, so \"on\" didn't wait for monado-service any longer.");
	}
}


/* The driver version as NVIDIA writes it, without the point: 36175 is 361.75. 0: no NVIDIA card. From Windows, so that
 * NVIDIA's library is asked for nothing more than needed. */
static uint32_t
find_driver(void)
{
#ifdef HEADSET_VISIBILITY_TEST
	wchar_t number[16] = L"";
	const DWORD length = GetEnvironmentVariableW(L"HV_TEST_DRIVER", number, 16);
	return length > 0 && length < 16 ? wcstoul(number, NULL, 10) : 62101;
#else
	IDXGIFactory1 *factory;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory))) {
		return 0;
	}
	uint32_t driver = 0;
	IDXGIAdapter1 *adapter;
	for (UINT i = 0; driver == 0 && IDXGIFactory1_EnumAdapters1(factory, i, &adapter) == S_OK; i++) {
		DXGI_ADAPTER_DESC1 desc;
		LARGE_INTEGER version; /* 32.0.16.2101 is 621.01 */
		if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc)) && desc.VendorId == 0x10DE &&
		    SUCCEEDED(IDXGIAdapter1_CheckInterfaceSupport(adapter, &IID_IDXGIDevice, &version))) {
			driver = HIWORD(version.LowPart) % 10u * 10000u + LOWORD(version.LowPart);
		}
		IDXGIAdapter1_Release(adapter);
	}
	IDXGIFactory1_Release(factory);
	return driver;
#endif
}

static bool
check_driver(void)
{
	const uint32_t driver = find_driver();
	if (driver == 0) {
		say("STOP. Windows shows no NVIDIA card with a driver version. This is for NVIDIA cards only.");
		tell("failed Windows shows no NVIDIA card");
		return false;
	}
	say("NVIDIA's driver: %u.%02u", driver / 100, driver % 100);
	if (driver < OLDEST_DRIVER) {
		say("STOP. The driver is older than 361.75.");
		tell("failed NVIDIA's driver is older than 361.75");
		return false;
	}
	return true;
}


/*
 * NVIDIA's library.
 */

/* The driver says that this program may not do it: the name in nvapi_lite_common.h. Otherwise NULL. */
static const char *
refusal_name(int32_t status)
{
	switch (status) {
	case NV_INCORRECT_VENDOR: return "NVAPI_INCORRECT_VENDOR";
	case NV_INVALID_USER_PRIVILEGE: return "NVAPI_INVALID_USER_PRIVILEGE";
	case NV_ACCESS_DENIED: return "NVAPI_ACCESS_DENIED";
	case NV_LICENSE_CALLER_AUTHENTICATION_FAILED: return "NVAPI_LICENSE_CALLER_AUTHENTICATION_FAILED";
	case NV_PRIV_SEC_VIOLATION: return "NVAPI_PRIV_SEC_VIOLATION";
	case NV_NOT_PERMITTED: return "NVAPI_NOT_PERMITTED";
	default: return NULL;
	}
}

static bool
is_refusal(int32_t status)
{
	return refusal_name(status) != NULL;
}

static const char *
describe(int32_t status)
{
	static char text[128];
	char message[64] = "";
	const char *refusal = refusal_name(status);
	if (refusal != NULL) {
		/* After a refusal nothing more is called, not even for its text. */
		snprintf(text, sizeof(text), "%d %s", status, refusal);
		return text;
	}
	/* The public function writes at most 64 bytes, with the end mark. */
	if (nv.error_message == NULL || nv.error_message(status, message) != NV_OK) {
		strcpy_s(message, sizeof(message), "no text");
	}
	message[sizeof(message) - 1] = '\0';
	snprintf(text, sizeof(text), "%d %s", status, message);
	return text;
}

static void
say_stop(const char *what, int32_t status)
{
	const char *words = describe(status);
	say("STOP. %s: %s", what, words);
	tell("%s %s", is_refusal(status) ? "refused" : "error", words);
	if (is_refusal(status)) {
		say("That is a refusal: the driver doesn't let this program do it. Nothing else is tried.");
	}
}

static void *
find_function(uint32_t id, const char *name)
{
	void *function = nv.query(id);
	if (function == NULL) {
		say("STOP. NVIDIA's driver doesn't have the function \"%s\" (0x%08X).", name, id);
		tell("failed NVIDIA's driver doesn't have the function for it");
	}
	return function;
}

static bool
load_library(void)
{
	wchar_t path[MAX_PATH + 32];
#ifdef HEADSET_VISIBILITY_TEST
	/* The whole path of this program's own folder: Windows searches nowhere else for it. */
	const DWORD length = GetModuleFileNameW(NULL, path, MAX_PATH);
	wchar_t *name = length > 0 && length < MAX_PATH ? wcsrchr(path, L'\\') : NULL;
	if (name == NULL) {
		tell("failed Windows doesn't name this program's folder");
		return false;
	}
	wcscpy_s(name + 1, 31, L"headset-stand-in.dll");
	const DWORD flags = LOAD_LIBRARY_SEARCH_SYSTEM32; /* for what it needs itself */
#else
	const UINT length = GetSystemDirectoryW(path, MAX_PATH);
	if (length == 0 || length >= MAX_PATH) {
		tell("failed Windows doesn't name its system folder");
		return false;
	}
	wcscat_s(path, ARRAYSIZE(path), L"\\nvapi64.dll");
	const DWORD flags = LOAD_LIBRARY_SEARCH_SYSTEM32;
#endif
	begin_call("loading the library");
	const HMODULE library = LoadLibraryExW(path, NULL, flags);
	const DWORD error = GetLastError();
	end_call();
	if (library == NULL) {
		say("STOP. %s can't be loaded (error %lu).", narrow(path), error);
		tell("failed NVIDIA's library can't be loaded");
		return false;
	}
#ifdef HEADSET_VISIBILITY_TEST
	if (GetProcAddress(library, "headset_visibility_stand_in") == NULL) {
		say("STOP. %s isn't the stand-in. Nothing in it is called.", narrow(path));
		tell("failed that isn't the stand-in");
		return false;
	}
#endif
	nv.query = (query_fn)(void *)GetProcAddress(library, "nvapi_QueryInterface");
	if (nv.query == NULL) {
		say("STOP. %s has no nvapi_QueryInterface.", narrow(path));
		tell("failed NVIDIA's library isn't as expected");
		return false;
	}
	const initialize_fn initialize = (initialize_fn)find_function(ID_INITIALIZE, "NvAPI_Initialize");
	nv.error_message = (error_message_fn)find_function(ID_GET_ERROR_MESSAGE, "NvAPI_GetErrorMessage");
	if (initialize == NULL || nv.error_message == NULL) {
		return false;
	}
	begin_call("NvAPI_Initialize");
	const int32_t status = initialize();
	end_call();
	if (status != NV_OK) {
		say_stop("NvAPI_Initialize", status);
		return false;
	}
	return true;
}

static bool
prepare(void)
{
	return check_programs() && check_driver() && load_library();
}

/* One kind. Prints status, count and records. False: stop. */
static bool
list_kind(uint32_t kind, struct listing *out)
{
	const char *words = kind == KIND_ON ? "kind 1 (hidden from Windows)" : "kind 0 (not hidden)";
	uint32_t room = FIRST_ROOM;
	for (int attempt = 1;; attempt++) {
		struct record *records = calloc(room + SPARE, sizeof(*records));
		if (records == NULL) {
			tell("failed there is no memory");
			return false;
		}
		uint32_t count = room;
		begin_call("list");
		const int32_t status = nv.list(MAKER, &count, records, kind);
		end_call();

		static const struct record nothing[SPARE] = {0};
		if (memcmp(records + room, nothing, sizeof(nothing)) != 0) {
			say("STOP. List, %s: the driver wrote more than %u records of 16 bytes. Our notes are wrong.", words, room);
			tell("failed NVIDIA's driver answers in another way than expected");
			return false;
		}
		if (status == NV_INSUFFICIENT_BUFFER && attempt == 1 && count > room && count <= MOST_RECORDS) {
			say("List, %s: %s, count %u. Again with room for that.", words, describe(status), count);
			free(records);
			room = count;
			continue;
		}
		out->status = status;
		out->count = 0;
		out->records = records;
		/* OPEN: how the driver answers when there is nothing of a kind. For kind 0 that may be an error. A second -174 isn't
		 * that: it says that there is something. */
		if (kind == KIND_OFF && status != NV_OK && status != NV_INSUFFICIENT_BUFFER && !is_refusal(status)) {
			say("List, %s: %s, count %u. Perhaps the driver's way to say that there is none. Kind 1 is what counts.", words,
			    describe(status), count);
			return true;
		}
		if (status != NV_OK) {
			char what[96];
			snprintf(what, sizeof(what), "List, %s, count %u", words, count);
			say_stop(what, status);
			return false;
		}
		say("List, %s: %s, count %u", words, describe(status), count);
		if (count > room) {
			say("STOP. That is more than there was room for (%u). Our notes are wrong.", room);
			tell("failed NVIDIA's driver answers in another way than expected");
			return false;
		}
		for (uint32_t i = 0; i < count; i++) {
			char hex[16 * 3 + 1];
			for (int b = 0; b < 16; b++) {
				snprintf(hex + b * 3, 4, "%02X ", records[i].bytes[b]);
			}
			say("  %u: %s", i + 1, hex);
		}
		out->count = count;
		return true;
	}
}

static bool
list_both(struct listing out[2])
{
	return list_kind(KIND_ON, &out[0]) && list_kind(KIND_OFF, &out[1]);
}

static bool
find_list(void)
{
	nv.list = (list_fn)find_function(ID_LIST, "list");
	return nv.list != NULL;
}


/*
 * After "on": can SteamVR have the display? "On" alone says nothing about that: on 2026-12-25 it answered well, and SteamVR got
 * no picture until the PC was restarted. So the driver is asked for the display in the way SteamVR asks, and gets it back at once.
 * No picture is set. OPEN: SteamVR also calls 0xAE9D975B, with 1 after it took the display and with 0 after it gave it back.
 * What that does isn't known, so it isn't called.
 */

/* The driver wants to know the graphics device the pictures would come from. NULL: there is none. */
static IDXGIDevice *
make_device(void)
{
	IDXGIAdapter1 *adapter = NULL;
#ifdef HEADSET_VISIBILITY_TEST
	const D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_WARP; /* on no graphics card */
#else
	const D3D_DRIVER_TYPE type = D3D_DRIVER_TYPE_UNKNOWN; /* the adapter says it */
	IDXGIFactory1 *factory;
	if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory))) {
		return NULL;
	}
	/* OPEN: with two NVIDIA cards, the first one, as in find_driver. */
	for (UINT i = 0; IDXGIFactory1_EnumAdapters1(factory, i, &adapter) == S_OK; i++) {
		DXGI_ADAPTER_DESC1 desc;
		if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc)) && desc.VendorId == 0x10DE) {
			break;
		}
		IDXGIAdapter1_Release(adapter);
		adapter = NULL;
	}
	IDXGIFactory1_Release(factory);
	if (adapter == NULL) {
		return NULL;
	}
#endif
	ID3D11Device *device = NULL;
	IDXGIDevice *dxgi = NULL;
	const HRESULT result = D3D11CreateDevice((IDXGIAdapter *)adapter, type, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, NULL, NULL);
	if (adapter != NULL) {
		IDXGIAdapter1_Release(adapter);
	}
	if (FAILED(result)) {
		say("No graphics device: 0x%08lx", result);
		return NULL;
	}
	if (FAILED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))) {
		dxgi = NULL;
	}
	ID3D11Device_Release(device);
	return dxgi;
}

/* All modes of one version. Returns the driver's status. */
static int32_t
look_for_mode(modes_fn modes, struct record *record, uint32_t count, uint32_t version, bool *found)
{
	const uint32_t size = version & 0xFFFFu;
	uint8_t *all = calloc(count + SPARE, size);
	if (all == NULL) {
		return -1;
	}
	for (uint32_t i = 0; i < count; i++) {
		((struct mode *)(all + i * size))->version = version;
	}
	uint32_t got = count;
	begin_call("modes");
	const int32_t status = modes(record->bytes, &got, all, 0);
	end_call();
	for (uint32_t i = 0; status == NV_OK && i < got && i < count; i++) {
		const struct mode *mode = (const struct mode *)(all + i * size);
		*found |= mode->width == 4000 && mode->height == 2040;
	}
	free(all);
	return status;
}

enum attempt
{
	ATTEMPT_GOOD,
	ATTEMPT_AGAIN, /* perhaps not ready yet */
	ATTEMPT_OVER,  /* another one wouldn't change it */
	ATTEMPT_UNTRIED,
};

static bool
steamvr_runs(void)
{
	uint32_t running;
	return find_programs(&running, false) && (running & PROGRAM_STEAMVR) != 0;
}

static enum attempt
try_once(modes_fn modes, take_fn take, give_fn give, IDXGIDevice *device, char why[128])
{
	struct listing hidden;
	if (!list_kind(KIND_ON, &hidden)) {
		/* OPEN: this can also be the driver's way to say that the headset is off. */
		strcpy_s(why, 128, "the driver doesn't list the headset");
		return ATTEMPT_UNTRIED;
	}
	if (hidden.count == 0) {
		free(hidden.records);
		why[0] = '\0';
		return ATTEMPT_AGAIN;
	}
	struct record record = hidden.records[0];
	free(hidden.records);

	uint32_t count = 0;
	bool found = false;
	begin_call("modes");
	int32_t status = modes(record.bytes, &count, NULL, 0);
	end_call();
	if (status == NV_OK && count > 0 && count <= MOST_RECORDS) {
		status = look_for_mode(modes, &record, count, MODE_VERSION, &found);
		if (status == NV_INCOMPATIBLE_STRUCT_VERSION) {
			status = look_for_mode(modes, &record, count, OLD_MODE_VERSION, &found);
		}
	}
	say("Modes: %s, count %u, 4000x2040 %s", describe(status), count, found ? "is there" : "isn't there");
	if (!found) {
		strcpy_s(why, 128, status == NV_OK ? "no 4000x2040" : describe(status));
		return is_refusal(status) ? ATTEMPT_OVER : ATTEMPT_AGAIN;
	}

	/* As late as possible: SteamVR takes the display itself. */
	if (steamvr_runs()) {
		strcpy_s(why, 128, "SteamVR was started");
		return ATTEMPT_UNTRIED;
	}
	begin_call("take");
	status = take(MAKER, device, record.bytes);
	end_call();
	say("Taking the display as SteamVR does: %s", describe(status));
	if (status != NV_OK && status != NV_HDCP_DISABLED) { /* SteamVR goes on with that one too */
		strcpy_s(why, 128, describe(status));
		return is_refusal(status) ? ATTEMPT_OVER : ATTEMPT_AGAIN;
	}
	begin_call("give");
	status = give(MAKER, record.bytes);
	end_call();
	say("Giving it back: %s", describe(status));
	if (status != NV_OK) {
		strcpy_s(why, 128, describe(status));
		return ATTEMPT_OVER;
	}
	return ATTEMPT_GOOD;
}

/* Then the display isn't taken: Windows can end this program before it has given it back. */
static bool
is_shutting_down(void)
{
#ifdef HEADSET_VISIBILITY_TEST
	wchar_t play[32] = L"";
	GetEnvironmentVariableW(L"HV_STANDIN_PLAY", play, ARRAYSIZE(play));
	if (wcscmp(play, L"shutdown") == 0) {
		return true;
	}
#endif
	return GetSystemMetrics(SM_SHUTTINGDOWN) != 0;
}

/* Tells the app how it went. */
static void
try_as_steamvr(void)
{
	nv.list = (list_fn)nv.query(ID_LIST);
	const modes_fn modes = (modes_fn)nv.query(ID_MODES);
	const take_fn take = (take_fn)nv.query(ID_TAKE);
	const give_fn give = (give_fn)nv.query(ID_GIVE);
	if (nv.list == NULL || modes == NULL || take == NULL || give == NULL) {
		say("NVIDIA's driver doesn't have the functions to try whether SteamVR can have the display.");
		tell("unchecked NVIDIA's driver doesn't have the function for it");
		return;
	}
	if (is_shutting_down()) {
		tell("unchecked Windows is shutting down");
		return;
	}
	/* From here on the app knows what to say if this program is ended in the middle. */
	tell("trying");
	trying = true;
	begin_call("the graphics device");
	IDXGIDevice *device = make_device();
	end_call();
	if (device == NULL) {
		trying = false;
		tell("unchecked there is no graphics device for it");
		return;
	}

	char why[128] = "";
	enum attempt attempt = ATTEMPT_AGAIN;
	for (int i = 0; attempt == ATTEMPT_AGAIN && i < TRIES; i++) {
		if (i > 0) {
			Sleep((DWORD)SECOND);
		}
		attempt = try_once(modes, take, give, device, why);
	}
	begin_call("the graphics device");
	IDXGIDevice_Release(device);
	end_call();
	trying = false;

	if (attempt == ATTEMPT_UNTRIED) {
		say("Not tried: %s.", why);
		tell("unchecked %s", why);
	} else if (attempt == ATTEMPT_GOOD) {
		say("SteamVR can have the display.");
		tell("hidden");
	} else if (why[0] == '\0') {
		say("The driver lists no headset any more: it is off or unplugged.");
		tell("unchecked the headset is off or unplugged");
	} else {
		say("STEAMVR WOULD GET NO PICTURE: the driver doesn't give the display (%s).", why);
		tell("taken %s", why);
	}
}


/*
 * The watcher: a second process of this program, without a window. It switches "on" again if the first one can't.
 */

static HANDLE
handle_from(const wchar_t *text)
{
	return (HANDLE)(uintptr_t)_wcstoui64(text, NULL, 10);
}

static int
watch(wchar_t **args)
{
	is_watcher = true;
	const HANDLE ready = handle_from(args[1]);
	const HANDLE program = handle_from(args[2]);
	shared = MapViewOfFile(handle_from(args[0]), FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(*shared));
	if (shared == NULL) {
		return EXIT_WRONG_COMMAND; /* typed by hand */
	}
	open_log(shared->log);
	/* As long as this process lives, no other "hold" may start. */
	CreateMutexW(NULL, FALSE, ONLY_ONE);

	/* All of this before anything is switched: what fails here must fail then. */
	if (!load_library() || (nv.on = (switch_fn)find_function(ID_ON, "on")) == NULL || !SetEvent(ready)) {
		return EXIT_STOPPED;
	}

	bool ended;
	LONG beats = -1;
	unsigned still = 0; /* looks since they last changed. Counted, not by the clock: that goes on while the PC sleeps */
	for (;;) {
		ended = WaitForSingleObject(program, POLL_MS) != WAIT_TIMEOUT;
		if (ended) {
			break;
		}
		const LONG phase = shared->phase;
		if (phase == PHASE_AFTER) {
			return EXIT_GOOD;
		}
		if (phase == PHASE_BEFORE) {
			continue;
		}
		if (phase == PHASE_WAIT) {
			still = shared->beats == beats ? still + 1 : 0;
			beats = shared->beats;
			if (still > BEAT_LIMIT) {
				break;
			}
			continue;
		}
		const ULONGLONG limit = phase == PHASE_CLOSE ? SERVICE_LIMIT + 5 * SECOND : WATCHER_LIMIT;
		/* With a sign: a phase that begins just now can be younger than the clock read here. */
		if ((LONG64)GetTickCount64() - shared->since > (LONG64)limit) {
			break;
		}
	}
	if (!is_switched()) {
		return EXIT_GOOD;
	}

	if (ended) {
		say("The program ended before it had switched \"on\" again.");
	} else {
		/* First its end, then "on": otherwise an "off" that is still on its way could come after the "on". */
		say("The program takes too long. Ending it.");
		TerminateProcess(program, EXIT_WATCHER_ACTS);
		if (WaitForSingleObject(program, (DWORD)(5 * SECOND)) == WAIT_TIMEOUT) {
			say("It can't be ended: it hangs inside the driver. Switching \"on\" all the same.");
		}
	}
	/* As the program does it. Where that had already waited, or had called "on", not once more. */
	enum service service = SERVICE_GONE;
	const LONG phase = shared->phase;
	if (phase != PHASE_ON) {
		service = wait_for_service(SERVICE_LIMIT +
		                           (phase == PHASE_CLOSE ? (ULONGLONG)shared->since : GetTickCount64()));
	}
	begin_call("on");
	const int32_t status = nv.on(MAKER, 0);
	end_call();
	say_service(service);
	if (status != NV_OK) {
		say_stop("\"On\" again, by the watcher", status);
		say_undo();
		return EXIT_LOOK;
	}
	say("\"On\" again, by the watcher: %s. The headset is hidden from Windows again.", describe(status));
	return EXIT_GOOD;
}

/* Starts this program once more, without a window and outside of the group ("job") it is in. It gets these three handles and
 * nothing else, above all not this window or whatever reads its output. Returns Windows' error, 0 if it runs. */
static DWORD
start_again(const wchar_t *command, HANDLE handles[3], PROCESS_INFORMATION *process)
{
	wchar_t exe[MAX_PATH];
	wchar_t line[MAX_PATH + 96];
	const DWORD length = GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (length == 0 || length >= MAX_PATH) {
		return ERROR_FILENAME_EXCED_RANGE;
	}
	swprintf_s(line, ARRAYSIZE(line), L"\"%ls\" %ls %llu %llu %llu", exe, command, (unsigned long long)(uintptr_t)handles[0],
	           (unsigned long long)(uintptr_t)handles[1], (unsigned long long)(uintptr_t)handles[2]);

	SIZE_T size = 0;
	InitializeProcThreadAttributeList(NULL, 1, 0, &size);
	STARTUPINFOEXW startup = {.StartupInfo = {.cb = sizeof(startup), .dwFlags = STARTF_USESTDHANDLES}};
	startup.lpAttributeList = malloc(size);
	if (startup.lpAttributeList == NULL) {
		return ERROR_NOT_ENOUGH_MEMORY;
	}
	if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &size) ||
	    !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, 3 * sizeof(HANDLE), NULL,
	                               NULL)) {
		return GetLastError();
	}
	/* DETACHED_PROCESS: Ctrl+C and closing the window don't reach it. */
	const DWORD flags = EXTENDED_STARTUPINFO_PRESENT | DETACHED_PROCESS | CREATE_BREAKAWAY_FROM_JOB;
	if (!CreateProcessW(exe, line, NULL, NULL, TRUE, flags, NULL, NULL, &startup.StartupInfo, process)) {
		return GetLastError();
	}
	CloseHandle(process->hThread);
	return 0;
}

static bool
is_in_group(HANDLE process)
{
	BOOL in = TRUE;
	return !IsProcessInJob(process, NULL, &in) || in;
}

/*
 * The step between the program and its watcher: starts the watcher and ends. Some programs, Task Manager's "End process tree"
 * too, end whatever descends from one, found by who started whom. With this step gone, the watcher descends from nothing
 * that still runs. Its exit code is for start_watcher: 0, or Windows' error.
 */
static int
start_watch(wchar_t **args)
{
	is_watcher = true;
	HANDLE handles[3] = {handle_from(args[0]), handle_from(args[1]), handle_from(args[2])};
	shared = MapViewOfFile(handles[0], FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(*shared));
	if (shared == NULL) {
		return EXIT_WRONG_COMMAND; /* typed by hand */
	}
	if (is_in_group(GetCurrentProcess())) {
		return ERROR_ACCESS_DENIED;
	}
	PROCESS_INFORMATION watcher = {0};
	const DWORD error = start_again(L"watch", handles, &watcher);
	if (error == 0) {
		shared->watcher = (LONG)watcher.dwProcessId;
	}
	return (int)error;
}

/* Starts the watcher and waits until it is ready to switch. NULL: stop. */
static HANDLE
start_watcher(const wchar_t *log)
{
	SECURITY_ATTRIBUTES inherit = {sizeof(inherit), NULL, TRUE};
	const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(*shared), NULL);
	const HANDLE ready = CreateEventW(&inherit, TRUE, FALSE, NULL);
	HANDLE self = NULL;
	DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self, SYNCHRONIZE | PROCESS_TERMINATE,
	                TRUE, 0);
	shared = mapping == NULL ? NULL : MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(*shared));
	if (shared == NULL || ready == NULL || self == NULL) {
		say("STOP. The watcher can't be prepared (error %lu).", GetLastError());
		tell("failed its watcher can't be prepared");
		return NULL;
	}
	wcscpy_s(shared->log, ARRAYSIZE(shared->log), log);

	HANDLE handles[3] = {mapping, ready, self};
	PROCESS_INFORMATION step = {0};
	DWORD error = start_again(L"start-watch", handles, &step);
	if (error == 0) {
		if (WaitForSingleObject(step.hProcess, (DWORD)WATCHER_LIMIT) != WAIT_OBJECT_0) {
			TerminateProcess(step.hProcess, EXIT_STOPPED);
			WaitForSingleObject(step.hProcess, (DWORD)(5 * SECOND));
			error = ERROR_TIMEOUT;
		} else if (!GetExitCodeProcess(step.hProcess, &error)) {
			error = GetLastError();
		}
	}
	const DWORD number = (DWORD)shared->watcher;
	const HANDLE watcher =
	    number == 0 ? NULL : OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, number);
	if (error == 0 && watcher == NULL) {
		say("STOP. The watcher isn't ready, so nothing is switched.");
		tell("failed its watcher doesn't start");
		return NULL;
	}

	/* A program can put what it starts into a group ("job") that ends as a whole, the watcher with it. Windows either
	 * doesn't let the watcher out at all, or, with a group inside a group, only out of the inner one. */
	if (error == ERROR_ACCESS_DENIED || (error == 0 && is_in_group(watcher))) {
		if (watcher != NULL) {
			TerminateProcess(watcher, EXIT_STOPPED);
		}
		say("STOP. The window or program that started this one keeps the watcher in its own group. If that group ends, "
		    "nobody switches \"on\" again. Nothing was switched.");
		tell("failed DriverKit was started by a program that would end the watcher too. Start DriverKit from Explorer");
		return NULL;
	}
	if (error != 0) {
		if (watcher != NULL) {
			TerminateProcess(watcher, EXIT_STOPPED);
		}
		say("STOP. The watcher can't be started (error %lu).", error);
		tell("failed its watcher can't be started");
		return NULL;
	}

	const HANDLE either[2] = {ready, watcher};
	if (WaitForMultipleObjects(2, either, FALSE, (DWORD)WATCHER_LIMIT) != WAIT_OBJECT_0) {
		TerminateProcess(watcher, EXIT_STOPPED);
		say("STOP. The watcher isn't ready, so nothing is switched.");
		tell("failed its watcher doesn't start");
		return NULL;
	}
	return watcher;
}


/*
 * The commands.
 */

static BOOL WINAPI
on_control(DWORD type)
{
	if (shared == NULL || shared->phase == PHASE_BEFORE) {
		return FALSE; /* Nothing was switched: Windows ends the program. If it is just being switched, the watcher sees it. */
	}
	SetEvent(stop_event);
	if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) {
		/* The window closes: Windows ends the program when this returns, or after about 5 s. */
		WaitForSingleObject(finished_event, INFINITE);
	}
	return TRUE;
}

static int
command_hide(void)
{
	switches_alone = true;
	if (!prepare() || (nv.on = (switch_fn)find_function(ID_ON, "on")) == NULL) {
		return EXIT_STOPPED;
	}
	begin_call("on");
	const int32_t status = nv.on(MAKER, 0);
	end_call();
	if (status != NV_OK) {
		say_stop("\"On\"", status);
		say_undo();
		return EXIT_LOOK;
	}
	say("\"On\": %s. The headset should be hidden from Windows again.", describe(status));
	try_as_steamvr();
	return EXIT_GOOD;
}

/* The app's end of the pipe is closed: by the app, or by Windows when the app is gone, however that happened. */
static DWORD WINAPI
read_lifeline(void *unused)
{
	(void)unused;
	char some[64];
	DWORD got = 0;
	while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), some, sizeof(some), &got, NULL) && got > 0) {
	}
	SetEvent(stop_event);
	return 0;
}

enum end
{
	END_ASKED,
	END_SERVICE,
	END_STEAMVR,
	END_WATCHER,
	END_BROKEN,
};

static const char *const end_words[] = {
    [END_ASKED] = "asked",     /* stdin was closed, or Ctrl+C */
    [END_SERVICE] = "service", /* it ran, and ended by itself */
    [END_STEAMVR] = "steamvr", /* was started, and needs the headset hidden */
    [END_WATCHER] = "watcher", /* is gone: nobody would switch back after a crash */
    [END_BROKEN] = "broken",   /* Windows couldn't wait */
};

static enum end
wait_visible(HANDLE watcher)
{
	const HANDLE any[2] = {stop_event, watcher};
	bool service_ran = false;
	for (;;) {
		InterlockedIncrement(&shared->beats);
		uint32_t running;
		if (find_programs(&running, false)) {
			if ((running & PROGRAM_STEAMVR) != 0) {
				return END_STEAMVR;
			}
			const bool service_runs = (running & PROGRAM_SERVICE) != 0;
			if (service_ran && !service_runs) {
				return END_SERVICE;
			}
			service_ran = service_runs;
		}
		switch (WaitForMultipleObjects(2, any, FALSE, (DWORD)LOOK_EVERY)) {
		case WAIT_TIMEOUT: break;
		case WAIT_OBJECT_0: return END_ASKED;
		case WAIT_OBJECT_0 + 1: return END_WATCHER;
		default: return END_BROKEN;
		}
	}
}

/* No other one of these, nor its watcher, which can still be switching back. */
static bool
be_the_only_one(void)
{
	const ULONGLONG end = GetTickCount64() + BUSY_LIMIT;
	for (;;) {
		const HANDLE mutex = CreateMutexW(NULL, FALSE, ONLY_ONE);
		if (mutex != NULL && GetLastError() != ERROR_ALREADY_EXISTS) {
			return true; /* stays open until this program ends */
		}
		if (mutex != NULL) {
			CloseHandle(mutex);
		}
		if (GetTickCount64() >= end) {
			return false;
		}
		Sleep(POLL_MS);
	}
}

/* "On", after "off" was called. False: the headset may still be visible. */
static bool
switch_on(void)
{
	enter(PHASE_ON);
	begin_call("on");
	const int32_t on = nv.on(MAKER, 0);
	end_call();
	enter(PHASE_AFTER);
	if (on != NV_OK) {
		say_stop("\"On\" again", on);
		say_undo();
		return false;
	}
	say("\"On\" again: %s", describe(on));
	return true;
}

static int
command_hold(const wchar_t *log)
{
	if (log_file == INVALID_HANDLE_VALUE || wcslen(log) >= MAX_PATH) {
		tell("failed its log can't be written");
		return EXIT_STOPPED;
	}
	if (!be_the_only_one()) {
		tell("busy");
		return EXIT_STOPPED;
	}
	stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	finished_event = CreateEventW(NULL, TRUE, FALSE, NULL);
	if (stop_event == NULL || finished_event == NULL || CreateThread(NULL, 0, read_lifeline, NULL, 0, NULL) == NULL) {
		tell("failed Windows has no room for it");
		return EXIT_STOPPED;
	}

	struct listing before[2];
	if (!prepare() || !find_list() || !list_both(before)) {
		return EXIT_STOPPED;
	}
	if (before[0].count != 1) {
		say("STOP. Exactly 1 display has to be in kind 1, but there are %u. Nothing was switched.", before[0].count);
		tell(before[0].count > 1 ? "several" : before[1].count > 0 ? "not-hidden" : "no-headset");
		return EXIT_STOPPED;
	}
	nv.off = (switch_fn)find_function(ID_OFF, "off");
	nv.on = (switch_fn)find_function(ID_ON, "on");
	if (nv.off == NULL || nv.on == NULL) {
		return EXIT_STOPPED;
	}
	const HANDLE watcher = start_watcher(log);
	if (watcher == NULL) {
		return EXIT_STOPPED;
	}
	/* Also when this program was started with Ctrl+C switched off. */
	SetConsoleCtrlHandler(NULL, FALSE);
	if (!SetConsoleCtrlHandler(on_control, TRUE)) {
		tell("failed Windows won't tell when it has to end");
		return EXIT_STOPPED;
	}
	if (!check_programs()) { /* again: something may have been started since */
		return EXIT_STOPPED;
	}
	if (WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) {
		say("Asked to end before anything was switched.");
		tell("closing %s", end_words[END_ASKED]);
		tell("hidden");
		return EXIT_STOPPED;
	}

	/* The switch is for all Sony displays on the NVIDIA card, not only for the PS VR2. */
	say("Switching \"off\" now: the headset is shown to Windows.");
	enter(PHASE_OFF);
	begin_call("off");
	const int32_t off = nv.off(MAKER, 0);
	end_call();
	if (is_refusal(off)) {
		/* Nothing more is called, not even "on". The watcher sees this phase and calls nothing either. */
		enter(PHASE_AFTER);
		say_stop("\"Off\"", off);
		return EXIT_STOPPED;
	}
	if (off != NV_OK) {
		/* An error that isn't a refusal doesn't prove that nothing was switched. "On" is the state from before, so it is
		 * called once. */
		const bool good = switch_on();
		say_stop("\"Off\"", off);
		return good ? EXIT_STOPPED : EXIT_LOOK;
	}
	enter(PHASE_WAIT);
	say("\"Off\": %s", describe(off));
	tell("shown");

	const enum end end = wait_visible(watcher);
	enter(PHASE_CLOSE);
	tell("closing %s", end_words[end]);
	/* SteamVR needs the headset hidden while it looks for it: no waiting then. */
	const enum service service = end == END_STEAMVR ? SERVICE_GONE : wait_for_service(GetTickCount64() + SERVICE_LIMIT);
	const bool good = switch_on();
	say_service(service);
	if (!good) {
		return EXIT_LOOK;
	}

	/* Only that nothing is visible that wasn't before: the headset may have been turned off since, then it's in no list. */
	struct listing after;
	if (list_kind(KIND_OFF, &after) && after.count > before[1].count) {
		say("The driver says that the headset is still not hidden.");
		say_undo();
		return EXIT_LOOK;
	}
	if (end == END_STEAMVR || service == SERVICE_STEAMVR) {
		tell("unchecked SteamVR was started");
	} else {
		try_as_steamvr();
	}
	return EXIT_GOOD;
}

static int
say_usage(void)
{
	switches_alone = true;
	say("The DriverKit app uses this program. By hand, after monado-service has ended:");
	say("headset-visibility.exe hide   hides the PS VR2's display from Windows again");
	return EXIT_WRONG_COMMAND;
}

int
wmain(int argc, wchar_t **argv)
{
	/* A crash ends the program at once, without a window that keeps it alive: the watcher waits for its end. */
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
	SetUnhandledExceptionFilter(on_crash);

	const wchar_t *command = argc > 1 ? argv[1] : L"";
	const bool hold = wcscmp(command, L"hold") == 0 && argc == 4 && wcscmp(argv[2], L"--log") == 0;
	if (hold) {
		open_log(argv[3]);
	}
	if (CreateThread(NULL, 0, guard_calls, NULL, 0, NULL) == NULL) {
		tell("failed Windows has no room for it");
		return EXIT_STOPPED;
	}
	if (wcscmp(command, L"watch") == 0 && argc == 5) {
		return watch(argv + 2);
	}
	if (wcscmp(command, L"start-watch") == 0 && argc == 5) {
		return start_watch(argv + 2);
	}

	int result;
	if (hold) {
		result = command_hold(argv[3]);
	} else if (wcscmp(command, L"hide") == 0 && argc == 2) {
		result = command_hide();
	} else {
		return say_usage();
	}
	if (finished_event != NULL) {
		SetEvent(finished_event);
	}
	return result;
}
