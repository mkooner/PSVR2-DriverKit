// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for whether MediaPipe sees the hand that's followed (Mercury's hg_followed_off.hpp). The points are UmeTrack's and
 *         MediaPipe's of one left hand, from the recording hands-20261225-141713; both are on the hand in the pictures.
 */
#include "hg_followed_off.hpp"

#include "catch_amalgamated.hpp"

#include <Eigen/Geometry>

using namespace xrt::tracking::hand::mercury;

namespace {

using Points = std::array<Eigen::Vector3f, 21>;

struct Reading
{
	Points followed; //!< UmeTrack's points (m), seen from the camera
	Points seen;     //!< MediaPipe's landmarks, as directions from it
	float handedness;
};

// clang-format off
//! 1059.72 s, bottom right camera: presence 0.90, "right hand" score 0.93.
const Reading kCurled = {
    {{{-0.2793f, -0.1003f, -0.2329f}, {-0.2598f, -0.0810f, -0.2518f}, {-0.2305f, -0.0521f, -0.2803f}, {-0.2229f, -0.0267f, -0.3027f},
     {-0.2180f, -0.0098f, -0.3208f}, {-0.2285f, -0.0126f, -0.2411f}, {-0.2247f, 0.0012f, -0.2773f}, {-0.2226f, -0.0026f, -0.3018f},
     {-0.2221f, -0.0100f, -0.3236f}, {-0.2507f, -0.0067f, -0.2407f}, {-0.2425f, 0.0250f, -0.2701f}, {-0.2367f, 0.0335f, -0.2964f},
     {-0.2314f, 0.0375f, -0.3212f}, {-0.2706f, -0.0090f, -0.2481f}, {-0.2695f, 0.0298f, -0.2577f}, {-0.2620f, 0.0414f, -0.2812f},
     {-0.2528f, 0.0455f, -0.3041f}, {-0.2894f, -0.0158f, -0.2582f}, {-0.2945f, 0.0151f, -0.2615f}, {-0.2896f, 0.0259f, -0.2786f},
     {-0.2787f, 0.0308f, -0.2978f}}},
    {{{-0.7434f, -0.2240f, -0.6302f}, {-0.7634f, -0.1178f, -0.6351f}, {-0.7489f, -0.0129f, -0.6626f}, {-0.7077f, 0.0555f, -0.7044f},
     {-0.6622f, 0.0762f, -0.7455f}, {-0.7556f, 0.0017f, -0.6551f}, {-0.6905f, 0.0777f, -0.7192f}, {-0.6385f, 0.0914f, -0.7642f},
     {-0.5976f, 0.0869f, -0.7970f}, {-0.7334f, -0.0483f, -0.6781f}, {-0.6440f, 0.0109f, -0.7650f}, {-0.6120f, -0.0029f, -0.7908f},
     {-0.6009f, -0.0227f, -0.7990f}, {-0.7017f, -0.1012f, -0.7052f}, {-0.6194f, -0.0417f, -0.7840f}, {-0.6033f, -0.0454f, -0.7963f},
     {-0.6085f, -0.0588f, -0.7914f}, {-0.6658f, -0.1512f, -0.7307f}, {-0.6013f, -0.0890f, -0.7941f}, {-0.5893f, -0.0704f, -0.8049f},
     {-0.5952f, -0.0660f, -0.8009f}}},
    0.93f,
};
//! 1081.40 s, bottom right camera: presence 0.84, "right hand" score 0.91.
const Reading kFist = {
    {{{-0.3190f, -0.0623f, -0.1959f}, {-0.3198f, -0.0309f, -0.1846f}, {-0.3209f, 0.0163f, -0.1678f}, {-0.3115f, 0.0487f, -0.1755f},
     {-0.3012f, 0.0676f, -0.1887f}, {-0.3552f, 0.0317f, -0.2097f}, {-0.3392f, 0.0667f, -0.2152f}, {-0.3193f, 0.0573f, -0.2034f},
     {-0.3171f, 0.0359f, -0.1954f}, {-0.3504f, 0.0239f, -0.2307f}, {-0.3304f, 0.0628f, -0.2358f}, {-0.3062f, 0.0603f, -0.2213f},
     {-0.3009f, 0.0401f, -0.2064f}, {-0.3368f, 0.0149f, -0.2445f}, {-0.3185f, 0.0500f, -0.2500f}, {-0.2983f, 0.0487f, -0.2317f},
     {-0.2960f, 0.0300f, -0.2152f}, {-0.3196f, 0.0044f, -0.2544f}, {-0.3030f, 0.0311f, -0.2556f}, {-0.2928f, 0.0290f, -0.2375f},
     {-0.2968f, 0.0149f, -0.2205f}}},
    {{{-0.8300f, -0.1371f, -0.5406f}, {-0.7942f, -0.0710f, -0.6034f}, {-0.7785f, 0.0065f, -0.6276f}, {-0.7740f, 0.0667f, -0.6297f},
     {-0.7611f, 0.1021f, -0.6405f}, {-0.8157f, 0.0822f, -0.5726f}, {-0.8039f, 0.1594f, -0.5730f}, {-0.8029f, 0.1346f, -0.5807f},
     {-0.8075f, 0.0965f, -0.5819f}, {-0.8406f, 0.0798f, -0.5357f}, {-0.8244f, 0.1623f, -0.5422f}, {-0.8214f, 0.1344f, -0.5543f},
     {-0.8254f, 0.0920f, -0.5570f}, {-0.8641f, 0.0671f, -0.4988f}, {-0.8507f, 0.1456f, -0.5051f}, {-0.8456f, 0.1237f, -0.5193f},
     {-0.8484f, 0.0844f, -0.5226f}, {-0.8877f, 0.0429f, -0.4585f}, {-0.8816f, 0.0959f, -0.4621f}, {-0.8735f, 0.0940f, -0.4776f},
     {-0.8697f, 0.0782f, -0.4874f}}},
    0.91f,
};
//! 1081.70 s, bottom left camera: presence 0.98, "right hand" score 0.02.
const Reading kNamedRightly = {
    {{{-0.0947f, -0.0496f, -0.3260f}, {-0.1005f, -0.0214f, -0.3092f}, {-0.1091f, 0.0209f, -0.2840f}, {-0.0884f, 0.0484f, -0.2802f},
     {-0.0662f, 0.0550f, -0.2902f}, {-0.1084f, 0.0509f, -0.3325f}, {-0.0871f, 0.0719f, -0.3075f}, {-0.0853f, 0.0484f, -0.2994f},
     {-0.0969f, 0.0332f, -0.3122f}, {-0.0922f, 0.0460f, -0.3479f}, {-0.0687f, 0.0670f, -0.3171f}, {-0.0639f, 0.0469f, -0.2979f},
     {-0.0761f, 0.0246f, -0.3012f}, {-0.0736f, 0.0368f, -0.3529f}, {-0.0538f, 0.0582f, -0.3253f}, {-0.0562f, 0.0375f, -0.3077f},
     {-0.0698f, 0.0174f, -0.3138f}, {-0.0547f, 0.0247f, -0.3533f}, {-0.0416f, 0.0449f, -0.3329f}, {-0.0490f, 0.0304f, -0.3199f},
     {-0.0639f, 0.0141f, -0.3246f}}},
    {{{-0.2782f, -0.1091f, -0.9543f}, {-0.3414f, -0.0279f, -0.9395f}, {-0.3809f, 0.0624f, -0.9225f}, {-0.3571f, 0.1433f, -0.9230f},
     {-0.2894f, 0.1544f, -0.9447f}, {-0.3068f, 0.1483f, -0.9401f}, {-0.2762f, 0.2377f, -0.9313f}, {-0.2938f, 0.1797f, -0.9388f},
     {-0.3088f, 0.1266f, -0.9427f}, {-0.2515f, 0.1303f, -0.9590f}, {-0.2257f, 0.2084f, -0.9516f}, {-0.2504f, 0.1382f, -0.9582f},
     {-0.2676f, 0.0916f, -0.9592f}, {-0.1977f, 0.1023f, -0.9749f}, {-0.1731f, 0.1747f, -0.9693f}, {-0.2041f, 0.1109f, -0.9726f},
     {-0.2267f, 0.0643f, -0.9718f}, {-0.1481f, 0.0615f, -0.9871f}, {-0.1386f, 0.1195f, -0.9831f}, {-0.1678f, 0.0795f, -0.9826f},
     {-0.1875f, 0.0443f, -0.9813f}}},
    0.02f,
};
// clang-format on

//! As far as the driver takes it for the same hand (UT_ON_HAND_MM).
constexpr float kOnHand = 40.0f;

float
off(const Reading &r, const Eigen::Vector3f &moved = Eigen::Vector3f::Zero())
{
	Points p = r.followed;
	for (Eigen::Vector3f &q : p) {
		q += moved;
	}
	return followed_hand_off_mm(p, r.seen, false, r.handedness);
}

} // namespace

TEST_CASE("a left hand MediaPipe takes for a right one is still the one followed")
{
	CHECK(off(kCurled) < kOnHand);
	CHECK(off(kFist) < kOnHand);
}

TEST_CASE("a left hand MediaPipe takes for a left one is the one followed")
{
	CHECK(off(kNamedRightly) < 15.0f);
}

TEST_CASE("a followed place beside the hand isn't on it, whichever hand MediaPipe takes it for")
{
	for (const Reading *r : {&kCurled, &kFist, &kNamedRightly}) {
		// Across the line of sight: one camera doesn't see how far away a hand is.
		const Eigen::Vector3f sight = r->followed[9].normalized();
		const Eigen::Vector3f across = sight.cross(Eigen::Vector3f::UnitY()).normalized(), up = across.cross(sight);
		for (float s : {-0.07f, 0.07f}) {
			CHECK(off(*r, across * s) > kOnHand);
			CHECK(off(*r, up * s) > kOnHand);
		}
	}
}
