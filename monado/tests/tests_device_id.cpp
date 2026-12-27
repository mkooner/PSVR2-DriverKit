// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Tests for util/u_device_id.h
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 */

#include "xrt/xrt_device.h"

#include "util/u_device_id.h"
#include "util/u_misc.h"

#include "catch_amalgamated.hpp"


TEST_CASE("generate_and_assign")
{
	xrt_device_id a = u_device_id_generate();
	xrt_device_id b = u_device_id_generate();

	CHECK(a.val != 0);
	CHECK(b.val != 0);
	CHECK(a.val != b.val);

	xrt_device xdev = {};
	u_device_id_assign(&xdev);
	CHECK(xdev.id.val != 0);
	CHECK(xdev.id.val != a.val);
	CHECK(xdev.id.val != b.val);
}

TEST_CASE("check_xdev")
{
	xrt_device with_id = {};
	u_device_id_assign(&with_id);

	u_device_id_check_xdev(&with_id);
	u_device_id_check_xdev(nullptr);
}

TEST_CASE("check_xdevs")
{
	xrt_device a = {};
	xrt_device b = {};
	u_device_id_assign(&a);
	u_device_id_assign(&b);

	xrt_device *xdevs[] = {&a, nullptr, &b};
	u_device_id_check_xdevs(xdevs, ARRAY_SIZE(xdevs));
	u_device_id_check_xdevs(nullptr, 0);
}