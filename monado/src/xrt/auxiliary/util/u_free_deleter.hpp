// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A small C++ deleter for memory allocated with malloc/calloc.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 *
 * @ingroup aux_util
 */

#pragma once

#include <cstdlib>

namespace xrt::auxiliary::util {

/*!
 * Stateless deleter for memory allocated with `malloc`/`calloc`, intended for
 * use with `std::unique_ptr<T, xrt::auxiliary::util::FreeDeleter>`.
 *
 * @ingroup aux_util
 */
struct FreeDeleter
{
	void
	operator()(void *p) const noexcept
	{
		std::free(p);
	}
};

} // namespace xrt::auxiliary::util