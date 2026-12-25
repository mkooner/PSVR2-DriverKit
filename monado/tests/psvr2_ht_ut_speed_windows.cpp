// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Windows: how fast the driver calculates UmeTrack's picture network. A program to run by hand, not a test.
 *
 *     psvr2_ht_ut_speed <...\models\umetrack\backbone.onnx>
 *
 * 1. The two innermost calculations as MSVC compiles them, against the same ones with their loops written out by hand. The
 *    source asks for that with "#pragma GCC unroll", which MSVC doesn't know, or with templates: about 1.0 times as long when
 *    MSVC does it as well.
 * 2. The whole network with the real weights: one picture on one thread, and a moment's pictures on several, as in the driver.
 * 3. The same with onnxruntime, which did it before, and how far the results are apart.
 *
 * About 20 seconds. The numbers only mean something on a PC with nothing else to do: the load before is printed first.
 */
#include "psvr2_ht_ut_net.cpp" // not only its interface: the calculations by themselves are timed too

#include "xrt/xrt_windows.h"

#include "onnx/onnx_wrapper.hpp"

#include <barrier>
#include <chrono>
#include <random>
#include <thread>

using namespace psvr2_ut;
using xrt::auxiliary::onnx::OnnxWrapper;

namespace {

constexpr int k_side = 96;
constexpr size_t k_results = 72 * 6 * 6;
constexpr int k_pictures = 4; //!< a moment's: two hands, each in two cameras

double
now_ms()
{
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Times
{
	double least, middle, slow; //!< ms: the fastest, half of them, 9 of 10
};

template <typename Fn>
Times
measure(int times, Fn &&fn)
{
	fn(); // the first ones fetch everything into the caches
	fn();
	std::vector<double> t;
	for (int i = 0; i < times; i++) {
		const double from = now_ms();
		fn();
		t.push_back(now_ms() - from);
	}
	std::sort(t.begin(), t.end());
	return {t[0], t[t.size() / 2], t[t.size() * 9 / 10]};
}

//! block<6> with its loops over the six rows written out.
__declspec(noinline) void
six_by_hand(const float *a, size_t a_row, const float *b, float *c, size_t c_row, int n, bool more)
{
#define ROWS(DO) DO(0) DO(1) DO(2) DO(3) DO(4) DO(5)
#define BEGIN(r)                                                                                                       \
	__m256 s##r = more ? _mm256_loadu_ps(c + r * c_row) : _mm256_setzero_ps();                                         \
	__m256 t##r = more ? _mm256_loadu_ps(c + r * c_row + 8) : _mm256_setzero_ps();
	ROWS(BEGIN)
	for (int k = 0; k < n; k++, b += k_wide) {
		const __m256 b0 = _mm256_load_ps(b), b1 = _mm256_load_ps(b + 8);
		_mm_prefetch((const char *)(b + 32 * k_wide), _MM_HINT_T0);
		__m256 x;
#define ADD_ROW(r)                                                                                                     \
	x = _mm256_broadcast_ss(a + r * a_row + k);                                                                        \
	s##r = _mm256_fmadd_ps(x, b0, s##r);                                                                               \
	t##r = _mm256_fmadd_ps(x, b1, t##r);
		ROWS(ADD_ROW)
	}
#define END(r)                                                                                                         \
	_mm256_storeu_ps(c + r * c_row, s##r);                                                                             \
	_mm256_storeu_ps(c + r * c_row + 8, t##r);
	ROWS(END)
#undef END
#undef ADD_ROW
#undef BEGIN
#undef ROWS
}

__declspec(noinline) void
six_compiled(const float *a, size_t a_row, const float *b, float *c, size_t c_row, int n, bool more)
{
	block<6>(a, a_row, b, c, c_row, n, more);
}

__declspec(noinline) void
change_compiled(const float *in, size_t in_step, float *out, size_t out_step, int channels)
{
	change<k_in4>(in, in_step, out, out_step, channels);
}

//! change(k_in4, ...) with its loops written out and the zeros left out, the sums in the same order.
__declspec(noinline) void
change_by_hand(const float *in, size_t in_step, float *out, size_t out_step, int channels)
{
	const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1), two = _mm256_set1_ps(2), four = _mm256_set1_ps(4);
	const __m256 less1 = _mm256_set1_ps(-1), less2 = _mm256_set1_ps(-2), less4 = _mm256_set1_ps(-4), less5 = _mm256_set1_ps(-5);
	for (int c = 0; c < channels; c += 8) {
		const __m256 x0 = _mm256_loadu_ps(in + c), x1 = _mm256_loadu_ps(in + in_step + c), x2 = _mm256_loadu_ps(in + 2 * in_step + c);
		const __m256 x3 = _mm256_loadu_ps(in + 3 * in_step + c), x4 = _mm256_loadu_ps(in + 4 * in_step + c);
		const __m256 x5 = _mm256_loadu_ps(in + 5 * in_step + c);
#define PLUS(m, x, s) _mm256_fmadd_ps(m, x, s)
		_mm256_storeu_ps(out + c, PLUS(one, x4, PLUS(less5, x2, PLUS(four, x0, zero))));
		_mm256_storeu_ps(out + out_step + c, PLUS(one, x4, PLUS(one, x3, PLUS(less4, x2, PLUS(less4, x1, zero)))));
		_mm256_storeu_ps(out + 2 * out_step + c, PLUS(one, x4, PLUS(less1, x3, PLUS(less4, x2, PLUS(four, x1, zero)))));
		_mm256_storeu_ps(out + 3 * out_step + c, PLUS(one, x4, PLUS(two, x3, PLUS(less1, x2, PLUS(less2, x1, zero)))));
		_mm256_storeu_ps(out + 4 * out_step + c, PLUS(one, x4, PLUS(less2, x3, PLUS(less1, x2, PLUS(two, x1, zero)))));
		_mm256_storeu_ps(out + 5 * out_step + c, PLUS(one, x5, PLUS(less5, x3, PLUS(four, x1, zero))));
#undef PLUS
	}
}

//! Both by turns, so that both have the same processor speed. False: their results differ.
template <typename A, typename B>
bool
compare(const char *what, int calls, const std::vector<float> &out, A &&compiled, B &&by_hand)
{
	Times c = {1e9, 1e9, 1e9}, h = c;
	compiled();
	const std::vector<float> first = out;
	by_hand();
	const bool same = memcmp(first.data(), out.data(), out.size() * sizeof(float)) == 0;
	const auto many = [calls](auto &fn) {
		return [calls, &fn] {
			for (int i = 0; i < calls; i++) {
				fn();
			}
		};
	};
	for (int turn = 0; turn < 10; turn++) {
		const Times a = measure(10, many(compiled)), b = measure(10, many(by_hand));
		c.middle = std::min(c.middle, a.middle);
		h.middle = std::min(h.middle, b.middle);
	}
	printf("  %-34s as compiled %7.1f ns, written out %7.1f ns: %.2f times as long%s\n", what, c.middle / calls * 1e6,
	       h.middle / calls * 1e6, c.middle / h.middle, same ? "" : "  THE RESULTS DIFFER");
	return same;
}

//! The part of all processors in use over a second, before anything here has begun.
double
load_percent()
{
	const auto read = [](uint64_t &idle, uint64_t &all) {
		FILETIME i, k, u;
		GetSystemTimes(&i, &k, &u);
		const auto n = [](FILETIME t) { return (uint64_t)t.dwHighDateTime << 32 | t.dwLowDateTime; };
		idle = n(i);
		all = n(k) + n(u);
	};
	uint64_t idle0, all0, idle1, all1;
	read(idle0, all0);
	Sleep(1000);
	read(idle1, all1);
	return all1 == all0 ? 0.0 : 100.0 * (1.0 - (double)(idle1 - idle0) / (double)(all1 - all0));
}

//! @p job(thread number) on this many threads that are there already, this one among them.
class Threads
{
public:
	explicit Threads(int n) : m_begin(n), m_end(n)
	{
		for (int i = 1; i < n; i++) {
			m_threads.emplace_back([this, i] {
				for (;;) {
					m_begin.arrive_and_wait();
					if (m_job == nullptr) {
						return;
					}
					(*m_job)(i);
					m_end.arrive_and_wait();
				}
			});
		}
	}
	~Threads()
	{
		m_job = nullptr;
		m_begin.arrive_and_wait();
		for (std::thread &t : m_threads) {
			t.join();
		}
	}
	void
	run(const std::function<void(int)> &job)
	{
		m_job = &job;
		m_begin.arrive_and_wait();
		job(0);
		m_end.arrive_and_wait();
	}

private:
	std::barrier<> m_begin, m_end;
	std::vector<std::thread> m_threads;
	const std::function<void(int)> *m_job = nullptr;
};

void
ort_picture(OnnxWrapper &w, float *in, float *out)
{
	const int64_t dims[4] = {1, 1, k_side, k_side};
	OrtValue *input = nullptr, *output = nullptr;
	ORT_SAFE(w, CreateTensorWithDataAsOrtValue(w.meminfo, in, (size_t)k_side * k_side * sizeof(float), dims, 4,
	                                           ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input));
	const char *in_name = "images", *out_name = "img_features";
	ORT_SAFE(w, Run(w.session, nullptr, &in_name, (const OrtValue *const *)&input, 1, &out_name, 1, &output));
	float *v = nullptr;
	ORT_SAFE(w, GetTensorMutableData(output, (void **)&v));
	memcpy(out, v, k_results * sizeof(float));
	w.api->ReleaseValue(output);
	w.api->ReleaseValue(input);
}

void
say(const char *what, const Times &t)
{
	printf("  %-46s fastest %6.2f ms, half within %6.2f, 9 of 10 within %6.2f\n", what, t.least, t.middle, t.slow);
}

int
speed(const char *path)
{
	printf("processor in use before: %.0f %% of %u threads\n", load_percent(), std::thread::hardware_concurrency());

	std::mt19937 rng(1);
	std::normal_distribution<float> d(0.0f, 1.0f);
	const auto fill = [&](std::vector<float> v) {
		for (float &x : v) {
			x = d(rng);
		}
		return v;
	};
	printf("the innermost calculations:\n");
	const std::vector<float> a = fill(std::vector<float>(6 * k_deep)), in = fill(std::vector<float>(6 * 64));
	Floats b((size_t)(k_deep + 32) * k_wide);
	for (int i = 0; i < k_deep * k_wide; i++) {
		b.get()[i] = d(rng);
	}
	std::vector<float> c(6 * k_wide), out(6 * 64);
	bool ok = compare(
	    "6 rows x 256 deep x 16 columns", 2000, c, [&] { six_compiled(a.data(), k_deep, b.get(), c.data(), k_wide, k_deep, false); },
	    [&] { six_by_hand(a.data(), k_deep, b.get(), c.data(), k_wide, k_deep, false); });
	ok = compare(
	         "Winograd's change, 64 channels", 10000, out, [&] { change_compiled(in.data(), 64, out.data(), 64, 64); },
	         [&] { change_by_hand(in.data(), 64, out.data(), 64, 64); }) &&
	     ok;

	std::string why;
	const std::unique_ptr<PictureNet> net = PictureNet::load(path, k_side, k_results, why);
	if (!net) {
		printf("the network isn't calculated by the driver: %s\n", why.c_str());
		return 1;
	}
	std::uniform_real_distribution<float> grey(0.0f, 1.0f);
	std::vector<std::vector<float>> picture(k_pictures), own(k_pictures), ort(k_pictures);
	const float *from[k_pictures];
	float *to[k_pictures];
	for (int i = 0; i < k_pictures; i++) {
		for (int k = 0; k < k_side * k_side; k++) {
			picture[i].push_back(grey(rng));
		}
		own[i].resize(k_results);
		ort[i].resize(k_results);
		from[i] = picture[i].data();
		to[i] = own[i].data();
	}

	printf("the whole network, by the driver:\n");
	const std::unique_ptr<PictureNet::Scratch> scratch = net->scratch();
	say("1 picture, 1 thread", measure(100, [&] { net->run(from[0], to[0], *scratch); }));
	const std::unique_ptr<PictureNet::Round> round = net->round(k_pictures);
	for (const auto &[pictures, threads] : {std::pair(2, 2), std::pair(4, 1), std::pair(4, 2), std::pair(4, 4)}) {
		Threads crew(threads);
		const std::function<void(int)> job = [&](int) { net->work(*round, [](int) {}); };
		const Times t = measure(100, [&] {
			net->begin(*round, pictures, from, to);
			crew.run(job);
		});
		say((std::to_string(pictures) + " pictures, " + std::to_string(threads) + " threads").c_str(), t);
	}

	printf("by onnxruntime:\n");
	{
		OnnxWrapper w(U_LOGGING_WARN, path, "psvr2_ht_ut_speed", 1);
		say("1 picture, 1 thread", measure(30, [&] { ort_picture(w, picture[0].data(), ort[0].data()); }));
	}
	{
		// As the driver has it: a thread for each picture, and 2 of onnxruntime's for each of those.
		OnnxWrapper w(U_LOGGING_WARN, path, "psvr2_ht_ut_speed", 2);
		Threads crew(k_pictures);
		const std::function<void(int)> job = [&](int i) { ort_picture(w, picture[i].data(), ort[i].data()); };
		say("4 pictures, 4 threads of 2, as in the driver", measure(30, [&] { crew.run(job); }));
	}
	float apart = 0.0f, biggest = 0.0f;
	for (int i = 0; i < k_pictures; i++) {
		for (size_t k = 0; k < k_results; k++) {
			apart = std::max(apart, fabsf(own[i][k] - ort[i][k]));
			biggest = std::max(biggest, fabsf(ort[i][k]));
		}
	}
	printf("the results are at most %.2g apart (the biggest is %.2g)\n", apart, biggest);
	return ok && apart < 1e-3f * biggest ? 0 : 1;
}

} // namespace

int
main(int argc, char **argv)
{
	if (argc != 2) {
		printf("psvr2_ht_ut_speed <...\\models\\umetrack\\backbone.onnx>\n");
		return 2;
	}
	try {
		return speed(argv[1]);
	} catch (const std::exception &e) {
		printf("%s\n", e.what());
		return 1;
	}
}
