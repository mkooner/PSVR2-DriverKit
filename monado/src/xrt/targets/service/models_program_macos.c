// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS: psvr2-xr-models (hands and controllers over the sky), started and stopped with monado-service.
 *
 * As on Windows: it gets a pipe as its stdin and ends when that closes, however the service ends.
 * @ingroup ipc
 */

#include "models_program.h"

#include "util/u_debug.h"
#include "util/u_logging.h"

#include <errno.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

// On unless turned off, as the sky it's shown over (target_builder_psvr2.c). Without that there's nothing to show it over.
DEBUG_GET_ONCE_BOOL_OPTION(controller_models, "PSVR2_CONTROLLER_MODELS", true)
DEBUG_GET_ONCE_BOOL_OPTION(models_passthrough, "PSVR2_PASSTHROUGH", true)

static int g_line = -1; //!< our end of its stdin

//! Beside the service, where macos/service.sh puts both, else where the build has it.
static bool
find_program(char *path, size_t size)
{
	char exe[PATH_MAX];
	uint32_t exe_size = sizeof(exe);
	char *slash = _NSGetExecutablePath(exe, &exe_size) == 0 ? strrchr(exe, '/') : NULL;
	if (slash == NULL) {
		return false;
	}
	*slash = '\0';
	static const char *const places[] = {"psvr2-xr-models", "../steamvr_hand_view/psvr2-xr-models"};
	for (size_t i = 0; i < 2; i++) {
		const int n = snprintf(path, size, "%s/%s", exe, places[i]);
		if (n > 0 && (size_t)n < size && access(path, X_OK) == 0) {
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
	char path[PATH_MAX + 64];
	if (!find_program(path, sizeof(path))) {
		U_LOG_W("Controller Models: psvr2-xr-models isn't there, no hands and controllers while no app runs");
		return -1;
	}
	int line[2];
	if (pipe(line) != 0) {
		U_LOG_W("Controller Models: no pipe: %s", strerror(errno));
		return -1;
	}

	// It gets the pipe and our outputs, so its lines go to the service's log, and nothing else that is open here.
	posix_spawn_file_actions_t files;
	posix_spawn_file_actions_init(&files);
	posix_spawn_file_actions_adddup2(&files, line[0], STDIN_FILENO);
	posix_spawn_file_actions_addinherit_np(&files, STDOUT_FILENO);
	posix_spawn_file_actions_addinherit_np(&files, STDERR_FILENO);
	posix_spawnattr_t how;
	posix_spawnattr_init(&how);
	posix_spawnattr_setflags(&how, POSIX_SPAWN_CLOEXEC_DEFAULT);
	char *const args[] = {path, NULL};
	pid_t pid = -1;
	const int error = posix_spawn(&pid, path, &files, &how, args, environ);
	posix_spawnattr_destroy(&how);
	posix_spawn_file_actions_destroy(&files);
	close(line[0]);
	if (error != 0) {
		U_LOG_W("Controller Models: %s couldn't be started: %s", path, strerror(error));
		close(line[1]);
		return -1;
	}
	g_line = line[1];
	U_LOG_I("Controller Models: started %s (%d)", path, (int)pid);
	return (int)pid;
}

void
models_program_stop(int pid)
{
	if (pid <= 0) {
		return;
	}
	close(g_line);
	g_line = -1;
	// The service is gone for it, so it can't be waiting for that: 2 s at the most.
	for (int i = 0; i < 100; i++) {
		const pid_t r = waitpid(pid, NULL, WNOHANG);
		if (r == pid || (r < 0 && errno != EINTR)) {
			return;
		}
		const struct timespec ts = {0, 20 * 1000 * 1000};
		nanosleep(&ts, NULL);
	}
	U_LOG_W("Controller Models: psvr2-xr-models didn't end, ended by force");
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
}
