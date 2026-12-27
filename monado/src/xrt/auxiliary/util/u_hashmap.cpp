// Copyright 2019, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Hashmap for integer values header.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Korcan Hussein <korcan.hussein@collabora.com>
 * @ingroup aux_util
 */

#include "util/u_hashmap.h"
#include "util/u_catch_guard.hpp"

#include <unordered_map>


/*
 *
 * Private structs and defines.
 *
 */

struct u_hashmap_int
{
	std::unordered_map<uint64_t, void *> map = {};
};


/*
 *
 * "Exported" functions.
 *
 */

extern "C" int
u_hashmap_int_create(struct u_hashmap_int **out_hashmap_int)
try {
	auto *hs = new u_hashmap_int;
	*out_hashmap_int = hs;
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashmap_int_destroy(struct u_hashmap_int **hmi)
try {
	delete *hmi;
	*hmi = NULL;
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

int
u_hashmap_int_find(struct u_hashmap_int *hmi, uint64_t key, void **out_item)
try {
	auto search = hmi->map.find(key);

	if (search != hmi->map.end()) {
		*out_item = search->second;
		return 0;
	}
	return -1;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashmap_int_insert(struct u_hashmap_int *hmi, uint64_t key, void *value)
try {
	hmi->map[key] = value;
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashmap_int_erase(struct u_hashmap_int *hmi, uint64_t key)
try {
	hmi->map.erase(key);
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

bool
u_hashmap_int_empty(const struct u_hashmap_int *hmi)
try {
	return hmi->map.empty();
}
U_CATCH_GUARDS_WITH_RETURN(true)

void
u_hashmap_int_for_each(const struct u_hashmap_int *hmi, u_hashmap_int_foreach_callback cb, void *priv_ctx)
try {
	if (hmi == NULL || cb == NULL)
		return;
	for (const auto &keyval : hmi->map) {
		cb(keyval.first, keyval.second, priv_ctx);
	}
}
U_CATCH_GUARDS_VOID

extern "C" void
u_hashmap_int_clear_and_call_for_each(struct u_hashmap_int *hmi, u_hashmap_int_callback cb, void *priv)
try {
	decltype(hmi->map) tmp;
	tmp.swap(hmi->map);

	for (auto &n : tmp) {
		cb(n.second, priv);
	}
}
U_CATCH_GUARDS_VOID
