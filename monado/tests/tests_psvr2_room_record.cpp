// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  PS VR2: the short room recording (psvr2_room_record.h).
 */

#include "catch_amalgamated.hpp"

#include "psvr2_room_record.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static std::vector<uint8_t>
read_all(const std::string &path)
{
	std::vector<uint8_t> v;
	FILE *f = fopen(path.c_str(), "rb");
	if (f != NULL) {
		uint8_t b[65536];
		size_t n;
		while ((n = fread(b, 1, sizeof(b), f)) > 0) {
			v.insert(v.end(), b, b + n);
		}
		fclose(f);
	}
	return v;
}

TEST_CASE("psvr2_room_record: from the first picture, for its length, everything in order")
{
	const std::string path = "psvr2_room_record_test.bin";
	psvr2_room_record *r = psvr2_room_record_create(path.c_str(), 1.0f);
	REQUIRE(r != NULL);
	std::vector<uint8_t> picture(1000);
	const int64_t s = 1000000000;
	uint32_t n = 7;
	psvr2_room_record_push(r, PSVR2_ROOM_RECORD_IMU, s, &n, 4, NULL, 0); // before the first picture
	for (int i = 0; i < 20; i++) {
		std::memset(picture.data(), i, picture.size());
		const bool going =
		    psvr2_room_record_push(r, PSVR2_ROOM_RECORD_PICTURE, 2 * s + i * s / 10, &i, 4, picture.data(), picture.size());
		CHECK(going == (i <= 10));
	}
	psvr2_room_record_destroy(&r);
	CHECK(r == NULL);

	const std::vector<uint8_t> v = read_all(path);
	REQUIRE(v.size() == 8 + 11 * (16 + 1004));
	CHECK(std::memcmp(v.data(), "PV2R", 4) == 0);
	for (int i = 0; i <= 10; i++) {
		const uint8_t *p = v.data() + 8 + (size_t)i * 1020;
		uint32_t head[2];
		int32_t k;
		std::memcpy(head, p, 8);
		std::memcpy(&k, p + 16, 4);
		CHECK(head[0] == PSVR2_ROOM_RECORD_PICTURE);
		CHECK(head[1] == 1004);
		CHECK(k == i);
		CHECK(p[1019] == i);
	}
	std::remove(path.c_str());
}

TEST_CASE("psvr2_room_record: gives up instead of piling up")
{
	const std::string path = "psvr2_room_record_full.bin";
	psvr2_room_record *r = psvr2_room_record_create(path.c_str(), 60.0f);
	REQUIRE(r != NULL);
	// More at once than there's room for, as when the drive stands still.
	std::vector<uint8_t> big(4 * 1024 * 1024);
	CHECK_FALSE(psvr2_room_record_push(r, PSVR2_ROOM_RECORD_PICTURE, 1, big.data(), big.size(), NULL, 0));
	CHECK_FALSE(psvr2_room_record_push(r, PSVR2_ROOM_RECORD_PICTURE, 2, big.data(), 10, NULL, 0));
	psvr2_room_record_destroy(&r);
	CHECK(read_all(path).size() == 8);
	std::remove(path.c_str());
}
