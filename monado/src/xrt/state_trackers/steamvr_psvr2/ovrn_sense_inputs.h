// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief PS VR2 Sense controller input components: Sony's names and the standard OpenXR names.
 *
 * The Sense controller is presented to SteamVR with Sony's input names (playstation_vr2_sense_controller_profile.json,
 * as Sony's driver): L2/R2 the trigger, L1/R1 the grip, the face buttons, create/options and PS per hand. Games that
 * come through SteamVR's own input (and the oculus_touch remapping in the profile) bind those, and they work.
 *
 * An app that reaches the controller through SteamVR's OpenXR layer instead -- a Windows VR mod running under Proton,
 * for instance -- is given the controller's declared paths as they are, with no remapping applied. Those apps bind the
 * standard OpenXR interaction-profile names (trigger, grip, joystick/thumbstick, a, b, x, y, system), which the Sony
 * names do not cover, so none of their actions bind and no controller input reaches them (2026-12-31, a Starfield VR
 * mod: video and head tracking fine, no controller input at all).
 *
 * So each hand also gets the standard names, as aliases of the Sony ones: the same Monado input and component behind
 * both, so an alias always carries exactly the value its Sony counterpart carries -- including the stick's
 * rest-centre calibration and deadzone, which the pssense driver applies before these components are read (see
 * pssense_stick_calib.h). The aliases are additive: every Sony path, the remapping and the existing games' bindings
 * are untouched. tests_ovrn_sense_inputs.cpp checks every alias still mirrors its Sony counterpart.
 *
 * The standard names follow Valve's oculus_touch profile (touch_profile.json): the inputs both hands have (trigger,
 * grip, joystick, thumbstick, system) are declared once with no side, and the hand-specific face buttons carry their
 * side (x/y on the left as on a Quest Touch, a/b on the right), because the Sense's left hand has square/triangle and
 * its right hand has cross/circle and no more.
 *
 * @ingroup st_ovrn
 */

#pragma once

#include "xrt/xrt_defines.h"

#include <stddef.h>

namespace ovrn {

namespace {

//! One SteamVR input component of a controller and the Monado input it reads.
struct InputMap
{
	const char *path;
	enum xrt_input_name name;
	int component;       //!< 0: the value itself, 1: x of a 2D input, 2: y
	bool bool_as_scalar; //!< a Monado button given to SteamVR as a 0/1 value
};

/*!
 * PS VR2 Sense with Sony's input names (playstation_vr2_sense_controller_profile.json, as Sony's driver): L2/R2 the
 * trigger, L1/R1 the grip button (a click on the Sense, given as a 0/1 value as Sony's profile declares it), the
 * _sensor inputs the finger proximity, the face buttons, create/options and PS per hand.
 */
const InputMap kSenseLeft[] = {
    {"/input/l2/value", XRT_INPUT_PSSENSE_TRIGGER_VALUE, 0, false},
    {"/input/l2/touch", XRT_INPUT_PSSENSE_TRIGGER_TOUCH, 0, false},
    {"/input/l2_sensor/value", XRT_INPUT_PSSENSE_TRIGGER_PROXIMITY_FLOAT, 0, false},
    {"/input/l1/value", XRT_INPUT_PSSENSE_SQUEEZE_CLICK, 0, true},
    {"/input/l1/touch", XRT_INPUT_PSSENSE_SQUEEZE_TOUCH, 0, false},
    {"/input/l1_sensor/value", XRT_INPUT_PSSENSE_SQUEEZE_PROXIMITY_FLOAT, 0, false},
    {"/input/left_stick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},
    {"/input/left_stick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},
    {"/input/left_stick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false},
    {"/input/left_stick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false},
    {"/input/square/click", XRT_INPUT_PSSENSE_SQUARE_CLICK, 0, false},
    {"/input/square/touch", XRT_INPUT_PSSENSE_SQUARE_TOUCH, 0, false},
    {"/input/triangle/click", XRT_INPUT_PSSENSE_TRIANGLE_CLICK, 0, false},
    {"/input/triangle/touch", XRT_INPUT_PSSENSE_TRIANGLE_TOUCH, 0, false},
    {"/input/create/click", XRT_INPUT_PSSENSE_SHARE_CLICK, 0, false},
    {"/input/left_ps/click", XRT_INPUT_PSSENSE_PS_CLICK, 0, false},
    // The standard OpenXR names, aliases of the Sony ones above (same Monado input and component, so the same value):
    // what an app reaching the controller through SteamVR's OpenXR layer binds. See the file comment.
    {"/input/trigger/value", XRT_INPUT_PSSENSE_TRIGGER_VALUE, 0, false},       // L2
    {"/input/trigger/touch", XRT_INPUT_PSSENSE_TRIGGER_TOUCH, 0, false},       // L2
    {"/input/grip/value", XRT_INPUT_PSSENSE_SQUEEZE_CLICK, 0, true},           // L1
    {"/input/grip/touch", XRT_INPUT_PSSENSE_SQUEEZE_TOUCH, 0, false},          // L1
    {"/input/joystick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},             // left stick
    {"/input/joystick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},             // left stick
    {"/input/joystick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false},   // left stick
    {"/input/joystick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false},   // left stick
    {"/input/thumbstick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},           // left stick (the Index name)
    {"/input/thumbstick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},           // left stick
    {"/input/thumbstick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false}, // left stick
    {"/input/thumbstick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false}, // left stick
    {"/input/x/click", XRT_INPUT_PSSENSE_SQUARE_CLICK, 0, false},              // square
    {"/input/x/touch", XRT_INPUT_PSSENSE_SQUARE_TOUCH, 0, false},              // square
    {"/input/y/click", XRT_INPUT_PSSENSE_TRIANGLE_CLICK, 0, false},            // triangle
    {"/input/y/touch", XRT_INPUT_PSSENSE_TRIANGLE_TOUCH, 0, false},            // triangle
    {"/input/system/click", XRT_INPUT_PSSENSE_PS_CLICK, 0, false},             // PS
};

const InputMap kSenseRight[] = {
    {"/input/r2/value", XRT_INPUT_PSSENSE_TRIGGER_VALUE, 0, false},
    {"/input/r2/touch", XRT_INPUT_PSSENSE_TRIGGER_TOUCH, 0, false},
    {"/input/r2_sensor/value", XRT_INPUT_PSSENSE_TRIGGER_PROXIMITY_FLOAT, 0, false},
    {"/input/r1/value", XRT_INPUT_PSSENSE_SQUEEZE_CLICK, 0, true},
    {"/input/r1/touch", XRT_INPUT_PSSENSE_SQUEEZE_TOUCH, 0, false},
    {"/input/r1_sensor/value", XRT_INPUT_PSSENSE_SQUEEZE_PROXIMITY_FLOAT, 0, false},
    {"/input/right_stick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},
    {"/input/right_stick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},
    {"/input/right_stick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false},
    {"/input/right_stick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false},
    {"/input/cross/click", XRT_INPUT_PSSENSE_CROSS_CLICK, 0, false},
    {"/input/cross/touch", XRT_INPUT_PSSENSE_CROSS_TOUCH, 0, false},
    {"/input/circle/click", XRT_INPUT_PSSENSE_CIRCLE_CLICK, 0, false},
    {"/input/circle/touch", XRT_INPUT_PSSENSE_CIRCLE_TOUCH, 0, false},
    {"/input/options/click", XRT_INPUT_PSSENSE_OPTIONS_CLICK, 0, false},
    {"/input/right_ps/click", XRT_INPUT_PSSENSE_PS_CLICK, 0, false},
    // The standard OpenXR names, aliases of the Sony ones above (same Monado input and component, so the same value).
    {"/input/trigger/value", XRT_INPUT_PSSENSE_TRIGGER_VALUE, 0, false},       // R2
    {"/input/trigger/touch", XRT_INPUT_PSSENSE_TRIGGER_TOUCH, 0, false},       // R2
    {"/input/grip/value", XRT_INPUT_PSSENSE_SQUEEZE_CLICK, 0, true},           // R1
    {"/input/grip/touch", XRT_INPUT_PSSENSE_SQUEEZE_TOUCH, 0, false},          // R1
    {"/input/joystick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},             // right stick
    {"/input/joystick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},             // right stick
    {"/input/joystick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false},   // right stick
    {"/input/joystick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false},   // right stick
    {"/input/thumbstick/x", XRT_INPUT_PSSENSE_THUMBSTICK, 1, false},           // right stick (the Index name)
    {"/input/thumbstick/y", XRT_INPUT_PSSENSE_THUMBSTICK, 2, false},           // right stick
    {"/input/thumbstick/click", XRT_INPUT_PSSENSE_THUMBSTICK_CLICK, 0, false}, // right stick
    {"/input/thumbstick/touch", XRT_INPUT_PSSENSE_THUMBSTICK_TOUCH, 0, false}, // right stick
    {"/input/a/click", XRT_INPUT_PSSENSE_CROSS_CLICK, 0, false},               // cross
    {"/input/a/touch", XRT_INPUT_PSSENSE_CROSS_TOUCH, 0, false},               // cross
    {"/input/b/click", XRT_INPUT_PSSENSE_CIRCLE_CLICK, 0, false},              // circle
    {"/input/b/touch", XRT_INPUT_PSSENSE_CIRCLE_TOUCH, 0, false},              // circle
    {"/input/system/click", XRT_INPUT_PSSENSE_PS_CLICK, 0, false},             // PS
};

constexpr size_t kSenseInputs = sizeof(kSenseLeft) / sizeof(kSenseLeft[0]);

} // namespace

} // namespace ovrn