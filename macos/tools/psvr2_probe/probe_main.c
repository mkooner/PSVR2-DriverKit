// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
/*
 * psvr2_probe: what does a PS VR2 headset send this Mac over USB?
 *
 * Started from tools/psvr2_probe.c of https://github.com/GAVProject/gav-psvr2-player-mac, commit 2dea230c. The packets are
 * read as our driver reads them (monado/src/xrt/drivers/psvr2). Safety rules: see probe_usb.c.
 */
#include "probe_record.h"
#include "probe_usb.h"

#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char USAGE[] =
    "Usage: psvr2_probe [--seconds N] [--record FILE]\n"
    "       psvr2_probe --decode FILE\n"
    "\n"
    "Listens to a PS VR2 headset on USB and says what it sends. It changes no setting of the headset.\n"
    "\n"
    "  --seconds N    how long to listen, 1 to 3600 (default 10). Ctrl-C stops early\n"
    "  --record FILE  also save the raw packets; never overwrites a file\n"
    "  --decode FILE  print the summary of a saved recording, without USB\n"
    "\n"
    "Ends with 0: done, 1: wrong use or a file problem, 2: no headset found, 3: headset found but it\n"
    "couldn't be opened, 4: the headset or one of its streams went away during the run.\n";

static void
on_stop(int sig)
{
	(void)sig;
	probe_usb_stop();
}

static void
on_alarm(int sig)
{
	(void)sig;
	static const char text[] = "USB doesn't answer any more, giving up. If the headset stays grey, turn it off and on.\n";
	(void)!write(STDERR_FILENO, text, sizeof(text) - 1);
	_exit(PROBE_EXIT_ERROR);
}

static void
handle_signals(void)
{
	struct sigaction a = {.sa_handler = on_stop};
	sigemptyset(&a.sa_mask);
	sigaction(SIGINT, &a, NULL);
	sigaction(SIGTERM, &a, NULL);
	sigaction(SIGHUP, &a, NULL);
	a.sa_handler = on_alarm;
	sigaction(SIGALRM, &a, NULL);
	signal(SIGPIPE, SIG_IGN); // `| head` must not end the program before the headset is put back
}

static int
decode(const char *path)
{
	static struct probe_usb_result r;
	const enum probe_read_result res = probe_record_read(path, &r.info, &r.stats, &r.end);
	switch (res) {
	case PROBE_READ_CANT_OPEN: fprintf(stderr, "%s can't be read: %s\n", path, strerror(errno)); return PROBE_EXIT_ERROR;
	case PROBE_READ_NOT_OURS: fprintf(stderr, "%s is not a recording of this program\n", path); return PROBE_EXIT_ERROR;
	case PROBE_READ_CUT_SHORT: fprintf(stderr, "%s is cut short; this is what is there:\n", path); break;
	case PROBE_READ_DAMAGED: fprintf(stderr, "%s is damaged; this is what came before that:\n", path); break;
	case PROBE_READ_OK: break;
	}
	probe_summary_print(stdout, &r.info, &r.stats, &r.end);
	return res == PROBE_READ_OK ? PROBE_EXIT_OK : PROBE_EXIT_ERROR;
}

static int
usage_error(void)
{
	fputs(USAGE, stderr);
	return PROBE_EXIT_ERROR;
}

int
main(int argc, char **argv)
{
	static const struct option options[] = {
	    {"seconds", required_argument, NULL, 's'}, {"record", required_argument, NULL, 'r'},
	    {"decode", required_argument, NULL, 'd'},  {"help", no_argument, NULL, 'h'},
	    {NULL, 0, NULL, 0},
	};
	unsigned long seconds = 10;
	bool live_option = false;
	const char *record_path = NULL, *decode_path = NULL;
	int c;
	while ((c = getopt_long(argc, argv, "", options, NULL)) != -1) {
		char *rest = NULL;
		switch (c) {
		case 's':
			seconds = strtoul(optarg, &rest, 10);
			if (*optarg < '0' || *optarg > '9' || *rest != '\0' || seconds < 1 || seconds > 3600) {
				return usage_error();
			}
			live_option = true;
			break;
		case 'r':
			record_path = optarg;
			live_option = true;
			break;
		case 'd': decode_path = optarg; break;
		case 'h': fputs(USAGE, stdout); return PROBE_EXIT_OK;
		default: return usage_error();
		}
	}
	if (optind != argc || (decode_path != NULL && live_option)) {
		return usage_error();
	}
	if (decode_path != NULL) {
		return decode(decode_path);
	}

	handle_signals();
	static struct probe_usb_result r;
	const int code = probe_usb_run((uint32_t)seconds * 1000, record_path, stderr, &r);
	if (r.started) {
		fprintf(stderr, "\n");
		probe_summary_print(stdout, &r.info, &r.stats, &r.end);
	}
	return code;
}
