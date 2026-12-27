// Copyright 2019-2020, Collabora, Ltd.
// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Hashset struct header.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup aux_util
 */

#include "util/u_misc.h"
#include "util/u_hashset.h"
#include "util/u_free_deleter.hpp"
#include "util/u_string_view_hash.hpp"
#include "util/u_catch_guard.hpp"

#include <cstring>
#include <memory>
#include <string>
#include <string_view>


/*
 *
 * Private structs and defines.
 *
 */

struct u_hashset
{
	xrt::auxiliary::util::StringMap<struct u_hashset_item *> map = {};
};


/*
 *
 * "Exported" functions.
 *
 */

extern "C" int
u_hashset_create(struct u_hashset **out_hashset)
try {
	auto *hs = new u_hashset;
	*out_hashset = hs;
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_destroy(struct u_hashset **hs)
try {
	delete *hs;
	*hs = NULL;
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_find_str(struct u_hashset *hs, const char *str, size_t length, struct u_hashset_item **out_item)
try {
	auto search = hs->map.find(std::string_view(str, length));

	if (search != hs->map.end()) {
		*out_item = search->second;
		return 0;
	}
	return -1;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_find_c_str(struct u_hashset *hs, const char *c_str, struct u_hashset_item **out_item)
try {
	size_t length = strlen(c_str);
	return u_hashset_find_str(hs, c_str, length, out_item);
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_insert_item(struct u_hashset *hs, struct u_hashset_item *item)
try {
	std::string key = std::string(item->c_str(), item->length);
	hs->map[key] = item;
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_create_and_insert_str(struct u_hashset *hs, const char *str, size_t length, struct u_hashset_item **out_item)
try {
	struct u_hashset_item *unused = NULL;
	size_t size = 0;
	int ret;

	ret = u_hashset_find_str(hs, str, length, &unused);
	if (ret >= 0) {
		return -1;
	}

	size += sizeof(struct u_hashset_item); // Hashset item.
	size += length;                        // String.
	size += 1;                             // Null terminate it.

	// Now allocate and setup the path.
	std::unique_ptr<struct u_hashset_item, xrt::auxiliary::util::FreeDeleter> item(
	    U_CALLOC_WITH_CAST(struct u_hashset_item, size));
	if (!item) {
		return -1;
	}

	item->length = length;
	// Yes a const cast! D:
	char *store = const_cast<char *>(item->c_str());
	for (size_t i = 0; i < length; i++) {
		store[i] = str[i];
	}
	store[length] = '\0';

	std::string key = std::string(item->c_str(), item->length);
	hs->map[key] = item.get();

	*out_item = item.release();

	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_create_and_insert_str_c(struct u_hashset *hs, const char *c_str, struct u_hashset_item **out_item)
try {
	size_t length = strlen(c_str);
	return u_hashset_create_and_insert_str(hs, c_str, length, out_item);
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_erase_item(struct u_hashset *hs, struct u_hashset_item *item)
try {
	return u_hashset_erase_str(hs, item->c_str(), item->length);
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_erase_str(struct u_hashset *hs, const char *str, size_t length)
try {
	auto it = hs->map.find(std::string_view(str, length));
	if (it != hs->map.end()) {
		hs->map.erase(it);
	}
	return 0;
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" int
u_hashset_erase_c_str(struct u_hashset *hs, const char *c_str)
try {
	size_t length = strlen(c_str);
	return u_hashset_erase_str(hs, c_str, length);
}
U_CATCH_GUARDS_WITH_RETURN(-1)

extern "C" void
u_hashset_clear_and_call_for_each(struct u_hashset *hs, u_hashset_callback cb, void *priv)
try {
	decltype(hs->map) tmp;
	tmp.swap(hs->map);

	for (auto &n : tmp) {
		cb(n.second, priv);
	}
}
U_CATCH_GUARDS_VOID
