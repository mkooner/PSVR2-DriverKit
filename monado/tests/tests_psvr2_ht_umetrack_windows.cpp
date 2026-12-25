// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: UmeTrack's start when the driver can't calculate the picture network itself.
 *
 * With files that aren't models at all: what is shown is that the start ends with an error and not the program, and that
 * onnxruntime was asked. Not that onnxruntime then does the work: that takes the real models, which tests don't have.
 */
#include "xrt/xrt_windows.h"

#include "psvr2_ht_umetrack.h"

#include "util/u_logging.h"

#include "catch_amalgamated.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

static void
keep_log(const char *, int, const char *, enum u_logging_level, const char *format, va_list args, void *data)
{
	char line[1024];
	vsnprintf(line, sizeof(line), format, args);
	*static_cast<std::string *>(data) += std::string(line) + "\n";
}

TEST_CASE("UmeTrack: models that are broken end the start, not the program, after onnxruntime was asked too")
{
	char temp[MAX_PATH] = "";
	REQUIRE(GetTempPathA(sizeof(temp), temp) != 0);
	const std::string dir = std::string(temp) + "psvr2-ut-models-" + std::to_string(GetCurrentProcessId());
	REQUIRE(CreateDirectoryA(dir.c_str(), nullptr));
	const char *const names[] = {"backbone.onnx",      "fusion_multiv.onnx",    "fusion_singlev.onnx", "temporal_step.onnx",
	                             "regressor_k.onnx",   "skeleton_encoder.onnx", "regressor_u.onnx",    "skinning_reference.onnx"};
	for (const char *name : names) {
		std::ofstream(dir + "/" + name) << "no model";
	}
	CHECK(psvr2_ht_ut_models_present(dir.c_str()));

	std::string log;
	REQUIRE(_putenv_s("XRT_LOG", "info") == 0); // read at the first line; those looked for here are of that level
	u_log_set_sink(keep_log, &log);
	// Neither can read this file. An old processor (no AVX2 or FMA) takes the same way with the real one.
	struct psvr2_ht_ut *ut = psvr2_ht_ut_create(dir.c_str(), 1, U_LOGGING_INFO);
	u_log_set_sink(nullptr, nullptr);
	CHECK(ut == nullptr);
	psvr2_ht_ut_destroy(ut);
	INFO(log);
	CHECK(log.find("the picture network is calculated by onnxruntime: ") != std::string::npos);
	CHECK(log.find("could not load the models from") != std::string::npos);

	for (const char *name : names) {
		DeleteFileA((dir + "/" + name).c_str());
	}
	RemoveDirectoryA(dir.c_str());
}
