// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A tracked bare hand as a SteamVR controller: its own device type (playstation_vr2_hand), the palm as the
 *         pose, the full hand skeleton from the tracked joints, pinch and grab as the trigger and grip.
 *
 * The hand is its own device next to the Sense controllers, never pretending to be another controller: SteamVR apps
 * that support skeletal input get the real joints through /input/skeleton/left|right (VRSkeletalTracking_Full, both
 * motion ranges the same, as no controller is held), and the profile's remapping lets apps with only Index or Touch
 * bindings use the trigger and grip. The hand stands in for the Sense controller of its side: it is connected only
 * while that controller isn't there.
 *
 * Its pose is OpenXR's palm joint (-Z along the fingers, +Y out of the back of the hand: as a controller held pointing
 * forward), the skeleton's root. Poses come from the backend's hand tracking, which answers from its latest result:
 * nothing here waits for a camera frame.
 *
 * It presents itself as SteamVR's own tracked hands do (Valve's vrlink driver, svl_hand_interaction_augmented): hand
 * priority -1 in the profile, the hand tracking status icons (from SteamVR's vrlink resources, referenced in place),
 * /pose/raw, /pose/grip and /pose/tip made by the driver (tip: the dashboard's laser, from the index knuckle along the
 * hand), per-finger pinches, and a system button on each hand: an open palm toward the face, raised, held about 1 s (with
 * MediaPipe's gestures; without them, the palm toward the face with an index pinch held), which the dashboard binding
 * uses to open and close the dashboard (Valve's has it on the left hand only).
 * @ingroup st_ovrn
 */

#pragma once

#include "ovrn_device.hpp"
#include "ovrn_hand_gestures.hpp"
#include "ovrn_led_pinch.hpp"
#include "ovrn_pinch_net_weights.hpp"
#include "ovrn_finger_pinch.hpp"
#include "ovrn_touch_pinch.hpp"
#include "ovrn_gesture_state.hpp"
#include "ovrn_dash_click.hpp"
#include "ovrn_dash_fist.hpp"
#include "ovrn_hand_aim.hpp"
#include "ovrn_hand_gate.hpp"
#include "ovrn_hand_share.hpp"
#include "ovrn_gesture_rules.hpp"
#include "ovrn_gesture_rules_default.hpp"
#include "ovrn_microgestures.hpp"
#ifdef OVRN_HAND_DIAG
#include "t_hand_diag.h"
#endif

#include <cstdlib>
#include <string>

namespace ovrn {

class HandDevice final : public TrackedDevice
{
public:
	HandDevice(Backend *backend, Hand hand)
	    : TrackedDevice(vr::TrackedDeviceClass_Controller, serialFor(backend, hand)), m_backend(backend), m_hand(hand),
	      m_joints(skel::detail::reference_rest(hand == Hand::Left, &m_restSource), hand == Hand::Left),
	      m_mp(gestureConfig()), m_mpDebug(envFlag("OVRN_GESTURE_DEBUG"))
	{
		const DisplayInfo d = backend->display();
		if (d.refresh_hz > 1.0) {
			m_seenInNs = (int64_t)((1.0 / d.refresh_hz + d.vsync_to_photons_s) * 1e9);
		}
	}

	~HandDevice()
	{
		if (m_fingerFile != nullptr) {
			std::fclose(m_fingerFile);
		}
	}

	Hand
	hand() const
	{
		return m_hand;
	}

	//! Whether the hand stands in for its controller now: hand tracking is there and the Sense of that side isn't.
	bool
	inUse() const
	{
		return m_backend->hasHandTracking() && !m_backend->controllerConnected(m_hand);
	}

	/*!
	 * The palm's pose (pose thread), as it will be when the picture drawn from it is on the display: one refresh from now and
	 * the way from there to light. No velocities: SteamVR adds nothing to it. (Until 2026-12-23 the hand was given as it is
	 * now, beside a head predicted for the display.)
	 */
	void
	updatePose(int64_t now_ns) override
	{
		vr::DriverPose_t pose = identityPose();
		setWorld(pose, m_backend->worldFromDriver());
		pose.deviceIsConnected = inUse();
		HandJoints j;
		if (!pose.deviceIsConnected || !m_backend->handJoints(m_hand, now_ns + m_seenInNs, &j) || !j.active || !j.joint_valid[0]) {
			pose.poseIsValid = false;
			pose.result = pose.deviceIsConnected ? vr::TrackingResult_Running_OutOfRange
			                                     : vr::TrackingResult_Uninitialized;
			submitPose(pose);
			return;
		}
		const Pose &palm = j.joint[0];
		pose.poseIsValid = true;
		pose.result = vr::TrackingResult_Running_OK;
		pose.qRotation = {palm.orientation.w, palm.orientation.x, palm.orientation.y, palm.orientation.z};
		pose.vecPosition[0] = palm.position.x;
		pose.vecPosition[1] = palm.position.y;
		pose.vecPosition[2] = palm.position.z;
		pose.poseTimeOffset = (double)(now_ns + m_seenInNs - ovrn::now_ns()) * 1e-9;
		submitPose(pose);
	}

	//! The skeleton and the gesture inputs (RunFrame thread, once per frame). A lost hand keeps its last skeleton.
	void
	updateInputs(int64_t now_ns)
	{
		if (!active() || m_skeleton == vr::k_ulInvalidInputComponentHandle) {
			return;
		}
		HandJoints j;
		gestureLog(now_ns);
		m_stat.frames++;
		if (!inUse() || !m_backend->handJoints(m_hand, now_ns + m_seenInNs, &j) || !j.active || !j.joint_valid[0]) {
			m_tracked = false;
			shareHand(nullptr, now_ns);
			m_aim.reset();
			m_fingers.reset();
			m_ledPinch.reset();
			m_dash.lost(now_ns);
			m_touchPinch.reset();
			sendDash({});
			logGestureEvents(m_mp.reset("hand not tracked"), now_ns);
			setHandGestures(nullptr);
			releaseFormulaGestures();
			ruleChanges(m_rules.reset(now_ns, "hand not tracked", m_ruleChanges, kRuleChanges), &sample_none());
			// Nothing held any more, but not to the dashboard's click: it remembers a pinch held through a short loss.
			setOutputs(skel::Gestures{}, false, false, false);
			setHandGestures(nullptr);
			pressLog(nullptr, now_ns);
			sendSystem(); // the headset button still works

			return;
		}
		m_stat.tracked++;
		const skel::Joints in_root = inPalm(j);
		vr::VRBoneTransform_t bones[skel::kBoneCount];
		if (m_joints.convert(in_root, bones)) {
			vr::VRDriverInput()->UpdateSkeletonComponent(m_skeleton, vr::VRSkeletalMotionRange_WithController, bones,
			                                             skel::kBoneCount);
			vr::VRDriverInput()->UpdateSkeletonComponent(m_skeleton, vr::VRSkeletalMotionRange_WithoutController,
			                                             bones, skel::kBoneCount);
			m_updates++;
		}
		if (!m_tracked) {
			log("ovrn: %s hand tracked\n", m_hand == Hand::Left ? "left" : "right");
		}
		m_tracked = true;
		const skel::Gestures g = skel::gestures(in_root, j.radius);
		if (!m_aimOn) {
			updateTip(in_root);
		}
		updatePoke(in_root);
		/*
		 * MediaPipe's gesture measurements when the hand tracker has them (MERCURY_MEDIAPIPE_GESTURES): pinch and
		 * fist from them, through the debounced state machine. While they're on but this frame's is invalid (hand
		 * doubtful, old), the gestures are released rather than switching to the joint rules and back. Without
		 * them (off, models missing), the joint-based gestures as before.
		 */
		gest::Sample sample;
		const bool mp_on = m_backend->handGestures(m_hand, &sample);
		if (mp_on) {
			// The tracker's profile decides the gesture tuning; a change (start, switch) starts the gestures afresh.
			const std::string profile = m_backend->handTrackingProfile();
			if (profile != m_gestureProfile) {
				m_gestureProfile = profile;
				logGestureEvents(m_mp.reset("hand tracking profile changed"), now_ns);
				m_mp = gest::Machine(gestureConfig(profile));
				log("ovrn: %s hand gestures: tuning for the '%s' hand tracking profile\n",
				    m_hand == Hand::Left ? "left" : "right", profile.empty() ? "default" : profile.c_str());
			}
		}
		if (mp_on) {
			/*
			 * The calibrated rules (fitted on labelled recordings; ovrn_gesture_rules.hpp) on this frame's joint
			 * features: an enabled fist rule decides the fist, an active point / claw rules out a pinch. The pinch
			 * itself stays the custom mapping's (the joints don't carry it on these cameras).
			 *
			 * With the dashboard open a fist comes before the pinch only as a full one. In games as ever: there a loose
			 * grip holds things, and a pinch would drop them.
			 */
			m_rules.setFist(m_dashboard != dash::Dashboard::Closed,
			                !sample.tips_valid || dash::fullFist(sample.tip_reach, false, m_dashFist.config()));
			// In games too, a pinch that's on ends for a full fist only (index-and-middle pinches turned into grips).
			m_rules.setPinchKeeps(true);
			// Games keep the pinch they have here too.
			m_rules.setTouch(m_dashboard != dash::Dashboard::Closed,
			                 sample.tips_valid && sample.tips_fit_valid ? sample.tip_fit[0] : NAN);
			ruleChanges(m_rules.update(sample.features, sample.valid && sample.features_valid, sample.confidence,
			                           sample.timestamp_ns, m_ruleChanges, kRuleChanges),
			            &sample);
			sample.rule_fist_decides = m_rules.decides(gest::rules::Output::Grip);
			sample.rule_fist = m_rules.activeOutput(gest::rules::Output::Grip);
			sample.rule_block_pinch = m_rules.activeOutput(gest::rules::Output::BlockPinch);
			/*
			 * The formula pinch (thumb tip to index tip) decides whenever this frame has the joint measurements, or
			 * while its pinch is held through a short dropout (the rules' grace time); otherwise the fallback (the
			 * image detector if installed, else the gesture mapping) covers the frame.
			 */
			sample.rule_pinch = m_rules.activeOutput(gest::rules::Output::Pinch);
			/*
			 * In the dashboard only the index pinch clicks: a middle, ring or little pinch there clicked wherever the laser
			 * pointed, and SteamVR closes its dashboard on a click off its panels (2026-12-04 22:25: closed twice, each
			 * right after a finger pinch of the laser hand). In games every finger pinch is the trigger.
			 */
			if (m_dashboard != dash::Dashboard::Closed && m_rules.activeFingerPinch()) {
				sample.rule_pinch = false;
			}
			sample.rule_pinch_decides = m_rules.decides(gest::rules::Output::Pinch) &&
			                            ((sample.valid && sample.features_valid) || sample.rule_pinch);
			m_stat.pinch_formula += sample.rule_pinch_decides ? 1 : 0;
			m_stat.pinch_image += !sample.rule_pinch_decides && sample.pinch_image_valid ? 1 : 0;
			m_stat.pinch_mapping +=
			    !sample.rule_pinch_decides && !sample.pinch_image_valid && sample.custom_valid ? 1 : 0;
			// The middle, ring and little finger pinches; while one has the thumb, the index finger's doesn't begin.
			updateFingers(j, sample, now_ns);
			const bool led = m_ledPinch.takes(sample), waits = m_ledPinch.waits(sample, now_ns);
			if (waits) {
				m_pressWaits++;
			} else if (led) {
				updateLedPinch(sample);
			} else {
				m_ledPinch.reset();
				updateTouchPinch(sample);
			}
			/*
			 * The finger detector having the thumb blocks the index finger's pinch only. Since the middle, ring and little
			 * pinches are the trigger too (2026-12-04), its claim blocked exactly those (16:40 session: 640 left and 859
			 * right blocked frames, all with the detector claiming; offline on it, clicks in clear pinches left 10 -> 15
			 * of 24, right 19 -> 28 of 35 with the claim kept for the index pinch).
			 */
			sample.rule_block_pinch = sample.rule_block_pinch ||
			                          (!led && thumbClaimed() && !m_mp.state().pinch);
			if (!waits) {
				logGestureEvents(m_mp.update(sample, now_ns), now_ns, &sample);
			}
			diagRules(sample);
			updateFormulaGestures(j, now_ns, sample);
			m_stat.mp_frames++;
			m_stat.mp_valid += m_mp.state().valid ? 1 : 0;
		} else if (m_mp.state().valid) {
			logGestureEvents(m_mp.reset("gesture measurements unavailable"), now_ns);
			m_fingers.reset();
			releaseFormulaGestures();
			ruleChanges(m_rules.reset(now_ns, "gesture measurements unavailable", m_ruleChanges, kRuleChanges),
			            &sample_none());
		}
		/*
		 * No hand gesture opens the dashboard (user 2026-12-04: "just remove open dashboard gesture ... only using the
		 * camera passthrough button works reliably"). The fist at eye level took loose pinches at chest height; the open
		 * palm raised to the eyes was where the bottom cameras can't hold a hand (lost about every 0.4 s there, its 0.6 s
		 * hold never completed). The headset button (sendSystem) is the system button.
		 */
		bool facing_head = false; // for the log: how often the palm faces the head
		TrackedPose head;
		if (m_backend->headPose(now_ns, &head) && head.position_valid) {
			using namespace skel::detail;
			const Pose &palm = j.joint[0];
			facing_head = skel::palm_faces(V{(float)palm.position.x, (float)palm.position.y, (float)palm.position.z},
			                               Q{(float)palm.orientation.w, (float)palm.orientation.x,
			                                 (float)palm.orientation.y, (float)palm.orientation.z},
			                               V{(float)head.pose.position.x, (float)head.pose.position.y,
			                                 (float)head.pose.position.z});
		}
		sendSystem();

		m_stat.palm_facing += facing_head ? 1 : 0;
		m_stat.max_pinch = std::max(m_stat.max_pinch, g.pinch);
		m_stat.max_grab = std::max(m_stat.max_grab, g.grab);

		skel::Gestures out = g;
		if (m_aimOn) {
			updateAim(j, now_ns, sample, mp_on);
		}
		if (mp_on) {
			// Trigger = pinch, grip = fist (the dashboard gesture is an open palm: neither).
			const gest::State &st = m_mp.state();
			out.pinch = m_mp.pinchValue();
			out.finger_pinch[0] = out.pinch;
			out.grab = st.fist ? 1.0f : 0.0f;
			// The fingers' own pinches (ovrn_finger_pinch.hpp): 1 while pinching, under kOpenValue otherwise.
			for (int i = 0; i < gest::fingers::kFingers; i++) {
				out.finger_pinch[1 + i] = m_fingers.state(i).value;
			}
			if (const int f = st.pinch ? m_ledPinch.finger() : -1; f > 0) {
				out.finger_pinch[f] = 1.0f;
			}
			setOutputs(out, st.pinch, st.fist);
			setHandGestures(&st);
		} else {
			setGestures(out);
		}
		pressLog(&j.joint[0], now_ns);
		shareHand(&j, now_ns); // last: with this frame's laser and clicks
	}

	//! SteamVR opened or closed the dashboard (RunFrame thread).
	void
	setDashboard(bool open)
	{
		m_dashboard = open ? dash::Dashboard::Open : dash::Dashboard::Closed;
		if (m_dash.state() != dash::Click::State::Idle) {
			log("ovrn: %s hand: the dashboard %s during its click: let go\n", m_hand == Hand::Left ? "left" : "right",
			    open ? "opened" : "closed");
		}
		m_dash.drop(now_ns());
		if (m_dashClick != vr::k_ulInvalidInputComponentHandle) {
			sendDash({});
		}
	}

	//! SteamVR said which device has the dashboard's laser (RunFrame thread); invalid index: not known any more.
	void
	setLaserDevice(uint32_t device)
	{
		m_laser.set(device);
	}

	/*!
	 * The headset button while bare hands are in use (RunFrame thread, from the provider): pressed, it presses this
	 * hand's system button, which SteamVR's dashboard binding for the hands turns into "toggle dashboard".
	 */
	void
	setHeadButton(bool down)
	{
		m_headButton = down;
	}

	//! The system button: the headset button (sent when it changes); no hand gesture presses it (2026-12-04).
	void
	sendSystem()
	{
		const bool down = m_headButton;
		if (down != m_systemSent) {
			m_systemSent = down;
			vr::VRDriverInput()->UpdateBooleanComponent(m_system, down, 0.0);
		}
	}

	//! How many skeletons SteamVR got (for the tests and the log).
	uint64_t
	skeletonUpdates() const
	{
		return m_updates;
	}

protected:
	vr::EVRInitError
	activate(uint32_t) override
	{
		setIdentity(info(), m_backend->universe());
		vr::VRProperties()->SetInt32Property(m_container, vr::Prop_ControllerRoleHint_Int32,
		                                     m_hand == Hand::Left ? vr::TrackedControllerRole_LeftHand
		                                                          : vr::TrackedControllerRole_RightHand);
		vr::IVRDriverInput *in = vr::VRDriverInput();
		in->CreateScalarComponent(m_container, "/input/trigger/value", &m_trigger, vr::VRScalarType_Absolute,
		                          vr::VRScalarUnits_NormalizedOneSided);
		in->CreateBooleanComponent(m_container, "/input/trigger/click", &m_triggerClick);
		in->CreateScalarComponent(m_container, "/input/grip/value", &m_grip, vr::VRScalarType_Absolute,
		                          vr::VRScalarUnits_NormalizedOneSided);
		in->CreateBooleanComponent(m_container, "/input/grip/click", &m_gripClick);
		static const char *const kPinch[4] = {"/input/index_pinch/value", "/input/middle_pinch/value",
		                                      "/input/ring_pinch/value", "/input/pinky_pinch/value"};
		for (int f = 0; f < 4; f++) {
			in->CreateScalarComponent(m_container, kPinch[f], &m_pinch[f], vr::VRScalarType_Absolute,
			                          vr::VRScalarUnits_NormalizedOneSided);
		}
		in->CreateBooleanComponent(m_container, "/input/system/click", &m_system);
		in->CreateBooleanComponent(m_container, "/input/dashboard_click/click", &m_dashClick);
		in->CreateBooleanComponent(m_container, "/input/dashboard_lock/click", &m_dashLock);
		in->CreateBooleanComponent(m_container, "/input/dashboard_switch/click", &m_dashSwitch);
		for (int i = 0; i < kHandGestureCount; i++) {
			in->CreateBooleanComponent(m_container, kHandGestures[i].path, &m_handGesture[i]);
		}
		for (int i = 0; i < kFormulaInputs; i++) {
			in->CreateBooleanComponent(m_container, kFormulaInputPaths[i], &m_formulaInput[i]);
		}
		// The poses apps and the dashboard bind (no render model gives them): raw and grip at the palm, tip ahead.
		in->CreatePoseComponent(m_container, "/pose/raw", &m_poseRaw);
		in->CreatePoseComponent(m_container, "/pose/grip", &m_poseGrip);
		in->CreatePoseComponent(m_container, "/pose/tip", &m_poseTip);
		in->CreatePoseComponent(m_container, "/pose/poke", &m_posePoke);
		const vr::HmdMatrix34_t identity = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}};
		in->UpdatePoseComponent(m_poseRaw, &identity, 0.0);
		in->UpdatePoseComponent(m_poseGrip, &identity, 0.0);
		setTip({0.0f, 0.0f, -0.08f}); // until the hand is seen: 8 cm ahead of the palm, about the index knuckle
		const bool left = m_hand == Hand::Left;
		const vr::EVRInputError err = in->CreateSkeletonComponent(
		    m_container, left ? "/input/skeleton/left" : "/input/skeleton/right",
		    left ? "/skeleton/hand/left" : "/skeleton/hand/right", "/pose/raw", vr::VRSkeletalTracking_Full, nullptr,
		    0, &m_skeleton);
		if (err != vr::VRInputError_None) {
			m_skeleton = vr::k_ulInvalidInputComponentHandle;
			log("ovrn: %s tracked hand: skeleton not created (error %d)\n", left ? "left" : "right", (int)err);
		} else {
			// Both motion ranges hold a hand from the start (the reference hand at rest) until it's tracked.
			vr::VRBoneTransform_t bones[skel::kBoneCount];
			m_joints.convert(m_joints.openxr_frames_at_rest(), bones);
			in->UpdateSkeletonComponent(m_skeleton, vr::VRSkeletalMotionRange_WithController, bones, skel::kBoneCount);
			in->UpdateSkeletonComponent(m_skeleton, vr::VRSkeletalMotionRange_WithoutController, bones,
			                            skel::kBoneCount);
		}
		log("ovrn: %s tracked hand (%s), full skeleton from the cameras' hand tracking; bones from %s\n",
		    left ? "left" : "right", m_serial.c_str(), m_restSource.c_str());
		return vr::VRInitError_None;
	}

private:
	static std::string
	serialFor(Backend *backend, Hand hand)
	{
		return backend->headInfo().serial + (hand == Hand::Left ? "-hand-left" : "-hand-right");
	}

	DeviceInfo
	info() const
	{
		DeviceInfo d;
		d.manufacturer = m_backend->headInfo().manufacturer;
		d.model = m_hand == Hand::Left ? "PS VR2 tracked hand (left)" : "PS VR2 tracked hand (right)";
		d.serial = m_serial;
		d.controller_type = "playstation_vr2_hand";
		d.input_profile = "{monado_psvr2}/input/playstation_vr2_hand_profile.json";
		/*
		 * The model SteamVR's own tracked hands use: a small pointer marker at /pose/tip (vrlink's shuttlecock).
		 * SteamVR draws the hand itself from the skeleton; without a model it drew a generic controller (2026-11-20).
		 */
		d.render_model = "{vrlink}/rendermodels/shuttlecock";
		// SteamVR's own hand tracking icons (its vrlink driver's resources, part of every SteamVR install).
		const std::string icon = std::string("{vrlink}/icons/") + (m_hand == Hand::Left ? "left" : "right") + "_handtracking_";
		d.string_props = {
		    {vr::Prop_NamedIconPathDeviceOff_String, icon + "off.png"},
		    {vr::Prop_NamedIconPathDeviceSearching_String, icon + "searching.gif"},
		    {vr::Prop_NamedIconPathDeviceSearchingAlert_String, icon + "searching.gif"},
		    {vr::Prop_NamedIconPathDeviceReady_String, icon + "ready.png"},
		    {vr::Prop_NamedIconPathDeviceReadyAlert_String, icon + "ready_info.png"},
		    {vr::Prop_NamedIconPathDeviceNotReady_String, icon + "off.png"},
		    {vr::Prop_NamedIconPathDeviceStandby_String, icon + "off.png"},
		    {vr::Prop_NamedIconPathDeviceAlertLow_String, icon + "ready_info.png"},
		};
		return d;
	}

	/*!
	 * The joints for the hand renderer (targets/steamvr_hand_view), in SteamVR's raw tracking universe, as every device
	 * pose is there: the room transform applied. @p j null: no hand now.
	 */
	void
	shareHand(const HandJoints *j, int64_t now_ns)
	{
		static share::Writer writer; // both hands' (RunFrame thread)
		share::Hand out;
		out.stored_ns = now_ns;
		out.at_ns = now_ns + m_seenInNs;
		if (j != nullptr) {
			out.active = 1;
			out.seen_ns = j->timestamp_ns;
			// A measured hand is some 40 ms old; one the tracker keeps in place has the time it was asked for.
			out.held = j->timestamp_ns >= out.at_ns ? 1 : 0;
			const WorldTransform t = m_backend->worldFromDriver();
			for (int i = 0; i < share::kJoints; i++) {
				share::toWorld(t.rotation, t.translation, j->joint[i].position, out.pos[i]);
				out.valid |= j->joint_valid[i] ? 1u << i : 0;
			}
			if (m_rayOn) {
				const Vec3 pos{m_ray.pos.x, m_ray.pos.y, m_ray.pos.z}, dir{m_ray.dir.x, m_ray.dir.y, m_ray.dir.z};
				share::toWorld(t.rotation, t.translation, pos, out.ray_pos);
				share::toWorld(t.rotation, Vec3{}, dir, out.ray_dir);
			}
			out.ray_held = m_aim.holding() ? 1 : 0;
			out.click_down = m_dashOut.down ? 1 : 0;
			out.pinch_down = m_triggerOn ? 1 : 0;
			out.lock_down = m_dashOut.lock ? 1 : 0;
		}
		writer.put(m_hand == Hand::Left ? 0 : 1, out);
		m_rayOn = m_rayOn && j != nullptr;
	}

	//! The joints in the palm's frame (the skeleton's root).
	static skel::Joints
	inPalm(const HandJoints &j)
	{
		using namespace skel::detail;
		auto q = [](const Quat &r) { return normalized(Q{(float)r.w, (float)r.x, (float)r.y, (float)r.z}); };
		auto v = [](const Vec3 &p) { return V{(float)p.x, (float)p.y, (float)p.z}; };
		const Q palm = q(j.joint[0].orientation);
		const Q inv{palm.w, -palm.x, -palm.y, -palm.z};
		const V origin = v(j.joint[0].position);
		skel::Joints out;
		for (int i = 0; i < skel::kJointCount; i++) {
			out.pos[i] = rotate(inv, v(j.joint[i].position) - origin);
			out.rot[i] = normalized(inv * q(j.joint[i].orientation));
			out.valid[i] = j.joint_valid[i];
		}
		return out;
	}

	/*!
	 * The tip pose (the dashboard's laser) follows the index knuckle in the palm's frame, smoothed (0.1 s) so the
	 * laser's origin doesn't shake with the joints; it keeps the palm's direction (along the hand). Gated on the
	 * palm and wrist only (features_up, A3/4a): a doubted fingertip flag must not take the laser down.
	 */
	void
	updateTip(const skel::Joints &in_palm)
	{
		using namespace skel::detail;
		if (!features_up(in_palm)) {
			return;
		}
		const float a = 0.1f; // per frame at ~90 Hz: about 0.1 s
		m_tipPos = m_tipPos + (in_palm.pos[7] - m_tipPos) * a;
		setTip(m_tipPos);
	}

	/*!
	 * The tip pose from the shoulder and put back for a pinch (ovrn_hand_aim.hpp; OVRN_HAND_AIM, OVRN_HAND_HOLD),
	 * given in the hand's frame. VRChat's and other apps' hands come from the palm and the skeleton, which stay.
	 */
	void
	updateAim(const HandJoints &j, int64_t now_ns, const gest::Sample &sample, bool mp_on)
	{
		TrackedPose head;
		if (!features_up(j) || !m_backend->headPose(now_ns + m_seenInNs, &head) || !head.position_valid) {
			return; // the head at the hand's moment: the laser goes from the one through the other
		}
		const auto v = [](const Vec3 &p) { return aim::V{(float)p.x, (float)p.y, (float)p.z}; };
		const auto q = [](const Quat &r) { return aim::Q{(float)r.w, (float)r.x, (float)r.y, (float)r.z}; };
		aim::In in;
		in.t_ns = now_ns;
		in.head = v(head.pose.position);
		in.head_rot = q(head.pose.orientation);
		in.knuckle = v(j.joint[7].position);
		in.palm_rot = q(j.joint[0].orientation);
		using namespace xrt::tracking::hand::mercury::gesture;
		in.pinch_known = mp_on && sample.valid && sample.features_valid;
		in.thumb_index = sample.features[F_THUMB_INDEX];
		in.pinch_on = m_pinchOn;
		in.pinched = mp_on && m_mp.state().pinch;
		const bool held = m_aim.holding();
		const aim::Ray ray = m_aim.update(in);
		m_ray = ray;
		m_rayOn = true;
		m_aimHolds += !held && m_aim.holding() ? 1 : 0;
		const aim::Q inv = aim::conj(in.palm_rot);
		const aim::V p = aim::rotate(inv, ray.pos - v(j.joint[0].position));
		const aim::Q r = inv * aim::looking(ray.dir);
		const aim::V x = aim::rotate(r, {1, 0, 0}), y = aim::rotate(r, {0, 1, 0}), z = aim::rotate(r, {0, 0, 1});
		const vr::HmdMatrix34_t m = {{{x.x, y.x, z.x, p.x}, {x.y, y.y, z.y, p.y}, {x.z, y.z, z.z, p.z}}};
		vr::VRDriverInput()->UpdatePoseComponent(m_poseTip, &m, 0.0);
	}

	void
	setTip(skel::detail::V p)
	{
		m_tipPos = p;
		const vr::HmdMatrix34_t m = {{{1, 0, 0, p.x}, {0, 1, 0, p.y}, {0, 0, 1, p.z}}};
		vr::VRDriverInput()->UpdatePoseComponent(m_poseTip, &m, 0.0);
	}

	/*!
	 * Every 10 s while the hand was tracked: what the gestures sent SteamVR (RunFrame thread), to tell "the gesture
	 * never fired" from "it fired but nothing reacted": tracked share, trigger (pinch) / grip (grab) / system clicks
	 * and time held, peak pinch and grab values, how often the palm faced the head (the dashboard gesture's pose).
	 */
	void
	gestureLog(int64_t now_ns)
	{
		if (m_stat.since_ns == 0) {
			m_stat.since_ns = now_ns;
			return;
		}
		if (now_ns - m_stat.since_ns < 10'000'000'000LL) {
			return;
		}
		const gest::Stats s = m_mp.takeStats(); // this period's, logged or not
		if (m_stat.tracked > 0) {
			const double n = (double)m_stat.frames;
			log("ovrn: %s hand gestures (10 s): tracked %.0f%%; trigger %u clicks, on %.0f%%; grip %u clicks, on "
			    "%.0f%%; system %u; peak pinch %.2f, grab %.2f; palm toward the head %.0f%%\n",
			    m_hand == Hand::Left ? "left" : "right", 100.0 * m_stat.tracked / n, m_stat.trigger_clicks,
			    100.0 * m_stat.trigger_on / n, m_stat.grip_clicks, 100.0 * m_stat.grip_on / n, m_stat.system_clicks,
			    m_stat.max_pinch, m_stat.max_grab, 100.0 * m_stat.palm_facing / n);
			if (m_stat.mp_frames > 0) {
				log("ovrn: %s hand MediaPipe gestures (10 s): valid %.0f%% of tracked; %u frames, rejected: "
				    "%u invalid, %u old, %u low confidence, %u re-found; closest pinch %.2f (on < %.2f, off > "
				    "%.2f); categories: fist %u, open palm %u, pointing up %u, victory %u, I-love-you %u, none %u\n",
				    m_hand == Hand::Left ? "left" : "right", 100.0 * m_stat.mp_valid / m_stat.mp_frames,
				    s.frames, s.rejected_invalid, s.rejected_stale, s.rejected_low_confidence, s.reassociated,
				    s.frames > 0 ? s.min_pinch : 0.0f, m_mp.config().pinch_on, m_mp.config().pinch_off,
				    s.category[gest::ClosedFist], s.category[gest::OpenPalm], s.category[gest::PointingUp],
				    s.category[gest::Victory], s.category[gest::ILoveYou], s.category[gest::None]);
				log("ovrn: %s hand Hand Landmarker gestures (10 s presses): point %u, thumbs up %u, thumbs down %u, "
				    "victory %u, I-love-you %u, open palm %u\n",
				    m_hand == Hand::Left ? "left" : "right", m_handGestureClicks[0], m_handGestureClicks[1],
				    m_handGestureClicks[2], m_handGestureClicks[3], m_handGestureClicks[4], m_handGestureClicks[5]);
				for (uint32_t &c : m_handGestureClicks) {
					c = 0;
				}
				if (m_aimOn) {
					log("ovrn: %s hand laser (10 s): put back for a pinch %u times\n", m_hand == Hand::Left ? "left" : "right",
					    m_aimHolds);
					m_aimHolds = 0;
				}
				log("ovrn: %s hand formula gestures (10 s presses): palm pinch %u, poke ready %u, thumb tap %u, double "
				    "tap %u, swipe left %u, right %u, forward %u, back %u; palm angle now %.0f deg (limit %.0f); pinch "
				    "strength middle %.2f ring %.2f little %.2f\n",
				    m_hand == Hand::Left ? "left" : "right", m_formulaPresses[0], m_formulaPresses[1], m_formulaPresses[2],
				    m_formulaPresses[3], m_formulaPresses[4], m_formulaPresses[5], m_formulaPresses[6],
				    m_formulaPresses[7], m_palmAngle, m_microParams.palm_angle_deg, m_strength[0], m_strength[1],
				    m_strength[2]);
				for (uint32_t &c : m_formulaPresses) {
					c = 0;
				}
				for (int f = 0; f < gest::fingers::kFingers; f++) {
					namespace fg = gest::fingers;
					const fg::State &s = m_fingers.state(f);
					char near[256];
					int at = 0;
					near[0] = '\0';
					for (int w = fg::TooFar + 1; w < fg::kWhyCount && at < (int)sizeof(near); w++) {
						if (s.near_whys[w] > 0) {
							at += snprintf(near + at, sizeof(near) - at, "; %s %u", fg::whyName(w), s.near_whys[w]);
						}
					}
					if (s.presses > 0 || at > 0) {
						log("ovrn: %s hand %s pinch (10 s): %u presses; close but not a pinch (frames)%s\n",
						    m_hand == Hand::Left ? "left" : "right", fg::fingerName(f), s.presses, at > 0 ? near : ": none");
					}
				}
				m_fingers.takeCounts();
				if (const uint32_t *p = m_ledPresses; p[0] + p[1] + p[2] + p[3] + m_bridged > 0) {
					log("ovrn: %s hand pinches by the trained network and the rules (10 s): index %u, middle %u, ring %u, little "
					    "%u; the rules' own pinch was on for %u of them when they began, %u began on the 3D hand alone; %u "
					    "readings bridged with the 3D hand\n",
					    m_hand == Hand::Left ? "left" : "right", p[0], p[1], p[2], p[3], m_ledRules, m_ledBridged, m_bridged);
				}
				for (uint32_t &c : m_ledPresses) {
					c = 0;
				}
				m_ledRules = m_ledBridged = m_bridged = 0;
				const uint32_t pn = m_stat.pinch_formula + m_stat.pinch_image + m_stat.pinch_mapping;
				log("ovrn: %s hand pinch source (10 s): formula %.0f%%, image detector %.0f%%, gesture mapping "
				    "%.0f%% of %u frames\n",
				    m_hand == Hand::Left ? "left" : "right", pn ? 100.0 * m_stat.pinch_formula / pn : 0.0,
				    pn ? 100.0 * m_stat.pinch_image / pn : 0.0, pn ? 100.0 * m_stat.pinch_mapping / pn : 0.0, pn);
			}
		}
		const bool system_was = m_stat.system_was;
		m_stat = GestureStats{};
		m_stat.since_ns = now_ns;
		m_stat.system_was = system_was;
	}

	/*!
	 * Every press of the trigger, when it ends (RunFrame thread): how long, which finger, and how far the palm moved and turned from 0.1 s
	 * before it began until then. Games point from the palm (/pose/raw), which a pinch can swing off what was aimed at.
	 */
	void
	pressLog(const Pose *palm, int64_t now_ns)
	{
		if (palm != nullptr) {
			m_palms[m_palmN++ % kPalms] = {now_ns, *palm};
		}
		if (m_triggerOn == (m_pressNs != 0)) {
			return;
		}
		if (m_triggerOn) {
			m_pressNs = now_ns;
			m_pressWaits = 0;
			m_pressFinger = m_ledPinch.finger();
			m_pressTurn = m_pressMove = -1.0;
			const PalmAt *before = nullptr; // the newest at least 0.1 s old
			for (const PalmAt &p : m_palms) {
				if (p.ns != 0 && now_ns - p.ns >= 100'000'000 && now_ns - p.ns < 300'000'000 && (before == nullptr || p.ns > before->ns)) {
					before = &p;
				}
			}
			if (before != nullptr && palm != nullptr) {
				const Pose &a = before->pose, &b = *palm;
				const double d = a.orientation.w * b.orientation.w + a.orientation.x * b.orientation.x + a.orientation.y * b.orientation.y +
				                 a.orientation.z * b.orientation.z;
				m_pressTurn = 2.0 * std::acos(std::min(1.0, std::fabs(d))) * 180.0 / M_PI;
				m_pressMove = 1000.0 * std::hypot(a.position.x - b.position.x, a.position.y - b.position.y, a.position.z - b.position.z);
			}
			return;
		}
		static const char *const names[] = {"index", "middle", "ring", "little"};
		log("ovrn: %s trigger: pressed for %.0f ms (%s finger), %s; the palm moved %.0f mm and turned %.1f deg while it closed; kept through %d moments without a reading\n",
		    m_hand == Hand::Left ? "left" : "right", (now_ns - m_pressNs) / 1e6,
		    m_pressFinger >= 0 && m_pressFinger < 4 ? names[m_pressFinger] : "no",
		    m_dashboard != dash::Dashboard::Closed ? "dashboard" : "game", m_pressMove, m_pressTurn, m_pressWaits);
		m_pressNs = 0;
	}

	//! The joint-based gestures: clicks from the values with their hysteresis.
	void
	setGestures(const skel::Gestures &g)
	{
		setOutputs(g, skel::click(g.pinch, m_triggerOn), skel::click_grab(g.grab, m_gripOn));
		setHandGestures(nullptr); // Hand Landmarker's gestures need its measurements
	}

	//! The trigger, grip and finger pinch inputs (values from @p g, clicks given).
	void
	setOutputs(const skel::Gestures &g, bool trigger_click, bool grip_click, bool dash = true)
	{
		const bool trigger_was = m_triggerOn, grip_was = m_gripOn;
		m_triggerOn = trigger_click;
		m_gripOn = grip_click;
		m_stat.trigger_clicks += m_triggerOn && !trigger_was ? 1 : 0;
		m_stat.grip_clicks += m_gripOn && !grip_was ? 1 : 0;
		m_stat.trigger_on += m_triggerOn ? 1 : 0;
		m_stat.grip_on += m_gripOn ? 1 : 0;
		vr::IVRDriverInput *in = vr::VRDriverInput();
		in->UpdateScalarComponent(m_trigger, g.pinch, 0.0);
		in->UpdateBooleanComponent(m_triggerClick, m_triggerOn, 0.0);
		if (dash) {
			sendDash(m_dash.update(now_ns(), m_triggerOn, m_laser.of(m_objectId.load())));
		}
		if (m_dash.takeRefused() > 0) {
			log("ovrn: %s hand: a pinch under %d ms didn't take the dashboard's laser\n",
			    m_hand == Hand::Left ? "left" : "right", (int)(dash::Click::kTakeNs / 1000000));
		}
		in->UpdateScalarComponent(m_grip, g.grab, 0.0);
		in->UpdateBooleanComponent(m_gripClick, m_gripOn, 0.0);
		for (int f = 0; f < 4; f++) {
			in->UpdateScalarComponent(m_pinch[f], g.finger_pinch[f], 0.0);
		}
	}

	void
	sendDash(const dash::Click::Out &o)
	{
		m_dashOut = o;
		vr::IVRDriverInput *in = vr::VRDriverInput();
		in->UpdateBooleanComponent(m_dashSwitch, o.switch_hand, 0.0);
		in->UpdateBooleanComponent(m_dashLock, o.lock, 0.0);
		in->UpdateBooleanComponent(m_dashClick, o.down, 0.0);
	}

	static bool
	envFlag(const char *name)
	{
		const char *v = std::getenv(name);
		return v != nullptr && (v[0] == '1' || v[0] == 'y' || v[0] == 't');
	}

	//! On unless the variable says otherwise (0, n, f).
	static bool
	envOn(const char *name)
	{
		const char *v = std::getenv(name);
		return v == nullptr || !(v[0] == '0' || v[0] == 'n' || v[0] == 'f');
	}

	static aim::Aim
	makeAim(bool left)
	{
		aim::Aim a(left);
		a.from_shoulder = envOn("OVRN_HAND_AIM");
		a.hold_on_pinch = envOn("OVRN_HAND_HOLD");
		return a;
	}

	static float
	envFloat(const char *name, float fallback)
	{
		const char *v = std::getenv(name);
		return v != nullptr && v[0] != '\0' ? (float)std::atof(v) : fallback;
	}

	/*!
	 * The gesture state machine's tuning for the hand tracker's profile (MediaPipe's gesture crop sits on the 3D hand,
	 * which comes from a different model per profile, so each profile gets its own values; 2026-11-25: both still the
	 * values tuned with MediaPipe building the hand). OVRN_MP_* override them (development).
	 */
	static gest::Config
	gestureConfig(const std::string &profile = {})
	{
		gest::Config c;
		if (profile == "mercury") {
			// Mercury's model builds the 3D hand, MediaPipe reads the gestures: to be tuned (see psvr2-test/hands).
		} else {
			// MediaPipe builds the 3D hand (and the default before the tracker reports its profile): gest::Config.
		}
		c.pinch_on = envFloat("OVRN_MP_PINCH_ON", c.pinch_on);
		c.pinch_off = envFloat("OVRN_MP_PINCH_OFF", c.pinch_off);
		c.min_confidence = envFloat("OVRN_MP_MIN_CONFIDENCE", c.min_confidence);
		c.min_category_score = envFloat("OVRN_MP_CATEGORY_SCORE", c.min_category_score);
		c.confirm_frames = (int)envFloat("OVRN_MP_CONFIRM_FRAMES", (float)c.confirm_frames);
		return c;
	}

	//! OVRN_GESTURE_DEBUG=1: each gesture change with its reason and the measurement behind it.
	void
	logGestureEvents(const gest::Events &e, int64_t now_ns, const gest::Sample *s = nullptr)
	{
		if (!m_mpDebug || e.reason == nullptr) {
			return;
		}
		const char *side = m_hand == Hand::Left ? "left" : "right";
		if (s != nullptr) {
			log("ovrn: %s gesture: %s%s%s%s (%s); pinch %.3f, confidence %.2f, category %d score %.2f, age %.0f ms\n",
			    side, e.pinch_pressed ? "pinch pressed " : "", e.pinch_released ? "pinch released " : "",
			    e.fist_pressed ? "fist pressed " : "", e.fist_released ? "fist released " : "", e.reason,
			    s->pinch_distance_normalized, s->confidence, s->category, s->category_score,
			    (now_ns - s->timestamp_ns) / 1e6);
		} else {
			log("ovrn: %s gesture: %s%s%s%s (%s)\n", side, e.pinch_pressed ? "pinch pressed " : "",
			    e.pinch_released ? "pinch released " : "", e.fist_pressed ? "fist pressed " : "",
			    e.fist_released ? "fist released " : "", e.reason);
		}
	}

	Backend *const m_backend;
	int64_t m_seenInNs = 0; //!< so long after it's asked for, a hand is on the display
	const Hand m_hand;
	std::string m_restSource;
	const skel::JointSkeleton m_joints;
	vr::VRInputComponentHandle_t m_skeleton = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_trigger = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_triggerClick = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_grip = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_gripClick = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_pinch[4] = {vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle,
	                                           vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle};
	vr::VRInputComponentHandle_t m_system = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_dashClick = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_dashLock = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_dashSwitch = vr::k_ulInvalidInputComponentHandle;
	dash::Click m_dash; //!< SteamVR's dashboard's own click (RunFrame thread)
	// pressLog
	struct PalmAt
	{
		int64_t ns = 0;
		Pose pose = {};
	};
	static constexpr uint32_t kPalms = 48;
	PalmAt m_palms[kPalms];
	uint32_t m_palmN = 0;
	int64_t m_pressNs = 0;
	int m_pressFinger = -1, m_pressWaits = 0;
	double m_pressTurn = -1.0, m_pressMove = -1.0;

	// ---------------------------------------------------------------- formula gestures (ovrn_microgestures.hpp)
	gest::micro::Params m_microParams = gest::micro::Params::fromMap(m_hand == Hand::Left ? 0 : 1,
	                                                                  gestureRules().params[m_hand == Hand::Left ? 0 : 1]);
	gest::micro::Micro m_micro = gest::micro::Micro(m_microParams);
	bool m_menuPalmPinchOn = false;
	float m_palmAngle = NAN;
	bool m_strengthValid = false;
	float m_strength[3] = {};
	// The middle, ring and little finger pinches (RunFrame thread).
	gest::fingers::Detector m_fingers = gest::fingers::Detector(
	    gest::fingers::Params::fromMap(gestureRules().params[m_hand == Hand::Left ? 0 : 1]));
	const bool m_fingerDebug = envFlag("OVRN_PINCH_DEBUG");
	//! With the dashboard open the hand fitted in 3D leads the index pinch (ovrn_touch_pinch.hpp); OVRN_PINCH_3D=0: not.
	const bool m_touchOn = envOn("OVRN_PINCH_3D");
	gest::LedPinch m_ledPinch{gest::kPinchNetFull, gest::kPinchNetBridge};
	//! For the log: presses by finger, how many with the rules' pinch, and in moments only the 3D hand showed; such moments.
	uint32_t m_ledPresses[gest::ContactPinch::kTips] = {}, m_ledRules = 0, m_ledBridged = 0, m_bridged = 0;
	int64_t m_bridgedNs = 0;
	gest::TouchPinch m_touchPinch =
	    gest::TouchPinch(m_hand == Hand::Left ? gest::TouchPinch::kOnLeft : gest::TouchPinch::kOnRight);

	//! The pinch and fist while UmeTrack follows the hand (ovrn_led_pinch.hpp): any finger's in games, the index's in the dashboard.
	void
	updateLedPinch(gest::Sample &sample)
	{
		gest::LedPinch::Hand hand;
		hand.reach = &m_rules.smoothed()[gest::rules::geo::F_INDEX_REACH];
		hand.index_only = m_dashboard != dash::Dashboard::Closed;
		hand.grip = !hand.index_only && m_mp.state().fist;
		hand.net_fist = !hand.index_only;
		const bool was = m_ledPinch.finger() >= 0, rules = sample.rule_pinch;
		m_ledPinch.update(sample, hand);
		m_bridged += sample.bridged && sample.timestamp_ns != m_bridgedNs ? 1 : 0;
		m_bridgedNs = sample.bridged ? sample.timestamp_ns : m_bridgedNs;
		if (const int f = m_ledPinch.finger(); f >= 0 && !was) {
			m_ledPresses[f]++;
			m_ledRules += rules ? 1 : 0;
			m_ledBridged += sample.bridged ? 1 : 0;
		}
	}

	void
	updateTouchPinch(gest::Sample &sample)
	{
		if (!m_touchOn || !sample.rule_pinch_decides || !sample.valid || !sample.features_valid) {
			return;
		}
		namespace r = gest::rules;
		gest::TouchPinch::Input in;
		in.timestamp_ns = sample.timestamp_ns;
		in.rules = sample.rule_pinch;
		in.fist = sample.rule_fist;
		in.reach = 0.0f;
		for (int f = 0; f < 4; f++) {
			in.reach += m_rules.smoothed()[r::geo::F_INDEX_REACH + f] / 4.0f;
		}
		in.other_finger = thumbClaimed();
		in.fit = sample.tips_valid && sample.tips_fit_valid ? sample.tip_fit[0] : NAN;
		in.camera = m_rules.smoothed()[r::geo::F_THUMB_INDEX];
		in.confidence = sample.confidence;
		/*
		 * The 3D-led pinch goes by the index finger (its 3D distance, and a veto when the cameras see the thumb far from the
		 * index tip). Middle, ring and little pinches don't click in the dashboard (see where rule_pinch is set), so it
		 * decides the dashboard's pinch as before.
		 */
		const bool was = m_touchWas, led = m_dashboard != dash::Dashboard::Closed;
		m_touchWas = m_touchPinch.update(in, led);
		if (led && m_touchWas) {
			sample.rule_fist = false; // a pinch bends the finger the fist goes by
		}
		if (m_touchWas != was && m_fingerDebug) {
			log("ovrn: %s 3D-led pinch %s: 3D %.2f, cameras %.2f, rules %s\n", m_hand == Hand::Left ? "left" : "right",
			    m_touchWas ? "on" : "off", in.fit, in.camera, in.rules ? "on" : "off");
		}
		sample.rule_pinch = m_touchWas;
	}
	//! Another finger has the thumb, against the index finger's pinch: not while a middle, ring or little pinch rule is on.
	bool
	thumbClaimed() const
	{
		return m_fingers.claimsThumb() && !m_rules.activeFingerPinch();
	}

	//! Diagnostics (PSVR2_HT_DIAG, t_hand_diag.h RULES): what the pinch decisions saw this gesture frame.
	void
	diagRules(const gest::Sample &sample)
	{
#ifdef OVRN_HAND_DIAG
		if (!t_hand_diag_on() || sample.timestamp_ns == m_diagRulesNs) {
			return;
		}
		m_diagRulesNs = sample.timestamp_ns;
		namespace r = gest::rules;
		struct t_hand_diag_rec d = {};
		d.kind = T_HAND_DIAG_RULES;
		d.hand = m_hand == Hand::Left ? 0 : 1;
		d.view = -1;
		d.frame_ns = sample.timestamp_ns;
		d.code = m_rules.activeIndex();
		for (int f = 0; f < 4; f++) {
			d.f[f] = m_rules.smoothed()[r::geo::F_THUMB_INDEX + f];
			d.q[f] = sample.features_valid ? sample.features[r::geo::F_THUMB_INDEX + f] : -1.0f;
		}
		d.a[0] = sample.confidence;
		d.a[1] = (float)m_fingers.pinching();
		d.a[2] = m_mp.pinchValue();
		d.flags = (uint8_t)((sample.rule_pinch ? 1 : 0) | (sample.rule_block_pinch ? 2 : 0) |
		                    (m_fingers.claimsThumb() ? 4 : 0) | (sample.rule_fist ? 8 : 0) |
		                    (m_mp.state().pinch ? 16 : 0) | (sample.features_valid ? 32 : 0));
		t_hand_diag_put(&d);
#else
		(void)sample;
#endif
	}
	int64_t m_diagRulesNs = 0;
	bool m_touchWas = false;
	int64_t m_fingerFrameNs = 0, m_fingerLogNs = 0;
	std::FILE *m_fingerFile = nullptr;
	bool m_fingerFileTried = false;
	bool m_pokeReady = false;
	//! Inputs: the palm pinch, poke ready, thumb tap, double tap, swipes left / right / forward / back.
	static constexpr int kFormulaInputs = 8;
	static constexpr const char *kFormulaInputPaths[kFormulaInputs] = {
	    "/input/menu_palm_pinch/click", "/input/index_poke/click",       "/input/thumb_tap/click",
	    "/input/thumb_double_tap/click", "/input/thumb_swipe_left/click", "/input/thumb_swipe_right/click",
	    "/input/thumb_swipe_forward/click", "/input/thumb_swipe_back/click"};
	vr::VRInputComponentHandle_t m_formulaInput[kFormulaInputs] = {
	    vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle,
	    vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle,
	    vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle};
	bool m_formulaOn[kFormulaInputs] = {};
	int64_t m_pulseUntil[kFormulaInputs] = {}; //!< events (tap, swipes) are held this long so apps see them
	uint32_t m_formulaPresses[kFormulaInputs] = {};
	vr::VRInputComponentHandle_t m_posePoke = vr::k_ulInvalidInputComponentHandle;

	static gest::micro::Vec3
	g3(const Vec3 &v)
	{
		return {(float)v.x, (float)v.y, (float)v.z};
	}

	void
	setFormulaInput(int i, bool on)
	{
		if (on && !m_formulaOn[i]) {
			m_formulaPresses[i]++;
		}
		if (on != m_formulaOn[i] || on) {
			vr::VRDriverInput()->UpdateBooleanComponent(m_formulaInput[i], on, 0.0);
		}
		m_formulaOn[i] = on;
	}

	/*!
	 * The middle, ring and little finger pinches of this frame (ovrn_finger_pinch.hpp). OVRN_PINCH_DEBUG=1: a line per
	 * press and release, and 4 a second while a finger is close. OVRN_PINCH_RECORD=<file>: every camera frame's
	 * measurements and 3D joints, for psvr2-test hands/score_fingers.py (-left / -right is put in the name).
	 */
	void
	updateFingers(const HandJoints &j, const gest::Sample &sample, int64_t now_ns)
	{
		namespace fg = gest::fingers;
		fg::Input in;
		in.valid = sample.valid && sample.tips_valid;
		in.timestamp_ns = sample.timestamp_ns;
		in.confidence = sample.confidence;
		in.cameras = sample.tips_cameras;
		in.fit_valid = sample.tips_fit_valid;
		in.fit_palm_m = sample.fit_palm_m;
		for (int t = 0; t < fg::kTips; t++) {
			in.distance[t] = sample.tip_distance[t];
			in.spread[t] = sample.tip_spread[t];
			in.fit[t] = sample.tip_fit[t];
		}
		in.fist = m_mp.state().fist;
		in.index_pinch = m_mp.state().pinch;
		const int was = m_fingers.pinching();
		const bool changed = m_fingers.update(in, now_ns);
		const bool fresh = in.valid && in.timestamp_ns != m_fingerFrameNs;
		if (m_fingerDebug) {
			const char *side = m_hand == Hand::Left ? "left" : "right";
			if (changed) {
				const int f = m_fingers.pinching() >= 0 ? m_fingers.pinching() : was;
				if (f >= 0) {
					log("ovrn: %s %s pinch %s: %.0f ms after the fingers %s\n", side, fg::fingerName(f),
					    m_fingers.pinching() >= 0 ? "pressed" : "released", m_fingers.state(f).latency_ms,
					    m_fingers.pinching() >= 0 ? "met" : "parted (0: let go for another reason)");
				}
			}
			if (fresh && now_ns - m_fingerLogNs > 250'000'000) {
				for (int f = 0; f < fg::kFingers; f++) {
					const fg::State &s = m_fingers.state(f);
					const fg::Params &p = m_fingers.params();
					if (!(s.distance < p.on[f] + 0.15f)) {
						continue;
					}
					m_fingerLogNs = now_ns;
					const float mm = in.fit_palm_m * 1e3f;
					log("ovrn: %s %s: %s; cameras %.2f palm widths (%.0f mm; on %.2f, off %.2f, apart %.2f), 3D hand %.2f "
					    "(%.0f mm; limit %.2f), index %.2f, confidence %.2f, frames %d\n",
					    side, fg::fingerName(f), fg::whyName(s.why), s.distance, s.distance * mm, p.on[f], p.off[f],
					    in.spread[f + 1], in.fit[f + 1], in.fit[f + 1] * mm, p.fit[f], in.distance[0], in.confidence,
					    s.frames);
				}
			}
		}
		if (fresh) {
			recordFingers(j, sample);
		}
		m_fingerFrameNs = in.timestamp_ns;
	}

	//! OVRN_PINCH_RECORD (see updateFingers).
	void
	recordFingers(const HandJoints &j, const gest::Sample &sample)
	{
		if (m_fingerFile == nullptr && !m_fingerFileTried) {
			m_fingerFileTried = true;
			const char *path = std::getenv("OVRN_PINCH_RECORD");
			if (path != nullptr && path[0] != '\0') {
				m_fingerFile = std::fopen((std::string(path) + (m_hand == Hand::Left ? "-left.csv" : "-right.csv")).c_str(), "w");
				if (m_fingerFile != nullptr) {
					std::fprintf(m_fingerFile, "t_ns,cameras,confidence,fit_valid,palm_m,fist,index_on,on");
					static const char *const tips[4] = {"index", "middle", "ring", "little"};
					for (const char *k : {"d", "spread", "fit"}) {
						for (const char *t : tips) {
							std::fprintf(m_fingerFile, ",%s_%s", k, t);
						}
					}
					std::fprintf(m_fingerFile, ",why_middle,why_ring,why_little");
					for (int i = 0; i < 22; i++) {
						std::fprintf(m_fingerFile, ",%s", gest::rules::geo::featureName(i));
					}
					for (int i = 0; i < HandJoints::kCount; i++) {
						std::fprintf(m_fingerFile, ",x%d,y%d,z%d", i, i, i);
					}
					std::fputc('\n', m_fingerFile);
				}
			}
		}
		if (m_fingerFile == nullptr) {
			return;
		}
		std::fprintf(m_fingerFile, "%lld,%d,%.3f,%d,%.4f,%d,%d,%d", (long long)sample.timestamp_ns,
		             sample.tips_cameras, sample.confidence,
		             sample.tips_fit_valid ? 1 : 0, sample.fit_palm_m, m_mp.state().fist ? 1 : 0,
		             m_mp.state().pinch ? 1 : 0, m_fingers.pinching());
		for (const float *v : {sample.tip_distance, sample.tip_spread, sample.tip_fit}) {
			for (int t = 0; t < 4; t++) {
				std::fprintf(m_fingerFile, ",%.4f", v[t]);
			}
		}
		for (int f = 0; f < gest::fingers::kFingers; f++) {
			std::fprintf(m_fingerFile, ",%d", (int)m_fingers.state(f).why);
		}
		for (int i = 0; i < 22; i++) {
			std::fprintf(m_fingerFile, ",%.4f", sample.features[i]);
		}
		for (int i = 0; i < HandJoints::kCount; i++) {
			std::fprintf(m_fingerFile, ",%.4f,%.4f,%.4f", j.joint[i].position.x, j.joint[i].position.y,
			             j.joint[i].position.z);
		}
		std::fputc('\n', m_fingerFile);
	}

	//! Everything formula-based let go (the hand isn't tracked, or its measurements stopped).
	void
	releaseFormulaGestures()
	{
		m_menuPalmPinchOn = false;
		m_strengthValid = false;
		m_pokeReady = false;
		m_micro.reset();
		for (int i = 0; i < kFormulaInputs; i++) {
			m_pulseUntil[i] = 0;
			setFormulaInput(i, false);
		}
	}

	/*!
	 * The formula gestures for this frame (after the MediaPipe gesture state's update): the palm pinch (Mercury's
	 * joints and the head pose, both in the room frame), the pinch strengths, poke ready and the thumb tap / swipes
	 * (MediaPipe's joint features), and the poke pose (Mercury's fingertip, in the hand's frame).
	 */
	void
	updateFormulaGestures(const HandJoints &j, int64_t now_ns, const gest::Sample &sample)
	{
		using namespace gest::micro;
		using GV = gest::micro::Vec3;
		const gest::State &st = m_mp.state();
		const bool feats = sample.valid && sample.features_valid;

		// Palm pinch: palm normal = normalize(cross(index knuckle - wrist, little knuckle - wrist)), oriented by the
		// palm joint's inner axis; palm centre = mean of the wrist and the four knuckles; the angle to the headset.
		bool facing = false;
		m_palmAngle = NAN;
		TrackedPose head;
		static const int kW = 1, kI = 7, kM = 12, kR = 17, kL = 22; // OpenXR joints: wrist, proximal (knuckles)
		// The gate is the palm and wrist only (features_up, A3/4a); the constants below stay for the
		// palm centre and normal's positions.
		if (m_backend->headPose(now_ns, &head) && head.position_valid && features_up(j)) {
			using namespace skel::detail;
			const Pose &palm = j.joint[0];
			const V inner = rotate(Q{(float)palm.orientation.w, (float)palm.orientation.x, (float)palm.orientation.y,
			                         (float)palm.orientation.z},
			                       V{0, -1, 0});
			GV n;
			const GV center = geo::scale(
			    geo::add(geo::add(geo::add(g3(j.joint[kW].position), g3(j.joint[kI].position)),
			                      geo::add(g3(j.joint[kM].position), g3(j.joint[kR].position))),
			             g3(j.joint[kL].position)),
			    0.2f);
			float angle = 0.0f;
			if (palmNormal(g3(j.joint[kW].position), g3(j.joint[kI].position), g3(j.joint[kL].position),
			               GV{inner.x, inner.y, inner.z}, &n) &&
			    palmAngleDeg(n, center, g3(head.pose.position), &angle)) {
				m_palmAngle = angle;
				facing = angle < m_microParams.palm_angle_deg;
			}
		}
		const bool menu = st.valid && st.pinch && facing;
		if (menu != m_menuPalmPinchOn && m_mpDebug) {
			log("ovrn: %s palm pinch: %s (palm angle %.0f deg, limit %.0f; pinch %d)\n",
			    m_hand == Hand::Left ? "left" : "right", menu ? "on" : "off", m_palmAngle,
			    m_microParams.palm_angle_deg, st.pinch ? 1 : 0);
		}
		m_menuPalmPinchOn = menu;
		setFormulaInput(0, menu);

		// Pinch strengths (middle, ring, little), smoothed.
		if (feats) {
			for (int i = 0; i < 3; i++) {
				const float raw = pinchStrength(sample.features[geo::F_THUMB_MIDDLE + i], m_microParams.pinch_open[i],
				                                m_microParams.pinch_closed[i]);
				m_strength[i] = m_strengthValid ? m_microParams.pinch_alpha * raw +
				                                      (1.0f - m_microParams.pinch_alpha) * m_strength[i]
				                                : raw;
			}
		}
		m_strengthValid = feats;

		// Poke ready (index extended, middle not).
		m_pokeReady = feats && pokeReady(sample.features, m_microParams);
		setFormulaInput(1, m_pokeReady);

		// Thumb tap and swipes: discrete events, each held 100 ms for apps; not while a pinch, fist or palm pinch is on.
		const uint32_t ev =
		    m_micro.update(sample.timestamp_ns, sample.features, feats, st.pinch || st.fist || m_menuPalmPinchOn);
		static const uint32_t bits[6] = {E_TAP, E_DOUBLE_TAP, E_SWIPE_LEFT, E_SWIPE_RIGHT, E_SWIPE_FORWARD, E_SWIPE_BACK};
		for (int k = 0; k < 6; k++) {
			if (ev & bits[k]) {
				m_pulseUntil[2 + k] = now_ns + 100'000'000;
				if (m_mpDebug) {
					static const char *const names[6] = {"thumb tap", "thumb double tap", "thumb swipe left",
					                                     "thumb swipe right", "thumb swipe forward", "thumb swipe back"};
					log("ovrn: %s %s\n", m_hand == Hand::Left ? "left" : "right", names[k]);
				}
			}
			setFormulaInput(2 + k, now_ns < m_pulseUntil[2 + k]);
		}
	}

	/*!
	 * The poke pose (/pose/poke) in the hand's frame: at the index fingertip (Mercury's joint), its -Z along the last
	 * two index segments (distal weighted more), its +Y toward the back of the hand. Gated on the palm and wrist only
	 * (features_up, A3/4a): a doubted fingertip keeps the poke up by design (the design's decision 2).
	 */
	void
	updatePoke(const skel::Joints &in_palm)
	{
		using namespace gest::micro;
		using GV = gest::micro::Vec3;
		static const int kPip = 8, kDip = 9, kTip = 10; // OpenXR: index intermediate (PIP), distal (DIP), tip
		if (!features_up(in_palm)) {
			return;
		}
		const auto v = [](const skel::detail::V &a) { return GV{a.x, a.y, a.z}; };
		GV dir, x, y;
		if (!fingertipDirection(v(in_palm.pos[kPip]), v(in_palm.pos[kDip]), v(in_palm.pos[kTip]),
		                        m_microParams.poke_proximal_weight, m_microParams.poke_distal_weight, &dir)) {
			return;
		}
		const GV z = geo::scale(dir, -1.0f); // SteamVR poses point along -Z
		if (!geo::normalized(geo::cross(GV{0, 1, 0}, z), &x)) {
			if (!geo::normalized(geo::cross(GV{0, 0, 1}, z), &x)) {
				return;
			}
		}
		y = geo::cross(z, x);
		const GV p = v(in_palm.pos[kTip]);
		const vr::HmdMatrix34_t m = {{{x.x, y.x, z.x, p.x}, {x.y, y.y, z.y, p.y}, {x.z, y.z, z.z, p.z}}};
		vr::VRDriverInput()->UpdatePoseComponent(m_posePoke, &m, 0.0);
	}
	/*!
	 * Hand Landmarker's own gestures as buttons (its Gesture Recognizer categories, confirmed by the gesture state;
	 * all released while the hand isn't tracked): for games and SteamVR's binding screen.
	 */
	struct HandGestureInput
	{
		const char *path;
		int category;
	};
	static constexpr int kHandGestureCount = 6;
	static constexpr HandGestureInput kHandGestures[kHandGestureCount] = {
	    {"/input/point/click", gest::PointingUp}, {"/input/thumbs_up/click", gest::ThumbUp},
	    {"/input/thumbs_down/click", gest::ThumbDown}, {"/input/victory/click", gest::Victory},
	    {"/input/i_love_you/click", gest::ILoveYou}, {"/input/open_palm/click", gest::OpenPalm}};
	vr::VRInputComponentHandle_t m_handGesture[kHandGestureCount] = {
	    vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle,
	    vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle,
	    vr::k_ulInvalidInputComponentHandle, vr::k_ulInvalidInputComponentHandle};
	bool m_handGestureOn[kHandGestureCount] = {};
	uint32_t m_handGestureClicks[kHandGestureCount] = {};

	//! The Hand Landmarker gesture buttons from @p st (nullptr: all released).
	void
	setHandGestures(const gest::State *st)
	{
		vr::IVRDriverInput *in = vr::VRDriverInput();
		for (int i = 0; i < kHandGestureCount; i++) {
			const bool on = st != nullptr && st->valid && st->category[kHandGestures[i].category];
			if (on && !m_handGestureOn[i]) {
				m_handGestureClicks[i]++;
			}
			if (on != m_handGestureOn[i] || on) {
				in->UpdateBooleanComponent(m_handGesture[i], on, 0.0);
			}
			m_handGestureOn[i] = on;
		}
	}
	vr::VRInputComponentHandle_t m_poseRaw = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_poseGrip = vr::k_ulInvalidInputComponentHandle;
	vr::VRInputComponentHandle_t m_poseTip = vr::k_ulInvalidInputComponentHandle;
	aim::Aim m_aim = makeAim(m_hand == Hand::Left);
	const bool m_aimOn = envOn("OVRN_HAND_AIM") || envOn("OVRN_HAND_HOLD");
	float m_pinchOn = gest::rules::pinchOn(gestureRules(), m_hand == Hand::Left ? 0 : 1); //!< the formula pinch's threshold (thumb_index)
	aim::Ray m_ray;          //!< the laser as last sent (RunFrame thread)
	bool m_rayOn = false;    //!< it's from after the hand was last lost
	dash::Click::Out m_dashOut; //!< the dashboard inputs as last sent (RunFrame thread)
	dash::LaserHand m_laser;    //!< which hand has the dashboard's laser (RunFrame thread)
	uint32_t m_aimHolds = 0;   //!< times the laser was held for a pinch (10 s log)
	skel::detail::V m_tipPos{0.0f, 0.0f, -0.08f};
	bool m_triggerOn = false, m_gripOn = false, m_tracked = false;
	bool m_headButton = false, m_systemSent = false; //!< the headset button's share of the system button, last sent
	struct GestureStats
	{
		int64_t since_ns = 0;
		uint32_t frames = 0, tracked = 0, palm_facing = 0;
			uint32_t trigger_clicks = 0, grip_clicks = 0, system_clicks = 0, trigger_on = 0, grip_on = 0;
		//! Frames whose pinch the formula rule, the image detector, the gesture mapping decided.
		uint32_t pinch_formula = 0, pinch_image = 0, pinch_mapping = 0;
		uint32_t mp_frames = 0, mp_valid = 0; //!< frames with MediaPipe measurements, and how many valid
		float max_pinch = 0.0f, max_grab = 0.0f;
		bool system_was = false;
	} m_stat; //!< RunFrame thread: the 10 s gesture summary (gestureLog)
	uint64_t m_updates = 0;
	//! The gesture rules config, loaded once (both hands; the file or the built-in one).
	static const gest::rules::Config &
	gestureRules()
	{
		static const gest::rules::Config c = [] {
			std::string note;
			gest::rules::Config cfg = gest::rules::loadConfig(gest::rules::kDefaultConfig, &note);
			log("ovrn: gesture rules: %s\n", note.c_str());
			if (envOn("OVRN_PINCH_GAP")) {
				gest::rules::widenPinch(&cfg);
				log("ovrn: gesture rules: wider gap between pinch on and off (OVRN_PINCH_GAP)\n");
			}
			static const char *const hn[2] = {"left", "right"};
			for (int h = 0; h < 2; h++) {
				for (const gest::rules::Gesture &g : cfg.hands[h].gestures) {
					log("ovrn: gesture rules: %s %s: %s (%s)\n", hn[h], g.id.c_str(),
					    g.enabled && !g.terms.empty() ? "on" : "off", g.status.c_str());
				}
			}
			return cfg;
		}();
		return c;
	}

	static const gest::Sample &
	sample_none()
	{
		static const gest::Sample s;
		return s;
	}

	//! Logs the rules' state changes into an active gesture or out of one (and every change with OVRN_GESTURE_DEBUG).
	void
	ruleChanges(int n, const gest::Sample *s)
	{
		for (int i = 0; i < n; i++) {
			const gest::rules::Change &c = m_ruleChanges[i];
			const bool edge = c.to == gest::rules::Phase::Active || c.from == gest::rules::Phase::Active ||
			                  c.from == gest::rules::Phase::Releasing;
			if (c.gesture < 0 || !(edge || m_mpDebug)) {
				continue;
			}
			const gest::rules::Gesture &g = m_rules.hand().gestures[c.gesture];
			std::string terms;
			for (const gest::rules::Term &t : g.terms) {
				char buf[96];
				snprintf(buf, sizeof(buf), "%s%s %.3f (on %s %.3f, off %.3f)", terms.empty() ? "" : ", ",
				         gest::rules::geo::featureName(t.feature), m_rules.smoothed()[t.feature],
				         t.below ? "<=" : ">=", t.on, t.off);
				terms += buf;
			}
			log("ovrn: %s gesture rule %s: %s -> %s (%s); %s; presence %.2f\n", m_hand == Hand::Left ? "left" : "right",
			    g.id.c_str(), gest::rules::phaseName(c.from), gest::rules::phaseName(c.to), c.reason, terms.c_str(),
			    s != nullptr ? s->confidence : 0.0f);
		}
	}

	static constexpr int kRuleChanges = 16;
	gest::rules::Change m_ruleChanges[kRuleChanges];
	gest::Machine m_mp;   //!< RunFrame thread: MediaPipe gesture state
	gest::rules::Engine m_rules = gest::rules::Engine(gestureRules().hands[m_hand == Hand::Left ? 0 : 1],
	                                                  gestureRules().smooth_frames, gestureRules().grace_ns);
	const bool m_mpDebug; //!< OVRN_GESTURE_DEBUG
	dash::Dashboard m_dashboard = dash::Dashboard::Unknown; //!< RunFrame thread
	dash::Fist m_dashFist; //!< RunFrame thread: the fist's thresholds (the gesture rules use them)
	std::string m_gestureProfile;        //!< RunFrame thread: the profile the gesture tuning is for
};

} // namespace ovrn
