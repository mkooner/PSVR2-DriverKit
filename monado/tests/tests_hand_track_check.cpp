// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for dropping tracks that aren't on a hand (Mercury's hg_track_check.hpp). The presence sequences are
 *         the medians per 0.25 s from the replay of camera-20261128-233422.
 */
#include "hg_track_check.hpp"

#include "catch_amalgamated.hpp"

#include <vector>

using namespace xrt::tracking::hand::mercury;

namespace {

constexpr int64_t kMs = 1000 * 1000;

//! Plays per-0.25 s presences at 60 Hz; the times (s) the track was dropped at.
std::vector<double>
play(const std::vector<float> &presence, TrackCheck &c)
{
	std::vector<double> drops;
	int64_t t = 1000 * kMs;
	const int64_t t0 = t;
	for (float p : presence) {
		for (int i = 0; i < 15; i++, t += 1000 * kMs / 60) {
			if (c.update(t, true, p >= 0.5f ? TrackSeen::Hand : TrackSeen::NoHand, p)) {
				drops.push_back((double)(t - t0) / 1e9);
			}
		}
	}
	return drops;
}

} // namespace

TEST_CASE("Hand track check: the recorded hands are never dropped")
{
	TrackCheck left, right;
	// Left 2.0-14.75 s, with its weakest moments (hands together).
	CHECK(play({0.99f, 0.99f, 0.96f, 0.99f, 0.98f, 0.96f, 0.96f, 0.93f, 0.86f, 0.94f, 0.93f, 0.98f, 0.96f, 0.90f, 0.91f,
	            0.97f, 0.94f, 0.99f, 0.87f},
	           left)
	          .empty());
	// Right 7.5-14.75 s.
	CHECK(play({0.98f, 0.97f, 0.96f, 0.97f, 0.97f, 0.96f, 0.97f, 0.95f, 0.97f, 0.98f, 0.99f, 1.0f, 0.98f, 0.88f}, right)
	          .empty());
}

TEST_CASE("Hand track check: a hand MediaPipe doubts for a moment isn't dropped")
{
	TrackCheck c;
	CHECK(play({0.97f, 0.78f, 0.36f, 0.91f, 0.89f, 0.40f, 0.95f}, c).empty()); // left 17.5-18.75 s, and once more
}

TEST_CASE("Hand track check: the recorded phantoms are dropped within 0.15 s")
{
	TrackCheck monitor; // right 16.25-18.25 s
	const std::vector<double> d = play({0.0f, 0.0f, 0.0f, 0.0f, 0.01f, 0.02f, 0.01f, 0.0f}, monitor);
	REQUIRE_FALSE(d.empty());
	CHECK(d[0] >= 0.08);
	CHECK(d[0] <= 0.15);

	TrackCheck start; // right 2.0-4.0 s
	CHECK_FALSE(play({0.01f, 0.25f, 0.06f, 0.04f, 0.07f, 0.06f, 0.08f, 0.03f}, start).empty());
}

TEST_CASE("Hand track check: a fist MediaPipe doubts for longer")
{
	TrackCheck c;
	int64_t t = 1000 * kMs;
	for (int i = 0; i < 22; i++, t += 17 * kMs) { // 0.37 s at 0.1-0.5
		CHECK_FALSE(c.update(t, true, TrackSeen::NoHand, 0.3f));
	}
	bool dropped = false;
	for (int i = 0; i < 10; i++, t += 17 * kMs) {
		dropped = dropped || c.update(t, true, TrackSeen::NoHand, 0.3f);
	}
	CHECK(dropped);
}

TEST_CASE("Hand track check: no measurement is no evidence")
{
	TrackCheck c;
	for (int i = 0; i < 600; i++) {
		CHECK_FALSE(c.update((1000 + i * 17) * kMs, true, TrackSeen::Unknown, 0.0f));
	}
}

TEST_CASE("Hand track check: a track found again starts afresh")
{
	TrackCheck c;
	int64_t t = 1000 * kMs;
	for (int i = 0; i < 5; i++, t += 17 * kMs) {
		CHECK_FALSE(c.update(t, true, TrackSeen::NoHand, 0.0f));
	}
	CHECK_FALSE(c.update(t += 17 * kMs, false, TrackSeen::Unknown, 0.0f)); // lost
	for (int i = 0; i < 5; i++, t += 17 * kMs) {
		CHECK_FALSE(c.update(t, true, TrackSeen::NoHand, 0.0f));
	}
}

TEST_CASE("Hand track check: a stalled tracker doesn't drop a hand")
{
	TrackCheck c;
	CHECK_FALSE(c.update(1000 * kMs, true, TrackSeen::NoHand, 0.0f));
	CHECK_FALSE(c.update(9000 * kMs, true, TrackSeen::NoHand, 0.0f));
	CHECK_FALSE(c.update(17000 * kMs, true, TrackSeen::NoHand, 0.0f));
}

TEST_CASE("Hand track check: after a drop the next track has its full time")
{
	TrackCheck c;
	const std::vector<double> d = play(std::vector<float>(8, 0.0f), c);
	REQUIRE(d.size() >= 2);
	CHECK(d[1] - d[0] >= 0.08);
}
