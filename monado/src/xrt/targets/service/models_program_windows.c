// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: psvr2-xr-models (hands and controllers over the sky), started and stopped with monado-service.
 *
 * It gets a pipe as its stdin and ends when that closes: when the service stops it, and however else the service ends.
 * @ingroup ipc
 */

#include "models_program.h"

#include "xrt/xrt_windows.h"

#include "util/u_debug.h"
#include "util/u_logging.h"

#include <stdlib.h>
#include <wchar.h>

// On unless turned off, as the sky it's shown over (target_builder_psvr2.c). Without that there's nothing to show it over.
DEBUG_GET_ONCE_BOOL_OPTION(controller_models, "PSVR2_CONTROLLER_MODELS", true)
DEBUG_GET_ONCE_BOOL_OPTION(models_passthrough, "PSVR2_PASSTHROUGH", true)

static HANDLE g_process = NULL;
static HANDLE g_line = NULL; //!< our end of its stdin
static HANDLE g_job = NULL;  //!< ends it with us even if it hangs

static void
close_handle(HANDLE *h)
{
	if (*h != NULL) {
		CloseHandle(*h);
		*h = NULL;
	}
}

//! One of our own outputs for it to inherit: its lines go to the service's log. NULL: there's none.
static HANDLE
inheritable(DWORD which)
{
	HANDLE own = GetStdHandle(which), copy = NULL;
	if (own == NULL || own == INVALID_HANDLE_VALUE ||
	    !DuplicateHandle(GetCurrentProcess(), own, GetCurrentProcess(), &copy, 0, TRUE, DUPLICATE_SAME_ACCESS)) {
		return NULL;
	}
	return copy;
}

//! Beside the service when installed, else where the build has it.
static bool
find_program(wchar_t *path, size_t size)
{
	wchar_t exe[MAX_PATH];
	const DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
	wchar_t *slash = n > 0 && n < MAX_PATH ? wcsrchr(exe, L'\\') : NULL;
	if (slash == NULL) {
		return false;
	}
	*slash = L'\0';
	static const wchar_t *const places[] = {L"psvr2-xr-models.exe", L"..\\steamvr_hand_view\\psvr2-xr-models.exe"};
	for (size_t i = 0; i < 2; i++) {
		if (_snwprintf_s(path, size, _TRUNCATE, L"%s\\%s", exe, places[i]) > 0 &&
		    GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
			return true;
		}
	}
	return false;
}

int
models_program_start(void)
{
	if (!debug_get_bool_option_controller_models() || !debug_get_bool_option_models_passthrough()) {
		return -1;
	}
	wchar_t path[MAX_PATH + 64], command[MAX_PATH + 80];
	if (!find_program(path, ARRAYSIZE(path)) ||
	    _snwprintf_s(command, ARRAYSIZE(command), _TRUNCATE, L"\"%s\"", path) < 0) {
		U_LOG_W("Controller Models: psvr2-xr-models.exe isn't there, no hands and controllers while no game runs");
		return -1;
	}

	HANDLE its_end = NULL;
	if (!CreatePipe(&its_end, &g_line, NULL, 0) ||
	    !SetHandleInformation(its_end, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) {
		U_LOG_W("Controller Models: no pipe, error %lu", GetLastError());
		close_handle(&its_end);
		close_handle(&g_line);
		return -1;
	}
	HANDLE out = inheritable(STD_OUTPUT_HANDLE), err = inheritable(STD_ERROR_HANDLE);

	// Only these: not the service's own stdin, by whose end it knows that DriverKit is gone.
	HANDLE given[3] = {its_end};
	DWORD count = 1;
	if (out != NULL) {
		given[count++] = out;
	}
	if (err != NULL) {
		given[count++] = err;
	}
	STARTUPINFOEXW si = {0};
	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = its_end;
	si.StartupInfo.hStdOutput = out;
	si.StartupInfo.hStdError = err;
	SIZE_T bytes = 0;
	InitializeProcThreadAttributeList(NULL, 1, 0, &bytes);
	si.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)calloc(1, bytes);
	const bool listed = si.lpAttributeList != NULL && InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &bytes);

	PROCESS_INFORMATION pi = {0};
	const bool started = listed &&
	                     UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, given,
	                                               count * sizeof(HANDLE), NULL, NULL) &&
	                     CreateProcessW(path, command, NULL, NULL, TRUE,
	                                    CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT |
	                                        NORMAL_PRIORITY_CLASS,
	                                    NULL, NULL, &si.StartupInfo, &pi);
	const DWORD error = GetLastError();
	if (listed) {
		DeleteProcThreadAttributeList(si.lpAttributeList);
	}
	free(si.lpAttributeList);
	close_handle(&its_end);
	close_handle(&out);
	close_handle(&err);
	if (!started) {
		U_LOG_W("Controller Models: psvr2-xr-models.exe couldn't be started, error %lu", error);
		close_handle(&g_line);
		return -1;
	}

	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	g_job = CreateJobObjectW(NULL, NULL);
	if (g_job == NULL ||
	    !SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
	    !AssignProcessToJobObject(g_job, pi.hProcess)) {
		U_LOG_W("Controller Models: no job, error %lu; it still ends with its stdin", GetLastError());
	}
	ResumeThread(pi.hThread);
	CloseHandle(pi.hThread);
	g_process = pi.hProcess;
	U_LOG_I("Controller Models: started psvr2-xr-models.exe (%lu)", pi.dwProcessId);
	return (int)pi.dwProcessId;
}

void
models_program_stop(int pid)
{
	if (pid <= 0 || g_process == NULL) {
		return;
	}
	close_handle(&g_line);
	// The service is gone for it, so it can't be waiting for that: 2 s at the most.
	if (WaitForSingleObject(g_process, 2000) != WAIT_OBJECT_0) {
		U_LOG_W("Controller Models: psvr2-xr-models.exe didn't end, ended by force");
		TerminateProcess(g_process, 1);
		WaitForSingleObject(g_process, 1000);
	}
	close_handle(&g_process);
	close_handle(&g_job);
}
