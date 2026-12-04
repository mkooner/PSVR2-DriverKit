// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// Replays a direct mode frame log (OVRN_FRAME_LOG) through the driver's own learners (ovrn_direct_mode.hpp:
// OvrnDelayLearner, OvrnLeadLearner), in recorded order and with only what the driver knew at each moment:
//   dm_replay <frames.csv> [lead_ms=12]
// Per first image of a pose: shown display time - (vsync its pose was handed out at + lead). The learned pose delay is
// then checked against every image: shown - (its vsync + the delay the driver would have used then).
#include "ovrn_direct_mode.hpp"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <array>

struct F { int64_t woke, disp, vsync, present; int flags; };
struct L { int64_t t, label; int game; };

static std::vector<int64_t> split_ints(const std::string &line, int n)
{
	std::vector<int64_t> v;
	std::stringstream ss(line);
	std::string x;
	std::getline(ss, x, ',');
	while ((int)v.size() < n && std::getline(ss, x, ',')) v.push_back(std::stoll(x));
	return v;
}

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: dm_replay frames.csv [lead_ms]\n"); return 2; }
	const int64_t lead = (int64_t)((argc > 2 ? atof(argv[2]) : 12.0) * 1e6);
	std::ifstream in(argv[1]);
	std::string line;
	std::vector<F> fs; std::vector<int64_t> pt; std::vector<std::pair<int64_t, int64_t>> us; std::vector<L> ls;
	while (std::getline(in, line)) {
		if (line.empty() || line[0] == '#') continue;
		const char k = line[0];
		if (k == 'F') { auto v = split_ints(line, 8); fs.push_back({v[0], v[2], v[3], v[4], (int)v[7]}); }
		else if (k == 'P') { pt.push_back(split_ints(line, 1)[0]); }
		else if (k == 'U') { auto v = split_ints(line, 2); us.push_back({v[0], v[1]}); }
		else if (k == 'L') { auto v = split_ints(line, 5); if (v[1] == 0 && v[2] != 0) ls.push_back({v[0], v[2], (int)v[4]}); }
	}
	if (fs.size() < 100) { fprintf(stderr, "too few frames\n"); return 1; }
	std::vector<int64_t> d; for (size_t i = 1; i < fs.size(); i++) d.push_back(fs[i].disp - fs[i - 1].disp);
	std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
	const int64_t period = d[d.size() / 2];
	std::vector<int64_t> vs; for (auto &f : fs) if (f.vsync) vs.push_back(f.vsync);
	std::sort(vs.begin(), vs.end()); vs.erase(std::unique(vs.begin(), vs.end()), vs.end());
	auto vsync_before = [&](int64_t t) -> int64_t { auto it = std::upper_bound(vs.begin(), vs.end(), t); return it == vs.begin() ? 0 : *(it - 1); };
	std::map<int64_t, int64_t> anchor; // pose target -> display time its vsync stands for
	for (auto &u : us) { int64_t v = vsync_before(u.first + 3000000); if (v) anchor[u.second] = v + lead; }
	std::map<int64_t, int64_t> shown; for (auto &f : fs) if (f.present && (f.flags & 1)) shown[f.present] = f.disp;
	// the lead learner over the Presents, once a second
	OvrnLeadLearner ll; int64_t cur_lead = lead, next_upd = 0, lead_min = lead, lead_max = lead;
	for (auto &f : fs) ll.addWake(f.disp - f.woke);
	for (int64_t t : pt) {
		int64_t v = vsync_before(t); if (!v) continue;
		ll.addCompose(t - v, period);
		if (t >= next_upd) { next_upd = t + 1000000000LL; cur_lead = ll.update(cur_lead, period); lead_min = std::min(lead_min, cur_lead); lead_max = std::max(lead_max, cur_lead); }
	}
	// the delay learner, then every image checked against the delay in use when its pose was handed out
	OvrnDelayLearner dl; int64_t delay = lead; std::vector<std::pair<int64_t, int64_t>> delay_at; // (time, delay from then)
	delay_at.push_back({0, delay});
	int64_t lastg[2] = {0, 0}; int first = 0;
	for (auto &l : ls) {
		auto a = anchor.find(l.label); if (a == anchor.end()) continue;
		auto pit = std::lower_bound(pt.begin(), pt.end(), l.t); if (pit == pt.end()) continue;
		auto s = shown.find(*pit); if (s == shown.end()) continue;
		if (l.label != lastg[l.game]) {
			lastg[l.game] = l.label; first++;
			if (dl.add(s->second - a->second, period, l.game != 0, s->second)) {
				int64_t nd = std::max<int64_t>(0, std::min<int64_t>(lead + 6 * period, lead + dl.pipelineNs()));
				if (nd != delay) { delay = nd; delay_at.push_back({s->second, delay}); }
			}
		}
	}
	auto delay_used = [&](int64_t t) { int64_t r = delay_at[0].second; for (auto &p : delay_at) if (p.first <= t) r = p.second; return r; };
	int on[2][2] = {}, n[2][2] = {}; int64_t last2[2] = {0, 0}; // [game][first]
	std::map<int, std::array<int, 4>> win; // 10 s window: game first images on time (replay), recorded on time, count, delay
	for (auto &l : ls) {
		auto a = anchor.find(l.label); if (a == anchor.end()) continue;
		auto pit = std::lower_bound(pt.begin(), pt.end(), l.t); if (pit == pt.end()) continue;
		auto s = shown.find(*pit); if (s == shown.end()) continue;
		const bool f1 = l.label != last2[l.game]; last2[l.game] = l.label;
		const int64_t err = s->second - (a->second - lead + delay_used(a->second - lead));
		n[l.game][f1]++; on[l.game][f1] += std::llabs(err) < 1000000;
		if (l.game && f1) {
			auto &w = win[(int)((l.t - fs[0].woke) / 10000000000LL)];
			w[0] += std::llabs(err) < 1000000; w[1] += std::llabs(s->second - l.label) < 1000000; w[2]++;
		}
	}
	printf("%s: period %.2f ms; %d first images; delay steps %zu, final %.2f ms (lead %.2f + pipeline %+.2f, largest group %.0f%%)\n",
	       argv[1], period / 1e6, first, delay_at.size() - 1, delay / 1e6, lead / 1e6, dl.pipelineNs() / 1e6, dl.share() * 100);
	{
		int jumps = 0; int64_t prev = delay_at[0].second;
		for (size_t i = 1; i < delay_at.size(); i++) {
			if (std::llabs(delay_at[i].second - prev) > period / 2) {
				if (jumps < 12) printf("  jump at %6.1f s: %.2f -> %.2f ms\n", (delay_at[i].first - fs[0].woke) / 1e9, prev / 1e6, delay_at[i].second / 1e6);
				jumps++;
			}
			prev = delay_at[i].second;
		}
		printf("  whole-refresh jumps: %d\n", jumps);
	}
	printf("  delay path (ms):"); for (size_t i = 0; i < delay_at.size() && i < 14; i++) printf(" %.2f", delay_at[i].second / 1e6); printf("%s\n", delay_at.size() > 14 ? " ..." : "");
	const char *names[2] = {"SteamVR's own", "game"};
	for (int g = 0; g < 2; g++) for (int f = 1; f >= 0; f--) if (n[g][f])
		printf("  %s %s: %d images, shown at their pose time (within 1 ms) %.0f%%\n", names[g], f ? "first images" : "repeats", n[g][f], 100.0 * on[g][f] / n[g][f]);
	for (auto &w : win) if (w.second[2] > 30) printf("  %3d-%3d s: game first images on time: recorded %3.0f%%, with the fix %3.0f%% (%d)\n", w.first * 10, w.first * 10 + 10, 100.0 * w.second[1] / w.second[2], 100.0 * w.second[0] / w.second[2], w.second[2]);
	printf("  vsync lead learned: %.2f..%.2f ms, last wanted %.2f ms\n", lead_min / 1e6, lead_max / 1e6, ll.wantNs() / 1e6);
	return 0;
}
