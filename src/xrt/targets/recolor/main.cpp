// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  psvr2-recolor: guesses the colours of the camera pictures for monado-service. Started by it, ends with it.
 */
#include "recolor_room.hpp"

// ONNX Runtime is loaded at start (load_runtime), not linked: Microsoft's package that DriverKit installs, whatever
// version the distribution has.
#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
#undef ORT_API_MANUAL_INIT

#include <algorithm>
#include <cmath>
#include <chrono>
#include <ctime>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <stdexcept>
#include <string>
#include <unordered_map>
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

/*!
 * Where DriverKit's Install dependencies puts what recolor needs (RECOLOR_DIR overrides it): Microsoft's ONNX Runtime
 * package in onnxruntime/, its WebGPU plugin in webgpu/, the model in model/.
 */
std::string
recolor_dir()
{
	if (const char *d = getenv("RECOLOR_DIR")) {
		return d;
	}
	const char *home = getenv("HOME");
	return std::string(home ? home : "") + "/.local/share/PSVR2-DriverKit/recolor";
}

/*!
 * Loads ONNX Runtime (RECOLOR_ORT, default the installed package's library) and initialises the C++ API with it.
 * The headers the helper was built with must not be newer than the library (ORT_API_VERSION).
 */
bool
load_runtime()
{
	const char *given = getenv("RECOLOR_ORT");
	const std::string path = given ? given : recolor_dir() + "/onnxruntime/lib/libonnxruntime.so.1.32.0";
	void *lib = dlopen(path.c_str(), RTLD_NOW | RTLD_GLOBAL);
	if (lib == nullptr) {
		fprintf(stderr, "recolor: can't load ONNX Runtime %s: %s (DriverKit: Install dependencies with Recolor ticked)\n",
		        path.c_str(), dlerror());
		return false;
	}
	using GetApiBase = const OrtApiBase *(*)();
	auto get = (GetApiBase)dlsym(lib, "OrtGetApiBase");
	const OrtApi *api = get != nullptr ? get()->GetApi(ORT_API_VERSION) : nullptr;
	if (api == nullptr) {
		fprintf(stderr, "recolor: %s is too old for this helper (needs API version %d)\n", path.c_str(), ORT_API_VERSION);
		return false;
	}
	Ort::InitApi(api);
	fprintf(stderr, "recolor: ONNX Runtime %s (%s)\n", get()->GetVersionString(), path.c_str());
	return true;
}

/*!
 * The model on the GPU, through ONNX Runtime's WebGPU plugin (RECOLOR_WEBGPU, default the installed one): Vulkan
 * underneath, so any GPU with a Vulkan driver (AMD, Intel, NVIDIA). RECOLOR_EP=cuda: CUDA instead, for testing on
 * NVIDIA (needs a CUDA build of ONNX Runtime at RECOLOR_ORT). No GPU: throws, there's no slow version.
 */
struct Model
{
	Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "recolor"};
	Ort::Session session{nullptr};
	std::vector<float> in = std::vector<float>(6 * recolor::PIXELS, 0.4f);
	std::vector<float> out = std::vector<float>(4 * recolor::PIXELS);
	/*
	 * WebGPU: the model's input and output stay in GPU buffers, the guess is replayed from a graph capture (its 786
	 * GPU jobs recorded once) and validation is off. On an RTX 5080 (2026-12-08, the same answer as the CPU to 0.0004)
	 * a guess took 19.5 ms instead of 23.0, and the CPU's part of it 1.5 ms instead of ~23 (it waited for every job).
	 * Graph capture replays the same buffers, so the picture is copied into the same input tensor each time.
	 */
	bool on_gpu = false;
	bool registered = false;
	Ort::Allocator gpu_alloc{nullptr};
	Ort::Value cpu_in{nullptr}, cpu_out{nullptr}, gpu_in{nullptr}, gpu_out{nullptr};
	Ort::IoBinding binding{nullptr};

	explicit Model(const char *path, bool cpu_only = false)
	{
		Ort::SessionOptions so;
		so.SetIntraOpNumThreads(1);
		so.AddConfigEntry("session.intra_op.allow_spinning", "0");
		const char *ep = getenv("RECOLOR_EP");
		std::vector<Ort::ConstEpDevice> gpus;
		if (cpu_only) {
			// The reference for --check: ONNX Runtime's CPU code.
		} else if (ep != nullptr && strcmp(ep, "cuda") == 0) {
			// Arch's onnxruntime-cuda doesn't link it itself.
			dlopen("libcudnn.so.9", RTLD_NOW | RTLD_GLOBAL);
			OrtCUDAProviderOptionsV2 *cu = nullptr;
			Ort::ThrowOnError(Ort::GetApi().CreateCUDAProviderOptions(&cu));
			const char *k[] = {"arena_extend_strategy"}, *v[] = {"kSameAsRequested"};
			Ort::ThrowOnError(Ort::GetApi().UpdateCUDAProviderOptions(cu, k, v, 1));
			so.AppendExecutionProvider_CUDA_V2(*cu);
			Ort::GetApi().ReleaseCUDAProviderOptions(cu);
			fprintf(stderr, "recolor: the model on CUDA (RECOLOR_EP=cuda)\n");
		} else {
			const char *given = getenv("RECOLOR_WEBGPU");
			const std::string plugin =
			    given ? given : recolor_dir() + "/webgpu/libonnxruntime_providers_webgpu.so";
			env.RegisterExecutionProviderLibrary("webgpu", plugin);
			registered = true;
			for (const Ort::ConstEpDevice &d : env.GetEpDevices()) {
				if (strcmp(d.EpName(), "WebGpuExecutionProvider") == 0 &&
				    d.Device().Type() == OrtHardwareDeviceType_GPU) {
					gpus.push_back(d);
				}
			}
			if (gpus.empty()) {
				throw std::runtime_error("the WebGPU plugin found no GPU (" + plugin + ")");
			}
			// Nothing of the model on the CPU behind our back: a step WebGPU can't run fails here instead.
			so.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
			so.AppendExecutionProvider_V2(env, {gpus.front()},
			                              std::unordered_map<std::string, std::string>{
			                                  {"enableGraphCapture", "1"}, {"validationMode", "disabled"}});
			on_gpu = true;
			fprintf(stderr, "recolor: the model on the GPU through WebGPU (%s, PCI vendor 0x%04x)\n", plugin.c_str(),
			        gpus.front().Device().VendorId());
		}
		session = Ort::Session(env, path, so);
		const int64_t is[] = {2, 3, recolor::N, recolor::N}, os[] = {2, 2, recolor::N, recolor::N};
		auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
		cpu_in = Ort::Value::CreateTensor<float>(mem, in.data(), in.size(), is, 4);
		cpu_out = Ort::Value::CreateTensor<float>(mem, out.data(), out.size(), os, 4);
		if (on_gpu) {
			gpu_alloc = Ort::Allocator(session, gpus.front().GetMemoryInfo(OrtDeviceMemoryType_DEFAULT));
			gpu_in = Ort::Value::CreateTensor(gpu_alloc, is, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
			gpu_out = Ort::Value::CreateTensor(gpu_alloc, os, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT);
			binding = Ort::IoBinding(session);
			binding.BindInput("input", gpu_in);
			binding.BindOutput("output", gpu_out);
		}
		for (int i = 0; i < 5; i++) {
			run(); // the first ones are slow (and the first on WebGPU records the graph)
		}
	}

	~Model()
	{
		// Everything of the session before the plugin goes, and the plugin before the environment: left to the
		// destructors' order, ONNX Runtime freed something twice on exit with the WebGPU plugin loaded (2026-12-08).
		binding = Ort::IoBinding{nullptr};
		gpu_in = Ort::Value{nullptr};
		gpu_out = Ort::Value{nullptr};
		gpu_alloc = Ort::Allocator{nullptr};
		session = Ort::Session{nullptr};
		if (registered) {
			env.UnregisterExecutionProviderLibrary("webgpu");
		}
	}

	Model(const Model &) = delete;
	Model &
	operator=(const Model &) = delete;

	//! One guess from @ref in (both eyes) into @ref out.
	void
	run()
	{
		if (on_gpu) {
			Ort::Status st = env.CopyTensor(cpu_in, gpu_in, nullptr);
			if (!st.IsOK()) {
				throw std::runtime_error("copying the picture to the GPU: " + st.GetErrorMessage());
			}
			session.Run(Ort::RunOptions{nullptr}, binding);
			st = env.CopyTensor(gpu_out, cpu_out, nullptr);
			if (!st.IsOK()) {
				throw std::runtime_error("reading the guess back: " + st.GetErrorMessage());
			}
			return;
		}
		const char *n[] = {"input"}, *m[] = {"output"};
		session.Run(Ort::RunOptions{nullptr}, n, &cpu_in, 1, m, &cpu_out, 1);
	}
};

/*!
 * psvr2-recolor --check [model]: the installed runtime, WebGPU plugin and model on the GPU, against ONNX Runtime's
 * CPU code on the same picture (a test pattern): the largest difference and the time a guess takes. For DriverKit and
 * for testing; exit 0 when the GPU's answer matches.
 */
int
run_check(const char *model_path)
{
	if (!load_runtime()) {
		return 4;
	}
	try {
		Model gpu(model_path);
		Model cpu(model_path, true);
		for (size_t i = 0; i < gpu.in.size(); i++) {
			// Smooth shapes and fine detail, the same in all three channels as the camera's grey picture.
			const size_t px = i % recolor::PIXELS;
			const float x = (float)(px % recolor::N) / recolor::N, y = (float)(px / recolor::N) / recolor::N;
			gpu.in[i] = cpu.in[i] = 0.5f + 0.3f * sinf(9 * x + 4 * y) * cosf(7 * y) + 0.1f * sinf(80 * x * y);
		}
		cpu.run();
		std::vector<double> ms;
		timespec c0, c1;
		clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0);
		for (int k = 0; k < 30; k++) {
			const auto t = Clock::now();
			gpu.run();
			ms.push_back(since(t));
		}
		clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1);
		const double cpu_ms = ((c1.tv_sec - c0.tv_sec) * 1e3 + (c1.tv_nsec - c0.tv_nsec) / 1e6) / 30;
		std::sort(ms.begin(), ms.end());
		double worst = 0, mean_abs = 0;
		for (size_t i = 0; i < gpu.out.size(); i++) {
			worst = std::max(worst, (double)std::fabs(gpu.out[i] - cpu.out[i]));
			mean_abs += std::fabs(cpu.out[i]);
		}
		mean_abs /= gpu.out.size();
		const bool ok = worst <= 0.01 * std::max(1.0, mean_abs);
		printf("recolor check: %s: a guess (both eyes) %.1f ms on the GPU (median of 30), %.1f ms of CPU time; largest "
		       "difference to the CPU %.4f (outputs' mean size %.2f): %s\n",
		       model_path, ms[ms.size() / 2], cpu_ms, worst, mean_abs, ok ? "OK" : "WRONG (the GPU's answer differs)");
		return ok ? 0 : 5;
	} catch (const std::exception &e) {
		printf("recolor check: failed: %s\n", e.what());
		return 6;
	}
}

} // namespace

int
main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "--check") == 0) {
		const char *given = getenv("RECOLOR_MODEL");
		const std::string path = argc > 2 ? argv[2] : given ? given : recolor_dir() + "/model/ddcolor-tiny-256-b2.onnx";
		return run_check(path.c_str());
	}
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
	const char *given = getenv("RECOLOR_MODEL");
	const std::string path = given ? given : recolor_dir() + "/model/ddcolor-tiny-256-b2.onnx";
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
			if (!load_runtime()) {
				return 4;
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
		room.styled = getenv("RECOLOR_LOOK") == nullptr || atoi(getenv("RECOLOR_LOOK")) != 0;
		if (const char *k = getenv("RECOLOR_STEADY")) {
			room.steady = std::clamp((float)atof(k), 0.0f, 0.95f);
		}
		fprintf(stderr, "recolor: settings NEED=%g COLOUR=%g BRIGHT=%g LOOK=%d STEADY=%g\n", room.need, room.colour,
		        room.bright, (int)room.styled, room.steady);
		__atomic_store_n(&s->ready, 1, __ATOMIC_RELEASE);
		uint32_t reset = __atomic_load_n(&s->reset, __ATOMIC_ACQUIRE);
		float q[4] = {};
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
			// Every picture sent gets a guess: the whole picture's colour comes from the newest one. What's locked in the
			// room only steadies it.
			room.look(*s);
			room.input(in);
			if (fake) {
				for (size_t i = 0; i < out.size(); i++) {
					const bool a = (i / recolor::PIXELS) % 2 == 0;
					out[i] = a && (int)(i % recolor::N) < recolor::N / 2 ? 40.0f : 0.0f;
				}
			} else {
				// Into the model's own buffers (the GPU path copies from them, their address can't change).
				std::copy(in.begin(), in.end(), model->in.begin());
				model->run();
				std::copy(model->out.begin(), model->out.end(), out.begin());
			}
			room.add(out);
			__atomic_add_fetch(&s->runs, 1, __ATOMIC_RELAXED);
			room.style(since(t0));
			const uint32_t count = s->count + 1;
			recolor_map &m = s->map[count & 1];
			room.publish(m);
			room.live(out, *s, m);
			m.ms = (float)since(t);
			__atomic_store_n(&s->count, count, __ATOMIC_RELEASE);
			__atomic_store_n(&s->busy, 0, __ATOMIC_RELEASE);
		}
	} catch (const std::exception &e) {
		fprintf(stderr, "recolor: %s\n", e.what());
		return 4;
	}
	return 0;
}
