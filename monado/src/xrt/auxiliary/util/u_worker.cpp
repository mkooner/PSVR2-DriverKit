// Copyright 2022, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  C++ wrappers for workers.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 *
 * @ingroup aux_util
 */

#include "util/u_worker.hpp"
#include "util/u_catch_guard.hpp"

#include <utility>


void
xrt::auxiliary::util::TaskCollection::cCallback(void *data_ptr)
try {
	auto &slot = *static_cast<Functor *>(data_ptr);
	Functor f = std::move(slot);
	slot = nullptr;
	f();
}
U_CATCH_GUARDS_VOID
