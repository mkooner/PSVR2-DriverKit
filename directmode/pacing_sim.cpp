// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// Runs Monado's own client pacing (u_pacing_app) with the direct mode hand-over thread's timing:
//   pacing_sim <frames.csv> <t0_s> <t1_s> <wait|nowait> <lead_ms>
// SteamVR's Presents: each display's declared vsync (display - lead) + the compose times measured in the recording
// (Present - declared vsync, in recorded order). SteamVR's GPU writes finish (recorded take + GPU wait - Present) after each Present.
// Copy: lognormal, median 0.7 ms, p99 3.4 ms (the 10 s summaries). Monado's compositor wakes 7 ms before display
// (present 4 ms before display + 3 ms compositing) and tells the client pacing so (u_pa_info).
#include "ovrn_direct_mode.hpp"
#include "util/u_pacing.h"
#include "util/u_time.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

int main(int argc, char **argv)
{
	if (argc < 6) { fprintf(stderr, "usage\n"); return 2; }
	const double a = atof(argv[2]), b = atof(argv[3]);
	const bool wait = std::string(argv[4]) == "wait";
	const bool learn = std::string(argv[5]) == "learn";
	int64_t lead = learn ? 12000000 : (int64_t)(atof(argv[5]) * 1e6);
	const int64_t margin = 8000000;
	OvrnLeadLearner ll; int64_t next_upd = 0; double lead_sum = 0; int lead_n = 0;
	const int64_t comp_ahead = (int64_t)((getenv("COMP_AHEAD") ? atof(getenv("COMP_AHEAD")) : 7.0) * 1e6);
	const double copy_med = getenv("COPY_MED") ? atof(getenv("COPY_MED")) : 0.7, copy_p99 = getenv("COPY_P99") ? atof(getenv("COPY_P99")) : 3.4;
	std::ifstream in(argv[1]);
	std::string line;
	std::vector<int64_t> P, vs, gw, disp;
	int64_t t0 = 0;
	while (std::getline(in, line)) {
		if (line.size() < 2 || line[1] != ',') continue;
		std::stringstream ss(line.substr(2));
		std::vector<int64_t> v; std::string x;
		while (std::getline(ss, x, ',')) { try { v.push_back(std::stoll(x)); } catch (...) { v.push_back(0); } }
		if (line[0] == 'F') { if (!t0) t0 = v[0]; disp.push_back(v[2]); if (v[3]) vs.push_back(v[3]); if (v[0] >= t0 + a * 1e9 && v[0] <= t0 + b * 1e9 && (v[7] & 1) && v[4]) gw.push_back(v[5] > 0 ? std::max(v[0], v[4]) + v[5] * 1000 - v[4] : 0); }
		else if (line[0] == 'P') P.push_back(v[0]);
	}
	std::vector<int64_t> d; for (size_t i = 1; i < disp.size(); i++) d.push_back(disp[i] - disp[i - 1]);
	std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
	const int64_t T = d[d.size() / 2];
	std::sort(vs.begin(), vs.end()); vs.erase(std::unique(vs.begin(), vs.end()), vs.end());
	std::vector<int64_t> compose;               // per Present: compose time
	std::vector<int64_t> pidx;                  // per Present: its vsync's index from the first one in the window
	int64_t v0 = 0;
	for (int64_t t : P) {
		if (t < t0 + a * 1e9 || t > t0 + b * 1e9) continue;
		auto it = std::upper_bound(vs.begin(), vs.end(), t); if (it == vs.begin()) continue;
		const int64_t c = (t - *(it - 1)) % T, v = t - c;
		if (!v0) v0 = v;
		compose.push_back(c); pidx.push_back((v - v0 + T / 2) / T);
	}
	if (compose.empty() || gw.empty()) { fprintf(stderr, "no data\n"); return 1; }
	std::mt19937 rng(7);
	std::lognormal_distribution<double> copy(std::log(copy_med * 1e6), std::log(copy_p99 / copy_med) / 2.326);

	struct u_pacing_app_factory *paf = nullptr; u_pa_factory_create(&paf);
	struct u_pacing_app *pa = nullptr; u_paf_create(paf, &pa);
	const int64_t base = 1000000000000LL;   // display grid: base + n*T
	const int64_t count_from = base + (int64_t)((getenv("WARM_S") ? atof(getenv("WARM_S")) : 0.0) * 1e9);
	const int64_t secs = (int64_t)(b - a);
	const int64_t end = base + secs * 1000000000LL;
	int64_t now = base - 50000000, next_info = base - comp_ahead; int ci = 0, gi = 0;
	int64_t last_disp = 0; size_t next_fr = 0; int replaced = 0;
	int frames = 0, skips = 0, repeats = 0, late = 0, waited = 0;
	std::vector<double> wake_ahead;
	// SteamVR's frames: (grid index, arrival) in order, from the recorded Presents
	std::vector<std::pair<int64_t, int64_t>> fr; // (grid index, compose)
	for (size_t i = 0; i < compose.size(); i++) fr.push_back({pidx[i], compose[i]});
	std::sort(fr.begin(), fr.end(), [](auto &x, auto &y) { return x.first * 100000000LL + x.second < y.first * 100000000LL + y.second; });
	std::vector<int64_t> arr(fr.size(), 0), vsy(fr.size(), 0); size_t fixed_upto = 0;
	// a frame's arrival uses the lead in use when its vsync was declared (fixed once that time has passed)
	auto fix_until = [&](int64_t tnow) {
		while (fixed_upto < fr.size()) {
			const int64_t v = base + fr[fixed_upto].first * T - lead;
			if (v - 2000000 > tnow) break;
			vsy[fixed_upto] = v; arr[fixed_upto] = v + fr[fixed_upto].second;
			ll.addCompose(fr[fixed_upto].second, T);
			fixed_upto++;
		}
	};
	while (now < end) {
		while (next_info <= now) { const int64_t dn = next_info + comp_ahead; u_pa_info(pa, dn, T, comp_ahead); next_info += T; }
		int64_t id, wake, dp, per;
		u_pa_predict(pa, now, &id, &wake, &dp, &per);
		int64_t t = std::max(now, wake);
		while (next_info <= t) { const int64_t dn = next_info + comp_ahead; u_pa_info(pa, dn, T, comp_ahead); next_info += T; }
		u_pa_mark_point(pa, id, U_TIMING_POINT_WAKE_UP, t);
		ll.addWake(dp - t);
		if (learn && t >= next_upd) { next_upd = t + 1000000000LL; lead = ll.update(lead, T); }
		if (dp > count_from && dp < end) { lead_sum += lead / 1e6; lead_n++; }
		fix_until(t + 20000000);
		if (dp > count_from && dp < end) { frames++; wake_ahead.push_back((dp - t) / 1e6); if (last_disp && dp - last_disp > T * 3 / 2) skips += (int)((dp - last_disp + T / 2) / T) - 1; }
		last_disp = dp;
		// the newest SteamVR frame that has arrived and wasn't used yet (older waiting ones are replaced)
		int64_t newest = -1;
		while (next_fr < fixed_upto && arr[next_fr] <= t) { if (newest >= 0) replaced += dp > count_from && dp < end; newest = (int64_t)next_fr++; }
		if (newest < 0 && wait && next_fr < fixed_upto && arr[next_fr] <= dp - margin) {
			t = std::max(t, arr[next_fr]); waited++; newest = (int64_t)next_fr++;
		}
		int64_t took = t;
		if (newest >= 0) {
			static const double rs = getenv("READY_SCALE") ? atof(getenv("READY_SCALE")) : 1.0;
			const int64_t gpu_done = arr[(size_t)newest] + (int64_t)(rs * (double)gw[(size_t)gi++ % gw.size()]);
			const int64_t cp = (int64_t)copy(rng);
			ll.addReady(gpu_done - vsy[(size_t)newest], T);
			ll.addCopy(cp);
			took = std::max(took, gpu_done) + cp;
		} else if (dp > count_from && dp < end) {
			repeats++;
		}
		u_pa_mark_point(pa, id, U_TIMING_POINT_BEGIN, took);
		const int64_t delivered = took + 200000;
		u_pa_mark_delivered(pa, id, delivered, dp);
		u_pa_mark_gpu_done(pa, id, delivered + 300000);
		if (dp > count_from && dp < end && delivered > dp - comp_ahead) late++;
		now = delivered;
	}
	std::sort(wake_ahead.begin(), wake_ahead.end());
	const double s = (double)secs - (count_from - base) / 1e9;
	if (learn) printf("learned lead: mean %.2f ms, last %.2f, wanted %.2f (wake %.2f, compose p99 %.2f, ready p99 %.2f, copy p99 %.2f)\n", lead_sum / lead_n, lead / 1e6, ll.wantNs() / 1e6, ll.wakeNs() / 1e6, ll.composeNs() / 1e6, ll.readyNs() / 1e6, ll.copyNs() / 1e6);
	printf("%-5s lead %5.2f: skipped by Monado %4.1f/s, shown again %4.1f/s, replaced %4.1f/s, too late for Monado's compositor %4.1f/s, total %4.1f/s; wake-up %.1f ms before display (p90 %.1f)\n",
	       wait ? "wait" : "take", lead / 1e6, skips / s, repeats / s, replaced / s, late / s, (skips + repeats + replaced + late) / s,
	       wake_ahead[wake_ahead.size() / 2], wake_ahead[wake_ahead.size() * 9 / 10]);
	return 0;
}
