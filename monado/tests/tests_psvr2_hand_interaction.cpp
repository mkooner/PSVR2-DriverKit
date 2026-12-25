// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief The bare hands' OpenXR devices (psvr2_hand_interaction) on a fake hand tracker: gestures, poses, lost hands.
 */
#include "catch_amalgamated.hpp"

#include "xrt/xrt_config_build.h"
#include "xrt/xrt_device.h"
#include "os/os_time.h"
#include "util/u_device.h"
#include "ht_ctrl_emu/ht_ctrl_emu_interface.h"
#include "psvr2/psvr2_hand_interaction.h"
#include "ovrn_gesture_state.hpp"
#include "hg_gesture_geometry.hpp"

#ifdef XRT_FEATURE_OPENXR
#include "xrt/xrt_instance.h"
#include "xrt/xrt_system.h"
#include "xrt/xrt_compositor.h"
#include "b_app_policy.h"
#include "b_space_overseer.h"
#include "b_system.h"
#include "b_system_devices.h"
#include "oxr/oxr_api_funcs.h"
#endif

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
	#include <cerrno>
	// The Windows CRT has no POSIX setenv/unsetenv. Rig() below configures the
	// environment exactly as psvr2_hand_tracking.c does on Linux (built-in gesture
	// rules via XDG_CONFIG_HOME, the CEMU pinch thresholds, clearing
	// OVRN_GESTURE_RULES), so provide file-local shims with the same signature and
	// semantics — the same pattern as the driver's own shim. The write MUST go
	// through _putenv_s: it updates BOTH the Win32 process environment block and
	// the CRT's own environment copy that getenv reads — SetEnvironmentVariableA
	// updates only the former and would be invisible to every reader here
	// (ovrn_gesture_rules.hpp's OVRN_GESTURE_RULES, ht_ctrl_emu's CEMU_*), which
	// are all CRT-based (T4b CRITICAL-1, probe-verified under Wine). overwrite=0
	// checks getenv first (the no-clobber case, POSIX-faithful). unsetenv is
	// _putenv_s(name, ""), which deletes the variable (probe-verified under Wine:
	// getenv returns NULL afterwards). Failures set errno=ENOMEM and return -1,
	// mirroring the driver's shim; the call sites ignore the return codes.
	static int
	setenv(const char *name, const char *value, int overwrite)
	{
		if (overwrite == 0 && getenv(name) != NULL) {
			return 0;
		}
		if (_putenv_s(name, value) == 0) {
			return 0;
		}
		errno = ENOMEM;
		return -1;
	}

	static int
	unsetenv(const char *name)
	{
		if (_putenv_s(name, "") == 0) {
			return 0;
		}
		errno = ENOMEM;
		return -1;
	}
#endif

namespace geo = xrt::tracking::hand::mercury::gesture;

namespace {

struct World
{
	bool tracked[2] = {true, true};
	bool have_gestures = true;
	bool palm_to_face = false;
	float tip_gap_m = 0.08f;       // the joints' thumb to index tip
	float thumb_index = 1.2f;      // MediaPipe's, over the palm width
	float reach = 1.9f;            // every finger: 1.9 straight, 1.0 curled
	float bend = 0.1f;             // every finger joint's angle (rad)
	float fit = 0.0f;              // the 3D hand's thumb to index tip over the palm width (0: none)
	bool led = false;              // that hand is UmeTrack's
	const struct Reading *real = nullptr; // these measurements instead
	bool bridged = false;                 // of them only the 3D hand's
	float middle = 1.3f;           // MediaPipe's thumb to middle tip
	int category = 0;
	int destroyed = 0;
} w;

struct xrt_device *
device(enum xrt_device_type type)
{
	struct xrt_device *d = U_DEVICE_ALLOCATE(
	    struct xrt_device,
	    (enum u_device_alloc_flags)(U_DEVICE_ALLOC_TRACKING_NONE | (type == XRT_DEVICE_TYPE_HMD ? U_DEVICE_ALLOC_HMD : 0)), 2, 0);
	d->device_type = type;
	d->destroy = [](struct xrt_device *x) {
		w.destroyed++;
		u_device_free(x);
	};
	d->update_inputs = u_device_noop_update_inputs;
	return d;
}

//! Two readings of a right hand out of a real recording: thumb on the index finger, and open.
struct Reading
{
	float distance[4], reach[4], fit[4], features[22], fit_features[22];
};
const Reading kPinching = {{0.384f, 0.856f, 1.119f, 1.267f},
    {1.290f, 1.292f, 1.166f, 1.289f},
    {0.114f, 0.285f, 0.444f, 0.893f},
    {131.535f, 155.451f, 132.891f, 154.328f, 149.050f, 166.528f, 164.719f, 149.010f, 1.290f, 1.292f, 1.166f, 1.289f, 0.384f, 0.856f, 1.119f, 1.267f, 170.849f, 1.515f, 0.522f, 1.477f, 0.323f, 0.097f},
    {147.305f, 173.360f, 149.695f, 178.620f, 142.782f, 164.811f, 146.730f, 166.416f, 1.409f, 1.444f, 1.474f, 1.595f, 0.114f, 0.285f, 0.444f, 0.893f, 150.171f, 1.339f, 0.404f, 1.334f, 0.017f, -0.112f}};
const Reading kOpen = {{0.809f, 0.950f, 1.130f, 1.115f},
    {1.406f, 1.299f, 1.155f, 1.252f},
    {1.234f, 0.413f, 0.930f, 1.567f},
    {141.253f, 160.505f, 122.729f, 165.430f, 143.838f, 166.373f, 158.309f, 149.705f, 1.406f, 1.299f, 1.155f, 1.252f, 0.809f, 0.950f, 1.130f, 1.115f, 169.795f, 0.739f, 0.662f, 0.532f, 0.257f, -0.444f},
    {149.828f, 171.482f, 162.684f, 175.770f, 148.325f, 168.604f, 157.142f, 171.348f, 1.734f, 1.603f, 1.791f, 1.818f, 1.234f, 0.413f, 0.930f, 1.567f, 152.351f, 1.408f, 1.192f, 0.840f, -0.491f, -1.018f}};

xrt_result_t
head_pose(struct xrt_device *, enum xrt_input_name, int64_t, struct xrt_space_relation *out)
{
	*out = XRT_SPACE_RELATION_ZERO;
	out->pose.position = {0, 1.6f, 0};
	out->relation_flags = (enum xrt_space_relation_flags)(
	    XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT);
	out->pose.orientation.w = 1;
	return XRT_SUCCESS;
}

xrt_result_t
joints(struct xrt_device *, enum xrt_input_name name, int64_t at, struct xrt_hand_joint_set *out, int64_t *ts)
{
	memset(out, 0, sizeof(*out));
	*ts = at;
	const int h = name == XRT_INPUT_HT_UNOBSTRUCTED_RIGHT ? 1 : 0;
	out->is_active = w.tracked[h];
	const auto flags = (enum xrt_space_relation_flags)(
	    XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	    XRT_SPACE_RELATION_POSITION_TRACKED_BIT | XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT);
	out->hand_pose.pose.orientation.w = 1;
	out->hand_pose.relation_flags = flags;
	for (int j = 0; j < XRT_HAND_JOINT_COUNT; j++) {
		struct xrt_space_relation &r = out->values.hand_joint_set_default[j].relation;
		r.relation_flags = flags;
		// The palm's inner side (-Y) down, or toward the face (+Z).
		r.pose.orientation = w.palm_to_face ? xrt_quat{-0.70710678f, 0, 0, 0.70710678f} : xrt_quat{0, 0, 0, 1};
		r.pose.position = {0, 1.55f, -0.4f};
	}
	const auto place = [&](int j, float across, float along) {
		out->values.hand_joint_set_default[j].relation.pose.position =
		    w.palm_to_face ? xrt_vec3{across, 1.55f + along, -0.4f} : xrt_vec3{across, 1.55f, -0.4f - along};
	};
	const float s = h == 1 ? -1.0f : 1.0f; // the index finger's side, palm up/down as it may be
	place(XRT_HAND_JOINT_WRIST, 0, -0.06f);
	place(XRT_HAND_JOINT_INDEX_PROXIMAL, s * 0.03f, 0.03f);
	place(XRT_HAND_JOINT_MIDDLE_PROXIMAL, s * 0.01f, 0.03f);
	place(XRT_HAND_JOINT_RING_PROXIMAL, s * -0.01f, 0.03f);
	place(XRT_HAND_JOINT_LITTLE_PROXIMAL, s * -0.03f, 0.02f);
	place(XRT_HAND_JOINT_THUMB_TIP, 0, 0.1f);
	place(XRT_HAND_JOINT_INDEX_TIP, w.tip_gap_m, 0.1f);
	return XRT_SUCCESS;
}

bool
gestures(struct xrt_device *, int hand, struct t_hand_gestures *g)
{
	memset(g, 0, sizeof(*g));
	if (!w.have_gestures) {
		return false;
	}
	g->valid = w.tracked[hand];
	g->timestamp_ns = os_monotonic_get_ns() / 16000000 * 16000000; // 60 Hz camera frames
	g->confidence = 0.95f;
	g->pinch_distance_normalized = w.thumb_index;
	g->category = (enum t_hand_gesture_category)w.category;
	g->category_score = 0.9f;
	g->joint_features_valid = true;
	for (int f = 0; f < 4; f++) {
		g->joint_features[geo::F_INDEX_PIP + 2 * f] = w.bend;
		g->joint_features[geo::F_INDEX_DIP + 2 * f] = w.bend;
		g->joint_features[geo::F_INDEX_REACH + f] = w.reach;
		g->joint_features[geo::F_THUMB_INDEX + f] = w.thumb_index;
	}
	g->joint_features[geo::F_THUMB_INDEX_SIDE] = 1.0f;
	g->tips_valid = true;
	g->tips_cameras = 2;
	g->tips_fit_valid = w.fit > 0.0f;
	g->tips_fit_led = g->tips_fit_valid && w.led;
	for (int f = 0; f < 4; f++) {
		g->tip_distance[f] = f == 0 ? w.thumb_index : f == 1 ? w.middle : 1.5f;
		g->tip_reach[f] = w.reach;
		g->tip_fit[f] = f == 0 ? w.fit : w.fit > 0.0f && f == 1 ? w.middle : 1.5f;
	}
	if (w.real != nullptr) {
		g->tips_fit_valid = g->tips_fit_led = g->fit_features_valid = true;
		g->bridged = w.bridged;
		g->tips_valid = g->joint_features_valid = !w.bridged;
		for (int f = 0; f < 4; f++) {
			g->tip_distance[f] = w.bridged ? 0.0f : w.real->distance[f];
			g->tip_reach[f] = w.bridged ? 0.0f : w.real->reach[f];
			g->tip_fit[f] = w.real->fit[f];
		}
		for (int f = 0; f < 22; f++) {
			g->joint_features[f] = w.bridged ? 0.0f : w.real->features[f];
			g->fit_features[f] = w.real->fit_features[f];
		}
	}
	return true;
}

struct Rig
{
	struct xrt_device *head = device(XRT_DEVICE_TYPE_HMD);
	struct xrt_device *ht = device(XRT_DEVICE_TYPE_HAND_TRACKER);
	struct xrt_device *hand[2] = {};

	Rig()
	{
#ifdef _WIN32
		// 1 ms sleeps, as monado-service has them (ipc_server_process.c): at the default 15.6 ms
		// run()'s 8 ms steps take up to twice as long, so it makes fewer of them.
		static const bool timer = [] {
			timeBeginPeriod(1);
			PROCESS_POWER_THROTTLING_STATE throttling = {
			    .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
			    .ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
			    .StateMask = 0,
			};
			(void)SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
			return true;
		}();
		(void)timer;
#endif
		w = World{};
		setenv("XDG_CONFIG_HOME", "/nonexistent", 1); // the built-in gesture rules
#ifdef XRT_OS_WINDOWS
		setenv("LOCALAPPDATA", "/nonexistent", 1);
#endif
		unsetenv("OVRN_GESTURE_RULES");
		setenv("CEMU_PINCH_ON_MM", "40", 1); // as psvr2_hand_tracking_create
		setenv("CEMU_PINCH_OFF_MM", "55", 1);
		head->get_tracked_pose = head_pose;
		ht->get_hand_tracking = joints;
		ht->supported.hand_tracking = true;
		ht->inputs[0].name = XRT_INPUT_HT_UNOBSTRUCTED_LEFT;
		ht->inputs[1].name = XRT_INPUT_HT_UNOBSTRUCTED_RIGHT;
		struct xrt_device *cemu[2];
		REQUIRE(cemu_devices_create(head, ht, cemu) == 2);
		REQUIRE(psvr2_hand_interaction_create(head, ht, cemu, gestures, hand));
	}
	~Rig()
	{
		xrt_device_destroy(&hand[0]);
		xrt_device_destroy(&hand[1]);
		CHECK(w.destroyed == 1); // the hand tracker, with the second hand
		xrt_device_destroy(&head);
	}

	void
	run(int ms)
	{
		for (int64_t end = os_monotonic_get_ns() + ms * 1000000ll; os_monotonic_get_ns() < end;) {
			xrt_device_update_inputs(hand[0]);
			xrt_device_update_inputs(hand[1]);
			os_nanosleep(8000000);
		}
	}
	const struct xrt_input &
	in(int h, enum xrt_input_name name)
	{
		for (uint32_t i = 0; i < hand[h]->input_count; i++) {
			if (hand[h]->inputs[i].name == name) {
				return hand[h]->inputs[i];
			}
		}
		FAIL("no such input");
		abort();
	}
	bool pinch(int h) { return in(h, XRT_INPUT_HAND_PINCH_VALUE).value.vec1.x == 1.0f; }
	bool grasp(int h) { return in(h, XRT_INPUT_HAND_GRASP_VALUE).value.vec1.x == 1.0f; }
	bool system(int h) { return in(h, XRT_INPUT_HAND_SYSTEM_CLICK).value.boolean; }
	struct xrt_space_relation
	pose(int h, enum xrt_input_name name)
	{
		struct xrt_space_relation r;
		REQUIRE(xrt_device_get_tracked_pose(hand[h], name, os_monotonic_get_ns(), &r) == XRT_SUCCESS);
		return r;
	}
};

void
open_hand()
{
	w.thumb_index = 1.2f;
	w.reach = 1.9f;
	w.bend = 0.1f;
	w.fit = 0.0f;
	w.middle = 1.3f;
	w.category = 0;
}

} // namespace

TEST_CASE("hand_interaction_pinch_and_fist")
{
	Rig r;
	for (int h = 0; h < 2; h++) {
		CHECK(r.hand[h]->name == XRT_DEVICE_EXT_HAND_INTERACTION);
	}
	r.run(150);
	for (int h = 0; h < 2; h++) {
		CHECK_FALSE(r.pinch(h));
		CHECK_FALSE(r.grasp(h));
		CHECK(r.in(h, XRT_INPUT_HAND_PINCH_READY).value.boolean);
	}
	// A pinch: the tuned thumb-index rule, on and off.
	w.thumb_index = 0.3f;
	r.run(250);
	for (int h = 0; h < 2; h++) {
		CHECK(r.pinch(h));
		CHECK(r.in(h, XRT_INPUT_HAND_AIM_ACTIVATE_VALUE).value.vec1.x == 1.0f);
		CHECK_FALSE(r.grasp(h));
	}
	CHECK_FALSE(r.system(0)); // the palm isn't toward the face
	open_hand();
	r.run(250);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
	// A fist is the grasp, never a pinch, though the thumb is on the index finger.
	w.reach = 0.8f;
	w.bend = 1.6f;
	w.category = ovrn::gest::ClosedFist;
	r.run(400);
	for (int h = 0; h < 2; h++) {
		CHECK(r.grasp(h));
		CHECK_FALSE(r.pinch(h));
	}
	open_hand();
	r.run(400);
	CHECK_FALSE(r.grasp(0));
	CHECK_FALSE(r.grasp(1));
}

TEST_CASE("hand_interaction_lost_hand_lets_go")
{
	Rig r;
	w.thumb_index = 0.3f;
	r.run(300);
	REQUIRE(r.pinch(0));
	REQUIRE(r.pinch(1));
	w.tracked[0] = false;
	r.run(20);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.in(0, XRT_INPUT_HAND_PINCH_READY).value.boolean);
	CHECK(r.pinch(1));
	for (auto name : {XRT_INPUT_HAND_AIM_POSE, XRT_INPUT_HAND_GRIP_POSE, XRT_INPUT_HAND_PINCH_POSE,
	                  XRT_INPUT_HAND_POKE_POSE, XRT_INPUT_GENERIC_PALM_POSE}) {
		CHECK(r.pose(0, name).relation_flags == XRT_SPACE_RELATION_BITMASK_NONE);
		const struct xrt_space_relation p = r.pose(1, name);
		CHECK((p.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT) != 0);
		const struct xrt_quat &q = p.pose.orientation;
		CHECK(std::fabs(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w - 1.0f) < 0.01f);
		CHECK(std::isfinite(p.pose.position.x + p.pose.position.y + p.pose.position.z));
	}
}

TEST_CASE("hand_interaction_gives_way_to_a_controller")
{
	Rig r;
	w.thumb_index = 0.3f;
	r.run(300);
	REQUIRE(r.pinch(0));
	REQUIRE(r.pinch(1));
	psvr2_hand_interaction_set_replaced(r.hand[0], true);
	r.run(20);
	CHECK_FALSE(r.pinch(0));
	CHECK(r.pinch(1));
	CHECK(r.pose(0, XRT_INPUT_HAND_AIM_POSE).relation_flags == XRT_SPACE_RELATION_BITMASK_NONE);
	CHECK(r.pose(0, XRT_INPUT_HAND_GRIP_POSE).relation_flags == XRT_SPACE_RELATION_BITMASK_NONE);
	struct xrt_hand_joint_set set;
	int64_t ts = 0;
	REQUIRE(xrt_device_get_hand_tracking(r.hand[0], XRT_INPUT_HT_UNOBSTRUCTED_LEFT, 5, &set, &ts) == XRT_SUCCESS);
	CHECK_FALSE(set.is_active);
	REQUIRE(xrt_device_get_hand_tracking(r.hand[1], XRT_INPUT_HT_UNOBSTRUCTED_RIGHT, 5, &set, &ts) == XRT_SUCCESS);
	CHECK(set.is_active);
	psvr2_hand_interaction_set_replaced(r.hand[0], false);
	r.run(300);
	CHECK(r.pinch(0));
	CHECK(r.pose(0, XRT_INPUT_HAND_GRIP_POSE).relation_flags != XRT_SPACE_RELATION_BITMASK_NONE);
}

TEST_CASE("hand_interaction_nothing_held_goes_on_once_a_controller_is_there")
{
	// Every gesture, held while its controller connects: let go with the very next update.
	const auto nothing = [](Rig &r) {
		const struct xrt_device *d = r.hand[0];
		for (uint32_t i = 0; i < d->input_count; i++) {
			CAPTURE(i);
			const struct xrt_input &in = d->inputs[i];
			switch (XRT_GET_INPUT_TYPE(in.name)) {
			case XRT_INPUT_TYPE_BOOLEAN: CHECK_FALSE(in.value.boolean); break;
			case XRT_INPUT_TYPE_VEC1_ZERO_TO_ONE: CHECK(in.value.vec1.x == 0.0f); break;
			case XRT_INPUT_TYPE_POSE:
				CHECK(r.pose(0, in.name).relation_flags == XRT_SPACE_RELATION_BITMASK_NONE);
				break;
			default: break;
			}
		}
	};
	const auto fist = [] {
		w.palm_to_face = true;
		w.reach = 0.8f;
		w.bend = 1.6f;
		w.category = ovrn::gest::ClosedFist;
	};
	SECTION("pinch")
	{
		Rig r;
		w.thumb_index = 0.3f;
		r.run(300);
		REQUIRE(r.pinch(0));
		psvr2_hand_interaction_set_replaced(r.hand[0], true);
		xrt_device_update_inputs(r.hand[0]);
		nothing(r);
	}
	SECTION("fist and system gesture")
	{
		Rig r;
		fist();
		r.run(1500);
		REQUIRE(r.system(0));
		psvr2_hand_interaction_set_replaced(r.hand[0], true);
		xrt_device_update_inputs(r.hand[0]);
		nothing(r);
		// Off again: a new hand, nothing half held from before.
		psvr2_hand_interaction_set_replaced(r.hand[0], false);
		xrt_device_update_inputs(r.hand[0]);
		CHECK_FALSE(r.system(0));
	}
	SECTION("the joints' pinch, without measurements")
	{
		Rig r;
		w.have_gestures = false;
		w.tip_gap_m = 0.02f;
		r.run(100);
		REQUIRE(r.pinch(0));
		psvr2_hand_interaction_set_replaced(r.hand[0], true);
		xrt_device_update_inputs(r.hand[0]);
		nothing(r);
	}
}

TEST_CASE("hand_interaction_fist_at_eye_level_is_the_left_hands_system_gesture")
{
	Rig r;
	w.palm_to_face = true;
	w.reach = 0.8f;
	w.bend = 1.6f;
	r.run(250);
	CHECK_FALSE(r.system(0)); // not held long enough
	r.run(600);
	CHECK(r.system(0));
	CHECK_FALSE(r.system(1));
	open_hand();
	r.run(500);
	CHECK_FALSE(r.system(0));
	// Not with the palm elsewhere, nor for an open palm held up.
	w.palm_to_face = false;
	w.reach = 0.8f;
	r.run(900);
	CHECK_FALSE(r.system(0));
	open_hand();
	w.palm_to_face = true;
	w.category = ovrn::gest::OpenPalm;
	r.run(1500);
	CHECK_FALSE(r.system(0));
}

TEST_CASE("hand_interaction_palm_pinch_is_a_click")
{
	Rig r;
	w.palm_to_face = true;
	w.thumb_index = 0.3f;
	r.run(300);
	for (int h = 0; h < 2; h++) {
		CHECK(r.pinch(h));
		CHECK_FALSE(r.system(h));
	}
}

TEST_CASE("hand_interaction_the_3d_hand_leads_the_pinch")
{
	Rig r;
	r.run(150);
	w.fit = 0.9f;
	r.run(100);
	// The cameras read it open still; the left hand's limit is wider.
	w.thumb_index = 0.85f;
	w.fit = 0.25f;
	r.run(150);
	CHECK(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
	w.fit = 0.15f;
	r.run(150);
	CHECK(r.pinch(0));
	CHECK(r.pinch(1));
	// The finger the rules' fist goes by is bent (about 1.0, as in a real pinch): still a pinch, no grasp.
	w.reach = 1.02f;
	r.run(300);
	for (int h = 0; h < 2; h++) {
		CHECK(r.pinch(h));
		CHECK_FALSE(r.grasp(h));
	}
	w.reach = 1.9f;
	w.fit = 0.7f;
	r.run(150);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
}

TEST_CASE("hand_interaction_umetracks_hand_leads_the_pinch_with_its_own_limit")
{
	Rig r;
	w.led = true;
	w.fit = 0.9f;
	r.run(150);
	// Touching reads wider in UmeTrack's hand than in Mercury's, the same on both hands; the camera reads it open.
	w.thumb_index = 0.85f;
	w.fit = 0.45f;
	r.run(150);
	CHECK(r.pinch(0));
	CHECK(r.pinch(1));
	w.fit = 0.9f;
	r.run(150);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
	// The thumb on the middle finger, the index tip close by (it reads over 0.66 then).
	w.middle = 0.2f;
	w.thumb_index = 0.48f;
	w.fit = 0.7f;
	r.run(300);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
	// The index at the thumb too: a pinch, though the middle finger is nearer.
	w.fit = 0.4f;
	r.run(300);
	CHECK(r.pinch(0));
	CHECK(r.pinch(1));
}

TEST_CASE("hand_interaction_the_trained_pinch_on_real_readings")
{
	Rig r;
	w.led = true;
	w.real = &kOpen;
	r.run(300);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
	w.real = &kPinching;
	r.run(200);
	CHECK(r.pinch(0));
	CHECK(r.pinch(1));
	// MediaPipe loses the hand for a moment: the 3D hand holds the pinch.
	w.bridged = true;
	r.run(300);
	CHECK(r.pinch(0));
	CHECK(r.pinch(1));
	w.bridged = false;
	w.real = &kOpen;
	r.run(300);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
}

TEST_CASE("hand_interaction_the_thumb_on_the_middle_finger_is_no_click")
{
	Rig r;
	w.fit = 0.9f;
	r.run(150);
	w.middle = 0.2f;
	w.thumb_index = 0.48f;
	w.fit = 0.45f;
	r.run(300);
	CHECK_FALSE(r.pinch(0));
	CHECK_FALSE(r.pinch(1));
}

TEST_CASE("hand_interaction_aim_is_from_the_shoulder")
{
	Rig r;
	r.run(400);
	for (int h = 0; h < 2; h++) {
		const struct xrt_space_relation a = r.pose(h, XRT_INPUT_HAND_AIM_POSE);
		CHECK((a.relation_flags & XRT_SPACE_RELATION_POSITION_TRACKED_BIT) != 0);
		// The index knuckle in joints(), the shoulder of a head at 1.6 m looking along -Z (ovrn_hand_aim.hpp).
		const float k[3] = {h == 1 ? -0.03f : 0.03f, 1.55f, -0.43f};
		const float s[3] = {h == 1 ? 0.17f : -0.17f, 1.6f - 0.22f, 0.05f};
		float d[3], l = 0;
		for (int i = 0; i < 3; i++) {
			d[i] = k[i] - s[i];
			l += d[i] * d[i];
		}
		l = std::sqrt(l);
		const struct xrt_quat &q = a.pose.orientation; // its -Z
		const float f[3] = {-2 * (q.x * q.z + q.w * q.y), -2 * (q.y * q.z - q.w * q.x), -(1 - 2 * (q.x * q.x + q.y * q.y))};
		CHECK(f[0] * d[0] / l + f[1] * d[1] / l + f[2] * d[2] / l > 0.995f);
		CHECK(std::fabs(a.pose.position.x - k[0]) < 0.01f);
		CHECK(std::fabs(a.pose.position.y - k[1]) < 0.01f);
		CHECK(std::fabs(a.pose.position.z - k[2]) < 0.01f);
	}
}

TEST_CASE("hand_interaction_without_measurements_pinches_by_the_joints")
{
	Rig r;
	w.have_gestures = false;
	r.run(50);
	CHECK_FALSE(r.pinch(0));
	w.tip_gap_m = 0.02f;
	r.run(50);
	CHECK(r.pinch(0));
	CHECK(r.pinch(1));
	CHECK_FALSE(r.grasp(0));
	w.tip_gap_m = 0.08f;
	r.run(50);
	CHECK_FALSE(r.pinch(0));
}

#ifdef XRT_FEATURE_OPENXR
/*
 *
 * The same hands through Monado's OpenXR code, in this process (no service, no display): what an app gets.
 *
 */

namespace {

Rig *g_rig = nullptr;
//! With these, a side is its Sense controller's or its hand's, as the PS VR2 builder's swap_get_roles.
struct xrt_device *g_sense[2];
bool g_connected[2];
uint64_t g_generation;
xrt_result_t (*g_static_roles)(struct xrt_system_devices *, struct xrt_system_roles *);

xrt_result_t
swapping_roles(struct xrt_system_devices *d, struct xrt_system_roles *out)
{
	const xrt_result_t ret = g_static_roles(d, out);
	out->generation_id = g_generation;
	out->left = g_connected[0] ? 3 : 1;
	out->right = g_connected[1] ? 4 : 2;
	return ret;
}

void
connect(bool left, bool right)
{
	const bool now[2] = {left, right};
	for (int i = 0; i < 2; i++) {
		g_connected[i] = now[i];
		for (uint32_t k = 0; k < g_sense[i]->input_count; k++) {
			g_sense[i]->inputs[k].active = now[i];
		}
		psvr2_hand_interaction_set_replaced(g_rig->hand[i], now[i]);
	}
	g_generation++;
}

xrt_result_t
fake_create_system(struct xrt_instance *,
                   struct xrt_system **out_xsys,
                   struct xrt_system_devices **out_xsysd,
                   struct xrt_space_overseer **out_xso,
                   struct xrt_system_compositor **out_xsysc)
{
	struct b_system *bsys = b_system_create();
	struct b_system_devices_static *s = b_system_devices_static_allocate();
	struct xrt_system_devices *d = &s->base.base;
	struct xrt_device *xdevs[5] = {g_rig->head, g_rig->hand[0], g_rig->hand[1], g_sense[0], g_sense[1]};
	const uint32_t xdev_count = g_sense[0] != NULL ? 5 : 3;
	for (uint32_t i = 0; i < xdev_count; i++) {
		d->static_xdevs[d->static_xdev_count++] = xdevs[i];
	}
	d->static_roles.head = g_rig->head;
	d->static_roles.hand_tracking.unobstructed.left = g_rig->hand[0];
	d->static_roles.hand_tracking.unobstructed.right = g_rig->hand[1];
	b_system_devices_static_finalize(s, g_rig->hand[0], g_rig->hand[1], NULL);
	if (g_sense[0] != NULL) {
		g_static_roles = d->get_roles;
		d->get_roles = swapping_roles;
	}
	// The rig owns the devices.
	d->destroy = [](struct xrt_system_devices *x) {
		for (size_t i = 0; i < x->static_xdev_count; i++) {
			x->static_xdevs[i] = NULL;
		}
		x->static_xdev_count = 0;
		free(x);
	};
	b_system_fill_properties(bsys, "fake");
	struct b_space_overseer *so = b_space_overseer_create(&bsys->broadcast);
	struct xrt_pose id = XRT_POSE_IDENTITY;
	b_space_overseer_legacy_setup(so, xdevs, xdev_count, g_rig->head, &id, false, false);
	static struct xrt_system_compositor sysc;
	sysc = {};
	sysc.info.view_type_count = 1;
	sysc.info.view_types[0] = XRT_VIEW_TYPE_STEREO;
	sysc.get_view_config = [](struct xrt_system_compositor *, enum xrt_view_type type, struct xrt_view_config *out) {
		*out = {};
		out->view_type = type;
		out->view_count = 2;
		return XRT_SUCCESS;
	};
	sysc.destroy = [](struct xrt_system_compositor *) {};
	*out_xsys = &bsys->base;
	*out_xsysd = d;
	*out_xso = (struct xrt_space_overseer *)so;
	if (out_xsysc != NULL) {
		*out_xsysc = &sysc;
	}
	return XRT_SUCCESS;
}

} // namespace

extern "C" xrt_result_t
xrt_instance_create(struct xrt_instance_info *, struct xrt_instance **out)
{
	struct xrt_instance *x = U_TYPED_CALLOC(struct xrt_instance);
	x->is_system_available = [](struct xrt_instance *, bool *a) {
		*a = true;
		return XRT_SUCCESS;
	};
	x->create_system = fake_create_system;
	x->get_prober = [](struct xrt_instance *, struct xrt_prober **xp) {
		*xp = NULL;
		return XRT_SUCCESS;
	};
	x->create_app_instance = [](struct xrt_instance *, struct xrt_app_instance **a) {
		*a = &b_app_instance_create()->base;
		return XRT_SUCCESS;
	};
	x->destroy = [](struct xrt_instance *i) { free(i); };
	x->startup_timestamp = os_monotonic_get_ns();
	*out = x;
	return XRT_SUCCESS;
}

namespace {

//! A headless OpenXR app on the rig's hands.
struct App
{
	Rig rig;
	XrInstance inst = XR_NULL_HANDLE;
	XrSession ses = XR_NULL_HANDLE;
	XrActionSet set = XR_NULL_HANDLE;
	XrSpace local = XR_NULL_HANDLE;
	std::vector<XrActionSuggestedBinding> binds;

	explicit App(std::vector<const char *> exts)
	{
		g_rig = &rig;
		exts.push_back("XR_MND_headless");
		XrInstanceCreateInfo ici = {XR_TYPE_INSTANCE_CREATE_INFO};
		strcpy(ici.applicationInfo.applicationName, "test");
		ici.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 0);
		ici.enabledExtensionCount = (uint32_t)exts.size();
		ici.enabledExtensionNames = exts.data();
		REQUIRE(oxr_xrCreateInstance(&ici, &inst) == XR_SUCCESS);
		XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO, NULL, XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY};
		XrSystemId sys;
		REQUIRE(oxr_xrGetSystem(inst, &sgi, &sys) == XR_SUCCESS);
		XrSessionCreateInfo sci = {XR_TYPE_SESSION_CREATE_INFO, NULL, 0, sys};
		REQUIRE(oxr_xrCreateSession(inst, &sci, &ses) == XR_SUCCESS);
		XrActionSetCreateInfo asi = {XR_TYPE_ACTION_SET_CREATE_INFO};
		strcpy(asi.actionSetName, "set");
		strcpy(asi.localizedActionSetName, "Set");
		REQUIRE(oxr_xrCreateActionSet(inst, &asi, &set) == XR_SUCCESS);
	}
	~App()
	{
		if (inst != XR_NULL_HANDLE) {
			oxr_xrDestroyInstance(inst);
		}
		g_rig = nullptr;
	}
	XrPath
	path(const char *s)
	{
		XrPath p;
		REQUIRE(oxr_xrStringToPath(inst, s, &p) == XR_SUCCESS);
		return p;
	}
	XrAction
	action(const char *name, XrActionType type, const char *where)
	{
		XrActionCreateInfo ci = {XR_TYPE_ACTION_CREATE_INFO};
		strcpy(ci.actionName, name);
		strcpy(ci.localizedActionName, name);
		ci.actionType = type;
		XrAction a;
		REQUIRE(oxr_xrCreateAction(set, &ci, &a) == XR_SUCCESS);
		binds.push_back({a, path(where)});
		return a;
	}
	XrResult
	suggest(const char *profile)
	{
		XrInteractionProfileSuggestedBinding sb = {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING, NULL,
		                                           path(profile), (uint32_t)binds.size(), binds.data()};
		return oxr_xrSuggestInteractionProfileBindings(inst, &sb);
	}
	void
	start()
	{
		XrSessionActionSetsAttachInfo ai = {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO, NULL, 1, &set};
		REQUIRE(oxr_xrAttachSessionActionSets(ses, &ai) == XR_SUCCESS);
		XrReferenceSpaceCreateInfo rci = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO, NULL, XR_REFERENCE_SPACE_TYPE_LOCAL,
		                                  {{0, 0, 0, 1}, {0, 0, 0}}};
		REQUIRE(oxr_xrCreateReferenceSpace(ses, &rci, &local) == XR_SUCCESS);
		for (int i = 0; i < 50; i++) {
			XrEventDataBuffer ev = {XR_TYPE_EVENT_DATA_BUFFER};
			while (oxr_xrPollEvent(inst, &ev) == XR_SUCCESS) {
				auto *s = (XrEventDataSessionStateChanged *)&ev;
				if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED && s->state == XR_SESSION_STATE_READY) {
					XrSessionBeginInfo b = {XR_TYPE_SESSION_BEGIN_INFO, NULL,
					                        XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
					REQUIRE(oxr_xrBeginSession(ses, &b) == XR_SUCCESS);
				}
				ev = {XR_TYPE_EVENT_DATA_BUFFER};
			}
			os_nanosleep(2000000);
		}
	}
	void
	run(int ms)
	{
		XrActiveActionSet as = {set, XR_NULL_PATH};
		XrActionsSyncInfo si = {XR_TYPE_ACTIONS_SYNC_INFO, NULL, 1, &as};
		for (int64_t end = os_monotonic_get_ns() + ms * 1000000ll; os_monotonic_get_ns() < end;) {
			REQUIRE(oxr_xrSyncActions(ses, &si) == XR_SUCCESS);
			os_nanosleep(8000000);
		}
	}
	bool
	on(XrAction a, bool boolean = false)
	{
		XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO, NULL, a, XR_NULL_PATH};
		if (boolean) {
			XrActionStateBoolean b = {XR_TYPE_ACTION_STATE_BOOLEAN};
			REQUIRE(oxr_xrGetActionStateBoolean(ses, &gi, &b) == XR_SUCCESS);
			CHECK(b.isActive);
			return b.currentState;
		}
		XrActionStateFloat f = {XR_TYPE_ACTION_STATE_FLOAT};
		REQUIRE(oxr_xrGetActionStateFloat(ses, &gi, &f) == XR_SUCCESS);
		CHECK(f.isActive);
		return f.currentState > 0.5f;
	}
	std::string
	profile(const char *hand)
	{
		XrInteractionProfileState ps = {XR_TYPE_INTERACTION_PROFILE_STATE};
		REQUIRE(oxr_xrGetCurrentInteractionProfile(ses, path(hand), &ps) == XR_SUCCESS);
		char buf[256] = "";
		uint32_t n = 0;
		if (ps.interactionProfile != XR_NULL_PATH) {
			oxr_xrPathToString(inst, ps.interactionProfile, sizeof(buf), &n, buf);
		}
		return buf;
	}
};

const char *const kHandProfile = "/interaction_profiles/ext/hand_interaction_ext";

} // namespace

TEST_CASE("hand_interaction_openxr_app_gets_the_hands")
{
	// The extensions and paths of DriverKit's WayVR block (psvr2-test launcher-gui/src/wayvr_bindings.rs).
	App app({"XR_EXT_hand_interaction", "XR_MNDX_system_buttons"});
	XrAction aim_l = app.action("aim_l", XR_ACTION_TYPE_POSE_INPUT, "/user/hand/left/input/aim/pose");
	XrAction click_l = app.action("click_l", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/left/input/pinch_ext/value");
	XrAction click_r = app.action("click_r", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/pinch_ext/value");
	XrAction grab_r = app.action("grab_r", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/grasp_ext/value");
	XrAction menu = app.action("menu", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/system/click");
	REQUIRE(app.suggest(kHandProfile) == XR_SUCCESS);
	app.start();
	app.run(150);
	CHECK(app.profile("/user/hand/left") == kHandProfile);
	CHECK(app.profile("/user/hand/right") == kHandProfile);
	CHECK_FALSE(app.on(click_l));
	CHECK_FALSE(app.on(click_r));

	XrActionSpaceCreateInfo sci = {XR_TYPE_ACTION_SPACE_CREATE_INFO, NULL, aim_l, XR_NULL_PATH,
	                               {{0, 0, 0, 1}, {0, 0, 0}}};
	XrSpace space;
	REQUIRE(oxr_xrCreateActionSpace(app.ses, &sci, &space) == XR_SUCCESS);
	XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
	REQUIRE(oxr_xrLocateSpace(space, app.local, os_monotonic_get_ns(), &loc) == XR_SUCCESS);
	CHECK((loc.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) != 0);
	CHECK((loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT) != 0);

	w.thumb_index = 0.3f;
	app.run(250);
	CHECK(app.on(click_l));
	CHECK(app.on(click_r));
	w.reach = 0.8f;
	w.bend = 1.6f;
	w.category = ovrn::gest::ClosedFist;
	app.run(400);
	CHECK(app.on(grab_r));
	CHECK_FALSE(app.on(click_r));
	open_hand();
	app.run(400);
	CHECK_FALSE(app.on(grab_r));
	CHECK_FALSE(app.on(menu, true));
	w.palm_to_face = true;
	w.reach = 0.8f;
	w.bend = 1.6f;
	app.run(900);
	CHECK(app.on(menu, true));
	w.tracked[0] = false;
	app.run(400); // a short loss is bridged
	CHECK_FALSE(app.on(menu, true));
	loc = {XR_TYPE_SPACE_LOCATION};
	REQUIRE(oxr_xrLocateSpace(space, app.local, os_monotonic_get_ns(), &loc) == XR_SUCCESS);
	CHECK((loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) == 0); // WayVR's pointer hides
}

TEST_CASE("hand_interaction_openxr_simple_controller_app")
{
	App app({});
	XrAction select = app.action("select", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/right/input/select/click");
	REQUIRE(app.suggest("/interaction_profiles/khr/simple_controller") == XR_SUCCESS);
	app.start();
	app.run(150);
	CHECK_FALSE(app.on(select, true));
	w.thumb_index = 0.3f;
	app.run(250);
	CHECK(app.on(select, true));
}

TEST_CASE("hand_interaction_openxr_generic_controller_app")
{
	App app({"XR_KHR_generic_controller"});
	XrAction trigger = app.action("trigger", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/trigger/value");
	XrAction squeeze = app.action("squeeze", XR_ACTION_TYPE_FLOAT_INPUT, "/user/hand/right/input/squeeze/value");
	REQUIRE(app.suggest("/interaction_profiles/khr/generic_controller") == XR_SUCCESS);
	app.start();
	app.run(150);
	w.thumb_index = 0.3f;
	app.run(250);
	CHECK(app.on(trigger));
	CHECK_FALSE(app.on(squeeze));
}

TEST_CASE("hand_interaction_openxr_system_click_needs_its_extension")
{
	App app({"XR_EXT_hand_interaction"});
	app.action("menu", XR_ACTION_TYPE_BOOLEAN_INPUT, "/user/hand/left/input/system/click");
	CHECK(app.suggest(kHandProfile) == XR_ERROR_PATH_UNSUPPORTED);
}

TEST_CASE("hand_interaction_openxr_live_swap_with_the_sense_controllers")
{
	for (int i = 0; i < 2; i++) {
		g_sense[i] = U_DEVICE_ALLOCATE(struct xrt_device, U_DEVICE_ALLOC_TRACKING_NONE, 1, 0);
		g_sense[i]->name = XRT_DEVICE_PSSENSE;
		g_sense[i]->device_type =
		    i == 0 ? XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER : XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER;
		g_sense[i]->inputs[0].name = XRT_INPUT_PSSENSE_GRIP_POSE;
		g_sense[i]->update_inputs = u_device_noop_update_inputs;
		g_sense[i]->get_tracked_pose = [](struct xrt_device *, enum xrt_input_name, int64_t,
		                                  struct xrt_space_relation *out) {
			*out = XRT_SPACE_RELATION_ZERO;
			out->pose.orientation.w = 1;
			out->pose.position = {0.5f, 1, 0};
			out->relation_flags = (enum xrt_space_relation_flags)(
			    XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT);
			return XRT_SUCCESS;
		};
	}
	g_generation = 2;
	g_connected[0] = g_connected[1] = false;
	{
		// psvr2-xr-models' actions: the grip is the Sense controller's only, the pinch the hand's.
		App app({"XR_EXT_hand_interaction", "XR_MNDX_psvr2_interaction", "XR_EXT_hand_tracking"});
		const char *const kSense = "/interaction_profiles/mndx/pssense_controller_mndx";
		XrPath side[2] = {app.path("/user/hand/left"), app.path("/user/hand/right")};
		XrAction grip, pinch;
		XrActionCreateInfo ci = {XR_TYPE_ACTION_CREATE_INFO, NULL, "grip", XR_ACTION_TYPE_POSE_INPUT, 2, side, "grip"};
		REQUIRE(oxr_xrCreateAction(app.set, &ci, &grip) == XR_SUCCESS);
		ci = {XR_TYPE_ACTION_CREATE_INFO, NULL, "pinch", XR_ACTION_TYPE_FLOAT_INPUT, 2, side, "pinch"};
		REQUIRE(oxr_xrCreateAction(app.set, &ci, &pinch) == XR_SUCCESS);
		app.binds = {{grip, app.path("/user/hand/left/input/grip/pose")},
		             {grip, app.path("/user/hand/right/input/grip/pose")}};
		REQUIRE(app.suggest(kSense) == XR_SUCCESS);
		app.binds = {{pinch, app.path("/user/hand/left/input/pinch_ext/value")},
		             {pinch, app.path("/user/hand/right/input/pinch_ext/value")}};
		REQUIRE(app.suggest(kHandProfile) == XR_SUCCESS);
		XrHandTrackerEXT tracker[2];
		for (int i = 0; i < 2; i++) {
			XrHandTrackerCreateInfoEXT hc = {XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT, NULL,
			                                 i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT,
			                                 XR_HAND_JOINT_SET_DEFAULT_EXT};
			REQUIRE(oxr_xrCreateHandTrackerEXT(app.ses, &hc, &tracker[i]) == XR_SUCCESS);
		}
		app.start();
		XrSpace space[2];
		for (int i = 0; i < 2; i++) {
			XrActionSpaceCreateInfo sci = {XR_TYPE_ACTION_SPACE_CREATE_INFO, NULL, grip, side[i],
			                               {{0, 0, 0, 1}, {0, 0, 0}}};
			REQUIRE(oxr_xrCreateActionSpace(app.ses, &sci, &space[i]) == XR_SUCCESS);
		}
		const auto check = [&](bool left, bool right) {
			CAPTURE(left, right);
			app.run(60);
			const bool controller[2] = {left, right};
			for (int i = 0; i < 2; i++) {
				CAPTURE(i);
				const char *const user = i == 0 ? "/user/hand/left" : "/user/hand/right";
				CHECK(app.profile(user) == (controller[i] ? kSense : kHandProfile));
				XrActionStateGetInfo gi = {XR_TYPE_ACTION_STATE_GET_INFO, NULL, grip, side[i]};
				XrActionStatePose p = {XR_TYPE_ACTION_STATE_POSE};
				REQUIRE(oxr_xrGetActionStatePose(app.ses, &gi, &p) == XR_SUCCESS);
				CHECK((p.isActive == XR_TRUE) == controller[i]);
				gi.action = pinch;
				XrActionStateFloat f = {XR_TYPE_ACTION_STATE_FLOAT};
				REQUIRE(oxr_xrGetActionStateFloat(app.ses, &gi, &f) == XR_SUCCESS);
				CHECK((f.isActive == XR_TRUE) == !controller[i]);
				XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
				REQUIRE(oxr_xrLocateSpace(space[i], app.local, os_monotonic_get_ns(), &loc) == XR_SUCCESS);
				CHECK(((loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0) == controller[i]);
				XrHandJointLocationEXT joint[XR_HAND_JOINT_COUNT_EXT] = {};
				XrHandJointLocationsEXT out = {XR_TYPE_HAND_JOINT_LOCATIONS_EXT, NULL, XR_FALSE,
				                               XR_HAND_JOINT_COUNT_EXT, joint};
				XrHandJointsLocateInfoEXT li = {XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, NULL, app.local,
				                                os_monotonic_get_ns()};
				REQUIRE(oxr_xrLocateHandJointsEXT(tracker[i], &li, &out) == XR_SUCCESS);
				CHECK((out.isActive == XR_TRUE) == !controller[i]);
			}
		};
		check(false, false);
		const bool steps[][2] = {{true, true}, {false, false}, {true, false}, {false, true}, {true, true}, {false, true}, {false, false}};
		for (const auto &s : steps) {
			connect(s[0], s[1]);
			check(s[0], s[1]);
		}
	}
	for (struct xrt_device *&d : g_sense) {
		u_device_free(d);
		d = NULL;
	}
}
#endif
