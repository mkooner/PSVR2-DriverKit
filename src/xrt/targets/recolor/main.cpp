// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-recolor: guesses the colours of the camera pictures for monado-service. Started by it, ends with it.
 */
#include "recolor_room.hpp"

#include <onnxruntime_cxx_api.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {

using Clock = std::chrono::steady_clock;

double
since(Clock::time_point t)
{
	return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

//! The model on the GPU. No CUDA: throws, there's no slow version.
struct Model
{
	Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "recolor"};
	Ort::Session session{nullptr};
	std::vector<float> in = std::vector<float>(6 * recolor::PIXELS, 0.4f);
	std::vector<float> out = std::vector<float>(4 * recolor::PIXELS);

	explicit Model(const char *path)
	{
		// Arch's onnxruntime-cuda doesn't link it itself.
		dlopen("libcudnn.so.9", RTLD_NOW | RTLD_GLOBAL);
		Ort::SessionOptions so;
		so.SetIntraOpNumThreads(1);
		so.AddConfigEntry("session.intra_op.allow_spinning", "0");
		OrtCUDAProviderOptionsV2 *cu = nullptr;
		Ort::ThrowOnError(Ort::GetApi().CreateCUDAProviderOptions(&cu));
		const char *k[] = {"arena_extend_strategy"}, *v[] = {"kSameAsRequested"};
		Ort::ThrowOnError(Ort::GetApi().UpdateCUDAProviderOptions(cu, k, v, 1));
		so.AppendExecutionProvider_CUDA_V2(*cu);
		Ort::GetApi().ReleaseCUDAProviderOptions(cu);
		session = Ort::Session(env, path, so);
		for (int i = 0; i < 5; i++) {
			run(); // the first ones are slow
		}
	}

	void
	run()
	{
		const int64_t is[] = {2, 3, recolor::N, recolor::N}, os[] = {2, 2, recolor::N, recolor::N};
		auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
		auto ti = Ort::Value::CreateTensor<float>(mem, in.data(), in.size(), is, 4);
		auto to = Ort::Value::CreateTensor<float>(mem, out.data(), out.size(), os, 4);
		const char *n[] = {"input"}, *m[] = {"output"};
		session.Run(Ort::RunOptions{nullptr}, n, &ti, 1, m, &to, 1);
	}
};

} // namespace

int
main(int argc, char **argv)
{
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	if (argc > 1 && getppid() != atoi(argv[1])) {
		return 0;
	}
	setpriority(PRIO_PROCESS, 0, 5);
	auto *s = (recolor_shm *)mmap(nullptr, sizeof(recolor_shm), PROT_READ | PROT_WRITE, MAP_SHARED, RECOLOR_SHM_FD, 0);
	if (s == MAP_FAILED || s->magic != RECOLOR_MAGIC) {
		fprintf(stderr, "recolor: started by monado-service only\n");
		return 2;
	}
	const char *given = getenv("RECOLOR_MODEL"), *home = getenv("HOME");
	const std::string path =
	    given ? given : std::string(home ? home : "") + "/.local/share/monado/recolor/ddcolor-tiny-256-b2-fp16.onnx";
	const bool fake = getenv("RECOLOR_FAKE") != nullptr; // tests: no model, a red left half, the rest grey
	const float angle = (float)(M_PI * 150 / 180);       // what the driver's pictures cover
	try {
		std::unique_ptr<Model> model;
		std::vector<float> in, out(4 * recolor::PIXELS);
		const auto t0 = Clock::now();
		if (!fake) {
			if (access(path.c_str(), R_OK) != 0) {
				fprintf(stderr, "recolor: no model at %s (RECOLOR_MODEL)\n", path.c_str());
				return 3;
			}
			model = std::make_unique<Model>(path.c_str());
		}
		fprintf(stderr, "recolor: ready after %.1f s (%s)\n", since(t0) / 1000, fake ? "fake" : path.c_str());
		recolor::Room room;
		room.angle = angle;
		if (const char *k = getenv("RECOLOR_NEED")) {
			room.need = std::clamp((float)atof(k), 1.0f, 1000.0f);
		}
		if (const char *k = getenv("RECOLOR_COLOUR")) {
			room.colour = std::clamp((float)atof(k), 0.0f, 60.0f);
		}
		if (const char *k = getenv("RECOLOR_BRIGHT")) {
			room.bright = std::clamp((float)atof(k), 0.1f, 0.9f);
		}
		if (const char *k = getenv("RECOLOR_REST")) {
			room.rest = std::clamp((float)atof(k), 0.0f, 60.0f);
		}
		if (const char *k = getenv("RECOLOR_SOFT")) {
			room.soft = std::clamp((float)atof(k), 0.0f, 3600.0f);
		}
		if (const char *k = getenv("RECOLOR_GAIN")) {
			room.most_gain = std::clamp((float)atof(k), 0.5f, 10.0f);
		}
		room.styled = getenv("RECOLOR_LOOK") == nullptr || atoi(getenv("RECOLOR_LOOK")) != 0;
		fprintf(stderr, "recolor: settings NEED=%g COLOUR=%g BRIGHT=%g LOOK=%d REST=%g SOFT=%g GAIN=%g\n", room.need, room.colour, room.bright,
		        (int)room.styled, room.rest, room.soft, room.most_gain);
		__atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
		uint32_t reset = __atomic_load_n(&s->reset, __ATOMIC_ACQUIRE);
		float q[4] = {};
		int unchanged = 0;
		uint64_t n;
		while (read(RECOLOR_EVENT_FD, &n, sizeof(n)) == sizeof(n)) {
			if (__atomic_load_n(&s->busy, __ATOMIC_ACQUIRE) == 0) {
				continue;
			}
			const auto t = Clock::now();
			const uint32_t r = __atomic_load_n(&s->reset, __ATOMIC_ACQUIRE);
			// Turned by more than 30 degrees from one picture to the next: the room was moved, not the head.
			const float dot = fabsf(q[0] * s->q[0][0] + q[1] * s->q[0][1] + q[2] * s->q[0][2] + q[3] * s->q[0][3]);
			if (r != reset || (dot > 0 && dot < 0.966f)) {
				fprintf(stderr, "recolor: the room starts over\n");
				room.forget();
				reset = r;
			}
			memcpy(q, s->q[0], sizeof(q));
			// What's locked is still learned from, slowly.
			const bool open = room.look(*s);
			const bool learn = (open || room.soft > 0) && room.due(since(t0));
			if (learn) {
				room.input(in);
				if (fake) {
					for (size_t i = 0; i < out.size(); i++) {
						const bool a = (i / recolor::PIXELS) % 2 == 0;
						out[i] = a && (int)(i % recolor::N) < recolor::N / 2 ? 40.0f : 0.0f;
					}
				} else {
					model->in = in;
					model->run();
					out = model->out;
				}
				room.add(out);
				__atomic_add_fetch(&s->runs, 1, __ATOMIC_RELAXED);
			}
			unchanged = learn ? 0 : unchanged + 1;
			// Once it's learned only the brightness is followed, now and then.
			const bool styled = room.style(since(t0));
			if (learn || styled || unchanged % 15 == 1) {
				const uint32_t count = s->count + 1;
				recolor_map &m = s->map[count & 1];
				room.publish(m);
				m.ms = (float)since(t);
				__atomic_store_n(&s->count, count, __ATOMIC_RELEASE);
			}
			__atomic_store_n(&s->busy, 0, __ATOMIC_RELEASE);
		}
	} catch (const std::exception &e) {
		fprintf(stderr, "recolor: %s\n", e.what());
		return 4;
	}
	return 0;
}
