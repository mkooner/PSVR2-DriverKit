// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  UmeTrack's picture network as the driver calculates it: against the same graph done the plain way, in double precision.
 */

#include "catch_amalgamated.hpp"

#include "psvr2_ht_ut_net.cpp" // not only its interface: Winograd's change is tested by itself too

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>
#ifdef _WIN32
#include <windows.h>

#include <BaseTsd.h>
typedef SSIZE_T ssize_t;
#endif

using psvr2_ut::PictureNet;

namespace {

void
number(std::string &to, uint64_t v)
{
	for (; v > 127; v >>= 7) {
		to += (char)(v | 128);
	}
	to += (char)v;
}

void
bytes(std::string &to, int field, const std::string &s)
{
	number(to, (uint64_t)field << 3 | 2);
	number(to, s.size());
	to += s;
}

void
value(std::string &to, int field, uint64_t v)
{
	number(to, (uint64_t)field << 3);
	number(to, v);
}

struct Picture
{
	int n, c;
	std::vector<double> v; //!< channel by channel
};

//! A graph written as an ONNX file, and done the plain way next to it.
struct Net
{
	std::string graph;
	std::map<std::string, std::function<Picture()>> plain;
	std::mt19937 rng{7};
	int names = 0;

	void
	node(const char *kind, const std::vector<std::string> &in, const std::string &out, int size = 0, int step = 0, int edge = 0)
	{
		std::string s;
		for (const std::string &i : in) {
			bytes(s, 1, i);
		}
		bytes(s, 2, out);
		bytes(s, 4, kind);
		const auto ints = [&](const char *name, int count, int v) {
			std::string a;
			bytes(a, 1, name);
			for (int i = 0; i < count; i++) {
				value(a, 8, (uint64_t)v);
			}
			bytes(s, 5, a);
		};
		if (size > 0) {
			ints("kernel_shape", 2, size);
			ints("strides", 2, step);
			ints("pads", 4, edge);
		}
		bytes(graph, 1, s);
	}

	std::string
	weights(const std::vector<int> &dims, const std::vector<float> &v)
	{
		std::string s;
		const std::string name = "w" + std::to_string(names++);
		for (int d : dims) {
			value(s, 1, (uint64_t)d);
		}
		value(s, 2, 1);
		bytes(s, 8, name);
		bytes(s, 9, std::string((const char *)v.data(), v.size() * sizeof(float)));
		bytes(graph, 5, s);
		return name;
	}

	//! Results from @p dead on get no weights and a bias below zero.
	std::string
	filter(const std::string &in, int from, int to, int size, int step, int dead = 1000)
	{
		std::normal_distribution<float> d(0.0f, 1.0f / sqrtf((float)from * size * size));
		std::vector<float> w((size_t)from * to * size * size), b((size_t)to);
		for (size_t i = 0; i < w.size(); i++) {
			w[i] = (int)(i / ((size_t)from * size * size)) < dead ? d(rng) : 1e-39f;
		}
		for (int i = 0; i < to; i++) {
			b[i] = i < dead ? 0.1f * d(rng) : -0.01f;
		}
		const std::string out = "p" + std::to_string(names++);
		const int edge = size / 2;
		node("Conv", {in, weights({to, from, size, size}, w), weights({to}, b)}, out, size, step, edge);
		const auto before = plain[in];
		plain[out] = [=] {
			const Picture p = before();
			Picture r = {(p.n + 2 * edge - size) / step + 1, to, {}};
			for (int c = 0; c < to; c++) {
				for (int i = 0; i < r.n * r.n; i++) {
					double s = b[c];
					for (int k = 0; k < from; k++) {
						for (int q = 0; q < size * size; q++) {
							const int y = i / r.n * step - edge + q / size, x = i % r.n * step - edge + q % size;
							if (y >= 0 && x >= 0 && y < p.n && x < p.n) {
								s += (double)w[((size_t)c * from + k) * size * size + q] * p.v[((size_t)k * p.n + y) * p.n + x];
							}
						}
					}
					r.v.push_back(s);
				}
			}
			return r;
		};
		return out;
	}

	std::string
	relu(const std::string &in)
	{
		const std::string out = "p" + std::to_string(names++);
		node("Relu", {in}, out);
		const auto before = plain[in];
		plain[out] = [=] {
			Picture p = before();
			for (double &v : p.v) {
				v = v > 0 ? v : 0;
			}
			return p;
		};
		return out;
	}

	std::string
	add(const std::string &a, const std::string &b)
	{
		const std::string out = "p" + std::to_string(names++);
		node("Add", {a, b}, out);
		const auto one = plain[a], two = plain[b];
		plain[out] = [=] {
			Picture p = one();
			const Picture q = two();
			for (size_t i = 0; i < p.v.size(); i++) {
				p.v[i] += q.v[i];
			}
			return p;
		};
		return out;
	}

	std::string
	most(const std::string &in)
	{
		const std::string out = "p" + std::to_string(names++);
		node("MaxPool", {in}, out, 2, 2, 0);
		const auto before = plain[in];
		plain[out] = [=] {
			const Picture p = before();
			Picture r = {p.n / 2, p.c, {}};
			for (int c = 0; c < p.c; c++) {
				for (int i = 0; i < r.n * r.n; i++) {
					double m = -1e9;
					for (int q = 0; q < 4; q++) {
						m = std::max(m, p.v[((size_t)c * p.n + i / r.n * 2 + q / 2) * p.n + i % r.n * 2 + q % 2]);
					}
					r.v.push_back(m);
				}
			}
			return r;
		};
		return out;
	}

	std::string
	file(const std::string &out) const
	{
		std::string g = graph, m, o;
		bytes(o, 1, out);
		bytes(g, 12, o);
		value(m, 1, 10); // the format's version
		bytes(m, 7, g);
		return m;
	}
};

struct File
{
	char path[64] = "/tmp/psvr2_ut_net_XXXXXX";
	explicit File(const std::string &what)
	{
		const int fd = mkstemp(path);
		REQUIRE(fd >= 0);
		REQUIRE(write(fd, what.data(), what.size()) == (ssize_t)what.size());
		close(fd);
	}
	~File()
	{
		unlink(path);
	}
};

//! The largest difference from the plain way; the channels left out in @p left.
double
off(Net &n, const std::string &out, int side, const std::vector<float> &in, int &left)
{
	const Picture want = n.plain[out]();
	const File f(n.file(out));
	std::string why;
	const auto net = PictureNet::load(f.path, side, want.v.size(), why);
	INFO(why);
	REQUIRE(net != nullptr);
	int of;
	net->left_out(left, of);
	const auto scratch = net->scratch();
	std::vector<float> got(want.v.size());
	double most = 0;
	for (int round = 0; round < 2; round++) { // nothing of the first is left in the second
		std::fill(got.begin(), got.end(), NAN);
		net->run(in.data(), got.data(), *scratch);
		for (size_t i = 0; i < got.size(); i++) {
			most = std::isfinite(got[i]) ? std::max(most, fabs(got[i] - want.v[i])) : INFINITY;
		}
	}
	return most;
}

std::vector<float>
start(Net &n, int side)
{
	std::uniform_real_distribution<float> d(0, 1);
	std::vector<float> in((size_t)side * side);
	for (float &v : in) {
		v = d(n.rng);
	}
	n.plain["in"] = [=] { return Picture{side, 1, std::vector<double>(in.begin(), in.end())}; };
	return in;
}

bool
can()
{
#if defined(_WIN32) && defined(_M_X64)
	return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE) != 0; // the driver's own check has to agree
#elif defined(__x86_64__)
	return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#else
	return false;
#endif
}

} // namespace

TEST_CASE("UmeTrack's picture network: every kind of layer, against the plain way")
{
	if (!can()) {
		return; // onnxruntime does it on this processor
	}
	for (int side : {8, 17, 24, 30, 50}) { // tiles that fit and tiles that don't
		Net n;
		const std::vector<float> in = start(n, side);
		const std::string a = n.relu(n.filter("in", 1, 20, 3, 1));
		const std::string b = n.add(a, n.filter(n.relu(n.filter(a, 20, 33, 3, 1)), 33, 20, 3, 1));
		const std::string c = n.most(n.relu(b));
		const std::string d = n.relu(n.add(n.filter(c, 20, 40, 1, 2), n.filter(n.relu(n.filter(c, 20, 40, 3, 2)), 40, 40, 3, 1)));
		const std::string out = n.filter(d, 40, 5, 1, 1);
		int left;
		const double most = off(n, out, side, in, left);
		INFO("side " << side);
		CHECK(most < 2e-5);
		CHECK(left == 0);
	}
}

#ifdef UT_FAST
namespace {

//! Winograd's change against its sums one number at a time: each step rounded once, in the same order, so the same to the last bit.
template <int I, int J>
void
check_change(const float (&m)[I][J], void (*change)(const float *, size_t, float *, size_t, int))
{
	std::mt19937 rng(I * 10 + J);
	std::uniform_int_distribution<uint32_t> bits;
	std::normal_distribution<float> usual(0.0f, 1.0f);
	const float edges[] = {0.0f, -0.0f, 1e-45f, -1e-45f, 1.1754944e-38f, 3.4028235e38f, -3.4028235e38f, INFINITY, -INFINITY, NAN};
	for (int channels = 16; channels <= 256; channels += 16) {
		for (int kind = 0; kind < 3; kind++) { // as in the network, any bits at all, the edges of what a float can be
			const size_t in_step = (size_t)channels * (1 + kind), out_step = (size_t)channels * (3 - kind);
			std::vector<float> in(J * in_step), out(I * out_step, 7.0f), want = out;
			for (float &v : in) {
				const uint32_t b = bits(rng);
				memcpy(&v, &b, sizeof(v));
				v = kind == 0 ? usual(rng) : kind == 1 ? v : edges[b % 10];
			}
			for (int c = 0; c < channels; c++) {
				for (int i = 0; i < I; i++) {
					float s = 0.0f;
					for (int j = 0; j < J; j++) {
						s = m[i][j] != 0 ? fmaf(m[i][j], in[j * in_step + c], s) : s;
					}
					want[i * out_step + c] = s;
				}
			}
			change(in.data(), in_step, out.data(), out_step, channels);
			size_t differ = 0;
			for (size_t i = 0; i < out.size(); i++) {
				differ += std::isnan(want[i]) ? !std::isnan(out[i]) : memcmp(&out[i], &want[i], sizeof(float)) != 0;
			}
			INFO(I << " x " << J << ", " << channels << " channels, numbers of kind " << kind);
			CHECK(differ == 0);
		}
	}
}

template <const auto &m>
UT_FAST void
changed(const float *in, size_t in_step, float *out, size_t out_step, int channels)
{
	psvr2_ut::change<m>(in, in_step, out, out_step, channels);
}

} // namespace

TEST_CASE("UmeTrack's picture network: Winograd's change is its sums to the last bit, whatever the numbers")
{
	if (!can()) {
		return;
	}
	check_change(psvr2_ut::k_in4, changed<psvr2_ut::k_in4>);
	check_change(psvr2_ut::k_out4, changed<psvr2_ut::k_out4>);
	check_change(psvr2_ut::k_in2, changed<psvr2_ut::k_in2>);
	check_change(psvr2_ut::k_out2, changed<psvr2_ut::k_out2>);
}
#endif

TEST_CASE("UmeTrack's picture network: several pictures at once, by any number of threads, give what each gives by itself")
{
	if (!can()) {
		return;
	}
	for (int side : {24, 10}) { // with tiles of 4 and with tiles of 2
		Net n;
		const std::vector<float> in = start(n, side);
		// Two filters after another whose weights are too many for a thread's own cache, one beside them, and small ones around.
		const std::string a = n.relu(n.filter("in", 1, 32, 3, 1));
		const std::string b = n.relu(n.filter(a, 32, 144, 3, 2));
		const std::string c = n.relu(n.filter(b, 144, 144, 3, 1));
		const std::string d = n.relu(n.add(b, n.filter(c, 144, 144, 3, 1)));
		const std::string out = n.filter(d, 144, 6, 1, 1);
		int left;
		INFO("side " << side);
		CHECK(off(n, out, side, in, left) < 2e-5);

		const int half = (side + 1) / 2, k_most = 8;
		const size_t count = (size_t)6 * half * half;
		const File f(n.file(out));
		std::string why;
		const auto net = PictureNet::load(f.path, side, count, why);
		REQUIRE(net != nullptr);
		const auto scratch = net->scratch();
		std::uniform_real_distribution<float> any(0, 1);
		std::vector<std::vector<float>> pictures(k_most, std::vector<float>(in.size())), want(k_most, std::vector<float>(count));
		for (int i = 0; i < k_most; i++) {
			for (float &v : pictures[i]) {
				v = any(n.rng);
			}
			net->run(pictures[i].data(), want[i].data(), *scratch);
		}
		const auto round = net->round(k_most);
		for (int pass = 0; pass < 60; pass++) {
			const int now = 1 + pass % k_most, threads = 1 + pass % 5; // more threads than pictures too
			std::vector<std::vector<float>> got(now, std::vector<float>(count, NAN)), given(now, std::vector<float>(in.size(), NAN));
			std::vector<const float *> from;
			std::vector<float *> to;
			std::vector<int> asked(now, 0);
			for (int i = 0; i < now; i++) {
				from.push_back(given[i].data());
				to.push_back(got[i].data());
			}
			net->begin(*round, now, from.data(), to.data());
			const auto first = [&](int i) { // the picture is made when it's asked for
				asked[i]++;
				given[i] = pictures[i];
			};
			std::vector<std::thread> others;
			for (int t = 1; t < threads; t++) {
				others.emplace_back([&] { net->work(*round, first); });
			}
			net->work(*round, first);
			bool same = true;
			for (int i = 0; i < now; i++) { // done when any of them is back
				same = same && asked[i] == 1 && memcmp(got[i].data(), want[i].data(), count * sizeof(float)) == 0;
			}
			for (std::thread &t : others) {
				t.join();
			}
			INFO(now << " pictures, " << threads << " threads");
			CHECK(same);
		}
		CHECK_THROWS(net->begin(*round, k_most + 1, nullptr, nullptr));
	}
}

TEST_CASE("UmeTrack's picture network: channels that do nothing are left out, and only those")
{
	if (!can()) {
		return;
	}
	Net n;
	const std::vector<float> in = start(n, 24);
	const std::string a = n.relu(n.filter("in", 1, 24, 3, 1, 20)); // 4 are zero here, but not in what is added below
	const std::string b = n.relu(n.add(a, n.filter(n.relu(n.filter(a, 24, 48, 3, 1, 30)), 48, 24, 3, 1))); // 18 are zero
	const std::string c = n.filter(b, 24, 32, 3, 2, 25); // 7 never above zero, but read as they are, below zero
	const std::string out = n.filter(c, 32, 6, 1, 1);
	int left;
	CHECK(off(n, out, 24, in, left) < 2e-5);
	CHECK(left == 18);
}

TEST_CASE("UmeTrack's picture network: what it doesn't know it leaves to onnxruntime")
{
	std::string why;
	CHECK(PictureNet::load("/nowhere/backbone.onnx", 24, 100, why) == nullptr);
	CHECK(!why.empty());
	if (!can()) {
		return;
	}
	Net n;
	(void)start(n, 24);
	const std::string a = n.filter("in", 1, 16, 3, 1);
	const std::string whole = n.file(a);
	const size_t count = 16 * 24 * 24;
	{
		const File f(whole);
		CHECK(PictureNet::load(f.path, 24, count, why) != nullptr);
		CHECK(PictureNet::load(f.path, 24, count + 1, why) == nullptr); // another size than UmeTrack's next network reads
	}
	for (size_t cut = 0; cut < whole.size(); cut += 97) {
		const File f(whole.substr(0, cut));
		CHECK(PictureNet::load(f.path, 24, count, why) == nullptr);
	}
	n.node("Sigmoid", {a}, "s");
	const File f(n.file("s"));
	CHECK(PictureNet::load(f.path, 24, count, why) == nullptr);
	CHECK(why.find("Sigmoid") != std::string::npos);
}
