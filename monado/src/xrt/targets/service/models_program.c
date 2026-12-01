// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-xr-models (hands and controllers over WayVR), started and stopped with monado-service.
 * @ingroup ipc
 */

#include "models_program.h"

#include "util/u_debug.h"
#include "util/u_logging.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

DEBUG_GET_ONCE_BOOL_OPTION(controller_models, "PSVR2_CONTROLLER_MODELS", false)

int
models_program_start(void)
{
	if (!debug_get_bool_option_controller_models()) {
		return -1;
	}
	char exe[PATH_MAX], path[PATH_MAX + 64];
	const ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	char *slash = NULL;
	if (n > 0) {
		exe[n] = '\0';
		slash = strrchr(exe, '/');
	}
	if (slash == NULL) {
		return -1;
	}
	*slash = '\0';
	snprintf(path, sizeof(path), "%s/../steamvr_hand_view/psvr2-xr-models", exe);
	if (access(path, X_OK) != 0) {
		U_LOG_W("Controller Models: %s isn't there, no hands and controllers over WayVR", path);
		return -1;
	}

	const pid_t parent = getpid();
	const pid_t pid = fork();
	if (pid < 0) {
		U_LOG_W("Controller Models: fork failed: %s", strerror(errno));
		return -1;
	}
	if (pid == 0) {
		// It ends with the service however that ends.
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		if (getppid() != parent) {
			_exit(0);
		}
		// Not the service's: it quits when that one closes.
		const int null = open("/dev/null", O_RDONLY);
		if (null >= 0) {
			dup2(null, STDIN_FILENO);
		}
		execl(path, path, (char *)NULL);
		_exit(127);
	}
	U_LOG_I("Controller Models: started %s (%d)", path, (int)pid);
	return (int)pid;
}

void
models_program_stop(int pid)
{
	if (pid <= 0) {
		return;
	}
	kill(pid, SIGTERM);
	// The service is gone for it, so it can't be waiting for that: 2 s at the most.
	for (int i = 0; i < 100; i++) {
		const pid_t r = waitpid(pid, NULL, WNOHANG);
		if (r == pid || (r < 0 && errno != EINTR)) {
			return;
		}
		const struct timespec ts = {0, 20 * 1000 * 1000};
		nanosleep(&ts, NULL);
	}
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
}
