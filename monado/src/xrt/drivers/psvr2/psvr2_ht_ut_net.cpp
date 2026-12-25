// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  UmeTrack's picture network, calculated by the driver itself.
 *
 * Pictures between the layers are rows x columns x channels, the channels padded to a multiple of 16. All multiplying is one
 * matrix product (multiply()): for a plain layer of each output pixel's neighbourhood with the weights, for a Winograd layer of
 * each of the 16 or 36 transformed parts of all tiles.
 *
 * The weights are 34 MB, most of them in layers that use each only 9 times a picture: calculated one picture a thread, they came
 * from the main memory four times for a moment's four pictures, and that was more than half of the time. Those layers are done for
 * all pictures at once (Round), each thread some of the parts.
 * @ingroup drv_psvr2
 */

#include "psvr2_ht_ut_net.hpp"

#if (defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))) || (defined(_WIN32) && defined(_M_X64))
#include <immintrin.h>
#ifdef _WIN32
#include "psvr2_ht_ut_net_windows.hpp"
#else
#include <sys/mman.h>

#include <sched.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

#ifndef UT_FAST // MSVC: psvr2_ht_ut_net_windows.hpp
#define UT_FAST __attribute__((target("avx2,fma")))
#define UT_FAST_INLINE __attribute__((target("avx2,fma"), always_inline)) inline
#endif

namespace psvr2_ut {
namespace {

//! @name The file: as much of protobuf and ONNX as this graph uses
//! @{
struct Bytes
{
	const uint8_t *at = nullptr, *end = nullptr;

	uint64_t
	number()
	{
		uint64_t v = 0;
		for (int shift = 0; shift < 64; shift += 7) {
			if (at >= end) {
				throw std::runtime_error("the file ends too early");
			}
			const uint8_t b = *at++;
			v |= (uint64_t)(b & 0x7f) << shift;
			if ((b & 0x80) == 0) {
				return v;
			}
		}
		throw std::runtime_error("not an ONNX file");
	}

	//! The next field: its number, its value (@p v) or its bytes (@p in). 0 at the end.
	int
	field(uint64_t &v, Bytes &in)
	{
		if (at >= end) {
			return 0;
		}
		const uint64_t key = number();
		in = {};
		v = 0;
		uint64_t n = 0;
		switch (key & 7) {
		case 0: v = number(); return (int)(key >> 3);
		case 1: n = 8; break;
		case 2: n = number(); break;
		case 5: n = 4; break;
		default: throw std::runtime_error("not an ONNX file");
		}
		if (n > (uint64_t)(end - at)) {
			throw std::runtime_error("the file ends too early");
		}
		in = {at, at + n};
		at += n;
		return (int)(key >> 3);
	}

	std::string
	text() const
	{
		return std::string((const char *)at, (size_t)(end - at));
	}
};

struct Weights
{
	std::vector<int64_t> dims;
	std::vector<float> v;
};

struct Node
{
	std::string kind;
	std::vector<std::string> in, out;
	std::map<std::string, std::vector<int64_t>> ints;
	std::map<std::string, std::string> texts;

	int64_t
	get(const char *name, size_t i, int64_t otherwise) const
	{
		const auto it = ints.find(name);
		return it == ints.end() || it->second.size() <= i ? otherwise : it->second[i];
	}
};

struct Graph
{
	std::vector<Node> nodes;
	std::map<std::string, Weights> weights;
	std::vector<std::string> outputs;
};

void
add_ints(std::vector<int64_t> &to, uint64_t v, Bytes in)
{
	if (in.at == nullptr) {
		to.push_back((int64_t)v);
	}
	while (in.at != nullptr && in.at < in.end) {
		to.push_back((int64_t)in.number());
	}
}

void
read_weights(Bytes b, Graph &g)
{
	Weights w;
	std::string name;
	Bytes in, raw;
	uint64_t v, type = 0, place = 0;
	for (int f; (f = b.field(v, in)) != 0;) {
		switch (f) {
		case 1: add_ints(w.dims, v, in); break;
		case 2: type = v; break;
		case 8: name = in.text(); break;
		case 9: raw = in; break;
		case 14: place = v; break;
		default: break;
		}
	}
	size_t n = 1;
	for (int64_t d : w.dims) {
		if (d < 1 || d > 65536 || (n *= (size_t)d) > ((size_t)1 << 28)) {
			throw std::runtime_error("weights of an unknown shape");
		}
	}
	if (type != 1 || place != 0 || raw.at == nullptr || (size_t)(raw.end - raw.at) != n * sizeof(float)) {
		throw std::runtime_error("weights in a form this doesn't read");
	}
	w.v.resize(n);
	memcpy(w.v.data(), raw.at, n * sizeof(float));
	g.weights[name] = std::move(w);
}

void
read_node(Bytes b, Graph &g)
{
	Node n;
	Bytes in;
	uint64_t v;
	for (int f; (f = b.field(v, in)) != 0;) {
		if (f == 1 || f == 2) {
			(f == 1 ? n.in : n.out).push_back(in.text());
		} else if (f == 4) {
			n.kind = in.text();
		} else if (f == 5) {
			Bytes a = in, x;
			std::string name, text;
			std::vector<int64_t> ints;
			for (int k; (k = a.field(v, x)) != 0;) {
				if (k == 1) {
					name = x.text();
				} else if (k == 3 || k == 8) {
					add_ints(ints, v, x);
				} else if (k == 4) {
					text = x.text();
				}
			}
			n.ints[name] = ints;
			n.texts[name] = text;
		}
	}
	g.nodes.push_back(std::move(n));
}

Graph
read_graph(const std::string &path)
{
	std::vector<uint8_t> file;
	std::unique_ptr<FILE, int (*)(FILE *)> f(fopen(path.c_str(), "rb"), fclose);
	if (!f) {
		throw std::runtime_error("the file can't be opened");
	}
	uint8_t part[65536];
	for (size_t n; (n = fread(part, 1, sizeof(part), f.get())) > 0;) {
		file.insert(file.end(), part, part + n);
	}
	Graph g;
	Bytes b = {file.data(), file.data() + file.size()}, in;
	uint64_t v;
	for (int k; (k = b.field(v, in)) != 0;) {
		if (k != 7) {
			continue;
		}
		Bytes gb = in, x;
		for (int q; (q = gb.field(v, x)) != 0;) {
			if (q == 1) {
				read_node(x, g);
			} else if (q == 5) {
				read_weights(x, g);
			} else if (q == 12) {
				Bytes o = x, name;
				while ((q = o.field(v, name)) != 0) {
					if (q == 1) {
						g.outputs.push_back(name.text());
					}
				}
			}
		}
	}
	return g;
}
//! @}

/*!
 * Zeroed floats at the start of a cache line. Big blocks in big pages, where the system has them: the weights are read once
 * from end to end for each picture.
 */
class Floats
{
public:
	Floats() = default;
	explicit Floats(size_t n)
	{
		const size_t big = (size_t)2 << 20, bytes = (n * sizeof(float) + 127) & ~(size_t)63, align = bytes >= big ? big : 64;
		const size_t whole = (bytes + align - 1) & ~(align - 1);
		void *p = nullptr;
		if (posix_memalign(&p, align, whole) != 0) {
			throw std::bad_alloc();
		}
#ifdef MADV_HUGEPAGE
		if (align == big) {
			(void)madvise(p, whole, MADV_HUGEPAGE);
		}
#endif
		memset(p, 0, whole);
		m.reset((float *)p);
	}

	float *
	get() const
	{
		return m.get();
	}

private:
	struct Free
	{
		void
		operator()(float *p) const
		{
#ifdef _WIN32
			_aligned_free(p);
#else
			free(p);
#endif
		}
	};
	std::unique_ptr<float, Free> m;
};

//! @name The multiplying
//! @{
constexpr int k_wide = 16;   //!< columns done at once
constexpr int k_deep = 256;  //!< and how much of a row at once: that much of the weights stays in the nearest cache
constexpr int k_tiles = 48;  //!< Winograd tiles, or pixels of a plain layer, at once
constexpr int k_most = 256;  //!< channels at most
constexpr size_t k_shared = 1 << 20; //!< bytes of weights from which on a Winograd layer is done for all pictures at once

//! c (R rows of 16) = a (R rows of @p n) x b, added to what is there when @p more.
template <int R>
UT_FAST void
block(const float *a, size_t a_row, const float *b, float *c, size_t c_row, int n, bool more)
{
	__m256 s[R][2];
#pragma GCC unroll 6
	for (int r = 0; r < R; r++) {
		s[r][0] = more ? _mm256_loadu_ps(c + r * c_row) : _mm256_setzero_ps();
		s[r][1] = more ? _mm256_loadu_ps(c + r * c_row + 8) : _mm256_setzero_ps();
	}
	for (int k = 0; k < n; k++, b += k_wide) {
		const __m256 b0 = _mm256_load_ps(b), b1 = _mm256_load_ps(b + 8);
		_mm_prefetch((const char *)(b + 32 * k_wide), _MM_HINT_T0);
#pragma GCC unroll 6
		for (int r = 0; r < R; r++) {
			const __m256 x = _mm256_broadcast_ss(a + r * a_row + k);
			s[r][0] = _mm256_fmadd_ps(x, b0, s[r][0]);
			s[r][1] = _mm256_fmadd_ps(x, b1, s[r][1]);
		}
	}
#pragma GCC unroll 6
	for (int r = 0; r < R; r++) {
		_mm256_storeu_ps(c + r * c_row, s[r][0]);
		_mm256_storeu_ps(c + r * c_row + 8, s[r][1]);
	}
}

/*!
 * c (@p rows x @p cols) = a (@p rows x @p n) x b; @p cols a multiple of 16, b in strips of 16 columns. The rows in sixes, the
 * last ones in fours and fives where that comes out: three rows at once are half as fast.
 */
void
multiply(const float *a, size_t a_row, const float *b, float *c, size_t c_row, int rows, int n, int cols)
{
	for (int j = 0; j < cols; j += k_wide, b += (size_t)n * k_wide) {
		for (int k = 0; k < n; k += k_deep) {
			const int deep = std::min(k_deep, n - k);
			for (int r = 0; r < rows;) {
				const int left = rows - r, now = left >= 12 || left == 6 ? 6 : left > 6 ? (left + 1) / 2 : left;
				const float *from = a + r * a_row + k, *w = b + (size_t)k * k_wide;
				float *to = c + r * c_row + j;
				switch (now) {
				case 6: block<6>(from, a_row, w, to, c_row, deep, k > 0); break;
				case 5: block<5>(from, a_row, w, to, c_row, deep, k > 0); break;
				case 4: block<4>(from, a_row, w, to, c_row, deep, k > 0); break;
				case 3: block<3>(from, a_row, w, to, c_row, deep, k > 0); break;
				case 2: block<2>(from, a_row, w, to, c_row, deep, k > 0); break;
				default: block<1>(from, a_row, w, to, c_row, deep, k > 0); break;
				}
				r += now;
			}
		}
	}
}
//! @}

/*!
 * @name Winograd's method
 * For tiles of 2 x 2 (parts of 4 x 4) and 4 x 4 (6 x 6) results of a 3 x 3 filter (Lavin and Gray, "Fast Algorithms for
 * Convolutional Neural Networks", 2015): the picture's part, the filter and the result each change form.
 * @{
 */
constexpr float k_in4[6][6] = {{4, 0, -5, 0, 1, 0},  {0, -4, -4, 1, 1, 0}, {0, 4, -4, -1, 1, 0},
                               {0, -2, -1, 2, 1, 0}, {0, 2, -1, -2, 1, 0}, {0, 4, 0, -5, 0, 1}};
constexpr float k_out4[4][6] = {{1, 1, 1, 1, 1, 0}, {0, 1, -1, 2, -2, 0}, {0, 1, 1, 4, 4, 0}, {0, 1, -1, 8, -8, 1}};
constexpr double k_filter4[6][3] = {{1 / 4., 0, 0},          {-1 / 6., -1 / 6., -1 / 6.}, {-1 / 6., 1 / 6., -1 / 6.},
                                    {1 / 24., 1 / 12., 1 / 6.}, {1 / 24., -1 / 12., 1 / 6.}, {0, 0, 1}};
constexpr float k_in2[4][4] = {{1, 0, -1, 0}, {0, 1, 1, 0}, {0, -1, 1, 0}, {0, -1, 0, 1}};
constexpr float k_out2[2][4] = {{1, 1, 1, 0}, {0, 1, -1, 1}};
constexpr double k_filter2[4][3] = {{1, 0, 0}, {.5, .5, .5}, {.5, -.5, .5}, {0, 0, 1}};

//! s + m[i][j] x, or s where that's 0: decided when it's compiled.
template <const auto &m, size_t i, size_t j>
UT_FAST_INLINE __m256
plus(__m256 s, __m256 x)
{
	if constexpr (m[i][j] != 0) {
		s = _mm256_fmadd_ps(_mm256_set1_ps(m[i][j]), x, s);
	}
	return s;
}

template <const auto &m, size_t i, size_t... j>
UT_FAST_INLINE __m256
sum(const __m256 *x, std::index_sequence<j...>)
{
	__m256 s = _mm256_setzero_ps();
	((s = plus<m, i, j>(s, x[j])), ...);
	return s;
}

template <const auto &m, size_t... i, size_t... j>
UT_FAST_INLINE void
change(const float *in, size_t in_step, float *out, size_t out_step, int channels, std::index_sequence<i...>, std::index_sequence<j...> all)
{
	for (int c = 0; c < channels; c += 8) {
		const __m256 x[] = {_mm256_loadu_ps(in + j * in_step + c)...};
		(_mm256_storeu_ps(out + i * out_step + c, sum<m, i>(x, all)), ...);
	}
}

/*!
 * out[i] = the sum of m[i][j] in[j], each a row of @p channels; the steps between rows in floats. Templates write the sums
 * out: MSVC, which doesn't know "GCC unroll", kept the loops and looked at every number of @p m again for every 8 channels.
 */
template <const auto &m>
UT_FAST_INLINE void
change(const float *in, size_t in_step, float *out, size_t out_step, int channels)
{
	change<m>(in, in_step, out, out_step, channels, std::make_index_sequence<std::size(m)>(), std::make_index_sequence<std::size(m[0])>());
}
//! @}

struct Picture
{
	int rows = 0, cols = 0, channels = 0; //!< the channels that are kept
	bool single = false;                  //!< the one that comes in: one channel, and only plain filters read it
	int buffer = -1;                      //!< which of the scratch's: one is used again when its picture isn't needed any more

	int
	wide() const
	{
		return single ? 1 : (channels + k_wide - 1) & ~(k_wide - 1);
	}
};

struct Layer
{
	enum Kind
	{
		FILTER,
		RELU,
		ADD,
		MOST,
	} kind = RELU;
	int in = 0, in2 = 0, out = 0; //!< pictures
	int size = 1, step = 1, edge = 0;
	int tile = 0;      //!< Winograd's result tile, 0: a plain layer
	bool shared = false; //!< its weights are too many for a thread's own cache: done for all pictures at once
	bool relu = false; //!< the Relu that follows is done with it
	size_t weights = 0, bias = 0; //!< where in the net's weights
};

class ScratchImpl : public PictureNet::Scratch
{
public:
	std::vector<Floats> buffers;
	Floats edged, before, after;
};

//! A moment's pictures on their way through the net, worked on by several threads.
class RoundImpl : public PictureNet::Round
{
public:
	int most = 0, n = 0;
	const float *const *in = nullptr;
	float *const *out = nullptr;
	std::vector<std::unique_ptr<PictureNet::Scratch>> scratch; //!< one a picture
	Floats before, after;                                      //!< the shared layers' parts, of all pictures
	struct Step
	{
		std::atomic<int> next{0}, done{0};
	};
	std::unique_ptr<Step[]> steps;
};

//! d = d + bias, or zero where that's less (@p relu).
UT_FAST_INLINE void
finish(float *d, const float *from, const float *bias, int channels, __m256 least)
{
	for (int c = 0; c < channels; c += 8) {
		_mm256_storeu_ps(d + c, _mm256_max_ps(least, _mm256_add_ps(_mm256_loadu_ps(from + c), _mm256_load_ps(bias + c))));
	}
}

UT_FAST_INLINE __m256
least_of(bool relu)
{
	return relu ? _mm256_setzero_ps() : _mm256_set1_ps(-INFINITY);
}

//! @p in with @p edge zeros around it, and more below and to the right up to @p rows x @p cols.
void
with_edge(const Picture &p, const float *in, int edge, int rows, int cols, float *out)
{
	const size_t c = (size_t)p.wide(), row = (size_t)cols * c, own = (size_t)p.cols * c;
	for (int y = 0; y < rows; y++) {
		float *o = out + y * row;
		if (y < edge || y >= p.rows + edge) {
			memset(o, 0, row * sizeof(float));
			continue;
		}
		memset(o, 0, edge * c * sizeof(float));
		memcpy(o + edge * c, in + (y - edge) * own, own * sizeof(float));
		memset(o + edge * c + own, 0, (row - edge * c - own) * sizeof(float));
	}
}

//! Winograd's first step: @p n tiles of @p in (with its edge: @p cols wide) from tile @p first on, as rows @p at .. of every part, @p all rows each.
template <int M, int P, const float (&to)[P][P]>
UT_FAST void
to_parts(const float *edged, int cols, int ci, int across, int first, int n, float *before, int at, int all)
{
	alignas(32) float half[P * P * k_most];
	for (int t = 0; t < n; t++) {
		const int y = (first + t) / across * M, x = (first + t) % across * M;
		const float *from = edged + ((size_t)y * cols + x) * ci;
		for (int r = 0; r < P; r++) {
			change<to>(from + (size_t)r * cols * ci, ci, half + r * P * ci, ci, ci);
		}
		for (int q = 0; q < P; q++) {
			change<to>(half + q * ci, P * ci, before + ((size_t)q * all + at + t) * ci, (size_t)P * all * ci, ci);
		}
	}
}

//! And its last one: the picture's tiles from those rows of every part.
template <int M, int P, const float (&back)[M][P]>
UT_FAST void
from_parts(const float *after, int at, int all, const Picture &po, int across, int first, int n, float *out,
           const float *bias, bool relu)
{
	const int co = po.wide();
	const __m256 least = least_of(relu);
	alignas(32) float half[M * P * k_most], done[M * M * k_most];
	for (int t = 0; t < n; t++) {
		const int y = (first + t) / across * M, x = (first + t) % across * M;
		for (int q = 0; q < P; q++) {
			change<back>(after + ((size_t)q * all + at + t) * co, (size_t)P * all * co, half + q * co, P * co, co);
		}
		for (int r = 0; r < M; r++) {
			change<back>(half + r * P * co, co, done + r * M * co, co, co);
		}
		for (int r = 0; r < M && y + r < po.rows; r++) {
			for (int q = 0; q < M && x + q < po.cols; q++) {
				finish(out + ((size_t)(y + r) * po.cols + x + q) * co, done + (r * M + q) * co, bias, co, least);
			}
		}
	}
}

template <int M, int P, const float (&to)[P][P], const float (&back)[M][P]>
void
winograd(const Picture &pi, const Picture &po, const float *in, float *out, const float *weights, const float *bias, bool relu,
         ScratchImpl &s)
{
	const int ci = pi.wide(), co = po.wide(), down = (po.rows + M - 1) / M, across = (po.cols + M - 1) / M, all = down * across;
	const int cols = across * M + 2;
	float *before = s.before.get(), *after = s.after.get();
	with_edge(pi, in, 1, down * M + 2, cols, s.edged.get());
	for (int first = 0; first < all; first += k_tiles) {
		const int n = std::min(k_tiles, all - first);
		to_parts<M, P, to>(s.edged.get(), cols, ci, across, first, n, before, 0, n);
		for (int p = 0; p < P * P; p++) {
			multiply(before + (size_t)p * n * ci, ci, weights + (size_t)p * ci * co, after + (size_t)p * n * co, co, n, ci, co);
		}
		from_parts<M, P, back>(after, 0, n, po, across, first, n, out, bias, relu);
	}
}

UT_FAST void
plain(const Layer &l, const Picture &pi, const Picture &po, const float *in, float *out, const float *weights, const float *bias,
      ScratchImpl &s)
{
	const int ci = pi.wide(), co = po.wide(), n = l.size * l.size * ci, all = po.rows * po.cols, cols = pi.cols + 2 * l.edge;
	const bool as_is = l.size == 1 && l.step == 1;
	if (!as_is) {
		with_edge(pi, in, l.edge, pi.rows + 2 * l.edge, cols, s.edged.get());
	}
	const __m256 least = least_of(l.relu);
	for (int first = 0; first < all; first += k_tiles) {
		const int now = std::min(k_tiles, all - first);
		const float *a = as_is ? in + (size_t)first * ci : s.before.get();
		for (int t = 0; t < now && !as_is; t++) {
			const int y = (first + t) / po.cols * l.step, x = (first + t) % po.cols * l.step;
			for (int r = 0; r < l.size; r++) {
				memcpy(s.before.get() + (size_t)t * n + r * l.size * ci, s.edged.get() + ((size_t)(y + r) * cols + x) * ci,
				       (size_t)l.size * ci * sizeof(float));
			}
		}
		float *d = out + (size_t)first * co;
		multiply(a, as_is ? ci : n, weights, d, co, now, n, co);
		for (int t = 0; t < now; t++) {
			finish(d + (size_t)t * co, d + (size_t)t * co, bias, co, least);
		}
	}
}

UT_FAST void
relu_of(const float *in, float *out, size_t n)
{
	for (size_t i = 0; i < n; i += 8) {
		_mm256_store_ps(out + i, _mm256_max_ps(_mm256_setzero_ps(), _mm256_load_ps(in + i)));
	}
}

UT_FAST void
add(const float *a, const float *b, float *out, size_t n, bool relu)
{
	const __m256 least = least_of(relu);
	for (size_t i = 0; i < n; i += 8) {
		_mm256_store_ps(out + i, _mm256_max_ps(least, _mm256_add_ps(_mm256_load_ps(a + i), _mm256_load_ps(b + i))));
	}
}

UT_FAST void
most(const Layer &l, const Picture &pi, const Picture &po, const float *in, float *out)
{
	const int c = po.wide();
	for (int y = 0; y < po.rows; y++) {
		for (int x = 0; x < po.cols; x++) {
			for (int k = 0; k < c; k += 8) {
				__m256 m = _mm256_set1_ps(-INFINITY);
				for (int i = 0; i < l.size * l.size; i++) {
					const size_t at = (size_t)(y * l.step + i / l.size) * pi.cols + x * l.step + i % l.size;
					m = _mm256_max_ps(m, _mm256_load_ps(in + at * c + k));
				}
				_mm256_store_ps(out + ((size_t)y * po.cols + x) * c + k, m);
			}
		}
	}
}

class NetImpl : public PictureNet
{
public:
	NetImpl(const std::string &path, int side, size_t out_count);

	std::unique_ptr<Scratch>
	scratch() const override
	{
		std::unique_ptr<ScratchImpl> s(new ScratchImpl());
		for (size_t n : m_buffers) {
			s->buffers.emplace_back(n);
		}
		s->edged = Floats(m_edged);
		s->before = Floats(m_before);
		s->after = Floats(m_after);
		return s;
	}

	void
	run(const float *in, float *out, Scratch &scratch) const override;

	std::unique_ptr<Round>
	round(int most) const override
	{
		std::unique_ptr<RoundImpl> r(new RoundImpl());
		r->most = most;
		for (int i = 0; i < most; i++) {
			r->scratch.push_back(scratch());
		}
		r->before = Floats(m_shared_before * (size_t)most);
		r->after = Floats(m_shared_after * (size_t)most);
		r->steps.reset(new RoundImpl::Step[m_layers.size() * 2 + 1]);
		return r;
	}

	void
	begin(Round &round, int n, const float *const *in, float *const *out) const override;

	void
	work(Round &round, const std::function<void(int)> &first) const override;

	void
	left_out(int &channels, int &of) const override
	{
		channels = m_left_out;
		of = m_channels;
	}

private:
	static float *
	buffer(ScratchImpl &s, const Picture &p)
	{
		return s.buffers[p.buffer].get();
	}

	int
	tiles(const Layer &l) const
	{
		const Picture &po = m_pictures[l.out];
		return ((po.rows + l.tile - 1) / l.tile) * ((po.cols + l.tile - 1) / l.tile);
	}

	void
	put_in(const float *in, ScratchImpl &s) const;
	void
	take_out(float *out, ScratchImpl &s) const;
	void
	layer(const Layer &l, ScratchImpl &s) const;
	void
	own_part(const Layer &l, RoundImpl &r, int picture, bool last) const;

	size_t m_shared_before = 0, m_shared_after = 0; //!< of one picture
	std::vector<Picture> m_pictures; //!< the first is the one that comes in
	std::vector<Layer> m_layers;
	std::vector<size_t> m_buffers;
	Floats m_weights;
	size_t m_edged = 0, m_before = 0, m_after = 0;
	int m_result = 0, m_left_out = 0, m_channels = 0;
};

[[noreturn]] void
unknown(const std::string &what)
{
	throw std::runtime_error("the graph has something this doesn't do: " + what);
}

//! A FILTER node's weights (results x inputs x size x size) while channels are taken out.
struct Filter
{
	int results, inputs, size;
	std::vector<float> w, bias;

	float &
	at(int r, int i, int p)
	{
		return w[((size_t)r * inputs + i) * size * size + p];
	}

	bool
	nothing(bool of_result, int k)
	{
		// Far below what single precision can add to anything here.
		for (int j = 0; j < (of_result ? inputs : results); j++) {
			for (int p = 0; p < size * size; p++) {
				if (!(fabsf(of_result ? at(k, j, p) : at(j, k, p)) < 1e-20f)) {
					return false;
				}
			}
		}
		return true;
	}

	void
	keep(bool of_results, const std::vector<int> &which)
	{
		Filter f = {of_results ? (int)which.size() : results, of_results ? inputs : (int)which.size(), size, {}, {}};
		f.w.resize((size_t)f.results * f.inputs * size * size);
		for (int r = 0; r < f.results; r++) {
			for (int i = 0; i < f.inputs; i++) {
				for (int p = 0; p < size * size; p++) {
					f.at(r, i, p) = at(of_results ? which[r] : r, of_results ? i : which[i], p);
				}
			}
			f.bias.push_back(bias[of_results ? which[r] : r]);
		}
		*this = std::move(f);
	}
};

NetImpl::NetImpl(const std::string &path, int side, size_t out_count)
{
	Graph g = read_graph(path);
	if (g.outputs.size() != 1 || g.nodes.empty() || g.nodes[0].in.empty()) {
		unknown("not one picture in and one result out");
	}

	// The layers and their pictures. A Relu is part of the layer before it when nothing else reads that one.
	std::map<std::string, int> picture = {{g.nodes[0].in[0], 0}}, readers;
	for (const Node &n : g.nodes) {
		for (const std::string &i : n.in) {
			readers[i]++;
		}
	}
	readers[g.outputs[0]]++;
	m_pictures.push_back({side, side, 1, false, -1});
	std::vector<Filter> filters; // by layer; empty for the others
	for (const Node &n : g.nodes) {
		if (n.in.empty() || n.out.size() != 1 || picture.count(n.in[0]) == 0) {
			unknown(n.kind + " of something else than a picture");
		}
		const int in = picture[n.in[0]];
		const Picture from = m_pictures[in];
		Layer l;
		l.in = in;
		Picture to = from;
		Filter f = {0, 0, 0, {}, {}};
		if (n.kind == "Relu") {
			if (!m_layers.empty() && m_layers.back().out == in && readers[n.in[0]] == 1 &&
			    (m_layers.back().kind == Layer::FILTER || m_layers.back().kind == Layer::ADD)) {
				m_layers.back().relu = true;
				picture[n.out[0]] = in;
				continue;
			}
			l.kind = Layer::RELU;
		} else if (n.kind == "Add") {
			if (n.in.size() != 2 || picture.count(n.in[1]) == 0) {
				unknown("Add of something else than two pictures");
			}
			l.kind = Layer::ADD;
			l.in2 = picture[n.in[1]];
			const Picture &b = m_pictures[l.in2];
			if (b.rows != from.rows || b.cols != from.cols || b.channels != from.channels) {
				unknown("Add of two sizes");
			}
		} else if (n.kind == "Conv" || n.kind == "MaxPool") {
			const auto pad = n.texts.find("auto_pad");
			l.size = (int)n.get("kernel_shape", 0, 0);
			l.step = (int)n.get("strides", 0, 1);
			l.edge = (int)n.get("pads", 0, 0);
			bool known = l.size >= 1 && l.size <= 3 && n.get("kernel_shape", 1, 0) == l.size && l.step >= 1 &&
			             n.get("strides", 1, 1) == l.step && l.edge >= 0 && l.edge < l.size && n.get("dilations", 0, 1) == 1 &&
			             n.get("dilations", 1, 1) == 1 && n.get("group", 0, 1) == 1 && n.get("ceil_mode", 0, 0) == 0 &&
			             (pad == n.texts.end() || pad->second.empty() || pad->second == "NOTSET");
			for (size_t i = 1; i < 4; i++) {
				known = known && n.get("pads", i, 0) == l.edge;
			}
			if (!known || from.rows + 2 * l.edge < l.size || (n.kind == "MaxPool" && l.edge != 0)) {
				unknown("a " + n.kind + " of its own kind");
			}
			to.rows = (from.rows + 2 * l.edge - l.size) / l.step + 1;
			to.cols = (from.cols + 2 * l.edge - l.size) / l.step + 1;
			l.kind = n.kind == "Conv" ? Layer::FILTER : Layer::MOST;
			if (l.kind == Layer::FILTER) {
				const auto w = n.in.size() > 1 ? g.weights.find(n.in[1]) : g.weights.end();
				if (w == g.weights.end() || w->second.dims.size() != 4 || w->second.dims[1] != from.channels ||
				    w->second.dims[2] != l.size || w->second.dims[3] != l.size || w->second.dims[0] > k_most) {
					unknown("a Conv without fitting weights");
				}
				to.channels = (int)w->second.dims[0];
				f = {to.channels, from.channels, l.size, w->second.v, std::vector<float>((size_t)to.channels, 0.0f)};
				if (n.in.size() > 2) {
					const auto b = g.weights.find(n.in[2]);
					if (b == g.weights.end() || b->second.v.size() != f.bias.size()) {
						unknown("a Conv without fitting bias");
					}
					f.bias = b->second.v;
				}
			}
		} else {
			unknown(n.kind);
		}
		l.out = (int)m_pictures.size();
		picture[n.out[0]] = l.out;
		m_pictures.push_back(to);
		m_layers.push_back(l);
		filters.push_back(std::move(f));
	}
	if (picture.count(g.outputs[0]) == 0) {
		unknown("a result that isn't a picture");
	}
	m_result = picture[g.outputs[0]];
	const Picture &r = m_pictures[m_result];
	if ((size_t)r.rows * r.cols * r.channels != out_count) {
		unknown("a result of another size");
	}

	/*
	 * Channels that do nothing. Pictures that are added or passed on have the same channels: a channel goes from all of them when
	 * no filter reads it, or when it's zero in all: every filter that makes it has no weights and no bias above zero for it, and
	 * whoever reads it reads it after a Relu.
	 */
	std::vector<int> same(m_pictures.size());
	for (size_t i = 0; i < same.size(); i++) {
		same[i] = (int)i;
	}
	std::vector<bool> cut(m_pictures.size(), false); // never below zero
	const auto join = [&](int a, int b) {
		const int from = same[a], to = same[b];
		std::replace(same.begin(), same.end(), from, to);
	};
	for (const Layer &l : m_layers) {
		if (l.kind != Layer::FILTER) {
			join(l.in, l.out);
		}
		if (l.kind == Layer::ADD) {
			join(l.in2, l.out);
		}
		cut[l.out] = l.relu || l.kind == Layer::RELU || (l.kind == Layer::MOST && cut[l.in]);
	}
	for (size_t p = 0; p < m_pictures.size(); p++) {
		if (same[p] != (int)p) {
			continue;
		}
		const int channels = m_pictures[p].channels;
		m_channels += channels;
		std::vector<int> stay;
		bool read = false;
		for (const Layer &l : m_layers) {
			read = read || (l.kind == Layer::FILTER && same[l.in] == (int)p);
		}
		if (!read || same[m_result] == (int)p || same[0] == (int)p) {
			continue;
		}
		for (int c = 0; c < channels; c++) {
			bool unread = true, zero = true;
			for (size_t i = 0; i < m_layers.size(); i++) {
				const Layer &l = m_layers[i];
				if (l.kind != Layer::FILTER) {
					continue;
				}
				if (same[l.in] == (int)p) {
					unread = unread && filters[i].nothing(false, c);
					zero = zero && cut[l.in];
				}
				if (same[l.out] == (int)p) {
					zero = zero && filters[i].bias[c] <= 0 && filters[i].nothing(true, c);
				}
			}
			if (!unread && !zero) {
				stay.push_back(c);
			}
		}
		if (stay.empty() || (int)stay.size() == channels) {
			continue;
		}
		m_left_out += channels - (int)stay.size();
		for (size_t i = 0; i < m_layers.size(); i++) {
			if (m_layers[i].kind == Layer::FILTER && same[m_layers[i].out] == (int)p) {
				filters[i].keep(true, stay);
			}
			if (m_layers[i].kind == Layer::FILTER && same[m_layers[i].in] == (int)p) {
				filters[i].keep(false, stay);
			}
		}
		for (size_t q = 0; q < m_pictures.size(); q++) {
			if (same[q] == (int)p) {
				m_pictures[q].channels = (int)stay.size();
			}
		}
	}

	// The picture that comes in has one channel. With 15 empty ones beside it the first filter was a fifth of all multiplying.
	m_pictures[0].single = m_pictures[0].channels == 1 && m_result != 0;
	for (const Layer &l : m_layers) {
		m_pictures[0].single = m_pictures[0].single && (l.in != 0 || l.kind == Layer::FILTER) && (l.kind != Layer::ADD || l.in2 != 0);
	}

	// The weights, in the order and form they are multiplied in.
	size_t total = 0;
	for (Layer &l : m_layers) {
		if (l.kind != Layer::FILTER) {
			continue;
		}
		const Picture &pi = m_pictures[l.in], &po = m_pictures[l.out];
		const size_t ci = pi.wide(), co = po.wide();
		// Tiles of 4 for the bigger pictures; a 6 x 6 one has too few of them for so many weights.
		l.tile = l.size != 3 || l.step != 1 || l.edge != 1 || pi.channels < 16 ? 0 : po.rows >= 8 && po.cols >= 8 ? 4 : 2;
		const size_t parts = l.tile == 0 ? (size_t)l.size * l.size : (size_t)(l.tile + 2) * (l.tile + 2);
		l.shared = l.tile != 0 && parts * ci * co * sizeof(float) >= k_shared;
		l.weights = total;
		total += parts * ci * co;
		l.bias = total;
		total += co;
		const int t = l.tile == 0 ? 1 : l.tile, e = l.tile == 0 ? 2 * l.edge : 2;
		m_edged = std::max(m_edged, (size_t)((pi.rows + t - 1) / t * t + e) * ((pi.cols + t - 1) / t * t + e) * ci);
		m_before = std::max(m_before, parts * k_tiles * ci);
		m_after = std::max(m_after, parts * k_tiles * co);
		if (l.shared) {
			m_shared_before = std::max(m_shared_before, parts * tiles(l) * ci);
			m_shared_after = std::max(m_shared_after, parts * tiles(l) * co);
		}
	}
	m_weights = Floats(total);
	for (size_t i = 0; i < m_layers.size(); i++) {
		const Layer &l = m_layers[i];
		if (l.kind != Layer::FILTER) {
			continue;
		}
		Filter &f = filters[i];
		const int ci = m_pictures[l.in].wide(), P = l.tile + 2, parts = l.tile == 0 ? l.size * l.size : P * P;
		float *w = m_weights.get() + l.weights;
		std::copy(f.bias.begin(), f.bias.end(), m_weights.get() + l.bias);
		const double *k = l.tile == 4 ? &k_filter4[0][0] : &k_filter2[0][0];
		const size_t strip = (size_t)(l.tile == 0 ? parts : 1) * ci * k_wide, part = (size_t)ci * m_pictures[l.out].wide();
		for (int r = 0; r < f.results; r++) {
			for (int c = 0; c < f.inputs; c++) {
				for (int p = 0; p < parts; p++) {
					if (l.tile == 0) {
						w[r / k_wide * strip + ((size_t)p * ci + c) * k_wide + r % k_wide] = f.at(r, c, p);
						continue;
					}
					double s = 0;
					for (int q = 0; q < 9; q++) {
						s += k[p / P * 3 + q / 3] * k[p % P * 3 + q % 3] * f.at(r, c, q);
					}
					w[p * part + r / k_wide * strip + (size_t)c * k_wide + r % k_wide] = (float)s;
				}
			}
		}
	}

	// Which buffer each picture is in: a free one that's nearest in size.
	std::vector<size_t> last(m_pictures.size(), 0);
	for (size_t i = 0; i < m_layers.size(); i++) {
		last[m_layers[i].in] = i;
		if (m_layers[i].kind == Layer::ADD) {
			last[m_layers[i].in2] = i;
		}
	}
	last[m_result] = m_layers.size();
	std::vector<bool> used;
	const auto place = [&](int p) {
		const size_t need = (size_t)m_pictures[p].rows * m_pictures[p].cols * m_pictures[p].wide();
		int best = -1;
		for (size_t b = 0; b < m_buffers.size(); b++) {
			if (!used[b] && m_buffers[b] >= need && (best < 0 || m_buffers[b] < m_buffers[best])) {
				best = (int)b;
			}
		}
		if (best < 0) {
			best = (int)m_buffers.size();
			m_buffers.push_back(need);
			used.push_back(false);
		}
		used[best] = true;
		m_pictures[p].buffer = best;
	};
	place(0);
	for (size_t i = 0; i < m_layers.size(); i++) {
		place(m_layers[i].out);
		for (size_t p = 0; p < m_pictures.size(); p++) {
			if (last[p] == i && m_pictures[p].buffer >= 0) {
				used[m_pictures[p].buffer] = false;
			}
		}
	}
}

void
NetImpl::put_in(const float *in, ScratchImpl &s) const
{
	const Picture &p = m_pictures[0];
	const int wide = p.wide();
	float *to = buffer(s, p);
	if (wide == 1) {
		memcpy(to, in, (size_t)p.rows * p.cols * sizeof(float));
		return;
	}
	for (int i = 0; i < p.rows * p.cols; i++) {
		float *d = to + (size_t)i * wide;
		memset(d, 0, (size_t)wide * sizeof(float));
		d[0] = in[i];
	}
}

void
NetImpl::take_out(float *out, ScratchImpl &s) const
{
	const Picture &r = m_pictures[m_result];
	const float *res = buffer(s, r);
	for (int c = 0; c < r.channels; c++) {
		for (int i = 0; i < r.rows * r.cols; i++) {
			*out++ = res[(size_t)i * r.wide() + c];
		}
	}
}

void
NetImpl::layer(const Layer &l, ScratchImpl &s) const
{
	const Picture &pi = m_pictures[l.in], &po = m_pictures[l.out];
	const float *from = buffer(s, pi), *w = m_weights.get() + l.weights, *bias = m_weights.get() + l.bias;
	float *to = buffer(s, po);
	const size_t n = (size_t)po.rows * po.cols * po.wide();
	switch (l.kind) {
	case Layer::FILTER:
		if (l.tile == 4) {
			winograd<4, 6, k_in4, k_out4>(pi, po, from, to, w, bias, l.relu, s);
		} else if (l.tile == 2) {
			winograd<2, 4, k_in2, k_out2>(pi, po, from, to, w, bias, l.relu, s);
		} else {
			plain(l, pi, po, from, to, w, bias, s);
		}
		break;
	case Layer::RELU: relu_of(from, to, n); break;
	case Layer::ADD: add(from, buffer(s, m_pictures[l.in2]), to, n, l.relu); break;
	case Layer::MOST: most(l, pi, po, from, to); break;
	}
}

void
NetImpl::run(const float *in, float *out, Scratch &scratch) const
{
	ScratchImpl &s = static_cast<ScratchImpl &>(scratch);
	put_in(in, s);
	for (const Layer &l : m_layers) {
		layer(l, s);
	}
	take_out(out, s);
}

//! Of a shared layer what each picture has for itself: its parts, or (@p last) its result out of them.
void
NetImpl::own_part(const Layer &l, RoundImpl &r, int picture, bool last) const
{
	ScratchImpl &s = static_cast<ScratchImpl &>(*r.scratch[picture]);
	const Picture &pi = m_pictures[l.in], &po = m_pictures[l.out];
	const int n = tiles(l), at = picture * n, all = r.n * n, across = (po.cols + l.tile - 1) / l.tile, cols = across * l.tile + 2;
	if (last) {
		const float *bias = m_weights.get() + l.bias;
		float *out = buffer(s, po);
		if (l.tile == 4) {
			from_parts<4, 6, k_out4>(r.after.get(), at, all, po, across, 0, n, out, bias, l.relu);
		} else {
			from_parts<2, 4, k_out2>(r.after.get(), at, all, po, across, 0, n, out, bias, l.relu);
		}
		return;
	}
	with_edge(pi, buffer(s, pi), 1, n / across * l.tile + 2, cols, s.edged.get());
	if (l.tile == 4) {
		to_parts<4, 6, k_in4>(s.edged.get(), cols, pi.wide(), across, 0, n, r.before.get(), at, all);
	} else {
		to_parts<2, 4, k_in2>(s.edged.get(), cols, pi.wide(), across, 0, n, r.before.get(), at, all);
	}
}

void
NetImpl::begin(Round &round, int n, const float *const *in, float *const *out) const
{
	RoundImpl &r = static_cast<RoundImpl &>(round);
	if (n < 1 || n > r.most) {
		throw std::runtime_error("too many pictures at once");
	}
	r.n = n;
	r.in = in;
	r.out = out;
	for (size_t i = 0; i < m_layers.size() * 2 + 1; i++) {
		r.steps[i].next = 0;
		r.steps[i].done = 0;
	}
}

/*!
 * Every thread goes through the same steps and takes what is still to do of each: by turns whole pictures (up to the next shared
 * layer) and parts of a shared layer. A step begins when the one before is finished, so nobody waits for a thread that is late to
 * come, only for what one has begun.
 */
void
NetImpl::work(Round &round, const std::function<void(int)> &first) const
{
	RoundImpl &r = static_cast<RoundImpl &>(round);
	int step = 0;
	const auto share = [&](int count, const auto &job) {
		RoundImpl::Step &s = r.steps[step++];
		for (int i; (i = s.next.fetch_add(1, std::memory_order_relaxed)) < count;) {
			job(i);
			s.done.fetch_add(1, std::memory_order_release);
		}
		for (int spins = 0; s.done.load(std::memory_order_acquire) < count; spins++) {
			if (spins < 2000) {
				_mm_pause();
			} else {
				sched_yield(); // the one it waits for may not have a processor
			}
		}
	};
	const Layer *shared = nullptr; // the shared layer just multiplied: its results are still in parts
	for (size_t i = 0; i <= m_layers.size();) {
		size_t to = i;
		while (to < m_layers.size() && !m_layers[to].shared) {
			to++;
		}
		share(r.n, [&](int picture) {
			ScratchImpl &s = static_cast<ScratchImpl &>(*r.scratch[picture]);
			if (i == 0) {
				first(picture);
				put_in(r.in[picture], s);
			}
			if (shared != nullptr) {
				own_part(*shared, r, picture, true);
			}
			for (size_t k = i; k < to; k++) {
				layer(m_layers[k], s);
			}
			if (to < m_layers.size()) {
				own_part(m_layers[to], r, picture, false);
			} else {
				take_out(r.out[picture], s);
			}
		});
		if (to == m_layers.size()) {
			return;
		}
		shared = &m_layers[to];
		const int ci = m_pictures[shared->in].wide(), co = m_pictures[shared->out].wide(), all = r.n * tiles(*shared);
		const float *w = m_weights.get() + shared->weights;
		share((shared->tile + 2) * (shared->tile + 2), [&](int p) {
			multiply(r.before.get() + (size_t)p * all * ci, ci, w + (size_t)p * ci * co, r.after.get() + (size_t)p * all * co, co, all, ci, co);
		});
		i = to + 1;
	}
}

} // namespace

std::unique_ptr<PictureNet>
PictureNet::load(const std::string &path, int side, size_t out_count, std::string &why)
{
	if (!__builtin_cpu_supports("avx2") || !__builtin_cpu_supports("fma")) {
		why = "this processor has no AVX2 and FMA";
		return nullptr;
	}
	try {
		return std::unique_ptr<PictureNet>(new NetImpl(path, side, out_count));
	} catch (const std::exception &e) {
		why = e.what();
		return nullptr;
	}
}

} // namespace psvr2_ut

#else

namespace psvr2_ut {

std::unique_ptr<PictureNet>
PictureNet::load(const std::string &, int, size_t, std::string &why)
{
	why = "only for x86-64 processors";
	return nullptr;
}

} // namespace psvr2_ut

#endif
