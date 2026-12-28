// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
// A stand-in for an OpenXR program. It writes what it was given to the file $FAKE_OUT, then does what its first argument says:
//   key       runs until a character arrives on its standard input, as hello_xr does, then ends with 0
//   term      runs until it is asked to end with SIGTERM
//   stubborn  ignores SIGTERM and its standard input
//   exit N    ends at once with N
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	const char *out = getenv("FAKE_OUT");
	if (out != NULL) {
		static const char *names[] = {"XR_RUNTIME_JSON", "SIMULATED_ENABLE", "XRT_MACOS_WINDOWED", "XRT_MACOS_DISPLAY_ID",
		                              "XRT_MACOS_FLAT", "XRT_COMPOSITOR_SCALE_PERCENTAGE", "XRT_LOG",
		                              "PSVR2_MACOS_PANEL_SIZE", "XRT_MACOS_METAL_CPU_WAIT", "PSVR2_REFRESH_HZ"};
		FILE *f = fopen(out, "w");
		if (f == NULL) {
			return 99;
		}
		for (int i = 1; i < argc; i++) {
			fprintf(f, "arg[%s]\n", argv[i]);
		}
		for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			const char *v = getenv(names[i]);
			fprintf(f, "%s=%s\n", names[i], v != NULL ? v : "(unset)");
		}
		fclose(f);
	}
	const char *what = argc > 1 ? argv[1] : "key";
	fprintf(stderr, "fake app: %s\n", what);
	if (strcmp(what, "exit") == 0) {
		return argc > 2 ? atoi(argv[2]) : 0;
	}
	if (strcmp(what, "key") == 0) {
		return getchar() == EOF ? 98 : 0;
	}
	if (strcmp(what, "stubborn") == 0) {
		signal(SIGTERM, SIG_IGN);
	}
	alarm(60); // never left behind by a broken test
	for (;;) {
		pause();
	}
}
