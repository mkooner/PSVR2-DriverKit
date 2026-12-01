// Times a model on CUDA through ONNX Runtime (input from and output to CPU memory, as over shared memory), and colours raw inputs.
#include <unistd.h>
#include <cstring>
#include <string>
// bench model.onnx runs [in.f32 out.f32]
#include <onnxruntime_cxx_api.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numeric>
#include <vector>
using clk = std::chrono::steady_clock;
static double ms(clk::time_point a) { return std::chrono::duration<double, std::milli>(clk::now() - a).count(); }
int main(int c, char **v)
{
	const bool pace = getenv("PACE_MS") != nullptr;
	const double pace_ms = pace ? atof(getenv("PACE_MS")) : 0;
	Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "b");
	Ort::SessionOptions so;
	so.SetIntraOpNumThreads(2);
	so.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
	OrtCUDAProviderOptionsV2 *cu = nullptr;
	Ort::ThrowOnError(Ort::GetApi().CreateCUDAProviderOptions(&cu));
	const char *k[] = {"arena_extend_strategy", "cudnn_conv_algo_search"}, *x[] = {"kSameAsRequested", "EXHAUSTIVE"};
	Ort::ThrowOnError(Ort::GetApi().UpdateCUDAProviderOptions(cu, k, x, 2));
	so.AppendExecutionProvider_CUDA_V2(*cu);
	auto t = clk::now();
	Ort::Session s(env, v[1], so);
	const double load = ms(t);
	auto shape = s.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
	auto oshape = s.GetOutputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
	size_t n = 1, m = 1;
	for (auto d : shape) n *= d;
	for (auto d : oshape) m *= d;
	std::vector<float> in(n, 0.4f), out(m);
	auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
	auto ti = Ort::Value::CreateTensor<float>(mem, in.data(), n, shape.data(), shape.size());
	auto to = Ort::Value::CreateTensor<float>(mem, out.data(), m, oshape.data(), oshape.size());
	const char *in_n[] = {"input"}, *out_n[] = {"output"};
	auto run = [&] { auto a = clk::now(); s.Run(Ort::RunOptions{nullptr}, in_n, &ti, 1, out_n, &to, 1); return ms(a); };
	const double first = run();
	if (c > 4) {
		std::ifstream f(v[3], std::ios::binary);
		std::ofstream o(v[4], std::ios::binary);
		int k = 0;
		while (f.read((char *)in.data(), n * 4)) { run(); o.write((char *)out.data(), m * 4); k++; }
		printf("%d coloured\n", k);
		return 0;
	}
	for (int i = 0; i < 30; i++) run();
	std::vector<double> d;
	for (int i = 0; i < atoi(v[2]); i++) {
		auto a = clk::now();
		d.push_back(run());
		while (pace && ms(a) < pace_ms) {}
	}
	std::sort(d.begin(), d.end());
	std::string smi = "nvidia-smi --query-compute-apps=pid,used_memory --format=csv,noheader | grep ^" + std::to_string(getpid());
	printf("%-34s load %5.0f first %5.0f | median %6.2f p95 %6.2f worst %6.2f ms | ", strrchr(v[1], '/') + 1, load, first,
	       d[d.size() / 2], d[d.size() * 95 / 100], d.back());
	fflush(stdout);
	if (system(smi.c_str()) != 0) printf("\n");
}
