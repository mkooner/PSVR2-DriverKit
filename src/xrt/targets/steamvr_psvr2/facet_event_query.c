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
 * - insert: the query is marked pending;
 * - complete: done once a fence submitted after the queue submit that followed the insert has signalled. An empty
 *   vkQueueSubmit with a fence signals "when all work previously submitted to the queue has completed" (Vulkan spec),
 *   so the work recorded before the insert is finished by then (conservatively: possibly a little more).
 * Facet's own objects aren't read or written: the queries are told apart by their address only. Patched only when the
 * slots are verified to be Facet's NOIMPL stubs (a SteamVR that implements them is left alone). PSVR2_FACET_PATCH=0
 * leaves Facet as it is.
 *
 * Limits: an insert is fenced on the queue of the next submit after it (SteamVR's compositor submits its frame work on
 * one queue); a query that is never inserted reads as done.
 */

#define _GNU_SOURCE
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
#define FQ_FENCES 32
#define FQ_ENTRIES 256

struct fq_dev
{
	void *key;
	VkDevice device;
	PFN_vkCreateFence create_fence;
	PFN_vkDestroyFence destroy_fence;
	PFN_vkGetFenceStatus fence_status;
	PFN_vkResetFences reset_fences;
	PFN_vkQueueSubmit next_submit; //!< for our empty submit: the next layer's
	PFN_vkQueueSubmit inner_submit;
	PFN_vkQueueSubmit2 inner_submit2;
	PFN_vkQueueSubmit2 inner_submit2_khr;
};

struct fq_fence
{
	VkFence fence;
	void *dev_key;
	int refs; //!< queries waiting on it
	bool used;
};

struct fq_entry
{
	const void *query; //!< NULL: free
	int fence;         //!< -1: inserted, not fenced yet
	uint64_t seq;
};

static pthread_mutex_t g_fq = PTHREAD_MUTEX_INITIALIZER;
static struct fq_dev g_devs[FQ_DEVICES];
static struct fq_fence g_fences[FQ_FENCES];
static struct fq_entry g_entries[FQ_ENTRIES];
static uint64_t g_seq = 0;
static int g_pending = 0; //!< entries inserted, not fenced yet (read without the lock as a hint)
static int g_tried = 0;
static int g_patched = 0;
static int g_complaints = 0;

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

static void
fq_unref(struct fq_entry *e)
{
	if (e->fence >= 0 && g_fences[e->fence].refs > 0) {
		g_fences[e->fence].refs--;
	} else if (e->fence < 0 && e->query != NULL && g_pending > 0) {
		g_pending--;
	}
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
	struct fq_entry *e = fq_entry_of(query);
	if (e == NULL) {
		e = fq_entry_of(NULL);
	}
	if (e == NULL) { // full: the oldest one goes (it reads as done from then on)
		e = &g_entries[0];
		for (int i = 1; i < FQ_ENTRIES; i++) {
			if (g_entries[i].seq < e->seq) {
				e = &g_entries[i];
			}
		}
	}
	if (e->query != NULL) {
		fq_unref(e);
	}
	e->query = query;
	e->fence = -1;
	e->seq = ++g_seq;
	g_pending++;
	pthread_mutex_unlock(&g_fq);
}

static bool
fq_complete(void *renderer, void *query)
{
	(void)renderer;
	pthread_mutex_lock(&g_fq);
	bool done = true;
	struct fq_entry *e = query != NULL ? fq_entry_of(query) : NULL;
	if (e != NULL) {
		if (e->fence < 0) {
			done = false;
		} else {
			const struct fq_fence *f = &g_fences[e->fence];
			struct fq_dev *d = fq_dev_of(f->dev_key);
			// VK_NOT_READY: still running; VK_SUCCESS or an error (device lost): nothing more to wait for.
			done = d == NULL || d->fence_status(d->device, f->fence) != VK_NOT_READY;
		}
	}
	pthread_mutex_unlock(&g_fq);
	return done;
}

//! After a submit on @p queue (the lock not held): fences the queries inserted before it.
static void
fq_fence_queue(VkQueue queue)
{
	pthread_mutex_lock(&g_fq);
	struct fq_dev *d = fq_dev_of(fq_key(queue));
	if (d == NULL || g_pending == 0) {
		pthread_mutex_unlock(&g_fq);
		return;
	}
	int pick = -1;
	for (int i = 0; i < FQ_FENCES && pick < 0; i++) {
		struct fq_fence *f = &g_fences[i];
		if (f->used && f->dev_key == d->key && f->refs == 0 &&
		    d->fence_status(d->device, f->fence) == VK_SUCCESS && d->reset_fences(d->device, 1, &f->fence) == VK_SUCCESS) {
			pick = i;
		}
	}
	for (int i = 0; i < FQ_FENCES && pick < 0; i++) {
		struct fq_fence *f = &g_fences[i];
		if (!f->used) {
			const VkFenceCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
			if (d->create_fence(d->device, &ci, NULL, &f->fence) == VK_SUCCESS) {
				f->used = true;
				f->dev_key = d->key;
				f->refs = 0;
				pick = i;
			}
			break;
		}
	}
	if (pick < 0) { // every fence busy: the next submit tries again
		pthread_mutex_unlock(&g_fq);
		return;
	}
	struct fq_fence *f = &g_fences[pick];
	if (d->next_submit(queue, 0, NULL, f->fence) != VK_SUCCESS) {
		d->destroy_fence(d->device, f->fence, NULL);
		memset(f, 0, sizeof(*f));
		pthread_mutex_unlock(&g_fq);
		return;
	}
	for (int i = 0; i < FQ_ENTRIES; i++) {
		if (g_entries[i].query != NULL && g_entries[i].fence < 0) {
			g_entries[i].fence = pick;
			f->refs++;
		}
	}
	g_pending = 0;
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
	if (r == VK_SUCCESS && count > 0 && __atomic_load_n(&g_pending, __ATOMIC_RELAXED) > 0) {
		fq_fence_queue(queue);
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
	if (r == VK_SUCCESS && count > 0 && __atomic_load_n(&g_pending, __ATOMIC_RELAXED) > 0) {
		fq_fence_queue(queue);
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
		d->next_submit = (PFN_vkQueueSubmit)gdpa(device, "vkQueueSubmit");
		if (d->create_fence == NULL || d->destroy_fence == NULL || d->fence_status == NULL ||
		    d->reset_fences == NULL || d->next_submit == NULL) {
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
		for (int i = 0; i < FQ_FENCES; i++) {
			if (g_fences[i].used && g_fences[i].dev_key == d->key) {
				d->destroy_fence(d->device, g_fences[i].fence, NULL);
				for (int j = 0; j < FQ_ENTRIES; j++) {
					if (g_entries[j].fence == i) {
						memset(&g_entries[j], 0, sizeof(g_entries[j])); // reads as done
					}
				}
				memset(&g_fences[i], 0, sizeof(g_fences[i]));
			}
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
