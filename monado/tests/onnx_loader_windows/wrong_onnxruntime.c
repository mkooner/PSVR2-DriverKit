// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  For tests_onnx_loader_windows: an onnxruntime.dll that is in the way. It says who it is and offers nothing.
 */
#include <stdint.h>
#include <stddef.h>

struct base
{
	const void *(__stdcall *get_api)(uint32_t version);
	const char *(__stdcall *get_version)(void);
};

static const void *__stdcall
get_api(uint32_t version)
{
	(void)version;
	return NULL;
}

static const char *__stdcall
get_version(void)
{
	return "1.1.0-wrong";
}

__declspec(dllexport) const struct base *
OrtGetApiBase(void)
{
	static const struct base b = {get_api, get_version};
	return &b;
}
