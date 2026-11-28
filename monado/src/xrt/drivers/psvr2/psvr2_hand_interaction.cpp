// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Bare hands as OpenXR hand interaction devices (XR_EXT_hand_interaction) for monado-service.
 *
 * The gestures are the SteamVR driver's (ovrn_hand.hpp's MediaPipe path), through the same header-only code and the same
 * tuning: the calibrated rules, the pinch / fist state machine, and the left hand's dashboard gesture (an open palm
 * toward the face, raised, held about 1 s; or a pinch with the palm toward the face) as the system button.
 *
 * @ingroup drv_psvr2
 */

#include "psvr2_hand_interaction.h"

#include "ovrn_gesture_state.hpp"
#include "ovrn_gesture_rules.hpp"
#include "ovrn_gesture_rules_default.hpp"
#include "ovrn_microgestures.hpp"

#include "math/m_api.h"
#include "os/os_time.h"
#include "util/u_device.h"
#include "util/u_logging.h"

#include <cstdio>
#include <memory>
#include <mutex>

namespace {

namespace gest = ovrn::gest;
using gest::rules::Output;
using gest::micro::Vec3;

enum Input
{
	IN_HAND_TRACKING,
	IN_GRIP,
	IN_AIM,
	IN_PINCH_POSE,
	IN_POKE_POSE,
	IN_PALM_POSE,
	IN_PINCH,
	IN_PINCH_READY,
	IN_AIM_ACTIVATE,
	IN_AIM_ACTIVATE_READY,
	IN_GRASP,
	IN_GRASP_READY,
	IN_SYSTEM,
	IN_COUNT,
};

//! As ovrn_hand.hpp's kSystemMinHeightMpM: how far below the head the raised open palm may be (metres).
constexpr float kSystemMinHeight = -0.20f;

constexpr int kPoseFlags =
    XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT;

const gest::rules::Config &
rulesConfig()
{
	static const gest::rules::Config c = [] {
		std::string note;
		gest::rules::Config cfg = gest::rules::loadConfig(gest::rules::kDefaultConfig, &note);
		U_LOG_I("Hand gesture rules: %s", note.c_str());
		return cfg;
	}();
	return c;
}

struct Outputs
{
	bool pinch = false, fist = false, system = false;
};

//! One hand's gestures, from the measurements, the joints and the head.
class HandGestures
{
public:
	explicit HandGestures(int hand)
	    : m_left(hand == 0),
	      m_rules(rulesConfig().hands[hand], rulesConfig().smooth_frames, rulesConfig().grace_ns),
	      m_params(gest::micro::Params::fromMap(hand, rulesConfig().params[hand]))
	{}

	void
	reset(int64_t now_ns)
	{
		m_rules.reset(now_ns, "hand not tracked", m_changes, kChanges);
		m_machine.reset("hand not tracked");
		m_system.reset();
	}

	/*!
	 * @p g: the tracker's measurements; @p joint: the joints' poses and @p head the head's, in the same space (NULL: no
	 * head pose now, so no system gesture).
	 */
	Outputs
	update(const struct t_hand_gestures &g,
	       const struct xrt_pose joint[XRT_HAND_JOINT_COUNT],
	       const struct xrt_pose *head,
	       int64_t now_ns)
	{
		gest::Sample s;
		s.valid = g.valid;
		s.timestamp_ns = g.timestamp_ns;
		s.confidence = g.confidence;
		s.pinch_distance_normalized = g.pinch_distance_normalized;
		s.extended_mask = g.extended_mask;
		s.category = (int)g.category;
		s.category_score = g.category_score;
		s.pinch_image_valid = g.pinch_image_valid;
		s.pinch_image = g.pinch_image;
		s.features_valid = g.joint_features_valid;
		for (int f = 0; f < 22; f++) {
			s.features[f] = g.joint_features[f];
		}
		s.custom_valid = g.custom_valid;
		s.custom = (int)g.custom;
		for (int c = 0; c < gest::CustomCount && c < T_HAND_CUSTOM_COUNT; c++) {
			s.custom_scores[c] = g.custom_scores[c];
		}

		m_rules.update(s.features, s.valid && s.features_valid, s.confidence, s.timestamp_ns, m_changes, kChanges);
		s.rule_fist_decides = m_rules.decides(Output::Grip);
		s.rule_fist = m_rules.activeOutput(Output::Grip);
		s.rule_block_pinch = m_rules.activeOutput(Output::BlockPinch);
		s.rule_pinch = m_rules.activeOutput(Output::Pinch);
		s.rule_pinch_decides =
		    m_rules.decides(Output::Pinch) && ((s.valid && s.features_valid) || s.rule_pinch);
		m_machine.update(s, now_ns);

		const gest::State &st = m_machine.state();
		Outputs out;
		out.pinch = st.pinch;
		out.fist = st.fist;
		if (!m_left) {
			return out; // the dashboard gesture is the left hand's, as in SteamVR
		}

		bool raised_open_pose = false, palm_pinch = false;
		if (head != NULL) {
			const struct xrt_pose &palm = joint[XRT_HAND_JOINT_PALM];
			const struct xrt_vec3 down = {0, -1, 0};
			struct xrt_vec3 inner;
			math_quat_rotate_vec3(&palm.orientation, &down, &inner);
			const Vec3 in = {inner.x, inner.y, inner.z}, eye = v(head->position);
			Vec3 to_eye;
			raised_open_pose = gest::micro::geo::normalized(gest::micro::geo::sub(eye, v(palm.position)), &to_eye) &&
			                   gest::micro::geo::dot(in, to_eye) > 0.65f &&
			                   palm.position.y - head->position.y > kSystemMinHeight;
			palm_pinch = st.valid && st.pinch && palmFaces(joint, in, eye);
		}
		const gest::Config &c = m_machine.config();
		const bool cat_ok = s.valid && s.category_score >= c.min_category_score;
		const bool open = cat_ok && s.category == gest::OpenPalm;
		const bool bad = (cat_ok && s.category == gest::ClosedFist) ||
		                 (s.valid && s.pinch_distance_normalized < c.pinch_on);
		const bool held = m_system.update(now_ns, raised_open_pose, s.valid, open, bad);
		out.system = held || palm_pinch;
		// The palm pinch is the dashboard's: not also a click.
		out.pinch = out.pinch && !palm_pinch;
		return out;
	}

private:
	static Vec3
	v(const struct xrt_vec3 &p)
	{
		return Vec3{p.x, p.y, p.z};
	}

	//! The palm's plane (wrist and knuckles) within the palm pinch's angle of the direction to the headset.
	bool
	palmFaces(const struct xrt_pose joint[XRT_HAND_JOINT_COUNT], const Vec3 &inner, const Vec3 &eye) const
	{
		namespace geo = gest::micro::geo;
		const Vec3 w = v(joint[XRT_HAND_JOINT_WRIST].position), i = v(joint[XRT_HAND_JOINT_INDEX_PROXIMAL].position),
		           m = v(joint[XRT_HAND_JOINT_MIDDLE_PROXIMAL].position),
		           r = v(joint[XRT_HAND_JOINT_RING_PROXIMAL].position),
		           l = v(joint[XRT_HAND_JOINT_LITTLE_PROXIMAL].position);
		const Vec3 center = geo::scale(geo::add(geo::add(geo::add(w, i), geo::add(m, r)), l), 0.2f);
		Vec3 n;
		float angle = 0.0f;
		return gest::micro::palmNormal(w, i, l, inner, &n) &&
		       gest::micro::palmAngleDeg(n, center, eye, &angle) && angle < m_params.palm_angle_deg;
	}

	static constexpr int kChanges = 16;
	const bool m_left;
	gest::rules::Change m_changes[kChanges];
	gest::rules::Engine m_rules;
	gest::micro::Params m_params;
	gest::Machine m_machine;
	gest::SystemGesture m_system;
};

//! The device's C++ side (struct Hand is C allocated).
struct State
{
	explicit State(int hand) : gestures(hand) {}
	std::mutex mutex; //!< clients update the inputs from their own threads
	HandGestures gestures;
	Outputs was;
	bool tracked = false;
};

struct Hand
{
	struct xrt_device base;
	struct xrt_device *inner; //!< the emulated hand controller, owned
	struct xrt_device *head;
	struct xrt_device *ht;
	psvr2_hand_gestures_func_t get_gestures;
	int index;
	State *state;
};

Hand *
hand_of(struct xrt_device *xdev)
{
	return (Hand *)xdev;
}

//! The joints' poses in the tracking space; false: no hand now.
bool
get_joints(Hand *h, int64_t at_ns, struct xrt_pose out[XRT_HAND_JOINT_COUNT])
{
	struct xrt_hand_joint_set set = {};
	int64_t ts = 0;
	if (xrt_device_get_hand_tracking(h->inner, h->base.inputs[IN_HAND_TRACKING].name, at_ns, &set, &ts) !=
	        XRT_SUCCESS ||
	    !set.is_active || (set.hand_pose.relation_flags & kPoseFlags) != kPoseFlags) {
		return false;
	}
	for (int i = 0; i < XRT_HAND_JOINT_COUNT; i++) {
		math_pose_transform(&set.hand_pose.pose, &set.values.hand_joint_set_default[i].relation.pose, &out[i]);
	}
	return true;
}

xrt_result_t
hand_update_inputs(struct xrt_device *xdev)
{
	Hand *h = hand_of(xdev);
	std::lock_guard<std::mutex> lock(h->state->mutex);
	const int64_t now = os_monotonic_get_ns();

	struct xrt_pose joint[XRT_HAND_JOINT_COUNT];
	const bool tracked = get_joints(h, now, joint); // also what the gesture measurements' validity goes by
	Outputs o;
	struct t_hand_gestures g = {};
	if (!tracked) {
		h->state->gestures.reset(now);
	} else if (h->get_gestures(h->ht, h->index, &g)) {
		struct xrt_space_relation head = XRT_SPACE_RELATION_ZERO;
		const bool have_head =
		    xrt_device_get_tracked_pose(h->head, XRT_INPUT_GENERIC_HEAD_POSE, now, &head) == XRT_SUCCESS &&
		    (head.relation_flags & kPoseFlags) == kPoseFlags;
		o = h->state->gestures.update(g, joint, have_head ? &head.pose : NULL, now);
	} else {
		// No measurements (MediaPipe's models missing): the emulated controller's joint pinch, no fist or system.
		h->state->gestures.reset(now);
		if (xrt_device_update_inputs(h->inner) == XRT_SUCCESS) {
			for (uint32_t i = 0; i < h->inner->input_count; i++) {
				if (h->inner->inputs[i].name == XRT_INPUT_HAND_CTRL_EMU_PINCH_BOOL) {
					o.pinch = h->inner->inputs[i].value.boolean;
				}
			}
		}
	}

	const char *side = h->index == 0 ? "Left" : "Right";
	if (tracked && !h->state->tracked) {
		U_LOG_D("%s hand tracked", side);
	}
	if (o.system && !h->state->was.system) {
		U_LOG_I("%s hand: system gesture", side);
	}
	h->state->tracked = tracked;
	h->state->was = o;

	struct xrt_input *in = h->base.inputs;
	in[IN_PINCH].value.vec1.x = o.pinch ? 1.0f : 0.0f;
	in[IN_AIM_ACTIVATE].value.vec1.x = o.pinch ? 1.0f : 0.0f;
	in[IN_GRASP].value.vec1.x = o.fist ? 1.0f : 0.0f;
	in[IN_PINCH_READY].value.boolean = tracked;
	in[IN_AIM_ACTIVATE_READY].value.boolean = tracked;
	in[IN_GRASP_READY].value.boolean = tracked;
	in[IN_SYSTEM].value.boolean = o.system;
	for (int i = 0; i < IN_COUNT; i++) {
		in[i].timestamp = now;
	}
	return XRT_SUCCESS;
}

xrt_result_t
hand_get_hand_tracking(struct xrt_device *xdev,
                       enum xrt_input_name name,
                       int64_t at_ns,
                       struct xrt_hand_joint_set *out,
                       int64_t *out_ns)
{
	return xrt_device_get_hand_tracking(hand_of(xdev)->inner, name, at_ns, out, out_ns);
}

xrt_result_t
hand_get_tracked_pose(struct xrt_device *xdev,
                      enum xrt_input_name name,
                      int64_t at_ns,
                      struct xrt_space_relation *out)
{
	Hand *h = hand_of(xdev);
	*out = XRT_SPACE_RELATION_ZERO;
	const bool aim = name == XRT_INPUT_HAND_AIM_POSE || name == XRT_INPUT_HAND_PINCH_POSE ||
	                 name == XRT_INPUT_HAND_POKE_POSE;
	const bool grip = name == XRT_INPUT_HAND_GRIP_POSE || name == XRT_INPUT_GENERIC_PALM_POSE;
	if (!aim && !grip) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&h->base, U_LOGGING_WARN, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}
	xrt_result_t xret = xrt_device_get_tracked_pose(
	    h->inner, aim ? XRT_INPUT_HAND_CTRL_EMU_AIM_POSE : XRT_INPUT_HAND_CTRL_EMU_GRIP_POSE, at_ns, out);
	if (xret != XRT_SUCCESS || out->relation_flags == XRT_SPACE_RELATION_BITMASK_NONE ||
	    name == XRT_INPUT_HAND_AIM_POSE || name == XRT_INPUT_HAND_GRIP_POSE) {
		return xret;
	}
	// The others are those poses' directions, placed on the joints.
	struct xrt_pose joint[XRT_HAND_JOINT_COUNT];
	if (!get_joints(h, at_ns, joint)) {
		*out = XRT_SPACE_RELATION_ZERO;
		return XRT_SUCCESS;
	}
	if (name == XRT_INPUT_HAND_PINCH_POSE) {
		const struct xrt_vec3 &a = joint[XRT_HAND_JOINT_THUMB_TIP].position;
		const struct xrt_vec3 &b = joint[XRT_HAND_JOINT_INDEX_TIP].position;
		out->pose.position = {(a.x + b.x) / 2, (a.y + b.y) / 2, (a.z + b.z) / 2};
	} else if (name == XRT_INPUT_HAND_POKE_POSE) {
		out->pose = joint[XRT_HAND_JOINT_INDEX_TIP];
	} else {
		out->pose.position = joint[XRT_HAND_JOINT_PALM].position;
	}
	return XRT_SUCCESS;
}

void
hand_destroy(struct xrt_device *xdev)
{
	Hand *h = hand_of(xdev);
	xrt_device_destroy(&h->inner);
	delete h->state;
	u_device_free(&h->base);
}

Hand *
hand_create(struct xrt_device *head,
            struct xrt_device *ht,
            struct xrt_device *inner,
            psvr2_hand_gestures_func_t get_gestures,
            int index)
{
	Hand *h = U_DEVICE_ALLOCATE(Hand, U_DEVICE_ALLOC_NO_FLAGS, IN_COUNT, 0);
	if (h == NULL) {
		return NULL;
	}
	h->inner = inner;
	h->head = head;
	h->ht = ht;
	h->get_gestures = get_gestures;
	h->index = index;
	h->state = new State(index);

	u_device_populate_function_pointers(&h->base, hand_get_tracked_pose, hand_destroy);
	h->base.update_inputs = hand_update_inputs;
	h->base.get_hand_tracking = hand_get_hand_tracking;
	h->base.tracking_origin = inner->tracking_origin;
	h->base.name = XRT_DEVICE_EXT_HAND_INTERACTION;
	h->base.device_type = inner->device_type;
	h->base.supported.hand_tracking = true;
	h->base.supported.orientation_tracking = true;
	h->base.supported.position_tracking = true;
	snprintf(h->base.str, XRT_DEVICE_NAME_LEN, "%s", inner->str);
	snprintf(h->base.serial, XRT_DEVICE_NAME_LEN, "%s", inner->serial);

	const enum xrt_input_name names[IN_COUNT] = {
	    index == 0 ? XRT_INPUT_HT_UNOBSTRUCTED_LEFT : XRT_INPUT_HT_UNOBSTRUCTED_RIGHT,
	    XRT_INPUT_HAND_GRIP_POSE,
	    XRT_INPUT_HAND_AIM_POSE,
	    XRT_INPUT_HAND_PINCH_POSE,
	    XRT_INPUT_HAND_POKE_POSE,
	    XRT_INPUT_GENERIC_PALM_POSE,
	    XRT_INPUT_HAND_PINCH_VALUE,
	    XRT_INPUT_HAND_PINCH_READY,
	    XRT_INPUT_HAND_AIM_ACTIVATE_VALUE,
	    XRT_INPUT_HAND_AIM_ACTIVATE_READY,
	    XRT_INPUT_HAND_GRASP_VALUE,
	    XRT_INPUT_HAND_GRASP_READY,
	    XRT_INPUT_HAND_SYSTEM_CLICK,
	};
	for (int i = 0; i < IN_COUNT; i++) {
		h->base.inputs[i].name = names[i];
		h->base.inputs[i].active = true;
	}
	return h;
}

} // namespace

extern "C" bool
psvr2_hand_interaction_create(struct xrt_device *head,
                              struct xrt_device *ht,
                              struct xrt_device *const hands[2],
                              psvr2_hand_gestures_func_t get_gestures,
                              struct xrt_device *out_xdevs[2])
{
	Hand *made[2] = {hand_create(head, ht, hands[0], get_gestures, 0),
	                 hand_create(head, ht, hands[1], get_gestures, 1)};
	if (made[0] == NULL || made[1] == NULL) {
		for (Hand *h : made) {
			if (h != NULL) {
				delete h->state;
				u_device_free(&h->base);
			}
		}
		return false;
	}
	out_xdevs[0] = &made[0]->base;
	out_xdevs[1] = &made[1]->base;
	U_LOG_I("Bare hands are OpenXR hand interaction devices (pinch, grasp, aim; left hand: system gesture)");
	return true;
}
