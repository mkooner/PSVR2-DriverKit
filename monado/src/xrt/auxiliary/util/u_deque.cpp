// Copyright 2022, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Expose std::deque to C
 * @author Mateo de Mayo <mateo.demayo@collabora.com>
 * @ingroup aux_util
 */

#include "u_deque.h"
#include "util/u_time.h"
#include "util/u_catch_guard.hpp"

#include <deque>

using std::deque;

#define U_DEQUE_IMPLEMENTATION(TYPE)                                                                                   \
	u_deque_##TYPE u_deque_##TYPE##_create()                                                                       \
	try {                                                                                                          \
		u_deque_##TYPE ud{new deque<TYPE>};                                                                    \
		return ud;                                                                                             \
	}                                                                                                              \
	U_CATCH_GUARDS_WITH_RETURN(u_deque_##TYPE{nullptr})                                                            \
                                                                                                                       \
	void u_deque_##TYPE##_push_back(u_deque_##TYPE ud, TYPE e)                                                     \
	try {                                                                                                          \
		deque<TYPE> *d = static_cast<deque<TYPE> *>(ud.ptr);                                                   \
		d->push_back(e);                                                                                       \
	}                                                                                                              \
	U_CATCH_GUARDS_VOID                                                                                            \
                                                                                                                       \
	bool u_deque_##TYPE##_pop_front(u_deque_##TYPE ud, TYPE *e)                                                    \
	try {                                                                                                          \
		deque<TYPE> *d = static_cast<deque<TYPE> *>(ud.ptr);                                                   \
		bool pop = !d->empty();                                                                                \
		if (pop) {                                                                                             \
			*e = d->front();                                                                               \
			d->erase(d->begin());                                                                          \
		}                                                                                                      \
		return pop;                                                                                            \
	}                                                                                                              \
	U_CATCH_GUARDS_WITH_RETURN(false)                                                                              \
                                                                                                                       \
	TYPE u_deque_##TYPE##_at(u_deque_##TYPE ud, size_t i)                                                          \
	try {                                                                                                          \
		deque<TYPE> *d = static_cast<deque<TYPE> *>(ud.ptr);                                                   \
		return d->at(i);                                                                                       \
	}                                                                                                              \
	U_CATCH_GUARDS_WITH_RETURN(TYPE{})                                                                             \
                                                                                                                       \
	size_t u_deque_##TYPE##_size(u_deque_##TYPE ud)                                                                \
	try {                                                                                                          \
		deque<TYPE> *d = static_cast<deque<TYPE> *>(ud.ptr);                                                   \
		return d->size();                                                                                      \
	}                                                                                                              \
	U_CATCH_GUARDS_WITH_RETURN(0)                                                                                  \
                                                                                                                       \
	void u_deque_##TYPE##_destroy(u_deque_##TYPE *ud)                                                              \
	try {                                                                                                          \
		deque<TYPE> *d = static_cast<deque<TYPE> *>(ud->ptr);                                                  \
		delete d;                                                                                              \
		ud->ptr = nullptr;                                                                                     \
	}                                                                                                              \
	U_CATCH_GUARDS_VOID

extern "C" {
U_DEQUE_IMPLEMENTATION(timepoint_ns)
}
