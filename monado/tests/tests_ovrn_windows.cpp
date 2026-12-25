// Copyright 2026, PSVR2-DriverKit contributors
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the Windows parts of the SteamVR driver: the display's EDID, OpenVR's struct layout, replacing a
 *         file, timers, and what is off on Windows. No headset, display or SteamVR is needed or touched.
 */
#include "ovrn_test_windows.hpp"

#include "openvr_driver.h"
#include "os/os_rename.h"
#include "ovrn_display_edid_windows.hpp"
#include "ovrn_ring_log.hpp"
#include "ovrn_room.hpp"
#include "ovrn_steamvr_check_windows.hpp"
#include "ovrn_timer_windows.hpp"
#include "util/u_file.h"

#include "catch_amalgamated.hpp"

#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace ovrn;

/*
 * OpenVR packs these to 4 on Linux and to 8 on Windows. Written out so that a change of the header or of the compiler's
 * packing shows here and not in SteamVR.
 */
static_assert(offsetof(vr::VREvent_t, data) == 16);
static_assert(alignof(vr::VREvent_t) == 8);
static_assert(offsetof(vr::VRControllerState001_t, ulButtonPressed) == 8);
static_assert(offsetof(vr::Compositor_FrameTiming, m_flSystemTimeInSeconds) % 8 == 0);
// Not packed by system: the same as on Linux.
static_assert(offsetof(vr::DriverPose_t, qWorldFromDriverRotation) == 8);
static_assert(offsetof(vr::CameraVideoStreamFrame_t, m_flReferenceCamSyncTime) == 56);

namespace {

void
checksum(std::vector<uint8_t> &e, size_t block)
{
	uint8_t sum = 0;
	for (size_t i = 0; i < 127; i++) {
		sum = (uint8_t)(sum + e[block * 128 + i]);
	}
	e[block * 128 + 127] = (uint8_t)(0 - sum);
}

//! 18 bytes with only what's read: a pixel clock and the size.
void
timing(uint8_t *t, uint32_t w, uint32_t h)
{
	t[0] = 1;
	t[2] = (uint8_t)w;
	t[4] = (uint8_t)((w >> 8) << 4);
	t[5] = (uint8_t)h;
	t[7] = (uint8_t)((h >> 8) << 4);
}

std::vector<uint8_t>
display(uint16_t vendor, uint16_t product, uint32_t w, uint32_t h, bool in_extension = false)
{
	std::vector<uint8_t> e(in_extension ? 256 : 128);
	for (int i = 1; i < 7; i++) {
		e[i] = 0xff;
	}
	e[8] = (uint8_t)vendor;
	e[9] = (uint8_t)(vendor >> 8);
	e[10] = (uint8_t)product;
	e[11] = (uint8_t)(product >> 8);
	if (in_extension) {
		e[126] = 1;
		e[128] = 0x02;
		e[130] = 4 + 8; // after 8 bytes of data blocks
		timing(&e[128 + 12], w, h);
		checksum(e, 1);
	} else {
		timing(&e[54], w, h);
	}
	checksum(e, 0);
	return e;
}

std::string
text(const std::string &path)
{
	std::ifstream f(path);
	return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

} // namespace

TEST_CASE("edid: the headset's numbers as SteamVR writes them")
{
	// The three letters S, N, Y in 5 bits each, big-endian in the EDID: 4D D9.
	std::vector<uint8_t> e = display(edid::kVendorSony, edid::kProductPsvr2, 4000, 2040);
	CHECK(e[8] == 0x4d);
	CHECK(e[9] == 0xd9);
	CHECK((((e[8] << 8 | e[9]) >> 10) & 31) + 'A' - 1 == 'S');
	CHECK((((e[8] << 8 | e[9]) >> 5) & 31) + 'A' - 1 == 'N');
	CHECK(((e[8] << 8 | e[9]) & 31) + 'A' - 1 == 'Y');
	edid::Ids ids;
	REQUIRE(edid::parse(e.data(), e.size(), &ids));
	CHECK(ids.vendor == 0xD94D);
	CHECK(ids.product == 0xC207);
	CHECK(ids.headset_size);
}

TEST_CASE("edid: what isn't one is refused")
{
	edid::Ids ids;
	std::vector<uint8_t> e = display(edid::kVendorSony, edid::kProductPsvr2, 4000, 2040);
	CHECK_FALSE(edid::parse(nullptr, 0, &ids));
	CHECK_FALSE(edid::parse(e.data(), 127, &ids));
	std::vector<uint8_t> wrong = e;
	wrong[20] ^= 1; // the checksum
	CHECK_FALSE(edid::parse(wrong.data(), wrong.size(), &ids));
	wrong = e;
	wrong[0] = 1; // the header, with a right checksum
	checksum(wrong, 0);
	CHECK_FALSE(edid::parse(wrong.data(), wrong.size(), &ids));
	// An extension that starts its timings past its end, or is cut off, isn't read past.
	std::vector<uint8_t> ext = display(edid::kVendorSony, 1, 4000, 2040, true);
	ext[130] = 250;
	CHECK(edid::parse(ext.data(), ext.size(), &ids));
	CHECK_FALSE(ids.headset_size);
	CHECK(edid::parse(ext.data(), 200, &ids));
}

TEST_CASE("edid: the headset among other displays, and none")
{
	const auto desk = display(0xAC10, 0xA0B1, 3840, 2160), tv = display(edid::kVendorSony, 0x1234, 3840, 2160);
	const auto known = display(edid::kVendorSony, edid::kProductPsvr2, 4000, 2040);
	const auto other = display(edid::kVendorSony, 0xC300, 4000, 2040, true); // another panel of the same size
	const auto fake = display(0xAC10, edid::kProductPsvr2, 4000, 2040);
	edid::Ids ids;
	CHECK_FALSE(edid::pick({}, &ids));
	CHECK_FALSE(edid::pick({desk, tv, fake}, &ids));
	REQUIRE(edid::pick({desk, tv, other}, &ids));
	CHECK(ids.product == 0xC300);
	REQUIRE(edid::pick({other, desk, known}, &ids));
	CHECK(ids.product == edid::kProductPsvr2);
}

TEST_CASE("edid: this PC's displays are read, and without a headset the known numbers are given")
{
	for (const std::vector<uint8_t> &e : edid::readAll(true)) {
		edid::Ids ids;
		CHECK(edid::parse(e.data(), e.size(), &ids));
	}
	std::string source;
	const edid::Ids ids = edid::headset(&source);
	CHECK(ids.vendor == edid::kVendorSony);
	CHECK(ids.product != 0);
	CHECK_FALSE(source.empty());
	WARN("Vid=0x" << std::hex << ids.vendor << " Pid=0x" << ids.product << " " << source);
}

TEST_CASE("a file is replaced by renaming another over it")
{
	char dir[] = "/tmp/ovrn-windows-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string from = std::string(dir) + "/new", to = std::string(dir) + "/old";
	std::ofstream(from) << "new";
	std::ofstream(to) << "old";
	CHECK(XRT_RENAME(from.c_str(), to.c_str()) == 0);
	CHECK(text(to) == "new");
	CHECK(access(from.c_str(), F_OK) != 0);
	CHECK(XRT_RENAME(from.c_str(), to.c_str()) != 0); // nothing to rename: the old one stays
	CHECK(text(to) == "new");
	unlink(to.c_str());
	rmdir(dir);
}

TEST_CASE("timers: sleeping to a 1 ms grid, and vrserver's own settings put back")
{
	PROCESS_POWER_THROTTLING_STATE before = {}, during = {}, after = {};
	before.Version = during.Version = after.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
	const auto read = [](PROCESS_POWER_THROTTLING_STATE *s) {
		return GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, s, sizeof(*s)) != 0;
	};
	const bool known = read(&before);
	TimerResolution timers;
	timers.begin();
	timers.begin(); // once is enough
	if (known) {
		REQUIRE(read(&during));
		CHECK((during.StateMask & PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION) == 0);
	}
	{
		SleepUntil sleep_until;
		const int64_t start = os_monotonic_get_ns();
		int early = 0;
		for (int i = 1; i <= 200; i++) {
			sleep_until(start + i * 1000000LL);
			early += os_monotonic_get_ns() < start + i * 1000000LL ? 1 : 0;
		}
		const double took = (os_monotonic_get_ns() - start) / 1e6;
		CHECK(early == 0);
		CHECK(took >= 200.0);
		int64_t late = 0;
		for (int i = 0; i < 50; i++) {
			const int64_t at = os_monotonic_get_ns() + 1000000;
			sleep_until(at);
			late += os_monotonic_get_ns() - at;
		}
		WARN("woken on average " << late / 50 / 1000 << " us late");
		// The timer goes off within a tick of when it's set for, which is kEarlyNs before the deadline.
		CHECK(late / 50 <= SleepUntil::kTickNs - SleepUntil::kEarlyNs);
	}
	timers.end();
	timers.end();
	if (known) {
		REQUIRE(read(&after));
		CHECK(after.ControlMask == before.ControlMask);
		CHECK(after.StateMask == before.StateMask);
	}
}

TEST_CASE("threads: one that is through its start works while Windows' loader is taken, a new one waits")
{
	std::atomic<bool> ready_ran{false}, new_ran{false}, early{false};
	ReadyThread ready;
	ready.start(THREAD_PRIORITY_HIGHEST);
	REQUIRE(ready.in(10000));
	{
		LoaderTaken loader;
		REQUIRE(loader.taken());
		std::thread late([&] { new_ran = true; });
		SetThreadPriority((HANDLE)late.native_handle(), THREAD_PRIORITY_HIGHEST); // no help
		ready.go([&] { ready_ran = true; });
		for (int i = 0; i < 1000 && !ready_ran; i++) {
			Sleep(10);
		}
		Sleep(50);
		CHECK(ready_ran.load());
		CHECK_FALSE(new_ran.load()); // the cause of the late first poses
		loader.release();
		late.join();
		CHECK(new_ran.load());
	}
	ready.stop();

	ready.start(THREAD_PRIORITY_NORMAL); // again, and stopped without ever getting work
	ready.stop();
	ready.start(THREAD_PRIORITY_NORMAL); // work given before it is through its start
	ready.go([&] { early = true; });
	ready.stop();
	CHECK(early.load());
}

TEST_CASE("paths: which ones say by themselves where they are")
{
	using xrt::auxiliary::os::is_full_path;
	for (const char *s : {"C:\\Steam\\SteamVR", "d:/SteamVR", "C:\\", "\\\\server\\share\\SteamVR", "//server/share"}) {
		CHECK(is_full_path(s));
	}
	for (const char *s : {"", "C:", "C:SteamVR", "SteamVR", ".\\SteamVR", "..\\SteamVR", "\\SteamVR", "/SteamVR"}) {
		CHECK_FALSE(is_full_path(s));
	}
}

TEST_CASE("paths: a user name with letters outside ASCII, from the environment and from SteamVR's UTF-8 files")
{
	if (GetACP() != 1252) {
		SKIP("made for the western code page");
	}
	using xrt::auxiliary::os::path_from_utf8;
	CHECK(path_from_utf8("C:\\Users\\Jos\xc3\xa9\\x") == "C:\\Users\\Jos\xe9\\x");
	CHECK(path_from_utf8("C:\\Users\\Jos\xe9") == "C:\\Users\\Jos\xe9"); // in the code page already
	CHECK(path_from_utf8("plain") == "plain");
	CHECK(path_from_utf8("") == "");
	const std::string cyrillic = "C:\\Users\\\xd0\x98\xd0\xb2\xd0\xb0\xd0\xbd";
	CHECK(path_from_utf8(cyrillic) == cyrillic); // no such file, so no short name for it either

	// SteamVR's registry in a folder with an e acute, naming a config folder with another.
	char dir[] = "/tmp/ovrn-Jos\xe9-XXXXXX";
	REQUIRE(mkdtemp(dir) != nullptr);
	const std::string base = dir;
	REQUIRE(mkdir((base + "/openvr").c_str(), 0755) == 0);
	REQUIRE(mkdir((base + "/config\xe9").c_str(), 0755) == 0);
	std::string utf8 = base;
	utf8.replace(utf8.find('\xe9'), 1, "\xc3\xa9");
	std::ofstream(base + "/openvr/openvrpaths.vrpath")
	    << "{\"config\":[\"" << utf8 << "/config\xc3\xa9\"],\"log\":[\"" << utf8 << "/config\xc3\xa9\"]}";
	std::ofstream(base + "/config\xe9/vrcompositor.txt") << "here";
	const std::string old = getenv("LOCALAPPDATA") != nullptr ? getenv("LOCALAPPDATA") : "";
	setenv("LOCALAPPDATA", base.c_str(), 1);
	CHECK_FALSE(xrt::auxiliary::os::env_path_lost("LOCALAPPDATA"));
	CHECK(ovrd_room_chaperone_path() == base + "/config\xe9/chaperone_info.vrchap");
	CHECK(text(RingLog::defaultPath()) == "here");

	// The playspace, at the path u_file gives (backslashes), in a folder that isn't there yet and one that is.
	char path[1024];
	REQUIRE(u_file_get_path_in_config_dir("ovrd_playspace.json", path, sizeof(path)) > 0);
	CHECK(std::string(path).find("\\monado\\ovrd_playspace.json") != std::string::npos);
	const std::string room = ovrd_room_square_universe("5022", 2.0f);
	// Until 2026-12-24 saving made a folder of the file's name, and no save worked after that.
	REQUIRE(mkdir((base + "/monado").c_str(), 0755) == 0);
	REQUIRE(mkdir(path, 0755) == 0);
	CHECK(ovrd_room_save_playspace(path, room, "test"));
	CHECK(ovrd_room_save_playspace(path, room, "test")); // over the old one
	std::string back;
	CHECK(ovrd_room_load_playspace(path, &back));
	unlink(path);
	rmdir((base + "/monado").c_str());
	CHECK(ovrd_room_save_playspace(path, room, "test")); // makes the folder
	CHECK(ovrd_room_load_playspace(path, &back));

	wchar_t *const kept = _wgetenv(L"LOCALAPPDATA");
	REQUIRE(kept != nullptr);
	SetEnvironmentVariableW(L"LOCALAPPDATA", L"C:\\Users\\\x0418\x0432\x0430\x043d");
	CHECK(xrt::auxiliary::os::env_path_lost("LOCALAPPDATA"));
	setenv("LOCALAPPDATA", old.c_str(), 1);
	for (const char *f : {"/monado/ovrd_playspace.json", "/openvr/openvrpaths.vrpath", "/config\xe9/vrcompositor.txt"}) {
		unlink((base + f).c_str());
	}
	for (const char *d : {"/monado", "/openvr", "/config\xe9", ""}) {
		rmdir((base + d).c_str());
	}
}

TEST_CASE("the driver's own folder is found from an address in it")
{
	Dl_info info = {};
	REQUIRE(dladdr(reinterpret_cast<const void *>(&text), &info) != 0);
	const std::string path = info.dli_fname;
	CHECK(path.find('\\') == std::string::npos);
	CHECK(path.find("/tests_ovrn_windows.exe") != std::string::npos);
}

TEST_CASE("settings: direct mode stays off and says so, SteamVR's unpublished parts are asked for")
{
	setenv("LOCALAPPDATA", "/nonexistent-ovrn-test", 1);
	std::string source;
	unsetenv("OVRN_DIRECT_MODE");
	CHECK_FALSE(direct_mode_wanted(&source));
	CHECK(source == "DriverKit's setting");
	setenv("OVRN_DIRECT_MODE", "1", 1);
	CHECK_FALSE(direct_mode_wanted(&source));
	CHECK(source == "it's on, but not available on Windows yet");
	setenv("OVRN_DIRECT_MODE", "0", 1);
	CHECK_FALSE(direct_mode_wanted(&source));
	CHECK(source == "OVRN_DIRECT_MODE");
	unsetenv("OVRN_DIRECT_MODE");

	unsetenv("OVRN_STEAMVR_INTERNAL");
	CHECK(steamvr_internal_wanted()); // on, as on Linux; checked before use
	setenv("OVRN_STEAMVR_INTERNAL", "1", 1);
	CHECK(steamvr_internal_wanted());
	setenv("OVRN_STEAMVR_INTERNAL", "0", 1);
	CHECK_FALSE(steamvr_internal_wanted());
	unsetenv("OVRN_STEAMVR_INTERNAL");
}

namespace {

//! SteamVR's two unpublished interfaces in memory, right or wrong in one way.
struct FakeInternal : ovrn::steamvr::FrameQueue, ovrn::steamvr::Paths
{
	enum class Wrong
	{
		Nothing,
		SmallBlock,    //!< a block with less room than asked for
		OverEachOther, //!< the second block begins inside the first
		SameNumbers,   //!< one number for every name
		OtherValue,    //!< another value than the one set
		BesideQueue,   //!< writes more than the queue's number
		HasReader,     //!< our own queue is read
		IgnoresRoom,   //!< writes a whole value into a smaller buffer
	} wrong = Wrong::Nothing;
	std::map<std::string, uint64_t> names;
	std::map<uint64_t, int32_t> values;
	uint8_t *blocks[2] = {};
	uint32_t bytes = 0;
	int acquired = 0, released = 0, created = 0, destroyed = 0;

	~FakeInternal()
	{
		for (uint8_t *b : blocks) {
			if (b != nullptr) {
				VirtualFree(b, 0, MEM_RELEASE);
			}
		}
	}
	using Result = ovrn::steamvr::QueueResult;
	Result
	Create(vr::PropertyContainerHandle_t *out, const char *, uint32_t data, uint32_t, uint32_t, uint32_t) override
	{
		created++;
		bytes = data;
		for (uint8_t *&b : blocks) {
			// Whole pages, and nothing usable after them.
			b = static_cast<uint8_t *>(VirtualAlloc(nullptr, data + 0x10000, MEM_RESERVE, PAGE_NOACCESS));
			VirtualAlloc(b, wrong == Wrong::SmallBlock ? data / 2 : data + 0x1000, MEM_COMMIT, PAGE_READWRITE);
		}
		out[0] = 0x7000;
		if (wrong == Wrong::BesideQueue) {
			out[1] = 1;
		}
		return Result::Ok;
	}
	void
	unused_connect() override
	{}
	Result
	Destroy(vr::PropertyContainerHandle_t) override
	{
		destroyed++;
		return Result::Ok;
	}
	Result
	AcquireWriteOnlyBlock(vr::PropertyContainerHandle_t, vr::PropertyContainerHandle_t *out, void **buf) override
	{
		*buf = blocks[acquired % 2];
		if (wrong == Wrong::OverEachOther) {
			*buf = blocks[0] + (acquired % 2) * 0x1000;
		}
		*out = 0x8000 + acquired++ % 2;
		return Result::Ok;
	}
	Result
	ReleaseWriteOnlyBlock(vr::PropertyContainerHandle_t, vr::PropertyContainerHandle_t) override
	{
		released++;
		return Result::Ok;
	}
	void
	unused_wait_and_acquire_read() override
	{}
	void
	unused_acquire_read() override
	{}
	void
	unused_release_read() override
	{}
	Result
	QueueHasReader(vr::PropertyContainerHandle_t, bool *out) override
	{
		*out = wrong == Wrong::HasReader;
		return Result::Ok;
	}
	vr::ETrackedPropertyError
	ReadPathBatch(vr::PropertyContainerHandle_t, ovrn::steamvr::PathRead *r, uint32_t) override
	{
		const int32_t v = values[r->path] + (wrong == Wrong::OtherValue ? 1 : 0);
		memcpy(r->buffer, &v,
		       wrong == Wrong::IgnoresRoom ? sizeof(v) : std::min<size_t>(sizeof(v), r->buffer_bytes));
		r->tag = vr::k_unInt32PropertyTag;
		r->required_bytes = sizeof(v);
		return vr::TrackedProp_Success;
	}
	vr::ETrackedPropertyError
	WritePathBatch(vr::PropertyContainerHandle_t, ovrn::steamvr::PathWrite *w, uint32_t) override
	{
		memcpy(&values[w->path], w->buffer, sizeof(int32_t));
		return vr::TrackedProp_Success;
	}
	vr::ETrackedPropertyError
	StringToHandle(ovrn::steamvr::PathHandle *out, const char *path) override
	{
		if (!names.count(path)) {
			names[path] = names.size() + 1;
		}
		*out = wrong == Wrong::SameNumbers ? 1 : names[path];
		return vr::TrackedProp_Success;
	}
	void
	unused_handle_to_string() override
	{}
};

constexpr uint32_t kPicture = 2 * 1016 * 1016 * 3 / 2;

bool
internal_ok(FakeInternal &f, std::string *why)
{
	return steamvr::check::all_ok(&f, &f, kPicture, why);
}

} // namespace

TEST_CASE("ovrn windows: SteamVR's unpublished interfaces are used only when they are as known")
{
	std::string why;
	{
		FakeInternal f;
		CHECK(internal_ok(f, &why));
		CHECK(why.empty());
		CHECK(f.acquired == 8);
		CHECK(f.released == 8);
		CHECK(f.blocks[0][0] == 0); // nothing written to them
		CHECK(f.created == 1);
		CHECK(f.destroyed == 1);
		CHECK_FALSE(steamvr::check::all_ok(nullptr, &f, kPicture, &why));
		CHECK_FALSE(steamvr::check::all_ok(&f, nullptr, kPicture, &why));
	}
	using Wrong = FakeInternal::Wrong;
	const std::pair<Wrong, const char *> cases[] = {
	    {Wrong::SmallBlock, "doesn't fit"},      {Wrong::OverEachOther, "doesn't fit"},
	    {Wrong::SameNumbers, "numbers for path"}, {Wrong::OtherValue, "isn't the one set"},
	    {Wrong::BesideQueue, "beside the queue"}, {Wrong::HasReader, "our own queue is read"},
	    {Wrong::IgnoresRoom, "too small"},
	};
	for (const auto &[w, reason] : cases) {
		FakeInternal f;
		f.wrong = w;
		why.clear();
		CAPTURE(reason, why);
		CHECK_FALSE(internal_ok(f, &why));
		CHECK(why.find(reason) != std::string::npos);
		CHECK(f.created == f.destroyed); // nothing left behind
	}
}

TEST_CASE("ovrn windows: an object that isn't one of SteamVR's is found without calling it")
{
	const int used[] = {0, 1, 2};
	std::string why;
	CHECK_FALSE(steamvr::check::object_ok(nullptr, used, &why));
	void *zero[4] = {};
	CHECK_FALSE(steamvr::check::object_ok(zero, used, &why));
	// A function table outside every module.
	void *table[4] = {zero, zero, zero, zero};
	void *object[1] = {table};
	CHECK_FALSE(steamvr::check::object_ok(object, used, &why));
	// In a module, but no functions.
	static void *data_table[4] = {&data_table[0], &data_table[1], &data_table[2], &data_table[3]};
	void *object2[1] = {data_table};
	CHECK_FALSE(steamvr::check::object_ok(object2, used, &why));
	CHECK(why.find("function 0") != std::string::npos);
}
