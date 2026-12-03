// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// Tests the display mode order layer (trial targets/steamvr_psvr2/display_mode_order_layer.c) without a GPU: a fake
// next layer/driver lists the PS VR2's modes as the NVIDIA driver does (issue #10's log), the layer reorders them, and
// SteamVR 2.19.6's mode choice (vrcompositor 0x1ed090..0x1ed1cb, 0x1ed730, from its disassembly) is replayed on the
// result. Usage: mode_order_test <layer.so> <wanted Hz> <expect: reorder|pass>; run as "vrcompositor" (run.sh).
#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *g_disp[4];
struct obj { void *disp; };
static struct obj g_instance = {g_disp};

static const struct { uint32_t w, h, mhz; } kModes[] = {
	{1920, 1080, 60000}, {1920, 1080, 59940}, {1920, 1080, 119880}, {1920, 1080, 23976},
	{1920, 1080, 50000}, {4000, 2040, 119880}, {4000, 2040, 89910}, {640, 480, 59940},
};
#define N_MODES (uint32_t)(sizeof(kModes) / sizeof(kModes[0]))

static VKAPI_ATTR VkResult VKAPI_CALL fake_modes(VkPhysicalDevice pd, VkDisplayKHR d, uint32_t *n, VkDisplayModePropertiesKHR *p)
{
	(void)pd; (void)d;
	if (p == NULL) { *n = N_MODES; return VK_SUCCESS; }
	uint32_t c = *n < N_MODES ? *n : N_MODES;
	for (uint32_t i = 0; i < c; i++) {
		p[i].displayMode = (VkDisplayModeKHR)(uintptr_t)(100 + i);
		p[i].parameters.visibleRegion.width = kModes[i].w;
		p[i].parameters.visibleRegion.height = kModes[i].h;
		p[i].parameters.refreshRate = kModes[i].mhz;
	}
	*n = c;
	return c < N_MODES ? VK_INCOMPLETE : VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL fake_modes2(VkPhysicalDevice pd, VkDisplayKHR d, uint32_t *n, VkDisplayModeProperties2KHR *p)
{
	if (p == NULL) return fake_modes(pd, d, n, NULL);
	VkDisplayModePropertiesKHR tmp[16];
	uint32_t c = *n;
	VkResult r = fake_modes(pd, d, &c, tmp);
	for (uint32_t i = 0; i < c; i++) p[i].displayModeProperties = tmp[i];
	*n = c;
	return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL fake_create(const VkInstanceCreateInfo *i, const VkAllocationCallbacks *a, VkInstance *out)
{
	(void)i; (void)a;
	*out = (VkInstance)&g_instance;
	return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL fake_destroy(VkInstance i, const VkAllocationCallbacks *a) { (void)i; (void)a; }
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fake_gipa(VkInstance inst, const char *name)
{
	(void)inst;
	if (!strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)fake_create;
	if (!strcmp(name, "vkDestroyInstance")) return (PFN_vkVoidFunction)fake_destroy;
	if (!strcmp(name, "vkGetDisplayModePropertiesKHR")) return (PFN_vkVoidFunction)fake_modes;
	if (!strcmp(name, "vkGetDisplayModeProperties2KHR")) return (PFN_vkVoidFunction)fake_modes2;
	return NULL;
}

// SteamVR's choice, as in vrcompositor 2.19.6: refresh starts at 90; modes of the headset's size, in list order; a rate
// already seen is skipped; the first one only gets its index and distance stored; a later one closer to the wanted rate
// writes the refresh and the index.
static void steamvr_choice(const VkDisplayModePropertiesKHR *m, uint32_t n, float wanted, float *refresh, int *index)
{
	*refresh = 90.0f; *index = -1;
	float seen[16]; int ns = 0; float best = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (m[i].parameters.visibleRegion.width != 4000 || m[i].parameters.visibleRegion.height != 2040) continue;
		float rate = (float)m[i].parameters.refreshRate * 0.001f;
		int dup = 0;
		for (int k = 0; k < ns; k++) dup |= seen[k] == rate;
		if (dup) continue;
		float d = fabsf(rate - wanted);
		if (ns == 0) { *index = (int)i; best = d; }
		else if (best > d) { *refresh = rate; *index = (int)i; best = d; }
		seen[ns++] = rate;
	}
}

int main(int argc, char **argv)
{
	if (argc < 4) { fprintf(stderr, "usage\n"); return 2; }
	const float wanted = (float)atof(argv[2]);
	const int expect_reorder = !strcmp(argv[3], "reorder");
	int fails = 0;
#define CHECK(c, ...) do { if (c) printf("PASS: "); else { printf("FAIL: "); fails++; } printf(__VA_ARGS__); printf("\n"); } while (0)

	// Without the layer: the bug as in the logs.
	{
		VkDisplayModePropertiesKHR m[16]; uint32_t n = 16;
		fake_modes(NULL, 0, &n, m);
		float r; int idx; steamvr_choice(m, n, wanted, &r, &idx);
		printf("without the layer: SteamVR picks mode %d, frame rate %.2f Hz (wanted %.2f)\n", idx, r, wanted);
	}
	void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
	if (!lib) { printf("FAIL: dlopen %s\n", dlerror()); return 1; }
	PFN_vkNegotiateLoaderLayerInterfaceVersion neg = (PFN_vkNegotiateLoaderLayerInterfaceVersion)dlsym(lib, "vkNegotiateLoaderLayerInterfaceVersion");
	VkNegotiateLayerInterface ni = {LAYER_NEGOTIATE_INTERFACE_STRUCT, NULL, 2, NULL, NULL, NULL};
	CHECK(neg && neg(&ni) == VK_SUCCESS && ni.pfnGetInstanceProcAddr && ni.pfnGetDeviceProcAddr, "loader interface negotiated");
	PFN_vkGetInstanceProcAddr gipa = ni.pfnGetInstanceProcAddr;
	VkLayerInstanceLink link = {NULL, fake_gipa, NULL};
	VkLayerInstanceCreateInfo lci = {VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO, NULL, VK_LAYER_LINK_INFO, {0}};
	lci.u.pLayerInfo = &link;
	VkInstanceCreateInfo ci = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, &lci, 0, NULL, 0, NULL, 0, NULL};
	VkInstance inst;
	PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
	CHECK(create && create(&ci, NULL, &inst) == VK_SUCCESS, "instance created through the layer");
	PFN_vkGetDisplayModePropertiesKHR gm = (PFN_vkGetDisplayModePropertiesKHR)gipa(inst, "vkGetDisplayModePropertiesKHR");
	PFN_vkGetDisplayModeProperties2KHR gm2 = (PFN_vkGetDisplayModeProperties2KHR)gipa(inst, "vkGetDisplayModeProperties2KHR");
	const int intercepted = gm != (PFN_vkGetDisplayModePropertiesKHR)fake_modes;
	VkPhysicalDevice pd = (VkPhysicalDevice)&g_instance; // same dispatch key as its instance, as with the loader
	VkDisplayModePropertiesKHR m[16]; uint32_t n = 0;
	CHECK(gm(pd, 0, &n, NULL) == VK_SUCCESS && n == N_MODES, "count query passes through (%u)", n);
	n = 16;
	CHECK(gm(pd, 0, &n, m) == VK_SUCCESS && n == N_MODES, "modes listed");
	int moved = 0;
	for (uint32_t i = 0; i < n; i++) moved |= m[i].parameters.refreshRate != kModes[i].mhz || m[i].parameters.visibleRegion.width != kModes[i].w;
	VkDisplayModeProperties2KHR m2[16]; uint32_t n2 = 16;
	CHECK(gm2(pd, 0, &n2, m2) == VK_SUCCESS && n2 == n, "2KHR modes listed");
	int same = 1;
	for (uint32_t i = 0; i < n; i++) same &= m2[i].displayModeProperties.displayMode == m[i].displayMode;
	CHECK(same, "both calls give the same order");
	float r; int idx; steamvr_choice(m, n, wanted, &r, &idx);
	printf("with the layer: order");
	for (uint32_t i = 0; i < n; i++) printf(" %ux%u@%.2f", m[i].parameters.visibleRegion.width, m[i].parameters.visibleRegion.height, m[i].parameters.refreshRate / 1000.0);
	printf("\nwith the layer: SteamVR picks mode %d (%ux%u@%.2f), frame rate %.2f Hz\n", idx,
	       idx >= 0 ? m[idx].parameters.visibleRegion.width : 0, idx >= 0 ? m[idx].parameters.visibleRegion.height : 0,
	       idx >= 0 ? m[idx].parameters.refreshRate / 1000.0 : 0, r);
	if (expect_reorder) {
		CHECK(intercepted, "the layer is active");
		CHECK(fabsf(r - wanted) < 0.01f, "SteamVR keeps the wanted rate (%.2f)", r);
		CHECK(idx >= 0 && fabsf(m[idx].parameters.refreshRate / 1000.0f - wanted) < 0.01f, "and picks the wanted mode");
		uint32_t smallest = 0xffffffff;
		for (uint32_t i = 0; i < n; i++) if (m[i].displayMode < (VkDisplayModeKHR)(uintptr_t)smallest) smallest = (uint32_t)(uintptr_t)m[i].displayMode;
		int all = 1; // every mode still there, each with its own handle and values
		for (uint32_t i = 0; i < n; i++) { uint32_t k = (uint32_t)(uintptr_t)m[i].displayMode - 100; all &= k < N_MODES && kModes[k].mhz == m[i].parameters.refreshRate && kModes[k].w == m[i].parameters.visibleRegion.width; }
		CHECK(all, "every mode kept with its own handle and values");
	} else {
		CHECK(!moved, "order unchanged");
	}
	// A short buffer (VK_INCOMPLETE) is left as the driver gave it.
	VkDisplayModePropertiesKHR s[6]; uint32_t ns = 6;
	CHECK(gm(pd, 0, &ns, s) == VK_INCOMPLETE && s[5].parameters.refreshRate == kModes[5].mhz, "incomplete list left alone");
	PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)gipa(inst, "vkDestroyInstance");
	destroy(inst, NULL);
	printf(fails ? "FAILED\n" : "OK\n");
	return fails ? 1 : 0;
}
