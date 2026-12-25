// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Reading a program's options as <getopt.h> does, for MSVC (see xrt_msvc_compat_windows.h).
 *
 * As glibc's getopt_long, but: a long option has to be written out, what isn't an option is skipped where it stands instead of
 * moved to the end, and it never prints anything, whatever opterr says. For one source file per program.
 */
#pragma once

#include <stddef.h>
#include <string.h>

#define no_argument 0
#define required_argument 1
#define optional_argument 2

struct option
{
	const char *name;
	int has_arg;
	int *flag;
	int val;
};

static char *optarg = NULL;
static int optind = 1;
static int opterr = 1;
static int optopt = 0;

static __inline int
getopt_long(int argc, char *const argv[], const char *shorts, const struct option *longs, int *out_index)
{
	static char *group = NULL; // what is left of "-abc"

	optarg = NULL;
	if (group == NULL || *group == '\0') {
		while (optind < argc && (argv[optind][0] != '-' || argv[optind][1] == '\0')) {
			optind++;
		}
		if (optind >= argc) {
			return -1;
		}
		char *arg = argv[optind++];
		if (strcmp(arg, "--") == 0) {
			return -1;
		}
		if (arg[1] == '-') {
			arg += 2;
			const size_t length = strcspn(arg, "=");
			for (int i = 0; longs != NULL && longs[i].name != NULL; i++) {
				const struct option *o = &longs[i];
				if (strlen(o->name) != length || strncmp(o->name, arg, length) != 0) {
					continue;
				}
				optopt = o->val; // for the errors below
				if (arg[length] == '=') {
					if (o->has_arg == no_argument) {
						return '?';
					}
					optarg = arg + length + 1;
				} else if (o->has_arg == required_argument) {
					if (optind >= argc) {
						return '?';
					}
					optarg = argv[optind++];
				}
				if (out_index != NULL) {
					*out_index = i;
				}
				if (o->flag != NULL) {
					*o->flag = o->val;
					return 0;
				}
				return o->val;
			}
			optopt = 0;
			return '?';
		}
		group = arg + 1;
	}

	const int c = (unsigned char)*group++;
	const char *known = c == ':' ? NULL : strchr(shorts, c);
	if (known == NULL) {
		optopt = c;
		return '?';
	}
	if (known[1] == ':') {
		if (*group != '\0') {
			optarg = group; // "-p5"
		} else if (known[2] != ':') {
			if (optind >= argc) {
				optopt = c;
				return '?';
			}
			optarg = argv[optind++];
		}
		group = NULL;
	}
	return c;
}
