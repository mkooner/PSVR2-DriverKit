// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  hand-view.conf: KEY=value lines, read again whenever the file changes.
 *
 * PROFILE=veil|shadow|glass|skin|natural|clay|shell|ink picks the look. Lines before any section are for every profile;
 * those after a profile's [name] only for that one. COLOR is for glass, shadow, skin and natural:
 *   PROFILE=shadow
 *   SCALE=1.05
 *   [shadow]
 *   OPACITY=0.6
 *   [glass]
 *   COLOR=green
 */
#pragma once

#include "hv_track.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace hv {

//! The looks, in the order hand.frag knows them.
struct Profile
{
	const char *name;
	float opacity;
	const char *color;
};
constexpr Profile kProfiles[] = {{"skin", 0.85f, "natural"}, {"glass", 0.22f, "blue"},   {"shadow", 0.78f, "charcoal"},
                                 {"veil", 0.62f, "charcoal"}, {"natural", 1, "natural"}, {"clay", 1, "natural"},
                                 {"shell", 1, "natural"},     {"ink", 1, "natural"}};

struct Config
{
	std::string profile = "veil";
	int style = 3; //!< the profile's: its place in @ref kProfiles
	bool show[2] = {true, true};
	bool games = false; //!< with the dashboard closed too: in games (which may draw hands of their own) and Home
	std::string color = "charcoal";
	float rgb[3] = {0.20f, 0.185f, 0.175f};
	float opacity = 0.62f; //!< of the body
	bool tips = false, wrist = true;
	bool feedback = true; //!< the fingertips say: pinch registered, the side menu not open yet, open
	int px = 512, samples = 4;
	TrackConfig track;
	std::string bad; //!< lines not understood

	//! Whether the hands are shown, with the dashboard open or closed.
	bool
	shownWith(bool dashboard_open) const
	{
		return dashboard_open || games;
	}

	static bool
	isProfile(const std::string &v)
	{
		for (const Profile &p : kProfiles) {
			if (v == p.name) {
				return true;
			}
		}
		return false;
	}

	//! @p profile: the one when the file doesn't pick one.
	static Config
	parse(const std::string &text, const std::string &profile = "veil")
	{
		Config c;
		c.profile = profile;
		c.read(text, true); // which one
		c.bad.clear();
		c.start();
		c.read(text, false);
		return c;
	}

private:
	//! The profile as it comes.
	void
	start()
	{
		style = 0;
		while (profile != kProfiles[style].name) {
			style++;
		}
		opacity = kProfiles[style].opacity;
		tips = profile == "glass";
		set("COLOR", kProfiles[style].color);
	}

	void
	note(const std::string &line)
	{
		bad += (bad.empty() ? "" : "; ") + line;
	}

	void
	read(const std::string &text, bool only_profile)
	{
		std::string section;
		size_t at = 0;
		while (at < text.size()) {
			size_t end = text.find('\n', at);
			end = end == std::string::npos ? text.size() : end;
			std::string line = text.substr(at, end - at);
			at = end + 1;
			line = trim(line.substr(0, line.find('#')));
			if (line.empty()) {
				continue;
			}
			if (line.front() == '[' && line.back() == ']') {
				section = trim(line.substr(1, line.size() - 2));
				if (!isProfile(section)) {
					note(line);
				}
				continue;
			}
			const size_t eq = line.find('=');
			const std::string k = eq == std::string::npos ? "" : trim(line.substr(0, eq));
			const std::string v = eq == std::string::npos ? "" : trim(line.substr(eq + 1));
			if (k == "PROFILE") {
				// Which profile isn't a profile's own matter.
				if (!section.empty() || !isProfile(v)) {
					note(line);
				} else if (only_profile) {
					profile = v;
				}
				continue;
			}
			if (only_profile) {
				continue;
			}
			// Another profile's lines are checked too, so a mistake there shows now and not when it's picked.
			Config other;
			Config &to = section.empty() || section == profile ? *this : other;
			if (!to.set(k, v)) {
				note(line);
			}
		}
	}

	static std::string
	trim(const std::string &s)
	{
		const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
		return a == std::string::npos ? "" : s.substr(a, b - a + 1);
	}

	bool
	set(const std::string &k, const std::string &v)
	{
		char *end = nullptr;
		const float f = std::strtof(v.c_str(), &end);
		const bool number = !v.empty() && *end == 0 && std::isfinite(f);
		auto flag = [&](bool &out) { return number && (f == 0 || f == 1) ? (out = f == 1, true) : false; };
		auto range = [&](float &out, float lo, float hi) {
			return number && f >= lo && f <= hi ? (out = f, true) : false;
		};
		if (k == "LEFT") return flag(show[0]);
		if (k == "RIGHT") return flag(show[1]);
		if (k == "GAMES") return flag(games);
		if (k == "TIPS") return flag(tips);
		if (k == "WRIST") return flag(wrist);
		if (k == "FEEDBACK") return flag(feedback);
		if (k == "OPACITY") return range(opacity, 0.05f, 1);
		if (k == "SCALE") return range(track.scale, 0.5f, 2);
		if (k == "SMOOTH_MS") return range(track.smooth_ms, 0, 200);
		if (k == "HOLD_MS") return range(track.hold_ms, 0, 3000);
		if (k == "QUALITY") {
			if (v == "low") return px = 320, samples = 1, true;
			if (v == "medium") return px = 512, samples = 4, true;
			if (v == "high") return px = 768, samples = 4, true;
			return false;
		}
		if (k == "COLOR") {
			static const struct
			{
				const char *name;
				float rgb[3];
			} presets[] = {{"natural", {0.80f, 0.60f, 0.49f}}, {"light", {0.93f, 0.77f, 0.67f}},
			               {"brown", {0.55f, 0.37f, 0.27f}},   {"dark", {0.33f, 0.21f, 0.15f}},
			               {"white", {0.92f, 0.94f, 0.96f}},   {"blue", {0.18f, 0.55f, 1.0f}},
			               {"green", {0.40f, 0.80f, 0.52f}},   {"grey", {0.50f, 0.52f, 0.55f}},
			               {"charcoal", {0.20f, 0.185f, 0.175f}}};
			for (const auto &p : presets) {
				if (v == p.name) {
					color = v;
					std::copy(p.rgb, p.rgb + 3, rgb);
					return true;
				}
			}
		}
		return false;
	}
};

} // namespace hv
