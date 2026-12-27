// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Transparent hash and map alias for std::string_view lookups.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 *
 * @ingroup aux_util
 */

#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace xrt::auxiliary::util {

/*!
 * Transparent hash for `std::string_view`, so lookups with
 * `std::string_view` or `const char *` do not construct a `std::string`.
 *
 * @ingroup aux_util
 */
struct StringViewHash
{
	using is_transparent = void;

	std::size_t
	operator()(std::string_view str) const noexcept
	{
		return std::hash<std::string_view>{}(str);
	}
};

/*!
 * `std::unordered_map` keyed by `std::string` with transparent lookup, so
 * lookups with `std::string_view` or `const char *` do not construct a
 * `std::string`.
 *
 * @ingroup aux_util
 */
template <typename T> using StringMap = std::unordered_map<std::string, T, StringViewHash, std::equal_to<>>;

} // namespace xrt::auxiliary::util