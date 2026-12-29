// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  macOS, tests only: pretend Sense controllers and bare hands, see the header.
 * @ingroup xrt_iface
 */

#include "macos_test_hands.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"
#include "os/os_time.h"
#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_hand_simulation.h"
#include "util/u_logging.h"

#include <stdio.h>
#include <string.h>

DEBUG_GET_ONCE_OPTION(test_hands, "XRT_MACOS_TEST_HANDS", NULL)

#define MOVES_NS (10LL * U_TIME_1S_IN_NS)
#define TURN_NS (12LL * U_TIME_1S_IN_NS)

enum
{
	INPUT_GRIP,
	INPUT_AIM,
	INPUT_JOINTS,
	INPUT_COUNT,
};

struct test_hand
{
	struct xrt_device base;
	bool right;
	int64_t start_ns;
	int64_t hand_from_ns; //!< since the start: a controller before, a bare hand after
};

static struct test_hand *
test_hand(struct xrt_device *xdev)
{
	return (struct test_hand *)xdev;
}

static bool
is_hand(const struct test_hand *th, int64_t at_ns)
{
	return at_ns - th->start_ns >= th->hand_from_ns;
}

static void
place(const struct test_hand *th, int64_t at_ns, struct xrt_space_relation *out)
{
	const int64_t t_ns = CLAMP(at_ns - th->start_ns, 0, MOVES_NS);
	// Up and down once in 5 s, 10 cm each way.
	const float up = 0.10f * sinf((float)(time_ns_to_s(t_ns) * 2.0 * M_PI / 5.0));

	U_ZERO(out);
	out->pose.position = (struct xrt_vec3){th->right ? 0.15f : -0.15f, -0.10f + up, -0.45f};
	const struct xrt_vec3 x = XRT_VEC3_UNIT_X;
	math_quat_from_angle_vector(0.5f, &x, &out->pose.orientation);
	out->relation_flags = XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
	                      XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT;
}

static xrt_result_t
test_hand_update_inputs(struct xrt_device *xdev)
{
	struct test_hand *th = test_hand(xdev);
	const int64_t now_ns = os_monotonic_get_ns();
	for (uint32_t i = 0; i < INPUT_COUNT; i++) {
		xdev->inputs[i].timestamp = now_ns;
		xdev->inputs[i].active = (i == INPUT_JOINTS) == is_hand(th, now_ns);
	}
	return XRT_SUCCESS;
}

static xrt_result_t
test_hand_get_tracked_pose(struct xrt_device *xdev,
                           enum xrt_input_name name,
                           int64_t at_timestamp_ns,
                           struct xrt_space_relation *out_relation)
{
	struct test_hand *th = test_hand(xdev);
	if (name != XRT_INPUT_PSSENSE_GRIP_POSE && name != XRT_INPUT_PSSENSE_AIM_POSE) {
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}
	if (is_hand(th, at_timestamp_ns)) {
		U_ZERO(out_relation);
		out_relation->pose.orientation.w = 1;
		return XRT_SUCCESS;
	}
	place(th, at_timestamp_ns, out_relation);
	return XRT_SUCCESS;
}

static xrt_result_t
test_hand_get_hand_tracking(struct xrt_device *xdev,
                            enum xrt_input_name name,
                            int64_t desired_timestamp_ns,
                            struct xrt_hand_joint_set *out_value,
                            int64_t *out_timestamp_ns)
{
	struct test_hand *th = test_hand(xdev);
	if (name != xdev->inputs[INPUT_JOINTS].name) {
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}
	*out_timestamp_ns = desired_timestamp_ns;
	U_ZERO(out_value);
	if (!is_hand(th, desired_timestamp_ns)) {
		return XRT_SUCCESS; // it holds the controller
	}
	struct xrt_space_relation wrist;
	place(th, desired_timestamp_ns, &wrist);
	const struct u_hand_tracking_curl_values open = {
	    .little = 0.2f, .ring = 0.2f, .middle = 0.15f, .index = 0.1f, .thumb = 0.1f};
	u_hand_sim_simulate_for_valve_index_knuckles(&open, th->right ? XRT_HAND_RIGHT : XRT_HAND_LEFT, &wrist, out_value);
	out_value->is_active = true;
	return XRT_SUCCESS;
}

static void
test_hand_destroy(struct xrt_device *xdev)
{
	u_device_free(xdev);
}

bool
macos_test_hands_create(struct xrt_tracking_origin *origin, struct xrt_device *out_sides[2])
{
	const char *mode = debug_get_option_test_hands();
	if (mode == NULL) {
		return false;
	}
	int64_t hand_from_ns = 0;
	if (strcmp(mode, "controllers") == 0) {
		hand_from_ns = INT64_MAX;
	} else if (strcmp(mode, "turns") == 0) {
		hand_from_ns = TURN_NS;
	} else if (strcmp(mode, "hands") != 0) {
		U_LOG_E("XRT_MACOS_TEST_HANDS=%s: controllers, hands or turns", mode);
		return false;
	}
	const int64_t now_ns = os_monotonic_get_ns();
	for (int i = 0; i < 2; i++) {
		struct test_hand *th = U_DEVICE_ALLOCATE(struct test_hand, U_DEVICE_ALLOC_NO_FLAGS, INPUT_COUNT, 0);
		th->right = i == 1;
		th->start_ns = now_ns;
		th->hand_from_ns = hand_from_ns;
		struct xrt_device *xdev = &th->base;
		u_device_populate_function_pointers(xdev, test_hand_get_tracked_pose, test_hand_destroy);
		xdev->update_inputs = test_hand_update_inputs;
		xdev->get_hand_tracking = test_hand_get_hand_tracking;
		xdev->name = XRT_DEVICE_PSSENSE;
		xdev->device_type = i == 0 ? XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER : XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER;
		xdev->tracking_origin = origin;
		xdev->supported.orientation_tracking = true;
		xdev->supported.position_tracking = true;
		xdev->supported.hand_tracking = true;
		xdev->inputs[INPUT_GRIP].name = XRT_INPUT_PSSENSE_GRIP_POSE;
		xdev->inputs[INPUT_AIM].name = XRT_INPUT_PSSENSE_AIM_POSE;
		xdev->inputs[INPUT_JOINTS].name = i == 0 ? XRT_INPUT_HT_UNOBSTRUCTED_LEFT : XRT_INPUT_HT_UNOBSTRUCTED_RIGHT;
		snprintf(xdev->str, sizeof(xdev->str), "Pretend %s hand (test)", i == 0 ? "left" : "right");
		snprintf(xdev->serial, sizeof(xdev->serial), "PRETEND-%s", i == 0 ? "LEFT" : "RIGHT");
		test_hand_update_inputs(xdev);
		out_sides[i] = xdev;
	}
	U_LOG_W("XRT_MACOS_TEST_HANDS=%s: pretend controllers and hands (tests)", mode);
	return true;
}
