// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  SteamVR's Vulkan renderer releasing panel textures twice, repaired in the running compositor.
 *
 * SteamVR 2.19.6's compositor (build 27046145) frees textures of dashboard and overlay panels that are still in use
 * (SteamVR-for-Linux #1078): panels vanish or show the wrong picture, and the compositor crashes, mostly as it closes
 * (this headset's PC, 2026-12-09 to 12-11: 11 crashes through the release at +0x254a05). Two faults:
 *
 * 1. The per-panel cache (+0x188850) keeps a panel's texture in two places, +0x4120 and +0x4130. A new picture
 *    releases both, but when the new one has a single mip level only +0x4120 gets it. The release (DestroyTexture,
 *    +0x443880) clears the caller's pointer only when it was the last user, so +0x4130 can keep the old texture, and
 *    the next new picture releases that one again: somebody else's, by then. Repaired where it goes wrong: that branch
 *    clears +0x4130 too.
 * 2. The renderer's texture bookkeeping (use counts, handle maps, descriptor-set caches, the lists of things to free
 *    later) is changed by the threads that serve the apps and by the render thread without a lock. Repaired with two
 *    mutexes: a recursive one around the functions that use the bookkeeping, and one only for linking into and
 *    unlinking from the free-later lists, held for a few pointer writes and never while calling anything.
 *
 * Both faults were found, and both repairs worked out and tested on an AMD card, by koma-cute in that issue
 * (2026-12-10, CC0-1.0); this is the same repair made in the running program instead of in SteamVR's files.
 *
 * Only for the build it was checked on: the code of every function involved is compared (a hash) before anything is
 * changed, and then all of it is changed or nothing. Any other SteamVR is left alone. SteamVR's files aren't touched.
 *
 * OFF since 2026-12-11, kept in case it's needed again: SteamVR 2.19.7 fixed fault 1 itself (its DestroyTexture clears
 * the caller's pointer on every release). It still has no lock around the bookkeeping (fault 2). PSVR2_RENDERER_FIX=1 in
 * the compositor's environment turns this on; a SteamVR started through Steam doesn't pass that on, so to ship it for
 * another build, change the default in rf_install, and RF_BUILD, RF_HASH and the addresses for that build. Never run in
 * a headset: checked offline only, on the compositor's own code.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "renderer_fix.h"

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define RF_BUILD "2.19.6 (27046145)"
#define RF_HASH 0xf7a3f84bdd0e3136ull // of rf_code below, in that build

/*
 *
 * What the hooks call.
 *
 */

static pthread_mutex_t g_textures = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static pthread_mutex_t g_later = PTHREAD_MUTEX_INITIALIZER;

//! The renderer's free-later list node: std::list's links, then what to free.
struct rf_node
{
	struct rf_node *next;
	struct rf_node *prev;
	uint32_t type;
	uint32_t pad;
	uint64_t arg0;
	uint64_t arg1;
};

static void (*g_dispatch)(void *renderer, uint32_t type, uint64_t arg0, uint64_t arg1);
static void (*g_delete)(void *);

__attribute__((used)) static void
rf_lock(void)
{
	pthread_mutex_lock(&g_textures);
}

__attribute__((used)) static void
rf_unlock(void)
{
	pthread_mutex_unlock(&g_textures);
}

//! std::list's insert (+0x4a3f50), which the free-later enqueue ends with: @p node before @p pos, under the lock.
static void
rf_list_insert(struct rf_node *node, struct rf_node *pos)
{
	pthread_mutex_lock(&g_later);
	struct rf_node *prev = pos->prev;
	node->next = pos;
	node->prev = prev;
	prev->next = node;
	pos->prev = node;
	pthread_mutex_unlock(&g_later);
}

//! The drain's loops for one list: each node unlinked under the lock, then freed without it (that calls Vulkan).
__attribute__((used)) static void
rf_drain(void *renderer, struct rf_node *head)
{
	for (;;) {
		pthread_mutex_lock(&g_later);
		struct rf_node *node = head->next;
		if (node == head) {
			pthread_mutex_unlock(&g_later);
			return;
		}
		head->next = node->next;
		node->next->prev = head;
		pthread_mutex_unlock(&g_later);
		g_dispatch(renderer, node->type, node->arg0, node->arg1);
		g_delete(node);
	}
}

/*
 *
 * The hooks. A whole function run with the texture lock held: its first 6 bytes jump here, the lock is taken, the
 * function is called through a stub that has those 6 bytes' instructions, and the lock is released on its return.
 * None of these functions takes or returns floating-point values (checked: they read no xmm register before writing
 * it), so only the integer argument registers are kept over the lock. FRAME is the 8 bytes above the inner return
 * address: padding, or the function's one stack argument again.
 *
 */

#define RF_PAD "	subq $8, %rsp\n"
#define RF_STACK_ARG "	pushq 8(%rsp)\n"
#define RF_PROLOGUE_A "	pushq %rbp\n	movq %rsp, %rbp\n	pushq %r15\n"
#define RF_PROLOGUE_B "	pushq %rbp\n	xorl %eax, %eax\n	movq %rsp, %rbp\n"

#define RF_LOCKED(NAME, FRAME, FIRST)                                                                                  \
	__attribute__((used, visibility("hidden"))) uintptr_t rf_resume_##NAME;                                        \
	extern void rf_hook_##NAME(void) __attribute__((visibility("hidden")));                                        \
	__asm__(".text\n"                                                                                              \
	        "	.p2align 4\n"                                                                                  \
	        "	.hidden rf_hook_" #NAME "\n"                                                                   \
	        "	.globl rf_hook_" #NAME "\n"                                                                    \
	        "	.type rf_hook_" #NAME ", @function\n"                                                          \
	        "rf_hook_" #NAME ":\n"                                                                                 \
	        "	.cfi_startproc\n"                                                                              \
	        "	pushq %rdi\n	pushq %rsi\n	pushq %rdx\n	pushq %rcx\n	pushq %r8\n	pushq %r9\n"       \
	        "	subq $8, %rsp\n"                                                                               \
	        "	.cfi_adjust_cfa_offset 56\n"                                                                   \
	        "	call rf_lock\n"                                                                                \
	        "	addq $8, %rsp\n"                                                                               \
	        "	popq %r9\n	popq %r8\n	popq %rcx\n	popq %rdx\n	popq %rsi\n	popq %rdi\n"           \
	        "	.cfi_adjust_cfa_offset -56\n" FRAME                                                            \
	        "	.cfi_adjust_cfa_offset 8\n"                                                                    \
	        "	call 1f\n"                                                                                     \
	        "	pushq %rax\n	pushq %rdx\n"                                                                  \
	        "	.cfi_adjust_cfa_offset 16\n"                                                                   \
	        "	call rf_unlock\n"                                                                              \
	        "	popq %rdx\n	popq %rax\n"                                                                   \
	        "	addq $8, %rsp\n"                                                                               \
	        "	.cfi_adjust_cfa_offset -24\n"                                                                  \
	        "	ret\n"                                                                                         \
	        "	.cfi_endproc\n"                                                                                \
	        "1:\n" FIRST "	jmpq *rf_resume_" #NAME "(%rip)\n"                                                     \
	        "	.size rf_hook_" #NAME ", .-rf_hook_" #NAME "\n")

RF_LOCKED(destroy, RF_PAD, RF_PROLOGUE_A);
RF_LOCKED(purge_a, RF_PAD, RF_PROLOGUE_A);
RF_LOCKED(purge_b, RF_PAD, RF_PROLOGUE_A);
RF_LOCKED(sets_a, RF_PAD, RF_PROLOGUE_A);
RF_LOCKED(sets_b, RF_PAD, RF_PROLOGUE_A);
RF_LOCKED(create, RF_PAD, RF_PROLOGUE_A);
RF_LOCKED(import, RF_STACK_ARG, RF_PROLOGUE_B);
RF_LOCKED(wrap, RF_PAD, RF_PROLOGUE_A);
RF_LOCKED(setup, RF_PAD, RF_PROLOGUE_A);

//! The per-panel cache's single-mip branch: the new texture in +0x4120, and +0x4130 cleared (fault 1).
__attribute__((used, visibility("hidden"))) uintptr_t rf_resume_store;
extern void
rf_hook_store(void) __attribute__((visibility("hidden")));
__asm__(".text\n"
        "	.p2align 4\n"
        "	.hidden rf_hook_store\n"
        "	.globl rf_hook_store\n"
        "	.type rf_hook_store, @function\n"
        "rf_hook_store:\n"
        "	movq %r13, 0x4120(%rbx,%r14,1)\n"
        "	movq $0, 0x4130(%rbx,%r14,1)\n"
        "	jmpq *rf_resume_store(%rip)\n"
        "	.size rf_hook_store, .-rf_hook_store\n");

/*
 * In the drain (+0x437790), for its walk, its freeing loop and the list's reset: r12 the list, r13 the renderer, r14
 * the frame. The code after them expects rax = frame * 27 and rdi = the renderer, which they left behind.
 */
__attribute__((used, visibility("hidden"))) uintptr_t rf_resume_drain;
extern void
rf_hook_drain(void) __attribute__((visibility("hidden")));
__asm__(".text\n"
        "	.p2align 4\n"
        "	.hidden rf_hook_drain\n"
        "	.globl rf_hook_drain\n"
        "	.type rf_hook_drain, @function\n"
        "rf_hook_drain:\n"
        "	movq %r13, %rdi\n"
        "	movq %r12, %rsi\n"
        "	call rf_drain\n"
        "	leaq (%r14,%r14,2), %rax\n"
        "	leaq (%rax,%rax,8), %rax\n"
        "	movq %r13, %rdi\n"
        "	jmpq *rf_resume_drain(%rip)\n"
        "	.size rf_hook_drain, .-rf_hook_drain\n");

/*
 *
 * Where they go.
 *
 */

struct rf_hook
{
	uint32_t at;       //!< what is replaced, from the image's base
	uint32_t len;      //!< its whole instructions, at least 5 bytes
	void (*to)(void);  //!< what runs instead
	uint32_t resume;   //!< where the hook goes on in the original (0: it doesn't)
	uintptr_t *resume_var;
};

static const struct rf_hook rf_hooks[] = {
    {0x188a43, 10, rf_hook_store, 0x188a1c, &rf_resume_store},
    {0x443880, 6, rf_hook_destroy, 0x443886, &rf_resume_destroy}, // DestroyTexture
    {0x443520, 6, rf_hook_purge_a, 0x443526, &rf_resume_purge_a}, // a texture's descriptor sets out of the caches
    {0x445340, 6, rf_hook_purge_b, 0x445346, &rf_resume_purge_b},
    {0x441250, 6, rf_hook_sets_a, 0x441256, &rf_resume_sets_a}, // descriptor sets from the caches, or new ones
    {0x442380, 6, rf_hook_sets_b, 0x442386, &rf_resume_sets_b},
    {0x445860, 6, rf_hook_create, 0x445866, &rf_resume_create}, // CreateTexture
    {0x433500, 6, rf_hook_import, 0x433506, &rf_resume_import}, // ImportTextureFromSharedHandle
    {0x4390c0, 6, rf_hook_wrap, 0x4390c6, &rf_resume_wrap},     // an app's VkImage as a texture
    {0x4417c0, 6, rf_hook_setup, 0x4417c6, &rf_resume_setup},   // per-panel setup on the render thread
    {0x4370f0, 5, (void (*)(void))rf_list_insert, 0, NULL},     // the free-later enqueue's two ends
    {0x43716b, 5, (void (*)(void))rf_list_insert, 0, NULL},
    {0x4377ba, 95, rf_hook_drain, 0x437819, &rf_resume_drain},
};
#define RF_HOOKS (sizeof(rf_hooks) / sizeof(rf_hooks[0]))

//! The code that has to be exactly the known build's: every function hooked, returned into or called.
static const struct
{
	uint32_t from, to;
} rf_code[] = {
    {0x188850, 0x188a93}, {0x433500, 0x4341cb}, {0x437080, 0x437170}, {0x437600, 0x437836}, {0x4390c0, 0x439643},
    {0x441250, 0x4417be}, {0x4417c0, 0x441d37}, {0x442380, 0x44289a}, {0x443520, 0x4437b6}, {0x443880, 0x443ed8},
    {0x445340, 0x445581}, {0x445860, 0x446c2e}, {0x4a0cf0, 0x4a0cf8}, {0x4a3f50, 0x4a3f67},
};
#define RF_DISPATCH 0x437600
#define RF_DELETE 0x4a0cf0

//! FNV-1a over rf_code; 0 when the code doesn't reach that far.
static uint64_t
rf_hash(uintptr_t base, uintptr_t text, size_t size)
{
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < sizeof(rf_code) / sizeof(rf_code[0]); i++) {
		const uintptr_t a = base + rf_code[i].from, b = base + rf_code[i].to;
		if (a < text || b > text + size) {
			return 0;
		}
		for (const uint8_t *p = (const uint8_t *)a; p < (const uint8_t *)b; p++) {
			h = (h ^ *p) * 0x100000001b3ull;
		}
	}
	return h;
}

//! A page within a 5-byte jump's reach (2 GB) of the code, for the long jumps to the hooks. NULL: none free.
static uint8_t *
rf_near_page(uintptr_t text, size_t size, size_t page)
{
	for (uintptr_t step = 0x10000; step < 0x40000000; step += 0x10000) {
		const uintptr_t tries[2] = {(text & ~(uintptr_t)0xffff) - step,
		                            ((text + size + 0xffff) & ~(uintptr_t)0xffff) + step};
		for (int i = 0; i < 2; i++) {
			void *p = mmap((void *)tries[i], page, PROT_READ | PROT_WRITE,
			               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
			if (p == (void *)tries[i]) {
				return (uint8_t *)p;
			}
			if (p != MAP_FAILED) {
				munmap(p, page); // a kernel that takes the address as a hint only
			}
		}
	}
	return NULL;
}

//! The pages of hook @p h, readable and executable, or writable as well.
static bool
rf_protect(uintptr_t base, const struct rf_hook *h, size_t page, bool writable)
{
	const uintptr_t from = (base + h->at) & ~(uintptr_t)(page - 1);
	const uintptr_t to = (base + h->at + h->len + page - 1) & ~(uintptr_t)(page - 1);
	return mprotect((void *)from, to - from, PROT_READ | PROT_EXEC | (writable ? PROT_WRITE : 0)) == 0;
}

bool
rf_install_at(uintptr_t base, uintptr_t text, size_t size, const char **why)
{
	if (rf_hash(base, text, size) != RF_HASH) {
		*why = "another SteamVR build than " RF_BUILD ", or already changed";
		return false;
	}
	const size_t page = (size_t)sysconf(_SC_PAGESIZE);
	uint8_t *jumps = rf_near_page(text, size, page);
	if (jumps == NULL) {
		*why = "no memory near its code";
		return false;
	}
	// jmp *0(%rip), then the address: 14 bytes, one every 16.
	for (size_t i = 0; i < RF_HOOKS; i++) {
		static const uint8_t jmp_abs[6] = {0xff, 0x25, 0, 0, 0, 0};
		memcpy(jumps + i * 16, jmp_abs, sizeof(jmp_abs));
		memcpy(jumps + i * 16 + 6, &rf_hooks[i].to, 8);
		if (rf_hooks[i].resume_var != NULL) {
			*rf_hooks[i].resume_var = base + rf_hooks[i].resume;
		}
	}
	const uintptr_t dispatch = base + RF_DISPATCH, del = base + RF_DELETE;
	memcpy(&g_dispatch, &dispatch, sizeof(dispatch));
	memcpy(&g_delete, &del, sizeof(del));
	bool ok = mprotect(jumps, page, PROT_READ | PROT_EXEC) == 0;
	// Every page first: nothing is changed unless all of it can be.
	for (size_t i = 0; ok && i < RF_HOOKS; i++) {
		ok = rf_protect(base, &rf_hooks[i], page, true);
	}
	if (ok) {
		for (size_t i = 0; i < RF_HOOKS; i++) {
			uint8_t *p = (uint8_t *)(base + rf_hooks[i].at);
			const int32_t rel = (int32_t)((intptr_t)(jumps + i * 16) - (intptr_t)(p + 5));
			memset(p, 0x90, rf_hooks[i].len);
			p[0] = 0xe9;
			memcpy(p + 1, &rel, 4);
		}
	}
	for (size_t i = 0; i < RF_HOOKS; i++) {
		(void)rf_protect(base, &rf_hooks[i], page, false);
	}
	if (!ok) {
		munmap(jumps, page);
		*why = "its code can't be changed here (mprotect refused)";
	}
	return ok;
}

struct rf_image
{
	uintptr_t base, text;
	size_t size;
};

static int
rf_image_cb(struct dl_phdr_info *info, size_t size, void *data)
{
	(void)size;
	struct rf_image *im = (struct rf_image *)data;
	im->base = info->dlpi_addr;
	for (int i = 0; i < info->dlpi_phnum; i++) {
		const ElfW(Phdr) *p = &info->dlpi_phdr[i];
		if (p->p_type == PT_LOAD && (p->p_flags & PF_X) != 0 && im->size == 0) {
			im->text = info->dlpi_addr + p->p_vaddr;
			im->size = p->p_memsz;
		}
	}
	return 1; // the first object listed is the program itself
}

static bool
rf_in_compositor(void)
{
	char comm[64] = {0};
	FILE *f = fopen("/proc/self/comm", "r");
	if (f == NULL) {
		return false;
	}
	const bool read = fgets(comm, sizeof(comm), f) != NULL;
	fclose(f);
	comm[strcspn(comm, "\n")] = '\0';
	return read && strcmp(comm, "vrcompositor") == 0;
}

void
rf_install(void)
{
	static int tried = 0;
	if (__atomic_exchange_n(&tried, 1, __ATOMIC_ACQ_REL) != 0) {
		return;
	}
	const char *on = getenv("PSVR2_RENDERER_FIX");
	if (on == NULL || strcmp(on, "1") != 0 || !rf_in_compositor()) {
		return; // off by default, see above
	}
	// The Vulkan loader unloads a layer with its instance, but the compositor keeps running into the hooks until it
	// ends: this library has to stay.
	Dl_info self;
	if (dladdr(&rf_resume_store, &self) == 0 || self.dli_fname == NULL ||
	    dlopen(self.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE) == NULL) {
		fprintf(stderr, "PSVR2 layer: SteamVR's Vulkan renderer left as it is (this layer can't be kept loaded)\n");
		return;
	}
	struct rf_image im = {0, 0, 0};
	dl_iterate_phdr(rf_image_cb, &im);
	const char *why = "";
	if (rf_install_at(im.base, im.text, im.size, &why)) {
		fprintf(stderr, "PSVR2 layer: SteamVR " RF_BUILD "'s Vulkan renderer repaired: panel textures released once, "
		                "and by one thread at a time (SteamVR-for-Linux #1078)\n");
	} else {
		fprintf(stderr, "PSVR2 layer: SteamVR's Vulkan renderer left as it is: %s\n", why);
	}
}
