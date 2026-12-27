// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Catch guards for C entry points implemented in C++.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup aux_util
 */

#pragma once

#include "xrt/xrt_results.h"
#include "util/u_logging.h"
#include <exception>


#define U_CATCH_GUARDS_WITH_RETURN(...)                                                                                \
	catch (const std::exception &u_catch_guard_e)                                                                  \
	{                                                                                                              \
		U_LOG_E("Uncaught C++ exception: %s", u_catch_guard_e.what());                                         \
		return __VA_ARGS__;                                                                                    \
	}                                                                                                              \
	catch (...)                                                                                                    \
	{                                                                                                              \
		U_LOG_E("Uncaught unknown C++ exception");                                                             \
		return __VA_ARGS__;                                                                                    \
	}

#define U_CATCH_GUARDS_VOID U_CATCH_GUARDS_WITH_RETURN()
#define U_CATCH_GUARDS U_CATCH_GUARDS_WITH_RETURN(XRT_ERROR_UNCAUGHT_EXCEPTION)
