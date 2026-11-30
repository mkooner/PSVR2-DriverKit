// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*
 * The plugin's own middle / ring / little pinch detector (ovrn_finger_pinch.hpp) on a recording of the plugin
 * (OVRN_PINCH_RECORD=<name>, files <name>-left.csv / -right.csv), and the recorded index pinch; with the labels of
 * tools/gesture_prompts.py (GESTURE_PROMPTS_SET=fingers) a table per finger.
 * usage: finger_score recording-left.csv left [labels.csv] [name=value ...]   (the detector's params: finger_on_ring=0.6)
 * Build: see build_finger_score.sh. Labels: check them against pictures first (they follow the prompts, not the hand).
 */
#include "ovrn_finger_pinch.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

using namespace ovrn::gest::fingers;

static std::vector<std::string>
split(const std::string &l)
{
	std::vector<std::string> o;
	std::stringstream s(l);
	std::string c;
	while (std::getline(s, c, ',')) {
		o.push_back(c);
	}
	return o;
}

struct Press
{
	int f; // 0 index .. 3 little
	int64_t on, off;
};
struct Label
{
	int64_t a, b;
	std::string g;
};

int
main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: %s recording.csv left|right [labels.csv] [param=value ...]\n", argv[0]);
		return 1;
	}
	std::map<std::string, float> over;
	std::string labels;
	for (int i = 3; i < argc; i++) {
		const char *e = strchr(argv[i], '=');
		if (e != nullptr) {
			over[std::string(argv[i], e - argv[i])] = (float)atof(e + 1);
		} else {
			labels = argv[i];
		}
	}
	Detector det(Params::fromMap(over));
	std::ifstream in(argv[1]);
	std::string line;
	if (!std::getline(in, line)) {
		fprintf(stderr, "can't read %s\n", argv[1]);
		return 1;
	}
	std::map<std::string, int> col;
	{
		const std::vector<std::string> h = split(line);
		for (size_t i = 0; i < h.size(); i++) {
			col[h[i]] = (int)i;
		}
	}
	static const char *const tips[4] = {"index", "middle", "ring", "little"};
	std::vector<Press> presses;
	int64_t since[4] = {0, 0, 0, 0}, t = 0, first = 0, last = 0, lost_ns = 0;
	int frames = 0, gaps = 0;
	double conf = 0;
	const auto mark = [&](int f, bool on) {
		if (on && since[f] == 0) {
			since[f] = t;
		} else if (!on && since[f] != 0) {
			presses.push_back({f, since[f], t});
			since[f] = 0;
		}
	};
	while (std::getline(in, line)) {
		const std::vector<std::string> v = split(line);
		const auto at = [&](const std::string &k) { return v[(size_t)col.at(k)]; };
		if (v.size() < col.size()) {
			continue;
		}
		Input i;
		i.timestamp_ns = t = atoll(at("t_ns").c_str());
		i.valid = true;
		i.confidence = (float)atof(at("confidence").c_str());
		i.fit_valid = at("fit_valid") == "1";
		i.fist = at("fist") == "1";
		i.cameras = col.count("cameras") != 0 ? atoi(at("cameras").c_str()) : 1;
		i.index_pinch = at("index_on") == "1";
		for (int k = 0; k < 4; k++) {
			i.distance[k] = (float)atof(at(std::string("d_") + tips[k]).c_str());
			i.spread[k] = (float)atof(at(std::string("spread_") + tips[k]).c_str());
			i.fit[k] = (float)atof(at(std::string("fit_") + tips[k]).c_str());
		}
		if (last != 0 && t - last > 100'000'000) {
			gaps++;
			lost_ns += t - last;
		}
		det.update(i, t);
		mark(0, i.index_pinch);
		for (int f = 0; f < kFingers; f++) {
			mark(1 + f, det.state(f).on);
		}
		first = first != 0 ? first : t;
		last = t;
		conf += i.confidence;
		frames++;
	}
	for (int f = 0; f < 4; f++) {
		mark(f, false);
	}
	if (frames == 0) {
		fprintf(stderr, "no frames\n");
		return 1;
	}
	printf("%s: %d frames over %.1f s, confidence %.2f, lost %d times (%.1f s)\n", argv[2], frames, (last - first) / 1e9,
	       conf / frames, gaps, lost_ns / 1e9);
	for (int f = 0; f < kFingers; f++) {
		const State &s = det.state(f);
		printf("  %-6s %u presses; close but not a pinch (frames):", fingerName(f), s.presses);
		for (int w = TooFar + 1; w < kWhyCount; w++) {
			if (s.near_whys[w] > 0) {
				printf(" %s %u;", whyName(w), s.near_whys[w]);
			}
		}
		printf("\n");
	}
	if (labels.empty()) {
		for (const Press &p : presses) {
			if (p.f > 0) {
				printf("  %s %.2f s for %.2f s\n", tips[p.f], (p.on - first) / 1e9, (p.off - p.on) / 1e9);
			}
		}
		return 0;
	}
	std::vector<Label> L;
	std::ifstream lf(labels);
	std::getline(lf, line);
	while (std::getline(lf, line)) {
		const std::vector<std::string> v = split(line);
		if (v.size() >= 4 && (v[2] == argv[2] || v[2] == "both")) {
			L.push_back({atoll(v[0].c_str()), atoll(v[1].c_str()), v[3]});
		}
	}
	printf("| Hand | Pinch | Asked for | Precision | Recall | F1 | Missed | False | Press after the prompt | Release after |\n");
	printf("|---|---|---|---|---|---|---|---|---|---|\n");
	for (int f = 0; f < 4; f++) {
		const std::string want = f == 0 ? "pinch" : std::string(tips[f]) + "_pinch";
		int asked = 0, hit = 0, wrong = 0;
		double press_ms = 0, rel_ms = 0;
		int rel = 0;
		for (const Label &l : L) {
			if (l.g == "transition" || l.g == "burst" || l.g == "position") {
				continue;
			}
			bool in_hit = false;
			const bool mine = l.g == want || (f == 0 && l.g == "index_pinch");
			for (const Press &p : presses) {
				if (p.f != f || p.on < l.a || p.on >= l.b) {
					continue;
				}
				if (!mine) {
					wrong++;
				} else if (!in_hit) {
					in_hit = true;
					press_ms += (p.on - l.a) / 1e6;
					if (p.off >= l.b) {
						rel_ms += (p.off - l.b) / 1e6;
						rel++;
					}
				}
			}
			asked += mine ? 1 : 0;
			hit += in_hit ? 1 : 0;
		}
		const double P = hit + wrong > 0 ? (double)hit / (hit + wrong) : 0, R = asked > 0 ? (double)hit / asked : 0;
		printf("| %s | %s | %d | %.2f | %.2f | %.2f | %d | %d | %.0f ms | %.0f ms |\n", argv[2], tips[f], asked, P, R,
		       P + R > 0 ? 2 * P * R / (P + R) : 0, asked - hit, wrong, hit ? press_ms / hit : 0, rel ? rel_ms / rel : 0);
	}
	printf("(times include the person's own reaction to the prompt)\n");
	return 0;
}
