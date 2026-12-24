// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Calibrated gesture rules on MediaPipe's joint features (Mercury's gesture::jointFeatures), per hand, from a
 *         JSON config fitted on labelled recordings (psvr2-test hands/gesture_fit.py), with a state machine.
 *
 * A gesture is a set of terms, each one feature above or below a threshold; it may switch on when every term holds at
 * its "on" threshold and stays on while every term holds at its looser "off" threshold (hysteresis). States: idle ->
 * candidate (the on condition holds) -> active after activate_ms -> releasing when the off condition fails -> idle
 * after release_ms (back to active if it holds again). Gestures are mutually exclusive: one active at a time; a
 * candidate of higher priority takes over when its activate time is up. Measurements missing or below the gesture's
 * minimum hand confidence: everything is kept for grace_ms (a dropped frame doesn't release a held gesture), then
 * released; after such a loss the hand starts from idle with fresh smoothing (re-found). The features are averaged
 * over the last smooth_frames measurements.
 *
 * A fist rule goes by one finger, and a pinching hand can bend that one too (2026-11-29 22:48: the left "fist" was on for
 * 42 of 53 s, all four fingers were curled for 4; it blocked the pinch). With setFist(true, ...) a grip that isn't a full
 * fist neither blocks a pinch nor ends one. A grip that has been a full fist keeps its priority until it ends: the hand
 * opening from it passes a pinch's distance. A grip is a full one from its first frame: it took over from the index pinch
 * and lost to the waiting middle one in the same frame, 60 times in one dashboard session (2026-12-21 16:33).
 *
 * With setTouch(true, ...) a pinch may also begin when the hand fitted in 3D has the fingers touching and the cameras'
 * distance is not far off (2026-11-29 22:58: 8 of about 10 left pinches read 0.53 to 0.65 with the limit at 0.558, the 3D
 * hand 0.06 to 0.29), and goes on as long as the 3D hand has them touching: the cameras' distance bounces over the limit in
 * a held pinch. After any pinch the fingers must open before the 3D hand may begin another (the 3D hand gets stuck).
 * Not asked: how far the other fingers are curled. A guard against fists at a mean reach of 1.10 blocked 9 of 12 touching
 * right pinches (23:11): 42% of the frames of real ones are under it, and a half-curled hand at rest read 0.15 never.
 * Simulated on the two recordings: no pinch lost, merged or split.
 *
 * Config ($XDG_CONFIG_HOME/monado/psvr2-gestures.json, else the built-in one, ovrn_gesture_rules_default.hpp; same
 * format): {"smooth_frames": N, "grace_ms": ms, "hands": {"left": {"<id>": {"enabled": bool, "output": "grip" |
 * "block_pinch" | "none", "priority": n, "min_confidence": c, "activate_ms": ms, "release_ms": ms, "status": "...",
 * "terms": [{"feature": "<name>", "op": "<=" | ">=", "on": x, "off": y}]}}, "right": {...}}}. A gesture with no terms
 * never activates (definitions waiting for recordings).
 *
 * @ingroup st_ovrn
 */

#pragma once

#include "hg_gesture_geometry.hpp"
#include "util/u_json.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace ovrn::gest::rules {

namespace geo = xrt::tracking::hand::mercury::gesture;
constexpr int kFeatures = geo::kFeatureCount;

//! What an active gesture does to the hand's inputs.
enum class Output : int
{
	None = 0,       //!< nothing (recognised only)
	Grip = 1,       //!< the grip (grab)
	BlockPinch = 2, //!< no pinch while it's active (a pose that brings thumb and index close without pinching)
	Pinch = 3,      //!< the pinch (trigger) itself
};

struct Term
{
	int feature = -1;
	bool below = true; //!< the gesture has values at or below the thresholds ("<="), else at or above (">=")
	float on = 0.0f;   //!< to switch on
	float off = 0.0f;  //!< to stay on (looser than on)
};

struct Gesture
{
	std::string id;
	bool enabled = false;
	Output output = Output::None;
	int priority = 0;
	float min_confidence = 0.5f;
	int64_t activate_ns = 50'000'000;
	int64_t release_ns = 50'000'000;
	std::string status; //!< how it was calibrated, or why it's off
	std::vector<Term> terms;
};

struct HandConfig
{
	std::vector<Gesture> gestures;
};

struct Config
{
	int smooth_frames = 1;
	int64_t grace_ns = 100'000'000;
	HandConfig hands[2]; //!< 0 left, 1 right
	//! Formula gesture tunables per hand ("params": {"left": {name: value}, "right": {...}}; ovrn_microgestures.hpp).
	std::map<std::string, float> params[2];
	std::string source;  //!< where it came from (file path, or "built in")
	bool valid = false;
};

//! Parses @p text (the config format above); @p err gets why on failure.
inline Config
parse(const char *text, std::string *err)
{
	Config c;
	cJSON *root = cJSON_Parse(text != nullptr ? text : "");
	if (root == nullptr) {
		*err = "not JSON";
		return c;
	}
	const auto num = [](const cJSON *o, const char *k, double d) {
		const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
		return cJSON_IsNumber(v) ? v->valuedouble : d;
	};
	c.smooth_frames = (int)num(root, "smooth_frames", 1);
	c.smooth_frames = c.smooth_frames < 1 ? 1 : (c.smooth_frames > 30 ? 30 : c.smooth_frames);
	c.grace_ns = (int64_t)(num(root, "grace_ms", 100) * 1e6);
	const cJSON *params = cJSON_GetObjectItemCaseSensitive(root, "params");
	for (int h = 0; h < 2; h++) {
		const cJSON *v = nullptr;
		cJSON_ArrayForEach(v, cJSON_GetObjectItemCaseSensitive(params, h == 0 ? "left" : "right"))
		{
			if (cJSON_IsNumber(v) && v->string != nullptr) {
				c.params[h][v->string] = (float)v->valuedouble;
			}
		}
	}
	const cJSON *hands = cJSON_GetObjectItemCaseSensitive(root, "hands");
	static const char *const names[2] = {"left", "right"};
	bool ok = true;
	for (int h = 0; h < 2 && ok; h++) {
		const cJSON *hand = cJSON_GetObjectItemCaseSensitive(hands, names[h]);
		const cJSON *g = nullptr;
		cJSON_ArrayForEach(g, hand)
		{
			if (!cJSON_IsObject(g) || g->string == nullptr) {
				continue;
			}
			Gesture d;
			d.id = g->string;
			d.enabled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(g, "enabled"));
			const cJSON *out = cJSON_GetObjectItemCaseSensitive(g, "output");
			const std::string o = cJSON_IsString(out) ? out->valuestring : "none";
			d.output = o == "grip" ? Output::Grip
			           : o == "block_pinch" ? Output::BlockPinch
			           : o == "pinch" ? Output::Pinch
			                         : Output::None;
			d.priority = (int)num(g, "priority", 0);
			d.min_confidence = (float)num(g, "min_confidence", 0.5);
			d.activate_ns = (int64_t)(num(g, "activate_ms", 50) * 1e6);
			d.release_ns = (int64_t)(num(g, "release_ms", 50) * 1e6);
			const cJSON *st = cJSON_GetObjectItemCaseSensitive(g, "status");
			d.status = cJSON_IsString(st) ? st->valuestring : "";
			const cJSON *t = nullptr;
			cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(g, "terms"))
			{
				Term term;
				const cJSON *f = cJSON_GetObjectItemCaseSensitive(t, "feature");
				const cJSON *op = cJSON_GetObjectItemCaseSensitive(t, "op");
				term.feature = cJSON_IsString(f) ? geo::featureIndex(f->valuestring) : -1;
				if (term.feature < 0 || !cJSON_IsString(op)) {
					*err = "gesture " + d.id + ": unknown feature or op";
					ok = false;
					break;
				}
				term.below = std::string(op->valuestring) == "<=";
				term.on = (float)num(t, "on", NAN);
				term.off = (float)num(t, "off", term.on);
				if (!std::isfinite(term.on) || !std::isfinite(term.off)) {
					*err = "gesture " + d.id + ": threshold missing";
					ok = false;
					break;
				}
				d.terms.push_back(term);
			}
			if (!ok) {
				break;
			}
			c.hands[h].gestures.push_back(d);
		}
	}
	cJSON_Delete(root);
	c.valid = ok;
	return c;
}

enum class Phase : int
{
	Idle = 0,
	Candidate = 1,
	Active = 2,
	Releasing = 3,
};

inline const char *
phaseName(Phase p)
{
	switch (p) {
	case Phase::Idle: return "idle";
	case Phase::Candidate: return "candidate";
	case Phase::Active: return "active";
	case Phase::Releasing: return "releasing";
	}
	return "?";
}

//! What changed in one update.
struct Change
{
	int gesture = -1; //!< index into the hand's gestures (-1: none)
	Phase from = Phase::Idle, to = Phase::Idle;
	const char *reason = nullptr;
};

//! One hand's rules and states.
class Engine
{
public:
	Engine() = default;
	Engine(const HandConfig &hand, int smooth_frames, int64_t grace_ns)
	    : m_hand(hand), m_smooth(smooth_frames < 1 ? 1 : (smooth_frames > kMaxSmooth ? kMaxSmooth : smooth_frames)),
	      m_grace(grace_ns),
	      m_phase(hand.gestures.size(), Phase::Idle), m_since(hand.gestures.size(), 0)
	{}

	/*!
	 * Whether a grip needs a full fist to come before a pinch, and whether the hand makes one now. Before update().
	 */
	void
	setFist(bool needed, bool full)
	{
		m_fistNeeded = needed;
		m_fullNow = full;
	}

	/*!
	 * Whether a grip that isn't a full fist (setFist's @p full) may end a pinch that's on, everywhere, not only where
	 * setFist's @p needed asks: a thumb-to-index-and-middle pinch curls the other fingers, and the right hand's fist rule
	 * (by the little finger) took over 2 of 10 of them in the 2026-12-04 16:30 session, the thumb still at the index
	 * (0.24-0.31 palm widths). A pinch still doesn't take over a loose grip in games (a held thing would drop).
	 */
	void
	setPinchKeeps(bool keeps)
	{
		m_pinchKeeps = keeps;
	}

	/*!
	 * Whether the hand fitted in 3D may begin a pinch, and its thumb to index distance (palm widths; not finite: not
	 * measured). Before update().
	 */
	void
	setTouch(bool allowed, float fit)
	{
		m_touchAllowed = allowed;
		m_fitNow = std::isfinite(fit) ? fit : kNoFit;
	}

	/*!
	 * One camera frame's measurement (@p features valid or not, the hand presence @p confidence) at @p t_ns. Fills
	 * @p changes (up to its capacity, returns how many happened).
	 */
	int
	update(const float *features, bool valid, float confidence, int64_t t_ns, Change *changes, int capacity)
	{
		int n = 0;
		if (t_ns == m_lastT) {
			return 0; // the same camera frame again (read every SteamVR frame)
		}
		m_lastT = t_ns;
		const auto note = [&](int g, Phase to, const char *why) {
			if (m_phase[g] != to && n < capacity) {
				changes[n++] = Change{g, m_phase[g], to, why};
			}
			m_phase[g] = to;
			m_since[g] = t_ns;
		};
		bool any_valid_gesture = false;
		for (const Gesture &g : m_hand.gestures) {
			any_valid_gesture = any_valid_gesture || (g.enabled && confidence >= g.min_confidence);
		}
		if (!valid || !any_valid_gesture) {
			// Tracking lost: hold everything for the grace time, then let go.
			if (m_lastValid != 0 && t_ns - m_lastValid > m_grace) {
				for (size_t g = 0; g < m_phase.size(); g++) {
					note((int)g, Phase::Idle, "tracking lost");
				}
				resetTouch();
				m_count = m_next = 0;
				m_lastValid = 0;
			}
			return n;
		}
		if (m_lastValid != 0 && t_ns - m_lastValid > m_grace) {
			// Found again after a gap: fresh start.
			for (size_t g = 0; g < m_phase.size(); g++) {
				note((int)g, Phase::Idle, "tracking found again");
			}
			resetTouch();
			m_count = m_next = 0;
		}
		m_lastValid = t_ns;

		// Smoothing: the mean of the last smooth_frames measurements (a fixed ring, no allocation per frame).
		for (int i = 0; i < kFeatures; i++) {
			m_hist[m_next][i] = features[i];
		}
		m_next = (m_next + 1) % m_smooth;
		m_count = m_count < m_smooth ? m_count + 1 : m_smooth;
		for (int i = 0; i < kFeatures; i++) {
			float s = 0.0f;
			for (int k = 0; k < m_count; k++) {
				s += m_hist[k][i];
			}
			m_smoothed[i] = s / (float)m_count;
		}

		const bool touching = updateTouch();
		int active = activeIndex();
		m_wasFull = active >= 0 && m_hand.gestures[active].output == Output::Grip && (m_wasFull || m_fullNow);
		for (size_t gi = 0; gi < m_hand.gestures.size(); gi++) {
			const Gesture &g = m_hand.gestures[gi];
			const int i = (int)gi;
			const bool usable = g.enabled && !g.terms.empty() && confidence >= g.min_confidence;
			const bool rule = holds(g, true);
			const bool pinch = g.output == Output::Pinch;
			m_touch = m_touch && !(pinch && rule);
			const bool on = usable && (rule || (pinch && touching));
			const bool keep = usable && (holds(g, false) || (pinch && touchHolds()));
			switch (m_phase[i]) {
			case Phase::Idle:
				if (on) {
					note(i, Phase::Candidate, "on condition holds");
				}
				break;
			case Phase::Candidate:
				if (!on) {
					note(i, Phase::Idle, "on condition stopped holding");
				} else if (t_ns - m_since[i] >= g.activate_ns) {
					if (active >= 0 && active != i && !before(g, m_hand.gestures[active])) {
						break; // another gesture of at least this priority is active: stay a candidate
					}
					if (active >= 0 && active != i) {
						note(active, Phase::Idle, "replaced by a higher-priority gesture");
					}
					note(i, Phase::Active, pinch && !rule ? "held long enough (3D hand)" : "held long enough");
					if (pinch) {
						m_touch = !rule;
						m_opened = false;
					}
					active = i;
				}
				break;
			case Phase::Active:
				if (!keep) {
					note(i, Phase::Releasing, "off condition failed");
				}
				break;
			case Phase::Releasing:
				if (keep) {
					m_phase[i] = Phase::Active; // the dip was shorter than release_ms: still on, no change
				} else if (t_ns - m_since[i] >= g.release_ns) {
					note(i, Phase::Idle, "released");
					if (active == i) {
						active = -1;
					}
				}
				break;
			}
		}
		/*
		 * A gesture let go this frame and a candidate has held long enough (it waited for the active one): it takes
		 * over in the same frame. A candidate listed before the one that let go was passed over this frame, so the
		 * output dropped for one frame: a pinch rolling from one finger's rule to another clicked twice (2026-12-04,
		 * with the middle, ring and little pinches on).
		 */
		if (active < 0) {
			int best = -1;
			for (size_t gi = 0; gi < m_hand.gestures.size(); gi++) {
				const int i = (int)gi;
				if (m_phase[i] == Phase::Candidate && t_ns - m_since[i] >= m_hand.gestures[gi].activate_ns &&
				    (best < 0 || m_hand.gestures[gi].priority > m_hand.gestures[best].priority)) {
					best = i;
				}
			}
			if (best >= 0) {
				note(best, Phase::Active, "held long enough (took over)");
				if (m_hand.gestures[best].output == Output::Pinch) {
					m_touch = false;
					m_opened = false;
				}
			}
		}
		return n;
	}

	//! Lets go of everything at once (e.g. the hand isn't tracked).
	int
	reset(int64_t t_ns, const char *why, Change *changes, int capacity)
	{
		int n = 0;
		for (size_t g = 0; g < m_phase.size(); g++) {
			if (m_phase[g] != Phase::Idle && n < capacity) {
				changes[n++] = Change{(int)g, m_phase[g], Phase::Idle, why};
			}
			m_phase[g] = Phase::Idle;
			m_since[g] = t_ns;
		}
		resetTouch();
		m_count = m_next = 0;
		m_lastValid = 0;
		m_lastT = 0;
		return n;
	}

	//! The active gesture (active or releasing), or -1.
	int
	activeIndex() const
	{
		for (size_t g = 0; g < m_phase.size(); g++) {
			if (m_phase[g] == Phase::Active || m_phase[g] == Phase::Releasing) {
				return (int)g;
			}
		}
		return -1;
	}

	//! Whether an enabled gesture with this output exists (the rules decide it).
	bool
	decides(Output o) const
	{
		for (const Gesture &g : m_hand.gestures) {
			if (g.enabled && !g.terms.empty() && g.output == o) {
				return true;
			}
		}
		return false;
	}

	//! Whether the active gesture has this output.
	bool
	activeOutput(Output o) const
	{
		const int a = activeIndex();
		return a >= 0 && m_hand.gestures[a].output == o;
	}

	//! Whether the active gesture is a middle, ring or little finger pinch (a pinch rule on that finger's distance).
	bool
	activeFingerPinch() const
	{
		const int a = activeIndex();
		if (a < 0 || m_hand.gestures[a].output != Output::Pinch) {
			return false;
		}
		for (const Term &t : m_hand.gestures[a].terms) {
			if (t.feature == geo::F_THUMB_MIDDLE || t.feature == geo::F_THUMB_RING || t.feature == geo::F_THUMB_LITTLE) {
				return true;
			}
		}
		return false;
	}

	const HandConfig &
	hand() const
	{
		return m_hand;
	}
	Phase
	phase(int g) const
	{
		return m_phase[g];
	}
	const float *
	smoothed() const
	{
		return m_smoothed;
	}

private:
	static constexpr float kTouchOn = 0.70f, kTouchOff = 0.80f; //!< the cameras' distance, smoothed
	static constexpr float kFitOn = 0.15f, kFitOff = 0.30f;     //!< the 3D hand's, the middle of three
	static constexpr float kNoFit = 9.0f;
	static constexpr int kFitFrames = 3;

	void
	resetTouch()
	{
		m_touch = false;
		m_opened = true;
		m_fitCount = m_fitNext = 0;
		m_fit = kNoFit;
	}

	//! The fingers are apart, as a pinch the 3D hand began sees it.
	bool
	fingersOpen() const
	{
		return m_smoothed[geo::F_THUMB_INDEX] > kTouchOff || m_fit > kFitOff;
	}

	//! A new frame: whether the 3D hand may begin a pinch.
	bool
	updateTouch()
	{
		m_fitHist[m_fitNext] = m_fitNow;
		m_fitNext = (m_fitNext + 1) % kFitFrames;
		m_fitCount += m_fitCount < kFitFrames ? 1 : 0;
		const float a = m_fitHist[0], b = m_fitHist[1], c = m_fitHist[2];
		m_fit = m_fitCount < kFitFrames ? kNoFit : std::fmax(std::fmin(a, b), std::fmin(std::fmax(a, b), c));
		m_opened = m_opened || fingersOpen();
		return m_touchAllowed && m_opened && m_smoothed[geo::F_THUMB_INDEX] <= kTouchOn && m_fit <= kFitOn;
	}

	//! The 3D hand keeps the pinch that's on.
	bool
	touchHolds() const
	{
		return m_touchAllowed &&
		       ((m_touch && !fingersOpen()) || (m_smoothed[geo::F_THUMB_INDEX] <= kTouchOff && m_fit <= kFitOn));
	}

	//! Whether @p g may take over from the active @p a.
	bool
	before(const Gesture &g, const Gesture &a) const
	{
		if (m_fistNeeded && g.output == Output::Pinch && a.output == Output::Grip && !m_wasFull && !m_fullNow) {
			return true;
		}
		if ((m_fistNeeded || m_pinchKeeps) && g.output == Output::Grip && a.output == Output::Pinch && !m_fullNow) {
			return false;
		}
		return g.priority > a.priority;
	}

	bool
	holds(const Gesture &g, bool on) const
	{
		for (const Term &t : g.terms) {
			const float x = m_smoothed[t.feature];
			const float th = on ? t.on : t.off;
			if (t.below ? !(x <= th) : !(x >= th)) {
				return false;
			}
		}
		return true;
	}

	HandConfig m_hand;
	int m_smooth = 1;
	int64_t m_grace = 100'000'000;
	std::vector<Phase> m_phase;
	std::vector<int64_t> m_since;
	static constexpr int kMaxSmooth = 30;
	float m_hist[kMaxSmooth][kFeatures] = {};
	int m_count = 0, m_next = 0;
	float m_smoothed[kFeatures] = {};
	int64_t m_lastValid = 0;
	int64_t m_lastT = 0;
	bool m_fistNeeded = false, m_fullNow = false;
	bool m_pinchKeeps = false; //!< a loose grip doesn't end a pinch that's on (setPinchKeeps)
	bool m_wasFull = false; //!< the active grip has been a full fist
	bool m_touchAllowed = false;
	bool m_touch = false;  //!< the active pinch was begun by the 3D hand and hasn't reached its own "on"
	bool m_opened = true;  //!< the fingers were apart since the last pinch began
	float m_fitNow = kNoFit, m_fit = kNoFit, m_fitHist[kFitFrames] = {};
	int m_fitCount = 0, m_fitNext = 0;
};

//! The formula pinch's thumb-to-index thresholds (nullptr: none).
inline Term *
pinchTerm(Config *c, int hand)
{
	for (Gesture &g : c->hands[hand].gestures) {
		for (Term &t : g.terms) {
			if (g.enabled && g.output == Output::Pinch && t.below &&
			    t.feature == xrt::tracking::hand::mercury::gesture::F_THUMB_INDEX) {
				return &t;
			}
		}
	}
	return nullptr;
}

inline float
pinchOn(const Config &c, int hand)
{
	Config copy = c;
	const Term *t = pinchTerm(&copy, hand);
	return t != nullptr ? t->on : 0.5f;
}

/*!
 * A pinch ends later: in the sessions of 2026-11-25 to 29 the right hand pinched again within 0.35 s of 209 of 701
 * releases, 78% of them never having opened past 0.60 (38% of the other releases); the left 64 of 257, 72% within 0.64.
 */
inline void
widenPinch(Config *c)
{
	static constexpr float kOff[2] = {0.64f, 0.60f};
	for (int h = 0; h < 2; h++) {
		if (Term *t = pinchTerm(c, h); t != nullptr && t->off < kOff[h] && t->on < kOff[h]) {
			t->off = kOff[h];
		}
	}
}

//! The config file's path ($XDG_CONFIG_HOME or ~/.config, then monado/psvr2-gestures.json); empty without a home.
inline std::string
configPath()
{
#ifdef _WIN32
	const char *xdg = getenv("LOCALAPPDATA"); // its counterpart there
#else
	const char *xdg = getenv("XDG_CONFIG_HOME");
#endif
	const char *home = getenv("HOME");
	if (xdg != nullptr && xdg[0] != '\0') {
		return std::string(xdg) + "/monado/psvr2-gestures.json";
	}
	return home != nullptr ? std::string(home) + "/.config/monado/psvr2-gestures.json" : std::string();
}

/*!
 * The gesture config: the file at configPath() if it exists and parses, else the built-in one (@p note says which and
 * why).
 */
inline Config
loadConfig(const char *builtin, std::string *note)
{
	// OVRN_GESTURE_RULES=<file>: another config for a test (e.g. psvr2-test hands/configs/pinch-formula.json).
	const char *over = getenv("OVRN_GESTURE_RULES");
	const std::string path = over != nullptr && over[0] != '\0' ? std::string(over) : configPath();
	FILE *f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
	if (f != nullptr) {
		std::string text;
		char buf[4096];
		size_t r;
		while ((r = fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (1u << 20)) {
			text.append(buf, r);
		}
		fclose(f);
		std::string err;
		Config c = parse(text.c_str(), &err);
		if (c.valid) {
			c.source = path;
			*note = "from " + path;
			return c;
		}
		*note = path + " not used (" + err + "); built-in config";
	} else {
		*note = "built-in config (no " + (path.empty() ? std::string("config file") : path) + ")";
	}
	std::string err;
	Config c = parse(builtin, &err);
	c.source = "built in";
	return c;
}

} // namespace ovrn::gest::rules
