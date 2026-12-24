// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  UmeTrack's picture network, calculated by the driver itself: the same file and weights as onnxruntime reads.
 *
 * Nearly all of the hand tracking's processor time was this network in onnxruntime, which does its 3x3 filters the plain way.
 * Here they are done by Winograd's method (a quarter to under half of the multiplications), and channels that are always zero
 * or that nothing reads are left out. The result is the library's to within the rounding of single precision.
 *
 * @ingroup drv_psvr2
 */
#pragma once

#include <memory>
#include <string>

namespace psvr2_ut {

class PictureNet
{
public:
	//! What one calculation needs besides the weights: one for each thread.
	class Scratch
	{
	public:
		virtual ~Scratch() = default;
	};

	/*!
	 * @p path: a graph of convolutions, Relu, Add and MaxPool, one picture of 1 x @p side x @p side in, @p out_count numbers out.
	 * NULL when the graph or the processor (AVX2 and FMA) isn't one this can do, @p why says which: onnxruntime does it then.
	 */
	static std::unique_ptr<PictureNet>
	load(const std::string &path, int side, size_t out_count, std::string &why);

	virtual ~PictureNet() = default;

	virtual std::unique_ptr<Scratch>
	scratch() const = 0;

	//! One picture, on the calling thread. @p out as onnxruntime gives it: channel by channel.
	virtual void
	run(const float *in, float *out, Scratch &scratch) const = 0;

	//! How many channels were left out, of how many: for the log.
	virtual void
	left_out(int &channels, int &of) const = 0;
};

} // namespace psvr2_ut
