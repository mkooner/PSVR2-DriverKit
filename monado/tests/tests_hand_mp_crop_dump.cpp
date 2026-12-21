// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the MediaPipe crop dump record (hg_mp_crop_dump.hpp): the pinned byte layout
 *         (the C-phase plan's offset table — dataset_build.py parses against the same numbers) and
 *         the stretch-reconstruction formula's edges. The record is the fine-tuning dataset's
 *         harvest unit: the exact uint8 crop the driver fed the model, its contrast-stretch lo/hi
 *         (from which the float input rebuilds bit-identically), and the model's output summaries.
 */
#include "catch_amalgamated.hpp"

#include "hg_mp_crop_dump.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

using namespace xrt::tracking::hand::mercury;

namespace {

struct tmp_file {
	FILE *f = nullptr;
	std::string path;

	tmp_file() {
		char tmpl[] = "/tmp/tests_hand_mp_crop_dump_XXXXXX";
		int fd = mkstemp(tmpl);
		REQUIRE(fd >= 0);
		close(fd);
		path = tmpl;
		f = fopen(path.c_str(), "w+b"); // w+b: the test reads the record back from the same stream
		REQUIRE(f != nullptr);
	}
	~tmp_file() {
		if (f != nullptr) {
			fclose(f);
		}
		remove(path.c_str());
	}
	long size() const {
		fseek(f, 0, SEEK_END);
		long n = ftell(f);
		fseek(f, 0, SEEK_SET);
		return n;
	}
};

mp_crop_record
make_record(std::vector<float> &landmarks, std::vector<float> &world, std::vector<uint8_t> &crop)
{
	mp_crop_record r = {};
	r.ts = 0x0102030405060708LL;
	r.hand = 1;
	r.view = 0;
	r.presence = 0.75f;
	r.handedness = -0.25f;
	r.lo = 13;
	r.hi = 200;
	r.landmarks = landmarks.data();
	r.world = world.data();
	r.crop = crop.data();
	return r;
}

} // namespace

TEST_CASE("record layout: fields land at the pinned offsets")
{
	std::vector<float> landmarks(63), world(63);
	for (int i = 0; i < 63; i++) {
		landmarks[i] = (float)i;
		world[i] = 1000.0f + (float)i;
	}
	std::vector<uint8_t> crop(224 * 224);
	for (size_t i = 0; i < crop.size(); i++) {
		crop[i] = (uint8_t)(i % 256);
	}

	tmp_file tf;
	write_mp_crop_record(tf.f, make_record(landmarks, world, crop));
	fflush(tf.f);

	CHECK(mp_crop_record_size == 50706);
	CHECK(tf.size() == (long)mp_crop_record_size);

	// Magic + version at 0..5.
	char buf[8];
	fread(buf, 1, 4, tf.f);
	CHECK(memcmp(buf, "MPCD", 4) == 0);
	fread(buf, 1, 2, tf.f);
	CHECK((uint16_t)((uint8_t)buf[0] | ((uint8_t)buf[1] << 8)) == 1);
	// ts int64 at 6.
	fread(buf, 1, 8, tf.f);
	int64_t ts = 0;
	memcpy(&ts, buf, 8);
	CHECK(ts == 0x0102030405060708LL);
	// hand at 14, view at 15.
	fread(buf, 1, 1, tf.f);
	CHECK((int8_t)buf[0] == 1);
	fread(buf, 1, 1, tf.f);
	CHECK((int8_t)buf[0] == 0);
	// presence at 16, handedness at 20.
	fread(buf, 1, 4, tf.f);
	float presence = 0;
	memcpy(&presence, buf, 4);
	CHECK(presence == 0.75f);
	fread(buf, 1, 4, tf.f);
	float handedness = 0;
	memcpy(&handedness, buf, 4);
	CHECK(handedness == -0.25f);
	// lo at 24, hi at 25.
	fread(buf, 1, 1, tf.f);
	CHECK((uint8_t)buf[0] == 13);
	fread(buf, 1, 1, tf.f);
	CHECK((uint8_t)buf[0] == 200);
	// landmarks at 26 (63 floats): spot-check landmark 20.
	fseek(tf.f, 26 + 20 * 4, SEEK_SET);
	fread(buf, 1, 4, tf.f);
	float lm20 = 0;
	memcpy(&lm20, buf, 4);
	CHECK(lm20 == 20.0f);
	// world at 278 (63 floats).
	fseek(tf.f, 278, SEEK_SET);
	fread(buf, 1, 4, tf.f);
	float w0 = 0;
	memcpy(&w0, buf, 4);
	CHECK(w0 == 1000.0f);
	// crop at 530, 224*224 bytes: the last byte lands at 50705.
	fseek(tf.f, 50705, SEEK_SET);
	fread(buf, 1, 1, tf.f);
	CHECK((uint8_t)buf[0] == (uint8_t)((224 * 224 - 1) % 256));
}

TEST_CASE("two records concatenate with no padding")
{
	std::vector<float> landmarks(63, 0.0f), world(63, 0.0f);
	std::vector<uint8_t> crop(224 * 224, 7);
	tmp_file tf;
	write_mp_crop_record(tf.f, make_record(landmarks, world, crop));
	write_mp_crop_record(tf.f, make_record(landmarks, world, crop));
	fflush(tf.f);
	CHECK(tf.size() == 2 * (long)mp_crop_record_size);
	fseek(tf.f, (long)mp_crop_record_size, SEEK_SET);
	char magic[4];
	fread(magic, 1, 4, tf.f);
	CHECK(memcmp(magic, "MPCD", 4) == 0);
}

TEST_CASE("stretch reconstruction: the hi==lo edge cannot divide by zero, and the formula matches the driver")
{
	// hg_model.cpp's stretch block: scale = 1/fmaxf(hi-lo, 1) — a reciprocal multiply, not a
	// divide — then clamp((px-lo)*scale, 0, 1).
	CHECK(mp_crop_stretch_value(42, 42, 42) == 0.0f);   // uniform crop: scale 1, delta 0
	CHECK(mp_crop_stretch_value(128, 0, 255) == Catch::Approx(128.0f / 255.0f).margin(1e-6f));
	CHECK(mp_crop_stretch_value(255, 0, 255) == 1.0f);
	CHECK(mp_crop_stretch_value(0, 0, 255) == 0.0f);
	CHECK(mp_crop_stretch_value(0, 10, 200) == 0.0f);   // below lo: clamped
	CHECK(mp_crop_stretch_value(150, 100, 50) == 1.0f); // inverted range: scale 1, delta +50, clamped high
	CHECK(mp_crop_stretch_value(50, 100, 50) == 0.0f);  // inverted range, px below lo: clamped low
}