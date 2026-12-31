// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief The Sense controller's standard-name input aliases mirror the Sony ones exactly.
 *
 * ovrn_sense_inputs.h gives each hand the Sony input names (l2, l1, left_stick, cross, ...) that the games which work
 * bind, plus the standard OpenXR names (trigger, grip, joystick, thumbstick, a, b, x, y, system) that apps reaching the
 * controller through SteamVR's OpenXR layer bind. Every standard name must read the same Monado input and component as
 * its Sony counterpart, so it always carries the same value -- including the stick's rest-centre calibration and
 * deadzone, which the pssense driver applies before these components are read. These checks are that guarantee: a
 * typo in an alias (the wrong XRT input, the wrong axis of the stick, a missing component) fails here.
 *
 * @ingroup st_ovrn
 */

#include "catch_amalgamated.hpp"

#include "ovrn_sense_inputs.h"

#include <cstring>
#include <set>
#include <string>
#include <utility>

namespace {

using ovrn::InputMap;

//! One standard-name alias and the Sony-name entry it must mirror, for one hand.
struct Mirror
{
	const char *alias;
	const char *sony;
};

//! The left hand's aliases and what each mirrors (ovrn_sense_inputs.h's kSenseLeft).
const Mirror kLeftMirrors[] = {
    {"/input/trigger/value", "/input/l2/value"},
    {"/input/trigger/touch", "/input/l2/touch"},
    {"/input/grip/value", "/input/l1/value"},
    {"/input/grip/touch", "/input/l1/touch"},
    {"/input/joystick/x", "/input/left_stick/x"},
    {"/input/joystick/y", "/input/left_stick/y"},
    {"/input/joystick/click", "/input/left_stick/click"},
    {"/input/joystick/touch", "/input/left_stick/touch"},
    {"/input/thumbstick/x", "/input/left_stick/x"},
    {"/input/thumbstick/y", "/input/left_stick/y"},
    {"/input/thumbstick/click", "/input/left_stick/click"},
    {"/input/thumbstick/touch", "/input/left_stick/touch"},
    {"/input/x/click", "/input/square/click"},
    {"/input/x/touch", "/input/square/touch"},
    {"/input/y/click", "/input/triangle/click"},
    {"/input/y/touch", "/input/triangle/touch"},
    {"/input/system/click", "/input/left_ps/click"},
};

//! The right hand's aliases and what each mirrors (ovrn_sense_inputs.h's kSenseRight).
const Mirror kRightMirrors[] = {
    {"/input/trigger/value", "/input/r2/value"},
    {"/input/trigger/touch", "/input/r2/touch"},
    {"/input/grip/value", "/input/r1/value"},
    {"/input/grip/touch", "/input/r1/touch"},
    {"/input/joystick/x", "/input/right_stick/x"},
    {"/input/joystick/y", "/input/right_stick/y"},
    {"/input/joystick/click", "/input/right_stick/click"},
    {"/input/joystick/touch", "/input/right_stick/touch"},
    {"/input/thumbstick/x", "/input/right_stick/x"},
    {"/input/thumbstick/y", "/input/right_stick/y"},
    {"/input/thumbstick/click", "/input/right_stick/click"},
    {"/input/thumbstick/touch", "/input/right_stick/touch"},
    {"/input/a/click", "/input/cross/click"},
    {"/input/a/touch", "/input/cross/touch"},
    {"/input/b/click", "/input/circle/click"},
    {"/input/b/touch", "/input/circle/touch"},
    {"/input/system/click", "/input/right_ps/click"},
};

//! The Sony-name paths, which the games that work bind and which must stay present and unchanged.
const char *const kSonyLeft[] = {
    "/input/l2/value",    "/input/l2/touch",     "/input/l2_sensor/value", "/input/l1/value", "/input/l1/touch",
    "/input/l1_sensor/value", "/input/left_stick/x",  "/input/left_stick/y",  "/input/left_stick/click",
    "/input/left_stick/touch", "/input/square/click", "/input/square/touch", "/input/triangle/click",
    "/input/triangle/touch",   "/input/create/click", "/input/left_ps/click",
};
const char *const kSonyRight[] = {
    "/input/r2/value",    "/input/r2/touch",     "/input/r2_sensor/value", "/input/r1/value", "/input/r1/touch",
    "/input/r1_sensor/value", "/input/right_stick/x",  "/input/right_stick/y",  "/input/right_stick/click",
    "/input/right_stick/touch", "/input/cross/click",  "/input/cross/touch",  "/input/circle/click",
    "/input/circle/touch",     "/input/options/click", "/input/right_ps/click",
};

const InputMap *
find(const InputMap *table, size_t n, const char *path)
{
	for (size_t i = 0; i < n; i++) {
		if (strcmp(table[i].path, path) == 0) {
			return &table[i];
		}
	}
	return nullptr;
}

constexpr size_t kLeftN = sizeof(ovrn::kSenseLeft) / sizeof(ovrn::kSenseLeft[0]);
constexpr size_t kRightN = sizeof(ovrn::kSenseRight) / sizeof(ovrn::kSenseRight[0]);

} // namespace

TEST_CASE("sense inputs: both hands expose the same number of components", "[ovrn][sense_inputs]")
{
	// controllerInputs() walks kSenseInputs entries for whichever hand it is given, so both tables must be that long.
	REQUIRE(kLeftN == ovrn::kSenseInputs);
	REQUIRE(kRightN == ovrn::kSenseInputs);
	// 16 Sony names + 17 standard-name aliases per hand.
	REQUIRE(ovrn::kSenseInputs == 33);
}

TEST_CASE("sense inputs: no path appears twice in a hand", "[ovrn][sense_inputs]")
{
	for (const auto &hands : {std::pair<const InputMap *, size_t>{ovrn::kSenseLeft, kLeftN},
	                          std::pair<const InputMap *, size_t>{ovrn::kSenseRight, kRightN}}) {
		std::set<std::string> seen;
		for (size_t i = 0; i < hands.second; i++) {
			REQUIRE(seen.insert(hands.first[i].path).second);
		}
	}
}

TEST_CASE("sense inputs: every standard-name alias mirrors its Sony counterpart", "[ovrn][sense_inputs]")
{
	const struct
	{
		const InputMap *table;
		size_t n;
		const Mirror *mirrors;
		size_t n_mirrors;
	} hands[] = {
	    {ovrn::kSenseLeft, kLeftN, kLeftMirrors, sizeof(kLeftMirrors) / sizeof(kLeftMirrors[0])},
	    {ovrn::kSenseRight, kRightN, kRightMirrors, sizeof(kRightMirrors) / sizeof(kRightMirrors[0])},
	};
	for (const auto &hand : hands) {
		for (size_t m = 0; m < hand.n_mirrors; m++) {
			const InputMap *alias = find(hand.table, hand.n, hand.mirrors[m].alias);
			const InputMap *sony = find(hand.table, hand.n, hand.mirrors[m].sony);
			const std::string what = std::string("alias ") + hand.mirrors[m].alias + " <- sony " + hand.mirrors[m].sony;
			INFO(what);
			REQUIRE(alias != nullptr);
			REQUIRE(sony != nullptr);
			// The mirror is only a mirror if it reads exactly the same Monado input, axis and form.
			REQUIRE(alias->name == sony->name);
			REQUIRE(alias->component == sony->component);
			REQUIRE(alias->bool_as_scalar == sony->bool_as_scalar);
		}
	}
}

TEST_CASE("sense inputs: the stick aliases read the calibrated Monado stick", "[ovrn][sense_inputs]")
{
	// The pssense driver writes the rest-centre calibration and deadzone into XRT_INPUT_PSSENSE_THUMBSTICK; a stick
	// alias that read anything else would bypass the calibration (the joystick-drift fix) and could drift.
	const InputMap *sticks[] = {find(ovrn::kSenseLeft, kLeftN, "/input/joystick/x"),
	                            find(ovrn::kSenseLeft, kLeftN, "/input/joystick/y"),
	                            find(ovrn::kSenseLeft, kLeftN, "/input/thumbstick/x"),
	                            find(ovrn::kSenseLeft, kLeftN, "/input/thumbstick/y"),
	                            find(ovrn::kSenseRight, kRightN, "/input/joystick/x"),
	                            find(ovrn::kSenseRight, kRightN, "/input/joystick/y"),
	                            find(ovrn::kSenseRight, kRightN, "/input/thumbstick/x"),
	                            find(ovrn::kSenseRight, kRightN, "/input/thumbstick/y")};
	for (const InputMap *s : sticks) {
		REQUIRE(s != nullptr);
		REQUIRE(s->name == XRT_INPUT_PSSENSE_THUMBSTICK);
	}
	// x is component 1, y is component 2.
	REQUIRE(find(ovrn::kSenseLeft, kLeftN, "/input/joystick/x")->component == 1);
	REQUIRE(find(ovrn::kSenseLeft, kLeftN, "/input/joystick/y")->component == 2);
	REQUIRE(find(ovrn::kSenseRight, kRightN, "/input/thumbstick/x")->component == 1);
	REQUIRE(find(ovrn::kSenseRight, kRightN, "/input/thumbstick/y")->component == 2);
}

TEST_CASE("sense inputs: the Sony names the working games bind are all still there", "[ovrn][sense_inputs]")
{
	for (const char *p : kSonyLeft) {
		REQUIRE(find(ovrn::kSenseLeft, kLeftN, p) != nullptr);
	}
	for (const char *p : kSonyRight) {
		REQUIRE(find(ovrn::kSenseRight, kRightN, p) != nullptr);
	}
}

TEST_CASE("sense inputs: the shared standard names are on both hands, the face buttons per hand", "[ovrn][sense_inputs]")
{
	// trigger, grip, joystick, thumbstick and system are on both hands (no side in the profile); the face buttons are
	// per hand as on a Quest Touch: x/y on the left, a/b on the right, and the other hand's are not there (the Sense
	// has no cross/circle on the left and no square/triangle on the right).
	const char *shared[] = {"/input/trigger/value", "/input/grip/value", "/input/joystick/x", "/input/thumbstick/x",
	                        "/input/system/click"};
	for (const char *p : shared) {
		REQUIRE(find(ovrn::kSenseLeft, kLeftN, p) != nullptr);
		REQUIRE(find(ovrn::kSenseRight, kRightN, p) != nullptr);
	}
	REQUIRE(find(ovrn::kSenseLeft, kLeftN, "/input/x/click") != nullptr);
	REQUIRE(find(ovrn::kSenseLeft, kLeftN, "/input/y/click") != nullptr);
	REQUIRE(find(ovrn::kSenseRight, kRightN, "/input/a/click") != nullptr);
	REQUIRE(find(ovrn::kSenseRight, kRightN, "/input/b/click") != nullptr);
	REQUIRE(find(ovrn::kSenseLeft, kLeftN, "/input/a/click") == nullptr);
	REQUIRE(find(ovrn::kSenseRight, kRightN, "/input/x/click") == nullptr);
}