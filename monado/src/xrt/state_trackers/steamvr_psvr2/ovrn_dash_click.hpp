// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  A bare hand's pinch as SteamVR's laser mouse takes it: which hand has the laser, hold the pointer still, press,
 *         release. Plain logic, one for each hand, tested on its own.
 *
 * SteamVR's dashboard binding has three actions for it, each its own input here: SwitchLaserHand (an action set of the
 * hand that doesn't have the laser), LockMousePosition and LeftClick. With SteamVR's own tracked hands the pointer is
 * locked before the click (at a tenth of the pull) and stays so until after it. Here:
 *
 *   Idle -> Arming: the pinch. The pointer is locked; a hand not known to have the laser asks for it (see kTakeNs).
 *   Arming -> Down: the press, kLockLeadNs after the lock where the hand has the laser, once it has got it where not, at
 *           the latest kSwitchNs after asking (SteamVR may not tell us).
 *   Down -> Settling: the release, with the pinch's, but never sooner than kMinDownNs. A held pinch stays down (a drag).
 *   Settling -> Idle: the pointer stays locked kUnlockNs longer, so the release lands where the press did.
 *
 * A hand known not to have the laser asks for it only once the pinch has lasted kTakeNs: one over sooner takes nothing and
 * clicks nothing (2026-11-29: a left pinch of 22 ms took the laser from the right hand, clicked beside every panel, and
 * SteamVR closed the dashboard). A pinch held while the dashboard opens or closes is not a press in what comes after, nor
 * is one held through a loss of the hand: the pinch must open first.
 *
 * A pinch that begins before the last one's click is over clicks after it (kMaxWaiting of them). A lost hand lets go of
 * everything at once. Apps get the trigger as ever, untouched by this.
 *
 * @ingroup st_ovrn
 */
#pragma once

#include <cstdint>

namespace ovrn::dash {

enum class Laser
{
	Unknown,
	This,
	Other,
};

class Click
{
public:
	static constexpr int64_t kLockLeadNs = 20'000'000;
	static constexpr int64_t kSwitchNs = 60'000'000;
	static constexpr int64_t kTakeNs = 35'000'000;
	static constexpr int64_t kForgetNs = 500'000'000;
	static constexpr int64_t kMinDownNs = 40'000'000;
	static constexpr int64_t kUnlockNs = 30'000'000;
	static constexpr int kMaxWaiting = 4;

	enum class State
	{
		Idle,
		Arming,
		Down,
		Settling,
	};

	struct Out
	{
		bool switch_hand = false, lock = false, down = false;
	};

	//! Once a frame. At most one change of state each, so no step is ever too short to be seen.
	Out
	update(int64_t now, bool pinched, Laser laser)
	{
		if (pinched && !m_in && m_state != State::Idle) {
			m_waiting += m_waiting < kMaxWaiting ? 1 : 0;
		}
		const bool begins = pinched && !m_in;
		m_in = pinched;
		m_lostNs = 0;
		switch (m_state) {
		case State::Idle:
			if (begins || m_waiting > 0) {
				m_waiting -= begins ? 0 : 1;
				go(State::Arming, now);
				m_waits = laser == Laser::Other;
				m_asked = laser == Laser::Unknown;
				m_askedNs = now;
				m_switched = false;
				// One that came while the last was still at work and is over already: a short click.
				m_released = !pinched;
			}
			break;
		case State::Arming: {
			m_released = m_released || !pinched;
			if (m_waits) {
				if (m_released) {
					m_refused++;
					go(State::Idle, now);
					break;
				}
				if (now - m_since < kTakeNs) {
					break;
				}
				m_waits = false;
				m_asked = true;
				m_askedNs = now;
			}
			if (m_asked && laser == Laser::This && !m_switched) {
				m_switched = true;
				m_gotNs = now;
			}
			const int64_t since = now - m_since;
			const bool ready = !m_asked ? since >= kLockLeadNs
			                            : (m_switched && now - m_gotNs >= kLockLeadNs) || now - m_askedNs >= kSwitchNs;
			if (ready) {
				go(State::Down, now);
			}
			break;
		}
		case State::Down:
			m_released = m_released || !pinched;
			if (m_released && now - m_since >= kMinDownNs) {
				go(State::Settling, now);
			}
			break;
		case State::Settling:
			if (now - m_since >= kUnlockNs) {
				go(State::Idle, now);
			}
			break;
		}
		Out out;
		out.down = m_state == State::Down;
		out.lock = m_state != State::Idle && !m_waits; // waiting: the other hand is pointing
		out.switch_hand = m_asked && (m_state == State::Arming || m_state == State::Down);
		return out;
	}

	//! Every frame the hand is lost: let go at once, and nothing that was still to come.
	void
	lost(int64_t now)
	{
		drop(now);
		m_lostNs = m_lostNs == 0 ? now : m_lostNs;
		if (now - m_lostNs >= kForgetNs) {
			m_in = false; // long gone: a pinch it comes back with is a new one
		}
	}

	//! The dashboard opened or closed: let go, and a pinch that's held now is no press in what comes after.
	void
	drop(int64_t now)
	{
		m_waiting = 0;
		m_asked = m_waits = m_switched = m_released = false;
		go(State::Idle, now);
	}

	//! Pinches too short to take the laser from the other hand, since the last call.
	int
	takeRefused()
	{
		const int n = m_refused;
		m_refused = 0;
		return n;
	}

	State
	state() const
	{
		return m_state;
	}

private:
	void
	go(State s, int64_t now)
	{
		m_state = s;
		m_since = now;
	}

	State m_state = State::Idle;
	int64_t m_since = 0, m_gotNs = 0, m_askedNs = 0, m_lostNs = 0;
	bool m_in = false, m_released = false;
	bool m_asked = false;    //!< this click asks for the laser
	bool m_waits = false;    //!< it will, once the pinch has lasted
	bool m_switched = false; //!< and has got it
	int m_waiting = 0;       //!< pinches to click after this one
	int m_refused = 0;
};

/*!
 * Which device has the dashboard's laser, as far as SteamVR has said (VREvent_PrimaryDashboardDeviceChanged). Forgotten
 * when the dashboard closes: it may open with another one.
 */
class LaserHand
{
public:
	void
	set(uint32_t device)
	{
		m_device = device;
	}
	void
	forget()
	{
		m_device = kNone;
	}
	Laser
	of(uint32_t device) const
	{
		return m_device == kNone || device == kNone ? Laser::Unknown : (m_device == device ? Laser::This : Laser::Other);
	}

private:
	static constexpr uint32_t kNone = 0xffffffffu; //!< OpenVR's invalid index
	uint32_t m_device = kNone;
};

} // namespace ovrn::dash
