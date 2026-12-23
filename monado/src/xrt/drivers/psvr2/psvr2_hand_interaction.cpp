// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Bare hands as OpenXR hand interaction devices (XR_EXT_hand_interaction) for monado-service.
 *
 * The gestures are the SteamVR driver's (ovrn_hand.hpp's MediaPipe path), through the same header-only code and the same
 * tuning: the calibrated rules, the pinch led by the hand fitted in 3D, the finger pinches' claim on the thumb, the laser
 * from the shoulder, and the left hand's full fist at eye level as the system button.
 *
 * There it's the dashboard being open that lets the 3D hand lead and a pinch come before a loose fist (games keep theirs).
 * Here nothing says whether an app's menu or an overlay is pointed at, so it's always so: a loose grip with the thumb on
 * the index finger is a pinch. OVRN_PINCH_3D=0: the rules' pinch and fist alone.
 *
 * @ingroup drv_psvr2
 */

#include "psvr2_hand_interaction.h"

#include "ovrn_gesture_state.hpp"
#include "ovrn_gesture_rules.hpp"
#include "ovrn_gesture_rules_default.hpp"
#include "ovrn_dash_fist.hpp"
#include "ovrn_contact_pinch.hpp"
#include "ovrn_finger_pinch.hpp"
#include "ovrn_hand_aim.hpp"
#include "ovrn_touch_pinch.hpp"

#include "math/m_api.h"
#include "os/os_time.h"
#include "util/u_device.h"
#include "util/u_logging.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>

namespace {

namespace gest = ovrn::gest;
namespace aim = ovrn::aim;
namespace dash = ovrn::dash;
using gest::rules::Output;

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

//! As ovrn_hand.hpp's envOn: on unless the variable says otherwise (0, n, f).
bool
env_on(const char *name)
{
	const char *v = getenv(name);
	return v == NULL || !(v[0] == '0' || v[0] == 'n' || v[0] == 'f');
}

constexpr int kPoseFlags =
    XRT_SPACE_RELATION_POSITION_VALID_BIT | XRT_SPACE_RELATION_ORIENTATION_VALID_BIT;

const gest::rules::Config &
rulesConfig()
{
	static const gest::rules::Config c = [] {
		std::string note;
		gest::rules::Config cfg = gest::rules::loadConfig(gest::rules::kDefaultConfig, &note);
		U_LOG_I("Hand gesture rules: %s", note.c_str());
		if (env_on("OVRN_PINCH_GAP")) {
			gest::rules::widenPinch(&cfg);
		}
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
	      m_fingers(gest::fingers::Params::fromMap(rulesConfig().params[hand])),
	      m_touch(hand == 0 ? gest::TouchPinch::kOnLeft : gest::TouchPinch::kOnRight),
	      m_aim(hand == 0), m_pinchOn(gest::rules::pinchOn(rulesConfig(), hand))
	{
		m_aim.from_shoulder = env_on("OVRN_HAND_AIM");
		m_aim.hold_on_pinch = env_on("OVRN_HAND_HOLD");
	}

	//! The hand is lost, or (@p gone false) only its measurements. The dashboard fist bridges a short loss.
	Outputs
	reset(int64_t now_ns, bool gone = true)
	{
		m_rules.reset(now_ns, "hand not tracked", m_changes, kChanges);
		m_machine.reset("hand not tracked");
		m_fingers.reset();
		m_touch.reset();
		m_contact.reset();
		if (gone) {
			m_aim.reset();
		}
		Outputs out;
		out.system = m_left && m_fist.update(now_ns, false, false);
		return out;
	}

	//! A controller is in the hand's place: nothing goes on being held, and nothing is bridged.
	Outputs
	replaced(int64_t now_ns)
	{
		reset(now_ns);
		m_fist.reset();
		return {};
	}

	//! The aim pose, in the palm's frame, as the laser from the shoulder; false: none (no head pose, switched off).
	bool
	laser(const struct t_hand_gestures *g,
	      const struct xrt_pose joint[XRT_HAND_JOINT_COUNT],
	      const struct xrt_pose *head,
	      int64_t now_ns,
	      struct xrt_pose *out)
	{
		if (head == NULL || !(m_aim.from_shoulder || m_aim.hold_on_pinch)) {
			return false;
		}
		const auto v = [](const struct xrt_vec3 &p) { return aim::V{p.x, p.y, p.z}; };
		const auto q = [](const struct xrt_quat &r) { return aim::Q{r.w, r.x, r.y, r.z}; };
		const struct xrt_pose &palm = joint[XRT_HAND_JOINT_PALM];
		aim::In in;
		in.t_ns = now_ns;
		in.head = v(head->position);
		in.head_rot = q(head->orientation);
		in.knuckle = v(joint[XRT_HAND_JOINT_INDEX_PROXIMAL].position);
		in.palm_rot = q(palm.orientation);
		in.pinch_known = g != NULL && g->valid && g->joint_features_valid;
		in.thumb_index = in.pinch_known ? g->joint_features[gest::rules::geo::F_THUMB_INDEX] : 0.0f;
		in.pinch_on = m_pinchOn;
		in.pinched = g != NULL && m_machine.state().pinch;
		const aim::Ray ray = m_aim.update(in);
		const aim::Q inv = aim::conj(in.palm_rot);
		const aim::V p = aim::rotate(inv, ray.pos - v(palm.position));
		const aim::Q r = inv * aim::looking(ray.dir);
		out->position = {p.x, p.y, p.z};
		out->orientation = {r.x, r.y, r.z, r.w};
		math_quat_normalize(&out->orientation);
		return true;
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
		s.tips_valid = g.tips_valid;
		s.tips_cameras = g.tips_cameras;
		s.tips_fit_valid = g.tips_fit_valid;
		s.tips_fit_led = g.tips_fit_led;
		for (int f = 0; f < 4; f++) {
			s.tip_distance[f] = g.tip_distance[f];
			s.tip_spread[f] = g.tip_spread[f];
			s.tip_reach[f] = g.tip_reach[f];
			s.tip_fit[f] = g.tip_fit[f];
		}
		s.fit_palm_m = g.fit_palm_m;

		const float fit = s.tips_valid && s.tips_fit_valid ? s.tip_fit[0] : NAN;
		if (m_led) {
			m_rules.setFist(true, !s.tips_valid || dash::fullFist(s.tip_reach, false, m_fist.config()));
			m_rules.setTouch(true, fit);
		}
		m_rules.update(s.features, s.valid && s.features_valid, s.confidence, s.timestamp_ns, m_changes, kChanges);
		s.rule_fist_decides = m_rules.decides(Output::Grip);
		s.rule_fist = m_rules.activeOutput(Output::Grip);
		s.rule_block_pinch = m_rules.activeOutput(Output::BlockPinch);
		s.rule_pinch = m_rules.activeOutput(Output::Pinch);
		s.rule_pinch_decides =
		    m_rules.decides(Output::Pinch) && ((s.valid && s.features_valid) || s.rule_pinch);
		updateFingers(s, now_ns);
		const bool followed = m_led && s.tips_valid && s.tips_fit_valid && s.tips_fit_led;
		if (!followed) {
			m_contact.reset();
		}
		if (m_led && s.rule_pinch_decides && s.valid && s.features_valid) {
			followed ? updateContact(s) : updateTouch(s, fit);
		}
		s.rule_block_pinch = s.rule_block_pinch || (!followed && m_fingers.claimsThumb() && !m_machine.state().pinch);
		m_machine.update(s, now_ns);

		const gest::State &st = m_machine.state();
		Outputs out;
		out.pinch = st.pinch;
		out.fist = st.fist;
		if (!m_left) {
			return out; // the system gesture is the left hand's, as in SteamVR
		}

		// Nothing says whether what it opens is open: as if it were, the palm has to face the head too.
		bool in_place = false;
		if (head != NULL) {
			const struct xrt_pose &palm = joint[XRT_HAND_JOINT_PALM];
			const struct xrt_vec3 down = {0, -1, 0}, forward = {0, 0, -1};
			struct xrt_vec3 inner, ahead;
			math_quat_rotate_vec3(&palm.orientation, &down, &inner);
			math_quat_rotate_vec3(&head->orientation, &forward, &ahead);
			struct xrt_vec3 to_eye = {head->position.x - palm.position.x, head->position.y - palm.position.y,
			                          head->position.z - palm.position.z};
			const float l = std::sqrt(to_eye.x * to_eye.x + to_eye.y * to_eye.y + to_eye.z * to_eye.z);
			const bool facing =
			    l > 1e-3f && (inner.x * to_eye.x + inner.y * to_eye.y + inner.z * to_eye.z) / l > kFacing;
			const bool level = dash::atEyeLevel({palm.position.x, palm.position.y, palm.position.z},
			                                    {head->position.x, head->position.y, head->position.z},
			                                    {ahead.x, ahead.y, ahead.z}, m_fist.config());
			in_place = dash::inPlace(level, facing, dash::Dashboard::Unknown);
		}
		const bool full = s.valid && s.tips_valid && s.confidence >= m_machine.config().min_confidence &&
		                  dash::fullFist(s.tip_reach, m_fist.holding(), m_fist.config());
		out.system = m_fist.update(now_ns, full, in_place);
		return out;
	}

private:
	//! The middle, ring and little finger pinches: no inputs for them here, but the index finger's doesn't begin then.
	void
	updateFingers(const gest::Sample &s, int64_t now_ns)
	{
		gest::fingers::Input in;
		in.valid = s.valid && s.tips_valid;
		in.timestamp_ns = s.timestamp_ns;
		in.confidence = s.confidence;
		in.cameras = s.tips_cameras;
		in.fit_valid = s.tips_fit_valid;
		in.fit_palm_m = s.fit_palm_m;
		for (int t = 0; t < gest::fingers::kTips; t++) {
			in.distance[t] = s.tip_distance[t];
			in.spread[t] = s.tip_spread[t];
			in.fit[t] = s.tip_fit[t];
		}
		in.fist = m_machine.state().fist;
		in.index_pinch = m_machine.state().pinch;
		m_fingers.update(in, now_ns);
	}

	//! The pinch while UmeTrack follows the hand, as ovrn_hand.hpp's updateContactPinch; the index finger's only, as here before.
	void
	updateContact(gest::Sample &s)
	{
		namespace geo = gest::rules::geo;
		gest::ContactPinch::Input in;
		in.timestamp_ns = s.timestamp_ns;
		in.reach = in.straightest = 0.0f;
		for (int f = 0; f < gest::ContactPinch::kTips; f++) {
			const float reach = m_rules.smoothed()[geo::F_INDEX_REACH + f];
			in.fit[f] = s.tip_fit[f];
			in.reach += reach / 4.0f;
			in.straightest = std::fmax(in.straightest, reach);
		}
		in.rules = s.rule_pinch;
		in.index_only = true;
		in.grip = m_machine.state().fist;
		in.confidence = s.confidence;
		s.rule_pinch = m_contact.update(in);
		if (s.rule_pinch) {
			s.rule_fist = false; // a pinch bends the finger the fist goes by
		}
	}

	//! The pinch led by the 3D hand, as ovrn_hand.hpp's updateTouchPinch.
	void
	updateTouch(gest::Sample &s, float fit)
	{
		namespace geo = gest::rules::geo;
		gest::TouchPinch::Input in;
		in.timestamp_ns = s.timestamp_ns;
		in.rules = s.rule_pinch;
		in.fist = s.rule_fist;
		in.reach = 0.0f;
		for (int f = 0; f < 4; f++) {
			in.reach += m_rules.smoothed()[geo::F_INDEX_REACH + f] / 4.0f;
		}
		in.other_finger = m_fingers.claimsThumb();
		in.fit = fit;
		in.camera = m_rules.smoothed()[geo::F_THUMB_INDEX];
		in.confidence = s.confidence;
		s.rule_pinch = m_touch.update(in, true);
		if (s.rule_pinch) {
			s.rule_fist = false; // a pinch bends the finger the fist goes by
		}
	}

	//! As skel::palm_faces: the palm's inner side within about 50 degrees of the direction to the eyes.
	static constexpr float kFacing = 0.65f;
	static constexpr int kChanges = 16;
	const bool m_left;
	gest::rules::Change m_changes[kChanges];
	gest::rules::Engine m_rules;
	gest::Machine m_machine;
	gest::fingers::Detector m_fingers;
	gest::TouchPinch m_touch;
	gest::ContactPinch m_contact;
	dash::Fist m_fist;
	aim::Aim m_aim;
	float m_pinchOn;
	const bool m_led = env_on("OVRN_PINCH_3D");
};

//! The device's C++ side (struct Hand is C allocated).
struct State
{
	explicit State(int hand) : gestures(hand) {}
	std::atomic<bool> replaced{false}; //!< psvr2_hand_interaction_set_replaced
	std::mutex mutex; //!< clients update the inputs from their own threads
	HandGestures gestures;
	Outputs was;
	bool tracked = false;
	bool have_aim = false;
	struct xrt_pose aim = XRT_POSE_IDENTITY; //!< in the palm's frame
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
	if (h->state->replaced) {
		return false;
	}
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
	struct xrt_space_relation head = XRT_SPACE_RELATION_ZERO;
	const bool have_head =
	    tracked && xrt_device_get_tracked_pose(h->head, XRT_INPUT_GENERIC_HEAD_POSE, now, &head) == XRT_SUCCESS &&
	    (head.relation_flags & kPoseFlags) == kPoseFlags;
	h->state->have_aim = false;
	if (h->state->replaced) {
		o = h->state->gestures.replaced(now);
	} else if (!tracked) {
		o = h->state->gestures.reset(now);
	} else if (h->get_gestures(h->ht, h->index, &g)) {
		o = h->state->gestures.update(g, joint, have_head ? &head.pose : NULL, now);
		h->state->have_aim =
		    h->state->gestures.laser(&g, joint, have_head ? &head.pose : NULL, now, &h->state->aim);
	} else {
		// No measurements (MediaPipe's models missing): the emulated controller's joint pinch, no fist or system.
		o = h->state->gestures.reset(now, false);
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
	if (hand_of(xdev)->state->replaced) {
		*out = {};
		*out_ns = at_ns;
		return XRT_SUCCESS;
	}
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
	if (h->state->replaced) {
		return XRT_SUCCESS;
	}
	const bool aim = name == XRT_INPUT_HAND_AIM_POSE || name == XRT_INPUT_HAND_PINCH_POSE ||
	                 name == XRT_INPUT_HAND_POKE_POSE;
	const bool grip = name == XRT_INPUT_HAND_GRIP_POSE || name == XRT_INPUT_GENERIC_PALM_POSE;
	if (!aim && !grip) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&h->base, U_LOGGING_WARN, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}
	if (name == XRT_INPUT_HAND_AIM_POSE) {
		// The laser as of the last inputs, carried by the palm's pose now (as SteamVR's tip pose).
		bool have_aim;
		struct xrt_pose in_palm;
		{
			std::lock_guard<std::mutex> lock(h->state->mutex);
			have_aim = h->state->have_aim;
			in_palm = h->state->aim;
		}
		struct xrt_pose joint[XRT_HAND_JOINT_COUNT];
		if (have_aim && get_joints(h, at_ns, joint)) {
			math_pose_transform(&joint[XRT_HAND_JOINT_PALM], &in_palm, &out->pose);
			out->relation_flags = (enum xrt_space_relation_flags)(
			    kPoseFlags | XRT_SPACE_RELATION_POSITION_TRACKED_BIT | XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT);
			return XRT_SUCCESS;
		}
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

extern "C" void
psvr2_hand_interaction_set_replaced(struct xrt_device *xdev, bool replaced)
{
	hand_of(xdev)->state->replaced = replaced;
}
