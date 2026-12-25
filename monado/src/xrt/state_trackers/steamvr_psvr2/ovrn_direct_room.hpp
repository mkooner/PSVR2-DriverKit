// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The room (the headset's cameras) in driver direct mode: drawn by Monado's compositor in the game's place.
 *
 * SteamVR can't: with a direct-mode driver it uses its Facet renderer, which aborts on a camera (SteamVR-for-Linux #909),
 * so it gets none.
 * @ingroup st_ovrn
 */
#pragma once

#include "xrt/xrt_compositor.h"
#include "xrt/xrt_passthrough.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace ovrn {

//! What's cut out of SteamVR's picture: magenta, at any brightness SteamVR may dim it to.
constexpr const char *kRoomKeyColor = "#FF00FF";

inline struct xrt_layer_chroma_key_data
roomKey()
{
	struct xrt_layer_chroma_key_data k = {};
	k.hsv_min.h = 0.78f;
	k.hsv_max.h = 0.885f;
	k.hsv_min.s = 0.55f;
	k.hsv_max.s = 1.01f;
	k.hsv_min.v = 0.25f;
	k.hsv_max.v = 1.01f;
	k.curve = 0.6f;
	k.despill = 1.0f;
	return k;
}

/*!
 * SteamVR's background cut out by working out what was drawn over it (XRT_CHROMA_KEY_CURVE_KNOWN_BACKGROUND), with
 * @p srgb the background as measured in SteamVR's picture (DirectRoom::keyColour: SteamVR may dim it). A colour range
 * (roomKey) also cut out what SteamVR draws semi-transparently over it: Playspace Setup's paint (20 % opacity) and its
 * laser vanished (2026-12-02; the user painted blind).
 */
inline struct xrt_layer_chroma_key_data
roomUnmix(const float srgb[3])
{
	struct xrt_layer_chroma_key_data k = {};
	const float r = srgb[0], g = srgb[1], b = srgb[2];
	const float hi = std::max(r, std::max(g, b)), lo = std::min(r, std::min(g, b)), d = hi - lo;
	float h = 0.0f;
	if (d > 1e-6f) {
		h = hi == r ? (g - b) / d : hi == g ? 2.0f + (b - r) / d : 4.0f + (r - g) / d;
		h /= 6.0f;
		if (h < 0.0f) {
			h += 1.0f;
		}
	}
	k.hsv_min.h = h;
	k.hsv_min.s = hi > 0.0f ? d / hi : 0.0f;
	k.hsv_min.v = hi;
	// At least what the colour range keeps (roomKey: hue 0.78-0.885 around magenta's 0.833, s >= 0.55, v >= 0.25).
	const struct xrt_layer_chroma_key_data range = roomKey();
	k.hsv_max.h = 0.5f * (range.hsv_max.h - range.hsv_min.h);
	k.hsv_max.s = range.hsv_min.s;
	k.hsv_max.v = range.hsv_min.v;
	k.despill = range.curve;
	k.curve = XRT_CHROMA_KEY_CURVE_KNOWN_BACKGROUND;
	return k;
}


/*!
 * When and how the room is shown.
 *
 * With no game SteamVR hands over one picture: its dashboard, drawn into the space around it. That picture is always kept,
 * with the space (made kRoomKeyColor, DirectBackground) cut out of it. A game's is replaced.
 */
class DirectRoom
{
public:
	enum class Show
	{
		Game,
		Room,  //!< in place of SteamVR's only picture: a game's, the dashboard closed
		Over,  //!< in place of the first, the others over it: a game and what's over it
		Keyed, //!< behind the only one
	};

	//! Pictures older than this aren't shown any more (Monado's compositor drops them a little later).
	static constexpr int64_t kFreshNs = 400 * 1000000LL;
	static constexpr int64_t kPixelsNs = 200 * 1000000LL;     //!< How often setPixels is wanted.
	static constexpr int64_t kPixelsSoonNs = 30 * 1000000LL;  //!< And for a while after a change.
	static constexpr int64_t kChangeNs = 2 * 1000000000LL;

	//! Before the frames start. NULL: no cameras.
	void
	setSource(struct xrt_passthrough_source *source)
	{
		m_source = source;
	}

	bool
	available() const
	{
		return m_source != nullptr;
	}

	void
	setWanted(bool on)
	{
		m_wanted = on;
	}

	//! SteamVR's room setup is open (RunFrame thread; read on the frame thread): what it draws over the room shows.
	void
	setRoomSetup(bool on)
	{
		m_roomSetup = on;
	}
	bool
	roomSetup() const
	{
		return m_roomSetup;
	}

	bool
	wanted() const
	{
		return m_wanted;
	}

	/*!
	 * SteamVR's dashboard. Only for telling its picture from a game's while the key colour isn't in it. SteamVR doesn't say
	 * that it opened at the start (17 of 17 sessions with events begin with it closing), so until it says something a picture
	 * isn't taken for a game's.
	 */
	void
	setDashboard(bool open)
	{
		m_told = true;
		m_maybeDashboard = open;
	}

	//! A game is shown (or not). SteamVR may have been started by it, and never say anything about the dashboard.
	void
	setScene(bool on)
	{
		if (on && !m_told) {
			m_maybeDashboard = false;
		}
	}

	//! Wanted, and there's a picture of the room: SteamVR's background may be made the key colour.
	bool
	ready() const
	{
		return m_ready;
	}

	/*!
	 * What this frame shows (frame thread, every frame: keeps the cameras on). The room only with a picture that's new
	 * enough, so never black: the game until the first one, and again if they stop. @p layers: SteamVR's.
	 */
	Show
	frame(int64_t now_ns, int layers)
	{
		const bool wanted = sync(now_ns);
		// Switched off, but SteamVR's background is still the key colour for a moment: it isn't shown.
		const bool leaving = !wanted && m_key && now_ns - m_changeNs < kChangeNs;
		if (m_source == nullptr || (!wanted && !leaving)) {
			m_ready = false;
			return Show::Game;
		}
		m_source->keep_alive(m_source);
#ifdef _MSC_VER
		const int64_t at = *(const volatile int64_t *)&m_source->shown_exposure_ns; // one access on x64
#else
		const int64_t at = __atomic_load_n(&m_source->shown_exposure_ns, __ATOMIC_RELAXED);
#endif
		const bool fresh = at != 0 && now_ns - at < kFreshNs;
		if (fresh) {
			m_freshNs = now_ns;
		}
		// A gap in the pictures isn't worth changing SteamVR's settings for.
		m_ready = wanted && (fresh || (m_ready && now_ns - m_freshNs < kChangeNs));
		if (!fresh) {
			// Never the key colour, however long they're gone: it's still cut out, with nothing behind it.
			return layers == 1 && m_key ? Show::Keyed : Show::Game;
		}
		if (layers == 1 && (m_key || (wanted && m_maybeDashboard))) {
			return Show::Keyed;
		}
		if (!wanted) {
			return Show::Game;
		}
		return layers >= 2 ? Show::Over : Show::Room;
	}

	//! Whether setPixels is wanted for this frame (frame thread).
	bool
	wantsPixels(int64_t now_ns, int layers)
	{
		const bool wanted = sync(now_ns); // this comes before frame()
		const bool soon = now_ns - m_changeNs < kChangeNs;
		if (m_source == nullptr || layers != 1 || (!wanted && !(m_key && soon))) {
			m_key = false;
			m_pixelsNs = 0;
			return false;
		}
		if (m_pixelsNs != 0 && now_ns - m_pixelsNs < (soon ? kPixelsSoonNs : kPixelsNs)) {
			return false;
		}
		m_pixelsNs = now_ns;
		return true;
	}

	//! Pixels from all over the only layer (RGBA8 or BGRA8, sRGB, frame thread): whether the key colour is in it.
	bool
	setPixels(const std::vector<uint8_t> &px)
	{
		size_t n = px.size() / 4, key = 0;
		std::vector<uint8_t> ch[3];
		for (size_t i = 0; i < n; i++) {
			if (isKey(&px[4 * i])) {
				key++;
				for (int c = 0; c < 3; c++) {
					ch[c].push_back(px[4 * i + c]);
				}
			}
		}
		m_key = n > 0 && key * 50 >= n;
		if (m_key) {
			// The background as it is now (SteamVR may dim it): the median of the key-coloured points, per channel.
			for (int c = 0; c < 3; c++) {
				std::nth_element(ch[c].begin(), ch[c].begin() + ch[c].size() / 2, ch[c].end());
				m_keyColour[c] = ch[c][ch[c].size() / 2] / 255.0f;
			}
			// Magenta is the same in RGBA and BGRA, and red and blue are averaged so the order doesn't matter.
			const float rb = 0.5f * (m_keyColour[0] + m_keyColour[2]);
			m_keyColour[0] = m_keyColour[2] = rb;
		}
		return m_key;
	}

	//! SteamVR's background colour as last measured (sRGB, 0..1; frame thread).
	const float *
	keyColour() const
	{
		return m_keyColour;
	}

	//! Magenta: the same in RGBA and BGRA.
	static bool
	isKey(const uint8_t p[4])
	{
		const int low = p[1], a = p[0], c = p[2], high = a > c ? a : c;
		return high >= 64 && high - low >= (high * 55) / 100 && (a > c ? a - c : c - a) * 4 <= high - low;
	}

private:
	//! Notices a switch, whichever of the frame thread's calls comes first.
	bool
	sync(int64_t now_ns)
	{
		const bool wanted = m_wanted;
		if (wanted != m_was) {
			m_was = wanted;
			m_changeNs = now_ns;
		}
		return wanted;
	}

	struct xrt_passthrough_source *m_source = nullptr;
	bool m_told = false; //!< (RunFrame thread) SteamVR said something about its dashboard
	std::atomic<bool> m_wanted{false}, m_maybeDashboard{true}, m_ready{false}, m_roomSetup{false};
	// The frame thread's:
	bool m_key = false, m_was = false;
	float m_keyColour[3] = {1.0f, 0.0f, 1.0f}; //!< kRoomKeyColor until measured
	int64_t m_pixelsNs = 0, m_changeNs = 0, m_freshNs = 0;
};

/*!
 * SteamVR's background as the key colour while the room is shown, the user's own otherwise (RunFrame thread). Theirs is kept
 * in our settings section, so that a session that ends without putting it back is made good at the next start.
 */
template <typename Settings>
class DirectBackground
{
public:
	static constexpr const char *kSection = "steamvr";
	static constexpr const char *kOwn = "driver_monado_psvr2";
	static constexpr const char *kNote = "roomBackgroundSet";

	//! At the start: puts back what an earlier session left.
	void
	start(Settings *s)
	{
		m_s = s;
		bool there = false;
		m_on = s != nullptr && s->getBool(kOwn, kNote, &there) && there;
		set(false);
	}

	void
	set(bool on)
	{
		if (m_s == nullptr || on == m_on) {
			return;
		}
		m_on = on;
		if (on) {
			save();
			m_s->setString(kSection, "background", kRoomKeyColor);
			m_s->setInt(kSection, "environmentMode", 0); // a picture or colour, not the aurora
			m_s->setBool(kSection, "showFloor", false);
		} else {
			restore();
		}
	}

private:
	void
	save()
	{
		bool there = false;
		const std::string b = m_s->getString(kSection, "background", &there);
		m_s->setBool(kOwn, "room_background_there", there);
		m_s->setString(kOwn, "room_background", b.c_str());
		const int e = m_s->getInt(kSection, "environmentMode", &there);
		m_s->setBool(kOwn, "room_environmentMode_there", there);
		m_s->setInt(kOwn, "room_environmentMode", e);
		const bool f = m_s->getBool(kSection, "showFloor", &there);
		m_s->setBool(kOwn, "room_showFloor_there", there);
		m_s->setBool(kOwn, "room_showFloor", f);
		m_s->setBool(kOwn, kNote, true); // last: only a complete note counts
	}

	void
	restore()
	{
		bool t = false;
		if (m_s->getBool(kOwn, "room_background_there", &t)) {
			m_s->setString(kSection, "background", m_s->getString(kOwn, "room_background", &t).c_str());
		} else {
			m_s->remove(kSection, "background");
		}
		if (m_s->getBool(kOwn, "room_environmentMode_there", &t)) {
			m_s->setInt(kSection, "environmentMode", m_s->getInt(kOwn, "room_environmentMode", &t));
		} else {
			m_s->remove(kSection, "environmentMode");
		}
		if (m_s->getBool(kOwn, "room_showFloor_there", &t)) {
			m_s->setBool(kSection, "showFloor", m_s->getBool(kOwn, "room_showFloor", &t));
		} else {
			m_s->remove(kSection, "showFloor");
		}
		m_s->remove(kOwn, kNote);
		for (const char *k : {"room_background_there", "room_background", "room_environmentMode_there",
		                      "room_environmentMode", "room_showFloor_there", "room_showFloor"}) {
			m_s->remove(kOwn, k);
		}
	}

	Settings *m_s = nullptr;
	bool m_on = false;
};

/*!
 * The headset's button in direct mode (RunFrame thread). With controllers a press toggles the room. While a bare hand is in
 * use the button is also the only sure way to the dashboard: a short press is the dashboard's, holding it toggles the room.
 */
class DirectButton
{
public:
	static constexpr int64_t kHoldNs = 600 * 1000000LL;
	static constexpr int64_t kPulseNs = 100 * 1000000LL;    //!< How long the dashboard's button is down for a short press.
	static constexpr int64_t kDebounceNs = 100 * 1000000LL; //!< Between two presses.

	//! True: toggle the room.
	bool
	update(bool down, bool hands, int64_t now)
	{
		bool toggle = false;
		if (down && !m_down && (m_upNs == 0 || now - m_upNs >= kDebounceNs)) {
			m_pressNs = now;
			m_done = !hands;
			toggle = !hands;
		}
		if (down && m_pressNs != 0 && !m_done && now - m_pressNs >= kHoldNs) {
			m_done = true;
			toggle = true;
		}
		if (!down && m_down) {
			m_upNs = now;
			if (m_pressNs != 0 && !m_done) {
				m_pulseUntilNs = now + kPulseNs;
			}
			m_pressNs = 0;
		}
		m_down = down;
		return toggle;
	}

	//! Whether the dashboard's button is down.
	bool
	dashboard(int64_t now) const
	{
		return now < m_pulseUntilNs;
	}

private:
	bool m_down = false, m_done = false;
	int64_t m_pressNs = 0, m_upNs = 0, m_pulseUntilNs = 0;
};

} // namespace ovrn
