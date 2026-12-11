// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Tests for the layer's Facet event queries (facet_event_query.c) on fake Vulkan queues and fences: a query is
 *         done only when the work before its insert is finished on every queue, and nothing is fenced before the first
 *         insert (driver direct mode off).
 */
extern "C" {
#include "../src/xrt/targets/steamvr_psvr2/facet_event_query.c"
}

#include "catch_amalgamated.hpp"

#include <map>
#include <vector>

namespace {

// Dispatchable handles: the first word is the loader's dispatch key (one device, so one key).
void *g_key = &g_key;
struct FakeHandle
{
	void *key;
};
FakeHandle g_device_obj{g_key};
FakeHandle g_queue_g{g_key}; // "graphics"
FakeHandle g_queue_c{g_key}; // "compute"

VkDevice
dev()
{
	return reinterpret_cast<VkDevice>(&g_device_obj);
}
VkQueue
qg()
{
	return reinterpret_cast<VkQueue>(&g_queue_g);
}
VkQueue
qc()
{
	return reinterpret_cast<VkQueue>(&g_queue_c);
}

// A tiny GPU: each queue numbers its submits and finishes them in order up to `finished`.
struct FakeQueue
{
	uint64_t submitted = 0;
	uint64_t finished = 0;
};
std::map<VkQueue, FakeQueue> g_gpu;
struct FakeFence
{
	VkQueue queue = VK_NULL_HANDLE;
	uint64_t index = 0; // 0: not submitted (reset)
};
std::vector<FakeFence> g_fence_list(1); // index 0 unused: VK_NULL_HANDLE
int g_fences_made = 0;
int g_empty_submits = 0;

FakeFence &
fence_of(VkFence f)
{
	return g_fence_list[reinterpret_cast<uintptr_t>(f)];
}

VKAPI_ATTR VkResult VKAPI_CALL
fake_create_fence(VkDevice, const VkFenceCreateInfo *, const VkAllocationCallbacks *, VkFence *out)
{
	g_fence_list.push_back({});
	*out = reinterpret_cast<VkFence>(static_cast<uintptr_t>(g_fence_list.size() - 1));
	g_fences_made++;
	return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL
fake_destroy_fence(VkDevice, VkFence, const VkAllocationCallbacks *)
{}
VKAPI_ATTR VkResult VKAPI_CALL
fake_fence_status(VkDevice, VkFence f)
{
	const FakeFence &ff = fence_of(f);
	if (ff.index == 0) {
		return VK_NOT_READY;
	}
	return g_gpu[ff.queue].finished >= ff.index ? VK_SUCCESS : VK_NOT_READY;
}
VKAPI_ATTR VkResult VKAPI_CALL
fake_reset_fences(VkDevice, uint32_t n, const VkFence *f)
{
	for (uint32_t i = 0; i < n; i++) {
		fence_of(f[i]).index = 0;
	}
	return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL
fake_wait_fences(VkDevice, uint32_t, const VkFence *, VkBool32, uint64_t)
{
	return VK_TIMEOUT;
}
VKAPI_ATTR VkResult VKAPI_CALL
fake_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *, VkFence fence)
{
	FakeQueue &q = g_gpu[queue];
	q.submitted++;
	if (count == 0) {
		g_empty_submits++;
	}
	if (fence != VK_NULL_HANDLE) {
		fence_of(fence) = {queue, q.submitted};
	}
	return VK_SUCCESS;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
fake_gdpa(VkDevice, const char *name)
{
	const std::string n = name;
	if (n == "vkCreateFence") {
		return reinterpret_cast<PFN_vkVoidFunction>(fake_create_fence);
	}
	if (n == "vkDestroyFence") {
		return reinterpret_cast<PFN_vkVoidFunction>(fake_destroy_fence);
	}
	if (n == "vkGetFenceStatus") {
		return reinterpret_cast<PFN_vkVoidFunction>(fake_fence_status);
	}
	if (n == "vkResetFences") {
		return reinterpret_cast<PFN_vkVoidFunction>(fake_reset_fences);
	}
	if (n == "vkWaitForFences") {
		return reinterpret_cast<PFN_vkVoidFunction>(fake_wait_fences);
	}
	if (n == "vkQueueSubmit") {
		return reinterpret_cast<PFN_vkVoidFunction>(fake_submit);
	}
	return nullptr;
}

//! Fresh layer state and GPU; returns the compositor's (wrapped) vkQueueSubmit.
PFN_vkQueueSubmit
setup()
{
	memset(g_devs, 0, sizeof(g_devs));
	memset(g_queues, 0, sizeof(g_queues));
	memset(g_entries, 0, sizeof(g_entries));
	g_clock = g_last_submit = 0;
	g_active = g_unassigned = 0;
	g_early = 0;
	g_patched = 1;
	g_gpu.clear();
	g_fence_list.assign(1, {});
	g_fences_made = g_empty_submits = 0;
	fq_device_created(dev(), fake_gdpa);
	return reinterpret_cast<PFN_vkQueueSubmit>(
	    fq_device_proc(dev(), "vkQueueSubmit", reinterpret_cast<PFN_vkVoidFunction>(fake_submit)));
}

VkResult
app_submit(PFN_vkQueueSubmit submit, VkQueue q)
{
	VkSubmitInfo si = {};
	si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	return submit(q, 1, &si, VK_NULL_HANDLE);
}

void
finish_all(VkQueue q)
{
	g_gpu[q].finished = g_gpu[q].submitted;
}

int g_query_a, g_query_b; // Facet's query objects: only their addresses matter

} // namespace

TEST_CASE("facet event query: nothing fenced before the first insert (driver direct mode off)")
{
	PFN_vkQueueSubmit submit = setup();
	REQUIRE(submit != nullptr);
	for (int i = 0; i < 20; i++) {
		CHECK(app_submit(submit, qg()) == VK_SUCCESS);
		CHECK(app_submit(submit, qc()) == VK_SUCCESS);
	}
	CHECK(g_empty_submits == 0);
	CHECK(g_fences_made == 0);
	CHECK(g_gpu[qg()].submitted == 20);
}

TEST_CASE("facet event query: never inserted reads as not done (as SteamVR's Vulkan renderer)")
{
	PFN_vkQueueSubmit submit = setup();
	fq_insert(nullptr, &g_query_a);
	app_submit(submit, qg());
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_b) == false);
	CHECK(fq_complete(nullptr, &g_query_a) == true);
}

TEST_CASE("facet event query: not done before anything is submitted after the insert")
{
	PFN_vkQueueSubmit submit = setup();
	app_submit(submit, qg());
	fq_insert(nullptr, &g_query_a);
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_a) == false);
	app_submit(submit, qg());
	CHECK(fq_complete(nullptr, &g_query_a) == false); // submitted, still running
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_a) == true);
}

TEST_CASE("facet event query: the next submit on another queue doesn't finish it (the old early answer)")
{
	PFN_vkQueueSubmit submit = setup();
	fq_insert(nullptr, &g_query_a);
	app_submit(submit, qc()); // the first submit after the insert is on the compute queue
	app_submit(submit, qg()); // Facet's work goes out on the graphics queue
	finish_all(qc());
	CHECK(fq_complete(nullptr, &g_query_a) == false); // the old check: done here
	CHECK(g_early == 1);
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_a) == true);
}

TEST_CASE("facet event query: waits for work already running on a queue that stays idle")
{
	PFN_vkQueueSubmit submit = setup();
	fq_insert(nullptr, &g_query_b); // starts fencing
	app_submit(submit, qg());
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_b) == true);
	app_submit(submit, qc()); // compute work, then nothing more on that queue
	fq_insert(nullptr, &g_query_a);
	app_submit(submit, qg());
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_a) == false); // compute still running
	finish_all(qc());
	CHECK(fq_complete(nullptr, &g_query_a) == true);
}

TEST_CASE("facet event query: a query inserted again waits for its new work")
{
	PFN_vkQueueSubmit submit = setup();
	fq_insert(nullptr, &g_query_a);
	app_submit(submit, qg());
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_a) == true);
	fq_insert(nullptr, &g_query_a);
	CHECK(fq_complete(nullptr, &g_query_a) == false);
	app_submit(submit, qg());
	CHECK(fq_complete(nullptr, &g_query_a) == false);
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_a) == true);
}

TEST_CASE("facet event query: fences are reused, not made per submit")
{
	PFN_vkQueueSubmit submit = setup();
	fq_insert(nullptr, &g_query_a);
	for (int i = 0; i < 500; i++) {
		app_submit(submit, qg());
		finish_all(qg());
		fq_complete(nullptr, &g_query_a);
	}
	CHECK(g_empty_submits == 500);
	CHECK(g_fences_made <= 2);
}

TEST_CASE("facet event query: GPU far behind, the ring full, nothing reads done early")
{
	PFN_vkQueueSubmit submit = setup();
	fq_insert(nullptr, &g_query_b);
	for (int i = 0; i < FQ_RING + 10; i++) { // more submits in flight than fences
		app_submit(submit, qg());
	}
	fq_insert(nullptr, &g_query_a);
	app_submit(submit, qg());
	g_gpu[qg()].finished = g_gpu[qg()].submitted - 2; // all but the last submit (and its fence)
	CHECK(fq_complete(nullptr, &g_query_a) == false);
	finish_all(qg());
	app_submit(submit, qg()); // the next fence covers what was left unfenced
	finish_all(qg());
	CHECK(fq_complete(nullptr, &g_query_a) == true);
}

TEST_CASE("facet event query: a destroyed device doesn't leave queries waiting")
{
	PFN_vkQueueSubmit submit = setup();
	fq_insert(nullptr, &g_query_a);
	app_submit(submit, qg());
	CHECK(fq_complete(nullptr, &g_query_a) == false);
	fq_device_destroyed(dev());
	CHECK(fq_complete(nullptr, &g_query_a) == true);
}
