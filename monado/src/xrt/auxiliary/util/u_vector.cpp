// Copyright 2022, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Expose std::vector to C
 * @author Mateo de Mayo <mateo.demayo@collabora.com>
 * @ingroup aux_util
 */

#include "u_vector.h"
#include "util/u_catch_guard.hpp"

#include <vector>

using std::vector;

#define U_VECTOR_IMPLEMENTATION(TYPE)                                                                                  \
	u_vector_##TYPE u_vector_##TYPE##_create()                                                                     \
	try {                                                                                                          \
		u_vector_##TYPE uv{new vector<TYPE>};                                                                  \
		return uv;                                                                                             \
	}                                                                                                              \
	U_CATCH_GUARDS_WITH_RETURN(u_vector_##TYPE{nullptr})                                                           \
                                                                                                                       \
	void u_vector_##TYPE##_push_back(u_vector_##TYPE uv, TYPE e)                                                   \
	try {                                                                                                          \
		vector<TYPE> *v = static_cast<vector<TYPE> *>(uv.ptr);                                                 \
		v->push_back(e);                                                                                       \
	}                                                                                                              \
	U_CATCH_GUARDS_VOID                                                                                            \
                                                                                                                       \
	TYPE u_vector_##TYPE##_at(u_vector_##TYPE uv, size_t i)                                                        \
	try {                                                                                                          \
		vector<TYPE> *v = static_cast<vector<TYPE> *>(uv.ptr);                                                 \
		return v->at(i);                                                                                       \
	}                                                                                                              \
	U_CATCH_GUARDS_WITH_RETURN(TYPE{})                                                                             \
                                                                                                                       \
	void u_vector_##TYPE##_destroy(u_vector_##TYPE *uv)                                                            \
	try {                                                                                                          \
		vector<TYPE> *v = static_cast<vector<TYPE> *>(uv->ptr);                                                \
		delete v;                                                                                              \
		uv->ptr = nullptr;                                                                                     \
	}                                                                                                              \
	U_CATCH_GUARDS_VOID

extern "C" {
U_VECTOR_IMPLEMENTATION(int)
U_VECTOR_IMPLEMENTATION(float)
}
