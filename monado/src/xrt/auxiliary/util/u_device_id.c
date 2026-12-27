// Copyright 2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Generator for per-process unique @ref xrt_device_id values.
 * @author Jakob Bornecrantz <tbornecrantz@nvidia.com>
 * @ingroup aux_util
 */

#include "util/u_device_id.h"
#include "util/u_limited_unique_id.h"
#include "util/u_logging.h"
#include "util/u_pretty_print.h"

#include <assert.h>
#include <stdbool.h>


static bool
is_missing_id(const struct xrt_device *xdev)
{
	return xdev != NULL && xdev->id.val == 0;
}


/*
 *
 * 'Exported' functions.
 *
 */

struct xrt_device_id
u_device_id_generate(void)
{
	/*
	 * The xrt_limited_unique_id only guartantees that it is unique within
	 * one process, that's its limitation. Device IDs are only generated
	 * in one process, either the service for out-of-processs  or the app
	 * for in-process mode. That's the rule for xrt_device_id which makes
	 * this is safe to use here. And also makes device IDs unique with any
	 * other uses of limited unique id, or using it to generate an ID.
	 */
	return XRT_C11_COMPOUND(struct xrt_device_id){
	    .val = u_limited_unique_id_get().data,
	};
}

void
u_device_id_assign(struct xrt_device *xdev)
{
	xdev->id = u_device_id_generate();
}

void
u_device_id_check_xdev(const struct xrt_device *xdev)
{
	if (!is_missing_id(xdev)) {
		return;
	}

	U_LOG_E("Device '%s' has no ID!", xdev->str);
	assert(false && "Device has no ID");
}

void
u_device_id_check_xdevs(struct xrt_device *const *xdevs, size_t xdev_count)
{
	if (xdevs == NULL && xdev_count > 0) {
		U_LOG_E("Got a NULL xdevs array with a count of %zu!", xdev_count);
		assert(false && "xdevs is NULL but xdev_count is not zero");
		return;
	}

	bool all_ok = true;
	for (size_t i = 0; i < xdev_count; i++) {
		if (is_missing_id(xdevs[i])) {
			all_ok = false;
			break;
		}
	}

	if (all_ok) {
		return;
	}

	struct u_pp_sink_stack_only sink;
	u_pp_delegate_t dg = u_pp_sink_stack_only_init(&sink);

	u_pp(dg, "Devices without an ID:");

	for (size_t i = 0; i < xdev_count; i++) {
		struct xrt_device *xdev = xdevs[i];
		if (!is_missing_id(xdev)) {
			continue;
		}

		u_pp(dg, "\n\t'%s'", xdev->str);
	}

	U_LOG_E("%s", sink.buffer);
	assert(false && "Devices without an ID");
}
