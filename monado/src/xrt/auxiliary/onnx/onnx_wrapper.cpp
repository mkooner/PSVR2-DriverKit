// Copyright 2022, Collabora, Ltd.
// Copyright 2026, Beyley Cardellio
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  onnxruntime wrapper objects and functions.
 * @author Beyley Cardellio <ep1cm1n10n123@gmail.com>
 * @author Moshi Turner <moshiturner@protonmail.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup aux_onnxruntime
 */

#include "onnx_wrapper.hpp"

#ifdef _WIN32
#include "xrt/xrt_windows.h" // xrt_config_os.h (XRT_OS_WINDOWS) + Windows.h: LoadLibraryW, GetProcAddress
#else
#include <dlfcn.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>


namespace xrt::auxiliary::onnx {

/*
 * onnxruntime is loaded here, when the first model is opened, not linked: any installed version works.
 *
 * Every function this wrapper and Mercury call (CreateEnv, CreateSession, Run, CreateTensorWithDataAsOrtValue,
 * GetTensorMutableData, ...) is in onnxruntime's first C API version, and its OrtApi table only ever grows, so the
 * table of whatever version is installed has them. Linked directly instead, a build only loaded with the version it
 * was built against (2026-12-16: built on 1.29, "version `VERS_1.29.0' not found" once 1.32 was installed), and a
 * library that couldn't load at all (Arch's 1.32 needs protobuf 37, CachyOS had 36.2) failed the whole build and kept
 * monado-service from starting; now it only keeps hand tracking from starting, with the reason in the log.
 *
 * Looked for: libonnxruntime.so.1 (the name every 1.x release has) the normal way (the program's RPATH, the system's
 * library folders), then in the folder the build found it in (XRT_ONNXRUNTIME_LIBDIR), then libonnxruntime.so.
 * On Windows the same search with DLL names: onnxruntime.dll, then the build's folder (XRT_ONNXRUNTIME_LIBDIR). Before
 * them, by its full path, the one beside the program or DLL this code is in: in SteamVR that is our driver, the program is
 * SteamVR's, and by name Windows' own older onnxruntime.dll in System32 came first (1.17, 2026-12-24).
 */
namespace {

struct Loaded
{
	const OrtApi *api = nullptr;
	std::string error;
};

int
api_version_of(const char *version)
{
	// "1.32.0" -> 32: onnxruntime 1.N has C API version N.
	int major = 0, minor = 0;
	if (version == nullptr || sscanf(version, "%d.%d", &major, &minor) != 2 || major != 1) {
		return 0;
	}
	return minor;
}

#ifdef XRT_OS_WINDOWS
// Paths in char strings are in Windows' ANSI code page here (os_path_windows.hpp); LoadLibraryW and onnxruntime want wide.
static std::wstring
path_to_wide(const std::string &s)
{
	int n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, nullptr, 0);
	if (n <= 0) {
		return std::wstring();
	}
	std::vector<WCHAR> buf((size_t)n);
	MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, buf.data(), n);
	return std::wstring(buf.data());
}

//! onnxruntime.dll in the folder of the program or DLL this code is in; empty: Windows doesn't say where that is.
static std::wstring
beside_this_module()
{
	HMODULE self = nullptr;
	std::vector<WCHAR> path(32768);
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                        reinterpret_cast<LPCWSTR>(&beside_this_module), &self)) {
		return {};
	}
	const DWORD n = GetModuleFileNameW(self, path.data(), (DWORD)path.size());
	const std::wstring file(path.data(), n < path.size() ? n : 0);
	const size_t slash = file.find_last_of(L"\\/");
	return slash == std::wstring::npos ? std::wstring() : file.substr(0, slash + 1) + L"onnxruntime.dll";
}

static std::string
for_log(const std::wstring &w)
{
	std::vector<char> a(w.size() * 3 + 1);
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, a.data(), (int)a.size(), nullptr, nullptr);
	return a.data();
}

// Why the load failed, for the same "why" list the Linux path builds from dlerror().
static std::string
load_error_string()
{
	DWORD err = GetLastError();
	char *msg = nullptr;
	if (FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
	                   nullptr, err, 0, (LPSTR)&msg, 0, nullptr) == 0 ||
	    msg == nullptr) {
		return "error " + std::to_string(err);
	}
	std::string out(msg);
	LocalFree(msg);
	while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) {
		out.pop_back();
	}
	return out;
}
#endif

Loaded
load_onnxruntime(enum u_logging_level log_level)
{
	Loaded out;
	std::string tried;
	void *lib = nullptr;
	std::string from;

#ifdef XRT_OS_WINDOWS
	// Windows: the same fallback structure as Linux with DLL names — the plain name (the program's folder, PATH,
	// where a deployed onnxruntime.dll sits), then the folder the build found it in (XRT_ONNXRUNTIME_LIBDIR).
	// HMODULE is void*, so lib holds the module handle.
	std::vector<std::string> names = {"onnxruntime.dll"};
#ifdef XRT_ONNXRUNTIME_LIBDIR
	names.push_back(std::string(XRT_ONNXRUNTIME_LIBDIR) + "/onnxruntime.dll");
#endif

	const std::wstring beside = beside_this_module();
	if (!beside.empty()) {
		// What it needs itself is looked for in its folder too.
		lib = LoadLibraryExW(beside.c_str(), nullptr,
		                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
		if (lib != nullptr) {
			from = for_log(beside);
			names.clear();
		} else {
			tried += "\n\t" + for_log(beside) + ": " + load_error_string();
		}
	}
	for (const std::string &name : names) {
		const std::wstring wname = path_to_wide(name);
		lib = LoadLibraryW(wname.c_str());
		if (lib != nullptr) {
			from = name;
			break;
		}
		tried += "\n\t" + name + ": " + load_error_string();
	}
#else
	std::vector<std::string> names = {"libonnxruntime.so.1"};
#ifdef XRT_ONNXRUNTIME_LIBDIR
	names.push_back(std::string(XRT_ONNXRUNTIME_LIBDIR) + "/libonnxruntime.so.1");
#endif
	names.push_back("libonnxruntime.so");
#ifdef __APPLE__
	names = {"@rpath/libonnxruntime.1.dylib"};
#ifdef XRT_ONNXRUNTIME_LIBDIR
	names.push_back(std::string(XRT_ONNXRUNTIME_LIBDIR) + "/libonnxruntime.1.dylib");
#endif
#endif

	for (const std::string &name : names) {
		lib = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
		if (lib != nullptr) {
			from = name;
			break;
		}
		const char *why = dlerror();
		tried += "\n\t" + name + ": " + (why != nullptr ? why : "not loadable");
	}
#endif
	if (lib == nullptr) {
		out.error = "onnxruntime couldn't be loaded, hand tracking is off:" + tried;
		return out;
	}

	using GetApiBaseFn = const OrtApiBase *(*)();
#ifdef XRT_OS_WINDOWS
	// lib holds the HMODULE LoadLibraryW returned (it is declared void* so the Linux path is untouched).
	auto get_base = reinterpret_cast<GetApiBaseFn>(GetProcAddress((HMODULE)lib, "OrtGetApiBase"));
#else
	auto get_base = reinterpret_cast<GetApiBaseFn>(dlsym(lib, "OrtGetApiBase"));
#endif
	const OrtApiBase *base = get_base != nullptr ? get_base() : nullptr;
	if (base == nullptr) {
		out.error = "onnxruntime at " + from + " has no OrtGetApiBase, hand tracking is off";
		return out;
	}

	const char *version = base->GetVersionString();
	// The installed library's own API version, at most the one of the headers this was built with (their OrtApi
	// table has nothing newer).
	int want = api_version_of(version);
	if (want <= 0 || want > ORT_API_VERSION) {
		want = ORT_API_VERSION;
	}
	for (int v = want; v >= 1 && out.api == nullptr; v--) {
		out.api = base->GetApi(v);
		if (out.api != nullptr) {
			U_LOG_IFL_I(log_level, "onnxruntime %s loaded (%s), C API version %d", version != nullptr ? version : "?",
			            from.c_str(), v);
		}
	}
	if (out.api == nullptr) {
		out.error = "onnxruntime " + std::string(version != nullptr ? version : "?") + " at " + from +
		            " gave no C API table, hand tracking is off";
	}
	// The library stays loaded for the life of the process (sessions and tensors live in it).
	return out;
}

const OrtApi *
get_api(enum u_logging_level log_level)
{
	static std::once_flag once;
	static Loaded loaded;
	std::call_once(once, [&]() { loaded = load_onnxruntime(log_level); });
	if (loaded.api == nullptr) {
		U_LOG_IFL_E(log_level, "%s", loaded.error.c_str());
		throw Error(loaded.error);
	}
	return loaded.api;
}

} // namespace

OnnxWrapper::OnnxWrapper(enum u_logging_level log_level, std::string path, std::string env_name, int intra_op)
{
	this->log_level = log_level;

	this->api = get_api(log_level);
	OrtSessionOptions *opts = nullptr;

	ORT_SAFE(*this, CreateSessionOptions(&opts));

	ORT_SAFE(*this, SetSessionGraphOptimizationLevel(opts, ORT_ENABLE_ALL));
	ORT_SAFE(*this, SetIntraOpNumThreads(opts, intra_op));
	if (intra_op > 1) {
		// Its threads sleep between runs: by default they spin, which kept whole cores busy between camera pictures.
		ORT_SAFE(*this, AddSessionConfigEntry(opts, "session.intra_op.allow_spinning", "0"));
	}

	ORT_SAFE(*this, CreateEnv(ORT_LOGGING_LEVEL_FATAL, env_name.c_str(), &this->env));
	ORT_SAFE(*this, DisableTelemetryEvents(this->env));

	ORT_SAFE(*this, CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &this->meminfo));

#ifdef XRT_OS_WINDOWS
	// ORT's C API takes the model path as ORTCHAR_T, which is wchar_t on Windows
	// (onnxruntime_c_api.h; every other string parameter here — the env id, the config key/value — is plain
	// char in that header). ORT copies the path while creating the session, so a wide local is enough.
	const std::wstring wpath = path_to_wide(path);
	ORT_SAFE(*this, CreateSession(this->env, wpath.c_str(), opts, &this->session));
#else
	ORT_SAFE(*this, CreateSession(this->env, path.c_str(), opts, &this->session));
#endif

	if (this->session == nullptr) {
		throw std::runtime_error("Failed to create ONNX Runtime session");
	}

	this->api->ReleaseSessionOptions(opts);
}

OnnxWrapper::~OnnxWrapper()
{
	this->api->ReleaseMemoryInfo(this->meminfo);
	this->meminfo = nullptr;

	this->api->ReleaseSession(this->session);
	this->session = nullptr;

	this->api->ReleaseEnv(this->env);
	this->env = nullptr;

	this->api = nullptr;
}

}; // namespace xrt::auxiliary::onnx
