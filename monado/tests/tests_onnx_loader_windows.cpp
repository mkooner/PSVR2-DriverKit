// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: which onnxruntime.dll hand tracking gets. As in SteamVR: a program with a wrong one beside it (and
 *         Windows' own old one in System32) loads our DLL from another folder, which has the right one beside it.
 */
#include "xrt/xrt_windows.h"

#include "catch_amalgamated.hpp"

#include <algorithm>
#include <filesystem>
#include <string>

namespace {

//! What the program says; its exit code in @p code.
std::string
run(const std::string &program, const std::string &plugin, const std::string &model, int *code)
{
	const std::string line = "\"\"" + program + "\" \"" + plugin + "\" \"" + model + "\"\"";
	FILE *f = _popen(line.c_str(), "r");
	REQUIRE(f != nullptr);
	std::string out;
	char b[1024];
	while (fgets(b, sizeof(b), f) != nullptr) {
		out += b;
	}
	*code = _pclose(f);
	std::replace(out.begin(), out.end(), '\\', '/');
	return out;
}

const std::string kFolder = ONNX_LOADER_FOLDER; // host.exe, the wrong onnxruntime.dll
const std::string kModel = ONNX_LOADER_MODEL;

} // namespace

TEST_CASE("onnxruntime: the driver DLL gets the one beside it, not the program's and not Windows'")
{
	int code = -1;
	const std::string out = run(kFolder + "/host.exe", kFolder + "/plugin/probe.dll", kModel, &code);
	INFO(out);
	CHECK(code == 0);
	CHECK(out.find("onnxruntime 1.32.0 loaded (") != std::string::npos);
	CHECK(out.find("/plugin/onnxruntime.dll)") != std::string::npos);
	CHECK(out.find("model open") != std::string::npos);
}

TEST_CASE("onnxruntime: without one beside the DLL it's found by name, as before")
{
	// This test can only tell because the wrong one is what the name gives here: it comes before System32.
	int code = -1;
	const std::string out = run(kFolder + "/host.exe", kFolder + "/bare/probe.dll", kModel, &code);
	INFO(out);
	CHECK(code != 0);
	CHECK(out.find("1.1.0-wrong at onnxruntime.dll") != std::string::npos);
}

TEST_CASE("onnxruntime: a program with the code in itself gets the one beside it, as monado-service")
{
	int code = -1;
	const std::string out = run(kFolder + "/plugin/host.exe", "-", kModel, &code);
	INFO(out);
	CHECK(code == 0);
	CHECK(out.find("onnxruntime 1.32.0 loaded (") != std::string::npos);
	CHECK(out.find("/plugin/onnxruntime.dll)") != std::string::npos);
}

TEST_CASE("onnxruntime: a model in a folder with letters outside ASCII")
{
	if (GetACP() != 1252) {
		SKIP("made for the western code page");
	}
	const std::string dir = "Jos\xe9";
	std::filesystem::create_directory(dir);
	std::filesystem::copy_file(kModel, dir + "/model.onnx", std::filesystem::copy_options::overwrite_existing);
	int code = -1;
	const std::string out = run(kFolder + "/host.exe", kFolder + "/plugin/probe.dll", dir + "/model.onnx", &code);
	INFO(out);
	CHECK(code == 0);
	CHECK(out.find("model open") != std::string::npos);
}
