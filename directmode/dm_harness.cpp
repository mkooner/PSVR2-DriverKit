// Offline check of the plugin's direct mode prototype (trial/src/xrt/state_trackers/steamvr_psvr2/ovrn_direct_mode.hpp):
// a fake SteamVR creates swap sets (memfd stands in for the dma-buf), runs a compositor loop the way vrcompositor
// drives a direct mode driver (GetNextSwapTextureSetIndex, SubmitLayer, Present, PostPresent) and checks the pacing,
// the vsync events and the frame log; then the same with a fake Monado compositor as output, where SteamVR skips
// frames and copies fail: every display period must still get a frame (no discard = no black frame).
// Build: see build.sh. Run: ./dm_harness <log.csv>
#include "ovrn_direct_mode.hpp"

#include <sys/mman.h>
#include <cstring>
#include <cassert>

using namespace vr;

static std::atomic<int> g_vsyncs{0};

struct FakeLog : IVRDriverLog
{
	void Log(const char *m) override { fputs(m, stdout); }
};

struct FakeHost : IVRServerDriverHost
{
	bool TrackedDeviceAdded(const char *, ETrackedDeviceClass, ITrackedDeviceServerDriver *) override { return true; }
	void TrackedDevicePoseUpdated(uint32_t, const DriverPose_t &, uint32_t) override {}
	void VsyncEvent(double) override { g_vsyncs++; }
	void VendorSpecificEvent(uint32_t, EVREventType, const VREvent_Data_t &, double) override {}
	bool IsExiting() override { return false; }
	bool PollNextEvent(VREvent_t *, uint32_t) override { return false; }
	void GetRawTrackedDevicePoses(float, TrackedDevicePose_t *, uint32_t) override {}
	void RequestRestart(const char *, const char *, const char *, const char *) override {}
	uint32_t GetFrameTimings(Compositor_FrameTiming *, uint32_t) override { return 0; }
	void SetDisplayEyeToHead(uint32_t, const HmdMatrix34_t &, const HmdMatrix34_t &) override {}
	void SetDisplayProjectionRaw(uint32_t, const HmdRect2_t &, const HmdRect2_t &) override {}
	void SetRecommendedRenderTargetSize(uint32_t, uint32_t, uint32_t) override {}
};

static std::atomic<int> g_live{0};
static std::atomic<uint64_t> g_next{1000};

struct FakeIpc : IVRIPCResourceManagerClient
{
	bool NewSharedVulkanImage(uint32_t, uint32_t w, uint32_t h, bool, bool, bool, uint32_t, uint32_t, uint32_t,
	                          uint32_t, SharedTextureHandle_t *out) override
	{
		*out = g_next++;
		g_live++;
		return true;
	}
	bool NewSharedVulkanBuffer(uint32_t, uint32_t, SharedTextureHandle_t *) override { return false; }
	bool NewSharedVulkanSemaphore(bool, SharedTextureHandle_t *) override { return false; }
	bool RefResource(SharedTextureHandle_t h, uint64_t *ipc) override { *ipc = h; return true; }
	bool UnrefResource(SharedTextureHandle_t) override { g_live--; return true; }
	bool GetDmabufFormats(uint32_t *n, uint32_t *) override { *n = 0; return false; }
	bool GetDmabufModifiers(EVRApplicationType, uint32_t, uint32_t *n, uint64_t *) override { *n = 0; return false; }
	bool ImportDmabuf(EVRApplicationType, DmabufAttributes_t *, SharedTextureHandle_t *) override { return false; }
	bool ReceiveSharedFd(uint64_t, int *fd) override
	{
		*fd = memfd_create("fake-dmabuf", 0);
		return *fd >= 0 && ftruncate(*fd, 3040 * 3100 * 4) == 0;
	}
};

static FakeLog g_log;
static FakeHost g_host;
static FakeIpc g_ipc;

struct FakeContext : IVRDriverContext
{
	void *GetGenericInterface(const char *v, EVRInitError *e) override
	{
		if (e) *e = VRInitError_None;
		if (!strcmp(v, IVRServerDriverHost_Version)) return &g_host;
		if (!strcmp(v, IVRIPCResourceManagerClient_Version)) return &g_ipc;
		if (!strcmp(v, IVRDriverLog_Version)) return &g_log;
		if (e) *e = VRInitError_Init_InterfaceNotFound;
		return nullptr;
	}
	DriverHandle_t GetDriverHandle() override { return 1; }
};


// A fake Monado compositor (direct mode's output): paces at 89.91 Hz and records what it is given.
struct FakeComp;
struct FakeSc
{
	struct xrt_swapchain_native n = {};
	uint32_t next = 0;
	FakeComp *fc = nullptr;
};
struct FakeComp
{
	struct xrt_compositor_native n = {};
	std::mutex m;
	int waits = 0, commits = 0, commitsWithLayers = 0, discards = 0, discardsAfterFirst = 0, created = 0;
	int liveSwapchains = 0, repeats = 0;
	int layersThisFrame = 0;
	bool alpha = false, sceneInRoom = false;
	int roomFrames = 0, gameFrames = 0, emptyGame = 0, overlays = 0, scenes = 0, keyed = 0;
	int64_t next_ns = 0, id = 0;
	uint32_t lastIndex[2] = {99, 99};
	FakeComp()
	{
		struct xrt_compositor *xc = &n.base;
		xc->wait_frame = [](struct xrt_compositor *xc, int64_t *id, int64_t *disp, int64_t *period) {
			FakeComp *f = (FakeComp *)xc;
			const int64_t p = 11122000;
			int64_t now = os_monotonic_get_ns();
			if (f->next_ns == 0) f->next_ns = now;
			f->next_ns += p;
			if (f->next_ns > now) os_nanosleep(f->next_ns - now);
			std::lock_guard<std::mutex> l(f->m);
			f->waits++;
			*id = ++f->id;
			*disp = f->next_ns + 20000000;
			*period = p;
			return XRT_SUCCESS;
		};
		xc->begin_frame = [](struct xrt_compositor *xc, int64_t) {
			FakeComp *f = (FakeComp *)xc;
			std::lock_guard<std::mutex> l(f->m);
			f->layersThisFrame = 0;
			return XRT_SUCCESS;
		};
		xc->discard_frame = [](struct xrt_compositor *xc, int64_t) {
			FakeComp *f = (FakeComp *)xc;
			std::lock_guard<std::mutex> l(f->m);
			f->discards++;
			if (f->commitsWithLayers > 0) f->discardsAfterFirst++;
			return XRT_SUCCESS;
		};
		xc->layer_begin = [](struct xrt_compositor *xc, const struct xrt_layer_frame_data *d) {
			FakeComp *f = (FakeComp *)xc;
			std::lock_guard<std::mutex> l(f->m);
			f->alpha = d->env_blend_mode == XRT_BLEND_MODE_ALPHA_BLEND;
			return XRT_SUCCESS;
		};
		xc->layer_projection = [](struct xrt_compositor *xc, struct xrt_device *, struct xrt_swapchain **,
		                          const struct xrt_layer_data *d) {
			FakeComp *f = (FakeComp *)xc;
			std::lock_guard<std::mutex> l(f->m);
			if (f->layersThisFrame == 0) {
				// The same images as the previous frame: the last frame shown again.
				if (d->proj.v[0].sub.image_index == f->lastIndex[0] && d->proj.v[1].sub.image_index == f->lastIndex[1])
					f->repeats++;
				f->lastIndex[0] = d->proj.v[0].sub.image_index;
				f->lastIndex[1] = d->proj.v[1].sub.image_index;
			}
			f->layersThisFrame++;
			const bool scene = (d->flags & XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT) == 0;
			f->sceneInRoom |= f->alpha && scene && d->proj.chroma_key.curve <= 0;
			f->scenes += scene;
			f->keyed += d->proj.chroma_key.curve > 0;
			f->overlays += f->alpha && !scene;
			f->overlays += f->alpha && scene && d->proj.chroma_key.curve > 0;
			return XRT_SUCCESS;
		};
		xc->layer_commit = [](struct xrt_compositor *xc, xrt_graphics_sync_handle_t) {
			FakeComp *f = (FakeComp *)xc;
			std::lock_guard<std::mutex> l(f->m);
			f->commits++;
			(f->alpha ? f->roomFrames : f->gameFrames)++;
			f->emptyGame += !f->alpha && f->layersThisFrame == 0;
			if (f->layersThisFrame > 0) f->commitsWithLayers++;
			return XRT_SUCCESS;
		};
		xc->create_swapchain = [](struct xrt_compositor *xc, const struct xrt_swapchain_create_info *,
		                          struct xrt_swapchain **out) {
			FakeComp *f = (FakeComp *)xc;
			FakeSc *s = new FakeSc();
			s->fc = f;
			s->n.base.reference.count = 1;
			s->n.base.image_count = 3;
			for (int i = 0; i < 3; i++) s->n.images[i].handle = memfd_create("fake-monado-image", 0);
			s->n.base.destroy = [](struct xrt_swapchain *x) {
				FakeSc *s = (FakeSc *)x;
				for (int i = 0; i < 3; i++) close(s->n.images[i].handle);
				std::lock_guard<std::mutex> l(s->fc->m);
				s->fc->liveSwapchains--;
				delete s;
			};
			s->n.base.acquire_image = [](struct xrt_swapchain *x, uint32_t *i) {
				FakeSc *s = (FakeSc *)x;
				*i = s->next++ % 3;
				return XRT_SUCCESS;
			};
			s->n.base.wait_image = [](struct xrt_swapchain *, int64_t, uint32_t) { return XRT_SUCCESS; };
			s->n.base.release_image = [](struct xrt_swapchain *, uint32_t) { return XRT_SUCCESS; };
			std::lock_guard<std::mutex> l(f->m);
			f->created++;
			f->liveSwapchains++;
			*out = &s->n.base;
			return XRT_SUCCESS;
		};
	}
};

int main(int argc, char **argv)
{
	static FakeContext ctx;
	VRDriverContext() = &ctx;
	OpenVRInternal_ModuleServerDriverContext().Clear();
	const char *log = argc > 1 ? argv[1] : "dm_harness.csv";
	int fails = 0;
	auto check = [&](bool ok, const char *what) { printf("%s: %s\n", ok ? "PASS" : "FAIL", what); fails += !ok; };

	// The pose delay learner (OvrnDelayLearner): SteamVR's pipeline from first images, grouped by whole refreshes.
	{
		const int64_t T = 11122000, ms = 1000000;
		int64_t now = 1000 * ms;
		auto feed = [&](OvrnDelayLearner &l, int n, bool app, std::function<int64_t(int)> sample) {
			bool changed = false;
			for (int i = 0; i < n; i++) {
				now += T;
				changed |= l.add(sample(i), T, app, now);
			}
			return changed;
		};
		OvrnDelayLearner own;
		feed(own, 48, false, [&](int i) { return (i % 10 == 3 ? T : 0) + (i % 3) * 20000; }); // 90% on time, 10% a refresh later
		check(std::llabs(own.pipelineNs()) < 100000, "delay: SteamVR's own frames -> no pipeline beyond the lead (delay = lead)");
		OvrnDelayLearner game;
		// WWHD at 90 Hz: first images 69% three refreshes after the vsync's display time, the rest 0, 1 and 4.
		feed(game, 96, true, [&](int i) { const int k = i % 13 == 0 ? 0 : i % 13 == 1 ? 1 : i % 13 < 4 ? 4 : 3; return k * T + 300000; });
		check(std::llabs(game.pipelineNs() - (3 * T + 300000)) < 1000, "delay: an application's images -> its largest group (lead + 3 refreshes)");
		// SteamVR's own images in between (pipeline 0) don't move it while the application draws.
		for (int i = 0; i < 200; i++) {
			now += T;
			game.add(i % 3 == 0 ? 3 * T + 300000 : 0, T, i % 3 == 0, now);
		}
		check(std::llabs(game.pipelineNs() - (3 * T + 300000)) < 1000, "delay: SteamVR's own images during a game are left out");
		// One window of another group doesn't move it a whole refresh; two in a row do (a fresh learner: whole windows).
		OvrnDelayLearner h;
		feed(h, 2 * OvrnDelayLearner::kWindow, true, [&](int) { return 3 * T; });
		feed(h, OvrnDelayLearner::kWindow, true, [&](int) { return 2 * T; });
		check(std::llabs(h.pipelineNs() - 3 * T) < 1000, "delay: one window a refresh away doesn't move it");
		feed(h, OvrnDelayLearner::kWindow, true, [&](int) { return 2 * T; });
		check(std::llabs(h.pipelineNs() - 2 * T) < 1000, "delay: two windows in a row move it");
		// The game stops: SteamVR's own images take over after a second, again with two agreeing windows.
		now += 2000 * ms;
		feed(game, 2 * OvrnDelayLearner::kWindow, false, [&](int) { return 0; });
		check(std::llabs(game.pipelineNs()) < 1000, "delay: SteamVR's own images again once the application stopped");
		// Microsecond noise isn't a change.
		const bool moved = feed(game, 4 * OvrnDelayLearner::kWindow, false, [&](int i) { return (i % 2) * 50000; });
		check(!moved, "delay: changes under 0.2 ms are left alone");
	}
	// The vsync lead learner (OvrnLeadLearner): as early as possible, just before the next refresh's wake-up.
	{
		const int64_t ms = 1000000, T = 8340000;
		OvrnLeadLearner l;
		int64_t lead = 12 * ms;
		check(l.update(lead, T) == lead, "lead: unchanged until there are enough samples");
		for (int i = 0; i < 500; i++) {
			l.addCompose(i % 100 == 0 ? 5 * ms : ms, T); // p99 5 ms
			l.addCompose(9 * ms, T);                     // a refresh late: left out
			l.addWake(10 * ms);
			l.addReady(i % 100 == 0 ? 6 * ms : 2 * ms, T); // p99 6 ms
			l.addCopy(i % 100 == 0 ? 2 * ms : ms / 2);      // p99 2 ms
		}
		bool up_ok = true;
		for (int i = 0; i < 20; i++) {
			const int64_t next = l.update(lead, T);
			up_ok &= next - lead <= 1000000 && next >= lead;
			lead = next;
		}
		check(up_ok, "lead: rises by at most 1 ms a step");
		printf("lead: %.2f ms (needed %.2f)\n", lead / 1e6, l.needNs() / 1e6);
		check(std::llabs(lead - (10 * ms + T - 1 * ms)) < 1000, "lead: wake-up + one refresh - 1 ms (17.34 at 120 Hz with a 10 ms wake-up)");
		check(std::llabs(l.needNs() - 15500000) < 1000, "lead: the need logged: max(wake-up + compose, 7 + GPU ready + copy) + 0.5 ms");
		// The wake-up moves earlier: the lead comes down by at most 0.25 ms a step.
		for (int i = 0; i < 600; i++) l.addWake(8 * ms);
		const int64_t next = l.update(lead, T);
		check(lead - next == 250000, "lead: falls by at most 0.25 ms a step");
		OvrnLeadLearner fast;
		for (int i = 0; i < 300; i++) { fast.addCompose(ms / 2, 11122000); fast.addWake(ms); }
		check(fast.update(12 * ms, 11122000) == 12 * ms, "lead: never below 12 ms (the value confirmed at 90 Hz)");
	}

	{
		OvrnDirectMode dm;
		dm.start(89.91f, log);
		IVRDriverDirectModeComponent *c = &dm;
		IVRDriverDirectModeComponent::SwapTextureSetDesc_t desc = {3040, 3100, 43 /* R8G8B8A8_SRGB */, 1};
		IVRDriverDirectModeComponent::SwapTextureSet_t set[2];
		c->CreateSwapTextureSet(4242, &desc, &set[0]);
		c->CreateSwapTextureSet(4242, &desc, &set[1]);
		check(g_live == 6 && set[0].rSharedTextureHandles[2] != 0, "two swap sets of 3 images created");

		// Compositor loop for 12 s: two layers per frame (scene + an overlay).
		const int64_t t0 = os_monotonic_get_ns();
		int frames = 0;
		uint32_t idx[2] = {0, 0};
		std::vector<int64_t> presents;
		while (os_monotonic_get_ns() - t0 < 12000000000LL) {
			SharedTextureHandle_t hs[2] = {set[0].rSharedTextureHandles[0], set[1].rSharedTextureHandles[0]};
			c->GetNextSwapTextureSetIndex(hs, &idx);
			IVRDriverDirectModeComponent::SubmitLayerPerEye_t eyes[2] = {};
			for (int e = 0; e < 2; e++) {
				eyes[e].hTexture = set[e].rSharedTextureHandles[idx[e]];
				eyes[e].bounds = {0, 0, 1, 1};
				eyes[e].mHmdPose.m[0][0] = eyes[e].mHmdPose.m[1][1] = eyes[e].mHmdPose.m[2][2] = 1;
				eyes[e].mHmdPose.m[1][3] = 1.6f;
				eyes[e].flHmdPosePredictionTimeInSecondsFromNow = 0.0195f;
			}
			c->SubmitLayer(eyes);
			c->SubmitLayer(eyes);
			os_nanosleep(2000000); // compositor GPU work
			c->Present(0);
			presents.push_back(os_monotonic_get_ns());
			IVRDriverDirectModeComponent::Throttling_t thr = {0, 0};
			c->PostPresent(&thr);
			frames++;
		}
		const double secs = (os_monotonic_get_ns() - t0) / 1e9;
		std::vector<double> gaps;
		for (size_t i = 1; i < presents.size(); i++) gaps.push_back((presents[i] - presents[i - 1]) / 1e6);
		std::sort(gaps.begin(), gaps.end());
		printf("frames %d in %.2f s (%.2f/s), vsync events %d (%.2f/s), present gap median %.3f p1 %.3f p99 %.3f ms\n",
		       frames, secs, frames / secs, g_vsyncs.load(), g_vsyncs / secs, gaps[gaps.size() / 2],
		       gaps[gaps.size() / 100], gaps[gaps.size() * 99 / 100]);
		check(std::fabs(frames / secs - 89.91) < 0.5, "PostPresent paces the compositor at the display rate");
		check(std::fabs(g_vsyncs / secs - 89.91) < 0.5, "vsync events at the display rate");
		check(gaps[gaps.size() * 99 / 100] - gaps[gaps.size() / 100] < 1.5, "present interval steady (p1-p99 < 1.5 ms)");
		IVRDriverDirectModeComponent::SwapTextureSetDesc_t d2 = desc;
		IVRDriverDirectModeComponent::SwapTextureSet_t s3;
		c->CreateSwapTextureSet(5555, &d2, &s3);
		c->DestroySwapTextureSet(set[1].rSharedTextureHandles[2]); // any handle of a set destroys the whole set
		check(g_live == 6, "destroying a set by any of its handles frees its 3 images");
		c->DestroyAllSwapTextureSets(4242);
		check(g_live == 3, "DestroyAllSwapTextureSets frees only that process's sets");
		vr::DriverDirectMode_FrameTiming ft = {};
		ft.m_nSize = sizeof(ft);
		ft.m_nReprojectionFlags = 0x100;
		c->GetFrameTiming(&ft);
		check(ft.m_nReprojectionFlags == 0 && ft.m_nNumFramePresents == 1, "GetFrameTiming clears the reprojection flags");
		dm.stop();
		check(g_live == 3, "stop leaves SteamVR's handles alone (closes our fds only)");
	}
	// With an output (a fake Monado compositor): every display period must get a frame. SteamVR skips some Presents
	// and some copies fail; the driver must then show the last frame again, never discard (Monado shows a discarded
	// frame as black: multi_compositor_discard_frame retires the client's delivered frame), 2026-11-24.
	{
		FakeComp fc;
		OvrnDirectMode dm;
		dm.gpu_sync = false;
		std::atomic<int> copies{0};
		dm.test_copy = [&]() { return (++copies % 23) != 0; }; // every 23rd copy fails
		OvrnDirectMode::Output out;
		out.xcn = &fc.n;
		out.fov[0] = out.fov[1] = {-0.8f, 0.8f, 0.8f, -0.8f};
		dm.setOutput(out);
		dm.start(89.91f, nullptr);
		IVRDriverDirectModeComponent *c = &dm;
		IVRDriverDirectModeComponent::SwapTextureSetDesc_t desc = {3040, 3100, 43, 1};
		IVRDriverDirectModeComponent::SwapTextureSet_t set[2];
		c->CreateSwapTextureSet(4343, &desc, &set[0]);
		c->CreateSwapTextureSet(4343, &desc, &set[1]);
		check(fc.created == 2, "output: copy mode, one Monado swapchain per set");
		const int64_t t0 = os_monotonic_get_ns();
		uint32_t idx[2] = {0, 0};
		int n = 0, skipped = 0;
		while (os_monotonic_get_ns() - t0 < 6000000000LL) {
			SharedTextureHandle_t hs[2] = {set[0].rSharedTextureHandles[0], set[1].rSharedTextureHandles[0]};
			c->GetNextSwapTextureSetIndex(hs, &idx);
			IVRDriverDirectModeComponent::SubmitLayerPerEye_t eyes[2] = {};
			for (int e = 0; e < 2; e++) {
				eyes[e].hTexture = set[e].rSharedTextureHandles[idx[e]];
				eyes[e].bounds = {0, 0, 1, 1};
				eyes[e].mHmdPose.m[0][0] = eyes[e].mHmdPose.m[1][1] = eyes[e].mHmdPose.m[2][2] = 1;
				eyes[e].flHmdPosePredictionTimeInSecondsFromNow = 0.0195f;
			}
			c->SubmitLayer(eyes);
			// A game that misses frames: every 15th, and a burst of 6 once a second.
			const bool skip = (n % 15) == 7 || ((n % 90) >= 40 && (n % 90) < 46);
			os_nanosleep(2000000);
			if (!skip) {
				c->Present(0);
			} else {
				skipped++;
			}
			IVRDriverDirectModeComponent::Throttling_t thr = {0, 0};
			c->PostPresent(&thr);
			n++;
		}
		int arr_spare = 0, arr_late = 0, arr_before = 0;
		dm.testArrivals(&arr_spare, &arr_late, &arr_before);
		dm.stop();
		printf("output: SteamVR frame arrival: %d while waited for, %d late, %d before the wake-up (%d Presents)\n",
		       arr_spare, arr_late, arr_before, n - skipped);
		check(arr_spare == 0 && arr_late + arr_before > 0, "output: taken at Monado's wake-up, no waiting (arrivals before the wake-up or late)");
		check(n - skipped - (arr_spare + arr_late + arr_before) <= 10,
		      "output: every Present's arrival classified (those before Monado's first frame, about 50 ms, aside)");
		std::lock_guard<std::mutex> l(fc.m);
		printf("output: %d Monado frames, %d committed (%d with layers), %d discarded (%d after the first shown), "
		       "%d SteamVR frames skipped, %d copies (%d failed)\n",
		       fc.waits, fc.commits, fc.commitsWithLayers, fc.discards, fc.discardsAfterFirst, skipped, copies.load(),
		       copies.load() / 23);
		check(skipped > 50 && copies.load() / 23 > 5, "output: SteamVR skipped frames and copies failed");
		check(fc.discardsAfterFirst == 0, "output: no frame discarded once one was shown (no black frames)");
		check(fc.commits == fc.commitsWithLayers, "output: every committed frame has layers");
		check(fc.waits - fc.commits - fc.discards <= 2, "output: every Monado frame was committed or (before the first) discarded");
		check(fc.repeats > skipped / 2, "output: missed frames got the last frame again");
		check(fc.liveSwapchains == 0, "output: all Monado swapchains released at stop");
	}
	// The room: the cameras in the game's place, with skipped frames and failed copies.
	{
		FakeComp fc;
		static std::atomic<int> kept{0};
		struct xrt_passthrough_source src = {};
		src.keep_alive = [](struct xrt_passthrough_source *) { kept++; };
		OvrnDirectMode dm;
		dm.gpu_sync = false;
		std::atomic<int> copies{0};
		dm.test_copy = [&]() { return (++copies % 23) != 0; };
		OvrnDirectMode::Output out;
		out.xcn = &fc.n;
		out.fov[0] = out.fov[1] = {-0.8f, 0.8f, 0.8f, -0.8f};
		dm.setOutput(out);
		dm.room.setSource(&src);
		dm.start(89.91f, nullptr);
		IVRDriverDirectModeComponent *c = &dm;
		IVRDriverDirectModeComponent::SwapTextureSetDesc_t desc = {3040, 3100, 43, 1};
		IVRDriverDirectModeComponent::SwapTextureSet_t set[2];
		c->CreateSwapTextureSet(4444, &desc, &set[0]);
		c->CreateSwapTextureSet(4444, &desc, &set[1]);
		uint32_t idx[2] = {0, 0};
		int n = 0;
		struct Count { int room, game, overlays, empty; };
		int nLayers = 2;
		auto run = [&](double secs, bool pictures, bool present) {
			Count a;
			{
				std::lock_guard<std::mutex> l(fc.m);
				a = {fc.roomFrames, fc.gameFrames, fc.overlays, fc.emptyGame};
			}
			const int64_t t0 = os_monotonic_get_ns();
			while (os_monotonic_get_ns() - t0 < (int64_t)(secs * 1e9)) {
				if (pictures) __atomic_store_n(&src.shown_exposure_ns, os_monotonic_get_ns(), __ATOMIC_RELAXED);
				SharedTextureHandle_t hs[2] = {set[0].rSharedTextureHandles[0], set[1].rSharedTextureHandles[0]};
				c->GetNextSwapTextureSetIndex(hs, &idx);
				IVRDriverDirectModeComponent::SubmitLayerPerEye_t eyes[2] = {};
				for (int e = 0; e < 2; e++) {
					eyes[e].hTexture = set[e].rSharedTextureHandles[idx[e]];
					eyes[e].bounds = {0, 0, 1, 1};
					eyes[e].mHmdPose.m[0][0] = eyes[e].mHmdPose.m[1][1] = eyes[e].mHmdPose.m[2][2] = 1;
				}
				const bool go = present && (n % 15) != 7;
				if (go) c->SubmitLayer(eyes); // a skipped frame submits nothing: its layers would join the next frame's
				if (go && nLayers == 2) c->SubmitLayer(eyes); // the dashboard
				os_nanosleep(2000000);
				if (go) c->Present(0);
				IVRDriverDirectModeComponent::Throttling_t thr = {0, 0};
				c->PostPresent(&thr);
				n++;
			}
			std::lock_guard<std::mutex> l(fc.m);
			return Count{fc.roomFrames - a.room, fc.gameFrames - a.game, fc.overlays - a.overlays, fc.emptyGame - a.empty};
		};
		Count r = run(0.5, true, true);
		check(r.room == 0 && kept == 0, "room: off, the game as before and the cameras left off");
		src.shown_exposure_ns = 0;
		dm.room.setWanted(true);
		r = run(0.5, false, true);
		check(r.room == 0 && r.game > 20 && kept > 20, "room: the game until the first picture, the cameras asked for");
		r = run(1.0, true, true);
		check(r.room > 60 && r.game <= 2, "room: shown, also for skipped frames and failed copies");
		check(r.overlays > 40, "room: the dashboard's layer stays over it");
		r = run(0.5, true, false);
		check(r.room > 20 && r.game == 0, "room: stays while SteamVR sends nothing");
		dm.room.setDashboard(true);
		r = run(0.5, true, true);
		check(r.room > 20 && r.game <= 1 && r.overlays > 15, "room: the dashboard's layer over it, the game's replaced");
		// Only one layer: no game, the dashboard is in it.
		std::atomic<bool> key{false};
		dm.test_pixels = [&](std::vector<uint8_t> *px) {
			px->clear();
			for (int i = 0; i < 1024; i++) {
				if (i % 4 != 0 && key) px->insert(px->end(), {255, 0, 255, 255});
				else px->insert(px->end(), {20, 30, 40, 255});
			}
			return true;
		};
		nLayers = 1;
		run(0.3, true, true);
		r = run(0.5, true, true);
		check(r.room > 20 && r.game <= 1 && r.overlays > 15, "room: the only picture is kept, also before the key colour is there");
		key = true;
		dm.room.setDashboard(false);
		run(0.4, true, true);
		const int keyed0 = fc.keyed;
		r = run(0.5, true, true);
		check(r.room > 20 && r.overlays > 15 && fc.keyed - keyed0 > 15, "room: the only picture is kept and cut out, dashboard closed");
		key = false;
		run(0.4, true, true);
		const int scenes0 = fc.scenes;
		r = run(0.5, true, true);
		check(r.room > 20 && r.overlays == 0 && fc.scenes - scenes0 == 0, "room: a game's only picture, dashboard closed: a full switch");
		nLayers = 2;
		run(0.1, true, true);
		r = run(1.0, false, true);
		check(r.room > 10 && r.game > 20, "room: the cameras stop, the game comes back");
		dm.room.setWanted(false);
		r = run(0.5, true, true);
		check(r.room <= 1 && r.game > 20, "room: off again");
		dm.stop();
		std::lock_guard<std::mutex> l(fc.m);
		check(!fc.sceneInRoom, "room: the game was never drawn into it");
		check(fc.emptyGame == 0 && fc.discardsAfterFirst == 0, "room: no black frame");
		check(fc.liveSwapchains == 0, "room: all Monado swapchains released at stop");
	}
	// The log: every frame's 2 S lines, its P and Q.
	FILE *f = fopen(log, "r");
	int nc = 0, ns = 0, np = 0, nq = 0;
	char line[512];
	while (f && fgets(line, sizeof(line), f)) {
		nc += line[0] == 'C'; ns += line[0] == 'S'; np += line[0] == 'P'; nq += line[0] == 'Q';
	}
	if (f) fclose(f);
	printf("log: %d C, %d S, %d P, %d Q lines\n", nc, ns, np, nq);
	check(nc == 3 && ns == 2 * np && np == nq && np > 1000, "frame log complete");
	return fails ? 1 : 0;
}
