// Copyright (c) 2026 Andrey Gerasimov
// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>
static int checks, failures;
#define CHECK(x)                                                                                                       \
	do {                                                                                                           \
		checks++;                                                                                              \
		if (!(x)) {                                                                                            \
			failures++;                                                                                    \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                   \
		}                                                                                                      \
	} while (0)
#define CHECK_DONE(name) (printf("%s: %d checks, %d failed\n", name, checks, failures), failures != 0)
