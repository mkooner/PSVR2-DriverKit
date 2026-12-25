// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  For tests_onnx_loader_windows: opens a model with aux_onnx, as hand tracking does. Built into a DLL, as our SteamVR
 *         driver, and into a program, as monado-service.
 */
#include "onnx/onnx_wrapper.hpp"
#include "util/u_logging.h"

#include <cstdarg>
#include <cstdio>
#include <exception>
#include <string>

static void
print(const char *, int, const char *, enum u_logging_level, const char *format, va_list args, void *)
{
	vprintf(format, args);
	putchar('\n');
}

extern "C" __declspec(dllexport) int
open_model(const char *model)
{
	u_log_set_sink(print, nullptr);
	int result = 1;
	try {
		xrt::auxiliary::onnx::OnnxWrapper w(U_LOGGING_INFO, model, "test", 1);
		puts("model open");
		result = 0;
	} catch (const std::exception &e) {
		printf("failed: %s\n", e.what());
	}
	u_log_set_sink(nullptr, nullptr);
	fflush(stdout);
	return result;
}
