// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  SteamVR's Facet renderer's missing event queries, filled in from our Vulkan layer, so SteamVR's own camera
 *         views (Room View, 2D and 3D) run in driver direct mode.
 *
 * With a direct-mode driver SteamVR's compositor draws with Facet, which in 2.19.6 creates event queries (an empty
 * placeholder) but aborts on inserting one or asking if it's done (ovrn_facet_find.h). SteamVR's tracked camera needs
 * both, so Room View aborted SteamVR in direct mode (2026-11-24, SteamVR-for-Linux #909). Here those two slots of
 * CFacetVRRenderer's vtable are pointed at:
 * - insert: the query gets a stamp;
 * - complete: done once, on every queue the compositor submits to, the work up to the insert is finished: from the
 *   first insert on, an empty vkQueueSubmit with a fence follows each of the compositor's submits (it signals "when all
 *   work previously submitted to the queue has completed", Vulkan spec). Which queue Facet's work went to isn't known,
 *   so all are asked (conservatively: possibly a little more). Until 2026-12-10 only the queue that happened to submit
 *   next was asked, which could read the query done while its work still ran on another queue.
 * Nothing changes before Facet's first insert: with driver direct mode off SteamVR uses its own Vulkan renderer
 * ("Using Vulkan Renderer"), Facet's slots are never called and no submit is fenced.
 * Facet's own objects aren't read or written: the queries are told apart by their address only. Patched only when the
 * slots are verified to be Facet's NOIMPL stubs (a SteamVR that implements them is left alone). PSVR2_FACET_PATCH=0
 * leaves Facet as it is.
 *
 * A query never inserted reads as not done, as SteamVR's own Vulkan renderer answers (vkGetEventStatus of an event never
 * set). Limits: at most 16 queues; submits from before the first insert count as finished.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "facet_event_query.h"
#include "../../state_trackers/steamvr_psvr2/ovrn_facet_find.h"

#include <vulkan/vk_layer.h>

#include <elf.h>
#include <link.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define FQ_DEVICES 8
#define FQ_QUEUES 16
#define FQ_RING 64
#define FQ_ENTRIES 1024

struct fq_dev
{
	void *key;
	VkDevice device;
	PFN_vkCreateFence create_fence;
	PFN_vkDestroyFence destroy_fence;
	PFN_vkGetFenceStatus fence_status;
	PFN_vkResetFences reset_fences;
	PFN_vkWaitForFences wait_fences;
	PFN_vkQueueSubmit next_submit; //!< for our empty submit: the next layer's
	PFN_vkQueueSubmit inner_submit;
	PFN_vkQueueSubmit2 inner_submit2;
	PFN_vkQueueSubmit2 inner_submit2_khr;
};

/*!
 * A queue the compositor submitted to (since the first insert), with our fences behind its submits.
 * Stamps come from one clock (g_clock) that also numbers the inserts; a submit and the fence placed right behind it share
 * a stamp (the fence is submitted inside the app's own submit call, so nothing else runs on that queue in between).
 */
struct fq_fence
{
	VkFence fence;
	uint64_t stamp;
	bool made;
	bool pending;
};

struct fq_queue
{
	VkQueue queue; //!< NULL: free
	void *dev_key;
	uint64_t last_submit; //!< stamp of its newest submit
	uint64_t done;        //!< newest stamp whose fence has signalled (work up to it finished)
	struct fq_fence ring[FQ_RING];
};

struct fq_entry
{
	const void *query; //!< NULL: free
	uint64_t seq;      //!< stamp of the insert
	int first_q;       //!< the queue of the first submit after the insert (-1: none yet); for the log only
};

static pthread_mutex_t g_fq = PTHREAD_MUTEX_INITIALIZER;
static struct fq_dev g_devs[FQ_DEVICES];
static struct fq_queue g_queues[FQ_QUEUES];
static struct fq_entry g_entries[FQ_ENTRIES];
static uint64_t g_clock = 0;
static uint64_t g_last_submit = 0; //!< stamp of the newest submit on any queue
static int g_active = 0;           //!< an insert happened: Facet is in use (driver direct mode), fence every submit
static int g_unassigned = 0;       //!< entries without first_q yet
static int g_tried = 0;
static int g_patched = 0;
static int g_complaints = 0;
static uint64_t g_early = 0; //!< answers the old one-queue check would have given too early (log only)

static void *
fq_key(const void *dispatchable)
{
	return *(void *const *)dispatchable;
}

static struct fq_dev *
fq_dev_of(void *key)
{
	for (int i = 0; i < FQ_DEVICES; i++) {
		if (g_devs[i].key == key && key != NULL) {
			return &g_devs[i];
		}
	}
	return NULL;
}

static struct fq_entry *
fq_entry_of(const void *query)
{
	for (int i = 0; i < FQ_ENTRIES; i++) {
		if (g_entries[i].query == query) {
			return &g_entries[i];
		}
	}
	return NULL;
}

static int
fq_queue_index(VkQueue queue, bool add)
{
	int free_slot = -1;
	for (int i = 0; i < FQ_QUEUES; i++) {
		if (g_queues[i].queue == queue && queue != VK_NULL_HANDLE) {
			return i;
		}
		if (g_queues[i].queue == VK_NULL_HANDLE && free_slot < 0) {
			free_slot = i;
		}
	}
	if (!add || free_slot < 0) {
		return -1;
	}
	memset(&g_queues[free_slot], 0, sizeof(g_queues[free_slot]));
	g_queues[free_slot].queue = queue;
	g_queues[free_slot].dev_key = fq_key(queue);
	return free_slot;
}

//! Collects the queue's signalled fences (a queue finishes its submits in order). An error (device lost) counts as done.
static void
fq_poll(struct fq_queue *q, struct fq_dev *d)
{
	for (int i = 0; i < FQ_RING; i++) {
		struct fq_fence *f = &q->ring[i];
		if (f->pending && d->fence_status(d->device, f->fence) != VK_NOT_READY) {
			f->pending = false;
			if (f->stamp > q->done) {
				q->done = f->stamp;
			}
		}
	}
}

/*!
 * Is the work before this insert finished on this queue? Which queue Facet's work went to isn't known, so every queue
 * the compositor uses is asked (the old check asked only the queue that happened to submit next, 2026-12-10):
 * - it submitted after the insert: its first submit after it is fenced and that fence has signalled;
 * - it didn't: its last submit (before the insert) is fenced and has signalled.
 */
static bool
fq_queue_done_for(struct fq_queue *q, uint64_t seq)
{
	if (q->last_submit == 0) {
		return true;
	}
	const uint64_t need = q->last_submit > seq ? seq + 1 : q->last_submit;
	return q->done >= need;
}

/*
 * Facet's slots, called as C++ member functions (this, query): the System V ABI passes them as two pointer arguments
 * and takes a bool back in al.
 */
static void
fq_insert(void *renderer, void *query)
{
	(void)renderer;
	if (query == NULL) {
		return;
	}
	pthread_mutex_lock(&g_fq);
	if (!g_active) {
		// Facet starts using event queries now; from here every submit is fenced. Submits before this weren't: they
		// count as finished (the camera's first query is inserted well after the compositor's start-up work).
		g_active = 1;
		for (int i = 0; i < FQ_QUEUES; i++) {
			g_queues[i].done = g_queues[i].last_submit;
		}
	}
	struct fq_entry *e = fq_entry_of(query);
	if (e == NULL) {
		e = fq_entry_of(NULL);
	}
	if (e == NULL) { // full: the oldest one goes (asked about again it reads as not done, as a never-set event)
		e = &g_entries[0];
		for (int i = 1; i < FQ_ENTRIES; i++) {
			if (g_entries[i].seq < e->seq) {
				e = &g_entries[i];
			}
		}
	}
	if (e->query == NULL || e->first_q >= 0) {
		g_unassigned++;
	}
	e->query = query;
	e->seq = ++g_clock;
	e->first_q = -1;
	pthread_mutex_unlock(&g_fq);
}

static bool
fq_complete(void *renderer, void *query)
{
	(void)renderer;
	pthread_mutex_lock(&g_fq);
	struct fq_entry *e = query != NULL ? fq_entry_of(query) : NULL;
	// Never inserted: not complete, as SteamVR's own Vulkan renderer answers for an event never set.
	bool done = e != NULL && g_last_submit > e->seq;
	bool old_done = false;
	for (int i = 0; done && i < FQ_QUEUES; i++) {
		struct fq_queue *q = &g_queues[i];
		struct fq_dev *d = q->queue != VK_NULL_HANDLE ? fq_dev_of(q->dev_key) : NULL;
		if (d == NULL) {
			continue;
		}
		fq_poll(q, d);
		done = fq_queue_done_for(q, e->seq);
	}
	if (!done && e != NULL && e->first_q >= 0) {
		old_done = g_queues[e->first_q].done >= e->seq + 1;
		if (old_done) {
			g_early++;
			if (g_early == 1 || g_early == 10 || g_early == 100 || g_early % 1000 == 0) {
				fprintf(stderr,
				        "PSVR2 layer: Facet event query %llu times not done yet on another queue where checking only the "
				        "next submit's queue would have read it done\n",
				        (unsigned long long)g_early);
			}
		}
	}
	pthread_mutex_unlock(&g_fq);
	return done;
}

//! Right after a submit on @p queue (inside the app's submit call): stamps it and puts a fence behind it.
static void
fq_after_submit(VkQueue queue)
{
	pthread_mutex_lock(&g_fq);
	struct fq_dev *d = fq_dev_of(fq_key(queue));
	const int qi = d != NULL ? fq_queue_index(queue, true) : -1;
	if (qi < 0) {
		if (d != NULL && g_complaints++ == 0) {
			fprintf(stderr, "PSVR2 layer: too many Vulkan queues for the Facet event queries\n");
		}
		pthread_mutex_unlock(&g_fq);
		return;
	}
	struct fq_queue *q = &g_queues[qi];
	const uint64_t s = ++g_clock;
	q->last_submit = s;
	g_last_submit = s;
	if (g_unassigned > 0) {
		for (int i = 0; i < FQ_ENTRIES; i++) {
			if (g_entries[i].query != NULL && g_entries[i].first_q < 0) {
				g_entries[i].first_q = qi;
			}
		}
		g_unassigned = 0;
	}
	fq_poll(q, d);
	struct fq_fence *f = NULL;
	for (int i = 0; i < FQ_RING && f == NULL; i++) {
		if (!q->ring[i].pending) {
			f = &q->ring[i];
		}
	}
	if (f == NULL) { // all in flight (the GPU far behind): wait for the oldest instead of leaving this submit unfenced
		f = &q->ring[0];
		for (int i = 1; i < FQ_RING; i++) {
			if (q->ring[i].stamp < f->stamp) {
				f = &q->ring[i];
			}
		}
		d->wait_fences(d->device, 1, &f->fence, VK_TRUE, 100000000ull);
		fq_poll(q, d);
		if (f->pending) { // still not: the next submit's fence covers this one too
			pthread_mutex_unlock(&g_fq);
			return;
		}
	}
	VkResult r = VK_SUCCESS;
	if (!f->made) {
		const VkFenceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
		r = d->create_fence(d->device, &ci, NULL, &f->fence);
		f->made = r == VK_SUCCESS;
	} else {
		r = d->reset_fences(d->device, 1, &f->fence);
	}
	if (r == VK_SUCCESS) {
		r = d->next_submit(queue, 0, NULL, f->fence);
	}
	if (r == VK_SUCCESS) {
		f->pending = true;
		f->stamp = s;
	} else {
		q->done = s; // no fence possible (device lost or out of memory): don't wait forever on this queue
	}
	pthread_mutex_unlock(&g_fq);
}

static VKAPI_ATTR VkResult VKAPI_CALL
fq_QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
	pthread_mutex_lock(&g_fq);
	struct fq_dev *d = fq_dev_of(fq_key(queue));
	PFN_vkQueueSubmit inner = d != NULL ? d->inner_submit : NULL;
	pthread_mutex_unlock(&g_fq);
	if (inner == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	const VkResult r = inner(queue, count, submits, fence);
	if (r == VK_SUCCESS && __atomic_load_n(&g_active, __ATOMIC_RELAXED)) {
		fq_after_submit(queue);
	}
	return r;
}

static VkResult
fq_submit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence, bool khr)
{
	pthread_mutex_lock(&g_fq);
	struct fq_dev *d = fq_dev_of(fq_key(queue));
	PFN_vkQueueSubmit2 inner = d != NULL ? (khr ? d->inner_submit2_khr : d->inner_submit2) : NULL;
	pthread_mutex_unlock(&g_fq);
	if (inner == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	const VkResult r = inner(queue, count, submits, fence);
	if (r == VK_SUCCESS && __atomic_load_n(&g_active, __ATOMIC_RELAXED)) {
		fq_after_submit(queue);
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
fq_QueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
	return fq_submit2(queue, count, submits, fence, false);
}

static VKAPI_ATTR VkResult VKAPI_CALL
fq_QueueSubmit2KHR(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submits, VkFence fence)
{
	return fq_submit2(queue, count, submits, fence, true);
}

struct fq_main
{
	uintptr_t base;
	const ElfW(Phdr) * ph;
	int phnum;
	bool found;
};

static int
fq_main_cb(struct dl_phdr_info *info, size_t size, void *data)
{
	(void)size;
	struct fq_main *m = (struct fq_main *)data;
	if (m->found) {
		return 1;
	}
	// The first object listed is the program itself.
	m->base = info->dlpi_addr;
	m->ph = info->dlpi_phdr;
	m->phnum = info->dlpi_phnum;
	m->found = true;
	return 1;
}

static bool
fq_in_compositor(void)
{
	char comm[64] = {0};
	FILE *f = fopen("/proc/self/comm", "r");
	if (f == NULL) {
		return false;
	}
	if (fgets(comm, sizeof(comm), f) == NULL) {
		comm[0] = '\0';
	}
	fclose(f);
	comm[strcspn(comm, "\n")] = '\0';
	return strcmp(comm, "vrcompositor") == 0;
}

void
fq_install(void)
{
	pthread_mutex_lock(&g_fq);
	if (g_tried) {
		pthread_mutex_unlock(&g_fq);
		return;
	}
	g_tried = 1;
	pthread_mutex_unlock(&g_fq);
	const char *off = getenv("PSVR2_FACET_PATCH");
	if ((off != NULL && strcmp(off, "0") == 0) || !fq_in_compositor()) {
		return;
	}
	struct fq_main m = {0};
	dl_iterate_phdr(fq_main_cb, &m);
	if (!m.found) {
		return;
	}
	struct ovrn_facet_image im;
	memset(&im, 0, sizeof(im));
	im.base = m.base;
	uintptr_t relro_lo = 0, relro_hi = 0;
	for (int i = 0; i < m.phnum; i++) {
		const ElfW(Phdr) *p = &m.ph[i];
		if (p->p_type == PT_LOAD && im.nseg < 16) {
			struct ovrn_facet_seg *s = &im.seg[im.nseg++];
			s->va = p->p_vaddr;
			s->size = p->p_filesz;
			s->data = (const uint8_t *)(m.base + p->p_vaddr);
			s->exec = (p->p_flags & PF_X) != 0;
		} else if (p->p_type == PT_GNU_RELRO) {
			relro_lo = m.base + p->p_vaddr;
			relro_hi = relro_lo + p->p_memsz;
		}
	}
	const uint64_t vt = ovrn_facet_find(&im);
	if (vt == 0) {
		fprintf(stderr, "PSVR2 layer: Facet's event queries left as they are (not the layout this layer knows: "
		                "implemented, already patched or changed)\n");
		return;
	}
	void **slots = (void **)(m.base + vt);
	const uintptr_t lo = (uintptr_t)&slots[OVRN_FACET_SLOT_INSERT];
	const uintptr_t hi = (uintptr_t)&slots[OVRN_FACET_SLOT_COMPLETE + 1];
	const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE);
	const uintptr_t p0 = lo & ~(page - 1), p1 = (hi + page - 1) & ~(page - 1);
	const bool relro = lo >= relro_lo && hi <= relro_hi;
	if (mprotect((void *)p0, p1 - p0, PROT_READ | PROT_WRITE) != 0) {
		fprintf(stderr, "PSVR2 layer: Facet's event queries not patched (mprotect failed)\n");
		return;
	}
	// Function pointers stored as the vtable's entries (memcpy: ISO C has no cast between the two).
	void (*ins)(void *, void *) = fq_insert;
	bool (*done)(void *, void *) = fq_complete;
	memcpy(&slots[OVRN_FACET_SLOT_INSERT], &ins, sizeof(ins));
	memcpy(&slots[OVRN_FACET_SLOT_COMPLETE], &done, sizeof(done));
	mprotect((void *)p0, p1 - p0, relro ? PROT_READ : (PROT_READ | PROT_WRITE));
	pthread_mutex_lock(&g_fq);
	g_patched = 1;
	pthread_mutex_unlock(&g_fq);
	fprintf(stderr, "PSVR2 layer: Facet's event-query insert and complete filled in (vtable +0x%llx, slots %d and %d), "
	                "so SteamVR's camera views run in driver direct mode (SteamVR-for-Linux #909)\n",
	        (unsigned long long)vt, OVRN_FACET_SLOT_INSERT, OVRN_FACET_SLOT_COMPLETE);
}

void
fq_device_created(VkDevice device, PFN_vkGetDeviceProcAddr gdpa)
{
	pthread_mutex_lock(&g_fq);
	if (!g_patched) {
		pthread_mutex_unlock(&g_fq);
		return;
	}
	struct fq_dev *d = fq_dev_of(fq_key(device));
	if (d == NULL) {
		for (int i = 0; i < FQ_DEVICES && d == NULL; i++) {
			if (g_devs[i].key == NULL) {
				d = &g_devs[i];
			}
		}
	}
	if (d != NULL) {
		memset(d, 0, sizeof(*d));
		d->key = fq_key(device);
		d->device = device;
		d->create_fence = (PFN_vkCreateFence)gdpa(device, "vkCreateFence");
		d->destroy_fence = (PFN_vkDestroyFence)gdpa(device, "vkDestroyFence");
		d->fence_status = (PFN_vkGetFenceStatus)gdpa(device, "vkGetFenceStatus");
		d->reset_fences = (PFN_vkResetFences)gdpa(device, "vkResetFences");
		d->wait_fences = (PFN_vkWaitForFences)gdpa(device, "vkWaitForFences");
		d->next_submit = (PFN_vkQueueSubmit)gdpa(device, "vkQueueSubmit");
		if (d->create_fence == NULL || d->destroy_fence == NULL || d->fence_status == NULL ||
		    d->reset_fences == NULL || d->wait_fences == NULL || d->next_submit == NULL) {
			memset(d, 0, sizeof(*d));
		}
	} else if (g_complaints++ == 0) {
		fprintf(stderr, "PSVR2 layer: too many Vulkan devices for the Facet event queries\n");
	}
	pthread_mutex_unlock(&g_fq);
}

void
fq_device_destroyed(VkDevice device)
{
	pthread_mutex_lock(&g_fq);
	struct fq_dev *d = fq_dev_of(fq_key(device));
	if (d != NULL) {
		for (int i = 0; i < FQ_QUEUES; i++) {
			struct fq_queue *q = &g_queues[i];
			if (q->queue == VK_NULL_HANDLE || q->dev_key != d->key) {
				continue;
			}
			for (int j = 0; j < FQ_RING; j++) {
				if (q->ring[j].made) {
					d->destroy_fence(d->device, q->ring[j].fence, NULL);
				}
			}
			memset(q, 0, sizeof(*q)); // its queries stop waiting on it
		}
		memset(d, 0, sizeof(*d));
	}
	pthread_mutex_unlock(&g_fq);
}

PFN_vkVoidFunction
fq_device_proc(VkDevice device, const char *name, PFN_vkVoidFunction inner)
{
	if (device == VK_NULL_HANDLE || inner == NULL || strncmp(name, "vkQueueSubmit", 13) != 0) {
		return NULL;
	}
	pthread_mutex_lock(&g_fq);
	struct fq_dev *d = g_patched ? fq_dev_of(fq_key(device)) : NULL;
	PFN_vkVoidFunction out = NULL;
	if (d != NULL) {
		if (strcmp(name, "vkQueueSubmit") == 0) {
			d->inner_submit = (PFN_vkQueueSubmit)inner;
			out = (PFN_vkVoidFunction)fq_QueueSubmit;
		} else if (strcmp(name, "vkQueueSubmit2") == 0) {
			d->inner_submit2 = (PFN_vkQueueSubmit2)inner;
			out = (PFN_vkVoidFunction)fq_QueueSubmit2;
		} else if (strcmp(name, "vkQueueSubmit2KHR") == 0) {
			d->inner_submit2_khr = (PFN_vkQueueSubmit2)inner;
			out = (PFN_vkVoidFunction)fq_QueueSubmit2KHR;
		}
	}
	pthread_mutex_unlock(&g_fq);
	return out;
}
