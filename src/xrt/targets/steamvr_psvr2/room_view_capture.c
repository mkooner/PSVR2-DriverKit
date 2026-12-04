// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Measurement only: logs what SteamVR's compositor feeds its Room View camera shaders
 *         (tracked_camera_reprojection_vs/ps): the constant block (4 matrices, scales, offsets, ranges), the vertex and
 *         index buffers of the draw and, where they're mapped, their contents. Once a second.
 *
 * Part of the display mode order layer's library (display_mode_order_layer.c), active only inside vrcompositor and
 * only while the trigger file exists (<runtime dir>/psvr2-driverkit/room-view-capture, whose first line is the log
 * path; the driver writes it with OVRN_ROOM_VIEW_CAPTURE=1). Otherwise no device function is intercepted.
 *
 * How the values are found: the shader modules are recognised by their bytes (SteamVR's resources/shaders/vulkan
 * files), their pipelines remembered; each draw with such a pipeline records its set 0 bindings 0 (vertex constants)
 * and 4 (pixel constants) as bound then (descriptor sets with their dynamic offsets, update templates, push descriptors)
 * and its vertex / index buffers; at the submit the constant blocks are read from the buffers' mapped memory (or from
 * vkCmdUpdateBuffer's data in the same command buffer).
 */

#include "room_view_capture.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RVC_MAX 4096
#define RVC_MAX_DEV 8
#define RVC_MAX_DRAWS 32
#define RVC_BLOCK 400 // the constant block: 388 bytes (struct in both shaders), read 400

struct dev_fns
{
	void *key;
	VkDevice device;
	PFN_vkGetDeviceProcAddr gdpa;
	PFN_vkCreateShaderModule CreateShaderModule;
	PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
	PFN_vkCreateBuffer CreateBuffer;
	PFN_vkBindBufferMemory BindBufferMemory;
	PFN_vkBindBufferMemory2 BindBufferMemory2;
	PFN_vkMapMemory MapMemory;
	PFN_vkUnmapMemory UnmapMemory;
	PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
	PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
	PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
	PFN_vkCreateDescriptorUpdateTemplate CreateDescriptorUpdateTemplate;
	PFN_vkUpdateDescriptorSetWithTemplate UpdateDescriptorSetWithTemplate;
	PFN_vkBeginCommandBuffer BeginCommandBuffer;
	PFN_vkCmdBindPipeline CmdBindPipeline;
	PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
	PFN_vkCmdPushDescriptorSetKHR CmdPushDescriptorSetKHR;
	PFN_vkCmdPushDescriptorSetWithTemplateKHR CmdPushDescriptorSetWithTemplateKHR;
	PFN_vkCmdPushConstants CmdPushConstants;
	PFN_vkCmdUpdateBuffer CmdUpdateBuffer;
	PFN_vkCmdCopyBuffer CmdCopyBuffer;
	PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
	PFN_vkCmdPipelineBarrier2 CmdPipelineBarrier2;
	PFN_vkCmdBindVertexBuffers CmdBindVertexBuffers;
	PFN_vkCmdBindIndexBuffer CmdBindIndexBuffer;
	PFN_vkCmdDraw CmdDraw;
	PFN_vkCmdDrawIndexed CmdDrawIndexed;
	PFN_vkQueueSubmit QueueSubmit;
	PFN_vkQueueSubmit2 QueueSubmit2;
	// The headset picture's read-back (vkQueuePresentKHR).
	PFN_vkSetDeviceLoaderData set_data;
	VkPhysicalDeviceMemoryProperties mp;
	PFN_vkGetDeviceQueue GetDeviceQueue;
	PFN_vkCreateSwapchainKHR CreateSwapchainKHR;
	PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR;
	PFN_vkQueuePresentKHR QueuePresentKHR;
	PFN_vkCreateCommandPool CreateCommandPool;
	PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
	PFN_vkEndCommandBuffer EndCommandBuffer;
	PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
	PFN_vkCreateFence CreateFence;
	PFN_vkWaitForFences WaitForFences;
	PFN_vkResetFences ResetFences;
	PFN_vkCreateSemaphore CreateSemaphore;
	PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
	PFN_vkAllocateMemory AllocateMemory;
	PFN_vkResetCommandBuffer ResetCommandBuffer;
};

static struct dev_fns g_devs[RVC_MAX_DEV];
static pthread_mutex_t g_rvc = PTHREAD_MUTEX_INITIALIZER;
static int g_on = -1;
static char g_path[512];
static FILE *g_out;
static double g_last_log;
static unsigned g_logged_draws;

// SteamVR's reprojection shaders, by file.
static const char *const k_shaders[] = {
    "tracked_camera_reprojection_vs.spv",
    "tracked_camera_reprojection_ps.spv",
    "tracked_camera_reprojection_simplified_vs.spv",
    "tracked_camera_reprojection_simplified_sharpen_vs.spv",
    "tracked_camera_reprojection_simplified_monochrome_ps.spv",
    "tracked_camera_reprojection_simplified_monochrome_nv12_ps.spv",
    "tracked_camera_reprojection_simplified_rgb_nv12_ps.spv",
    "tracked_camera_reprojection_simplified_sharpen_monochrome_ps.spv",
    "tracked_camera_reprojection_simplified_sharpen_monochrome_nv12_ps.spv",
    "tracked_camera_reprojection_simplified_sharpen_rgb_nv12_ps.spv",
    "tracked_camera_vs.spv",
    "tracked_camera_ps.spv",
};
#define K_SHADERS ((int)(sizeof(k_shaders) / sizeof(k_shaders[0])))
static void *g_shader_bytes[K_SHADERS];
static size_t g_shader_size[K_SHADERS];

// Handle tables (linear; a few hundred entries at most in vrcompositor).
struct kv
{
	uint64_t k;
	int64_t a, b, c, d;
};
struct table
{
	struct kv e[RVC_MAX];
	int n;
};
static struct table g_modules;   // module -> shader index + 1
static struct table g_pipelines; // pipeline -> vs index + 1 (a), ps index + 1 (b)
static struct table g_buffers;   // buffer -> memory (a), memory offset (b), size (c)
static struct table g_mapped;    // memory -> pointer to its offset 0 (a)
static struct table g_layouts;   // set layout -> bitmask of dynamic buffer bindings (a), up to binding 31
static struct table g_sets;      // set -> layout (a)
static struct table g_bind0;     // set -> buffer (a), offset (b), range (c) of binding 0
static struct table g_bind4;     // set -> the same for binding 4
static struct table g_meshbufs;  // vertex buffer of a capture draw -> uploads seen (a), uploads in the same command buffer
                                 // as a later draw from it (b), uploads elsewhere (c), draws (d)

static struct kv *
tfind(struct table *t, uint64_t k)
{
	for (int i = 0; i < t->n; i++) {
		if (t->e[i].k == k) {
			return &t->e[i];
		}
	}
	return NULL;
}

static struct kv *
tput(struct table *t, uint64_t k)
{
	struct kv *e = tfind(t, k);
	if (e == NULL && t->n < RVC_MAX) {
		e = &t->e[t->n++];
		memset(e, 0, sizeof(*e));
		e->k = k;
	}
	return e;
}

// Templates: entries kept per template.
struct tmpl
{
	uint64_t handle;
	uint32_t count;
	VkDescriptorUpdateTemplateEntry e[16];
	VkDescriptorUpdateTemplateType type;
	uint32_t set;
};
static struct tmpl g_tmpl[256];
static int g_ntmpl;

// Per command buffer state.
struct binding
{
	uint64_t buffer;
	int64_t offset, range;
};
struct draw
{
	int vs, ps;
	struct binding b0, b4;
	uint64_t vbuf;
	int64_t voff;
	uint64_t ibuf;
	int64_t ioff;
	int itype;
	uint32_t count, first, vfirst;
	int indexed;
	uint8_t pc[128];
	uint32_t pc_size;
	int has_block;           // the constant block as it was when the draw was recorded (preceding update)
	uint8_t block[RVC_BLOCK];
};
struct upd
{
	uint64_t buffer;
	int64_t offset;
	uint32_t size;
	uint8_t data[RVC_BLOCK];
};
struct cmd
{
	uint64_t cb;
	uint64_t pipeline;
	struct binding set0_b0, set0_b4;
	uint64_t vbuf;
	int64_t voff;
	uint64_t ibuf;
	int64_t ioff;
	int itype;
	uint8_t pc[128];
	uint32_t pc_size;
	struct draw draws[RVC_MAX_DRAWS];
	int ndraws;
	struct upd upd[2];  // unused (kept small); the latest update per buffer is in last_upd
	int nupd;
	struct upd last_upd; // the latest vkCmdUpdateBuffer in this command buffer
	uint64_t copies[16]; // destination buffers of vkCmdCopyBuffer / vkCmdUpdateBuffer in this command buffer
	int ncopies;
	char seq[64];         // order of events: C copy/update into any buffer, B barrier to vertex input, D capture draw
	int nseq;
};
static struct cmd g_cmds[256];
static int g_ncmds;
// The latest vkCmdUpdateBuffer data per buffer and offset, from any command buffer (another pass's constants).
static struct upd g_lastupd[64];
static int g_nlastupd;

static void
remember_update(uint64_t b, int64_t off, uint32_t size, const void *data)
{
	if (size > RVC_BLOCK) {
		return;
	}
	struct upd *u = NULL;
	for (int i = 0; i < g_nlastupd; i++) {
		if (g_lastupd[i].buffer == b && g_lastupd[i].offset == off) {
			u = &g_lastupd[i];
		}
	}
	if (u == NULL) {
		u = g_nlastupd < 64 ? &g_lastupd[g_nlastupd++] : &g_lastupd[63];
	}
	u->buffer = b;
	u->offset = off;
	u->size = size;
	memcpy(u->data, data, size);
}

static struct cmd *
cmd_of(VkCommandBuffer cb)
{
	for (int i = 0; i < g_ncmds; i++) {
		if (g_cmds[i].cb == (uint64_t)(uintptr_t)cb) {
			return &g_cmds[i];
		}
	}
	if (g_ncmds >= 256) {
		// Reuse the oldest slot (command buffers come and go).
		memmove(&g_cmds[0], &g_cmds[1], sizeof(g_cmds[0]) * 255);
		g_ncmds = 255;
	}
	struct cmd *c = &g_cmds[g_ncmds++];
	memset(c, 0, sizeof(*c));
	c->cb = (uint64_t)(uintptr_t)cb;
	return c;
}

static double
now_s(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void *
read_file(const char *path, size_t *size)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return NULL;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	void *p = n > 0 ? malloc((size_t)n) : NULL;
	if (p != NULL && fread(p, 1, (size_t)n, f) != (size_t)n) {
		free(p);
		p = NULL;
	}
	fclose(f);
	*size = p != NULL ? (size_t)n : 0;
	return p;
}

int
rvc_active(void)
{
	if (g_on >= 0) {
		return g_on;
	}
	g_on = 0;
	char comm[64] = {0};
	FILE *f = fopen("/proc/self/comm", "r");
	if (f == NULL) {
		return 0;
	}
	if (fgets(comm, sizeof(comm), f) == NULL) {
		comm[0] = '\0';
	}
	fclose(f);
	comm[strcspn(comm, "\n")] = '\0';
	const char *test = getenv("PSVR2_ROOM_VIEW_CAPTURE_ANY");
	if (strcmp(comm, "vrcompositor") != 0 && !(test != NULL && test[0] == '1')) {
		return 0;
	}
	char trig[512];
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt != NULL && rt[0] != '\0') {
		snprintf(trig, sizeof(trig), "%s/psvr2-driverkit/room-view-capture", rt);
	} else {
		snprintf(trig, sizeof(trig), "/tmp/psvr2-driverkit-%u/room-view-capture", (unsigned)getuid());
	}
	f = fopen(trig, "r");
	if (f == NULL) {
		return 0;
	}
	if (fgets(g_path, sizeof(g_path), f) == NULL) {
		g_path[0] = '\0';
	}
	fclose(f);
	g_path[strcspn(g_path, "\n")] = '\0';
	if (g_path[0] == '\0') {
		return 0;
	}
	g_out = fopen(g_path, "a");
	if (g_out == NULL) {
		return 0;
	}
	// SteamVR's shader files: <runtime>/resources/shaders/vulkan, from <runtime>/bin/linux64/vrcompositor.
	char exe[512] = {0}, dir[600];
	const char *sdir = getenv("PSVR2_ROOM_VIEW_CAPTURE_SHADERS");
	if (sdir != NULL && sdir[0] != '\0') {
		snprintf(dir, sizeof(dir), "%s", sdir);
	} else {
		ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
		if (n > 0) {
			exe[n] = '\0';
		}
		char *s = strrchr(exe, '/');
		if (s != NULL) {
			*s = '\0'; // bin/linux64
		}
		s = strrchr(exe, '/');
		if (s != NULL) {
			*s = '\0'; // bin
		}
		s = strrchr(exe, '/');
		if (s != NULL) {
			*s = '\0'; // runtime
		}
		snprintf(dir, sizeof(dir), "%s/resources/shaders/vulkan", exe);
	}
	int found = 0;
	for (int i = 0; i < K_SHADERS; i++) {
		char p[800];
		snprintf(p, sizeof(p), "%s/%s", dir, k_shaders[i]);
		g_shader_bytes[i] = read_file(p, &g_shader_size[i]);
		found += g_shader_bytes[i] != NULL;
	}
	fprintf(g_out, "# room view capture: pid %d, shaders from %s (%d of %d found)\n", (int)getpid(), dir, found,
	        K_SHADERS);
	fflush(g_out);
	g_on = 1;
	return 1;
}

static struct dev_fns *
dev_of(void *key)
{
	for (int i = 0; i < RVC_MAX_DEV; i++) {
		if (g_devs[i].key == key) {
			return &g_devs[i];
		}
	}
	return NULL;
}

#define KEY(x) (*(void **)(x))

void
rvc_device_created(VkDevice device,
                   PFN_vkGetDeviceProcAddr gdpa,
                   PFN_vkSetDeviceLoaderData set_data,
                   const VkPhysicalDeviceMemoryProperties *mp)
{
	if (!rvc_active()) {
		return;
	}
	pthread_mutex_lock(&g_rvc);
	struct dev_fns *d = dev_of(NULL);
	if (d != NULL) {
		memset(d, 0, sizeof(*d));
		d->key = KEY(device);
		d->device = device;
		d->gdpa = gdpa;
#define GET(n) d->n = (PFN_vk##n)gdpa(device, "vk" #n)
		GET(CreateShaderModule);
		GET(CreateGraphicsPipelines);
		GET(CreateBuffer);
		GET(BindBufferMemory);
		GET(BindBufferMemory2);
		GET(MapMemory);
		GET(UnmapMemory);
		GET(CreateDescriptorSetLayout);
		GET(AllocateDescriptorSets);
		GET(UpdateDescriptorSets);
		GET(CreateDescriptorUpdateTemplate);
		GET(UpdateDescriptorSetWithTemplate);
		GET(BeginCommandBuffer);
		GET(CmdBindPipeline);
		GET(CmdBindDescriptorSets);
		GET(CmdPushDescriptorSetKHR);
		GET(CmdPushDescriptorSetWithTemplateKHR);
		GET(CmdPushConstants);
		GET(CmdUpdateBuffer);
		GET(CmdCopyBuffer);
		GET(CmdPipelineBarrier);
		GET(CmdPipelineBarrier2);
		if (d->CmdPipelineBarrier2 == NULL) {
			d->CmdPipelineBarrier2 = (PFN_vkCmdPipelineBarrier2)gdpa(device, "vkCmdPipelineBarrier2KHR");
		}
		GET(CmdBindVertexBuffers);
		GET(CmdBindIndexBuffer);
		GET(CmdDraw);
		GET(CmdDrawIndexed);
		GET(QueueSubmit);
		GET(QueueSubmit2);
		GET(GetDeviceQueue);
		GET(CreateSwapchainKHR);
		GET(GetSwapchainImagesKHR);
		GET(QueuePresentKHR);
		GET(CreateCommandPool);
		GET(AllocateCommandBuffers);
		GET(EndCommandBuffer);
		GET(CmdCopyImageToBuffer);
		GET(CreateFence);
		GET(WaitForFences);
		GET(ResetFences);
		GET(CreateSemaphore);
		GET(GetBufferMemoryRequirements);
		GET(AllocateMemory);
		GET(ResetCommandBuffer);
#undef GET
		d->set_data = set_data;
		d->mp = *mp;
		if (d->CreateDescriptorUpdateTemplate == NULL) {
			d->CreateDescriptorUpdateTemplate =
			    (PFN_vkCreateDescriptorUpdateTemplate)gdpa(device, "vkCreateDescriptorUpdateTemplateKHR");
		}
		if (d->UpdateDescriptorSetWithTemplate == NULL) {
			d->UpdateDescriptorSetWithTemplate =
			    (PFN_vkUpdateDescriptorSetWithTemplate)gdpa(device, "vkUpdateDescriptorSetWithTemplateKHR");
		}
		if (d->QueueSubmit2 == NULL) {
			d->QueueSubmit2 = (PFN_vkQueueSubmit2)gdpa(device, "vkQueueSubmit2KHR");
		}
		fprintf(g_out, "# device %p\n", (void *)device);
		fflush(g_out);
	}
	pthread_mutex_unlock(&g_rvc);
}

void
rvc_device_destroyed(VkDevice device)
{
	if (g_on != 1) {
		return;
	}
	pthread_mutex_lock(&g_rvc);
	struct dev_fns *d = dev_of(KEY(device));
	if (d != NULL) {
		memset(d, 0, sizeof(*d));
	}
	pthread_mutex_unlock(&g_rvc);
}

// --- device hooks ------------------------------------------------------------------------------------------------

static VKAPI_ATTR VkResult VKAPI_CALL
h_CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a,
                     VkShaderModule *out)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->CreateShaderModule(device, ci, a, out);
	if (r == VK_SUCCESS) {
		for (int i = 0; i < K_SHADERS; i++) {
			if (g_shader_bytes[i] != NULL && g_shader_size[i] == ci->codeSize &&
			    memcmp(g_shader_bytes[i], ci->pCode, ci->codeSize) == 0) {
				pthread_mutex_lock(&g_rvc);
				struct kv *e = tput(&g_modules, (uint64_t)*out);
				if (e != NULL) {
					e->a = i + 1;
				}
				fprintf(g_out, "# shader module %s\n", k_shaders[i]);
				fflush(g_out);
				pthread_mutex_unlock(&g_rvc);
				break;
			}
		}
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_CreateGraphicsPipelines(VkDevice device,
                          VkPipelineCache cache,
                          uint32_t n,
                          const VkGraphicsPipelineCreateInfo *ci,
                          const VkAllocationCallbacks *a,
                          VkPipeline *out)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->CreateGraphicsPipelines(device, cache, n, ci, a, out);
	if (r != VK_SUCCESS) {
		return r;
	}
	pthread_mutex_lock(&g_rvc);
	for (uint32_t i = 0; i < n; i++) {
		int vs = 0, ps = 0;
		for (uint32_t s = 0; s < ci[i].stageCount; s++) {
			struct kv *m = tfind(&g_modules, (uint64_t)ci[i].pStages[s].module);
			if (m == NULL) {
				continue;
			}
			if (ci[i].pStages[s].stage == VK_SHADER_STAGE_VERTEX_BIT) {
				vs = (int)m->a;
			} else if (ci[i].pStages[s].stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
				ps = (int)m->a;
			}
		}
		if (vs || ps) {
			struct kv *e = tput(&g_pipelines, (uint64_t)out[i]);
			if (e != NULL) {
				e->a = vs;
				e->b = ps;
			}
			uint32_t stride = 0;
			if (ci[i].pVertexInputState != NULL && ci[i].pVertexInputState->vertexBindingDescriptionCount > 0) {
				stride = ci[i].pVertexInputState->pVertexBindingDescriptions[0].stride;
			}
			int cull = ci[i].pRasterizationState != NULL ? (int)ci[i].pRasterizationState->cullMode : -1;
			int front = ci[i].pRasterizationState != NULL ? (int)ci[i].pRasterizationState->frontFace : -1;
			int depth = ci[i].pDepthStencilState != NULL
			                ? (int)ci[i].pDepthStencilState->depthTestEnable * 2 +
			                      (int)ci[i].pDepthStencilState->depthWriteEnable
			                : -1;
			fprintf(g_out,
			        "# pipeline %#llx: vs %s, ps %s, vertex stride %u, cull %d, front face %d, depth test*2+write %d, "
			        "topology %d\n",
			        (unsigned long long)out[i], vs ? k_shaders[vs - 1] : "-", ps ? k_shaders[ps - 1] : "-", stride,
			        cull, front, depth,
			        ci[i].pInputAssemblyState != NULL ? (int)ci[i].pInputAssemblyState->topology : -1);
			fflush(g_out);
		}
	}
	pthread_mutex_unlock(&g_rvc);
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_CreateBuffer(VkDevice device, const VkBufferCreateInfo *ci, const VkAllocationCallbacks *a, VkBuffer *out)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->CreateBuffer(device, ci, a, out);
	if (r == VK_SUCCESS) {
		pthread_mutex_lock(&g_rvc);
		struct kv *e = tput(&g_buffers, (uint64_t)*out);
		if (e != NULL) {
			e->c = (int64_t)ci->size;
			e->a = 0;
		}
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_BindBufferMemory(VkDevice device, VkBuffer b, VkDeviceMemory m, VkDeviceSize off)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->BindBufferMemory(device, b, m, off);
	pthread_mutex_lock(&g_rvc);
	struct kv *e = tput(&g_buffers, (uint64_t)b);
	if (e != NULL) {
		e->a = (int64_t)m;
		e->b = (int64_t)off;
	}
	pthread_mutex_unlock(&g_rvc);
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_BindBufferMemory2(VkDevice device, uint32_t n, const VkBindBufferMemoryInfo *infos)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->BindBufferMemory2(device, n, infos);
	pthread_mutex_lock(&g_rvc);
	for (uint32_t i = 0; i < n; i++) {
		struct kv *e = tput(&g_buffers, (uint64_t)infos[i].buffer);
		if (e != NULL) {
			e->a = (int64_t)infos[i].memory;
			e->b = (int64_t)infos[i].memoryOffset;
		}
	}
	pthread_mutex_unlock(&g_rvc);
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_MapMemory(VkDevice device, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags fl, void **pp)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->MapMemory(device, m, off, size, fl, pp);
	if (r == VK_SUCCESS && pp != NULL && *pp != NULL) {
		pthread_mutex_lock(&g_rvc);
		struct kv *e = tput(&g_mapped, (uint64_t)m);
		if (e != NULL) {
			e->a = (int64_t)((uintptr_t)*pp - (uintptr_t)off);
		}
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

static VKAPI_ATTR void VKAPI_CALL
h_UnmapMemory(VkDevice device, VkDeviceMemory m)
{
	struct dev_fns *d = dev_of(KEY(device));
	pthread_mutex_lock(&g_rvc);
	struct kv *e = tfind(&g_mapped, (uint64_t)m);
	if (e != NULL) {
		e->a = 0;
	}
	pthread_mutex_unlock(&g_rvc);
	d->UnmapMemory(device, m);
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_CreateDescriptorSetLayout(VkDevice device,
                            const VkDescriptorSetLayoutCreateInfo *ci,
                            const VkAllocationCallbacks *a,
                            VkDescriptorSetLayout *out)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->CreateDescriptorSetLayout(device, ci, a, out);
	if (r == VK_SUCCESS) {
		int64_t dyn = 0;
		for (uint32_t i = 0; i < ci->bindingCount; i++) {
			const VkDescriptorType t = ci->pBindings[i].descriptorType;
			if ((t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) &&
			    ci->pBindings[i].binding < 63) {
				dyn |= (int64_t)1 << ci->pBindings[i].binding;
			}
		}
		pthread_mutex_lock(&g_rvc);
		struct kv *e = tput(&g_layouts, (uint64_t)*out);
		if (e != NULL) {
			e->a = dyn;
		}
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_AllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *ai, VkDescriptorSet *out)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->AllocateDescriptorSets(device, ai, out);
	if (r == VK_SUCCESS) {
		pthread_mutex_lock(&g_rvc);
		for (uint32_t i = 0; i < ai->descriptorSetCount; i++) {
			struct kv *e = tput(&g_sets, (uint64_t)out[i]);
			if (e != NULL) {
				e->a = (int64_t)ai->pSetLayouts[i];
			}
			struct kv *b0 = tfind(&g_bind0, (uint64_t)out[i]);
			if (b0 != NULL) {
				b0->a = 0;
			}
			struct kv *b4 = tfind(&g_bind4, (uint64_t)out[i]);
			if (b4 != NULL) {
				b4->a = 0;
			}
		}
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

static void
note_set_buffer(uint64_t set, uint32_t binding, const VkDescriptorBufferInfo *bi)
{
	if (binding != 0 && binding != 4) {
		return;
	}
	struct kv *e = tput(binding == 0 ? &g_bind0 : &g_bind4, set);
	if (e != NULL) {
		e->a = (int64_t)bi->buffer;
		e->b = (int64_t)bi->offset;
		e->c = (int64_t)bi->range;
	}
}

static int
is_buffer_type(VkDescriptorType t)
{
	return t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
	       t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
}

static VKAPI_ATTR void VKAPI_CALL
h_UpdateDescriptorSets(VkDevice device, uint32_t nw, const VkWriteDescriptorSet *w, uint32_t nc,
                       const VkCopyDescriptorSet *c)
{
	struct dev_fns *d = dev_of(KEY(device));
	pthread_mutex_lock(&g_rvc);
	for (uint32_t i = 0; i < nw; i++) {
		if (is_buffer_type(w[i].descriptorType) && w[i].pBufferInfo != NULL && w[i].dstArrayElement == 0) {
			note_set_buffer((uint64_t)w[i].dstSet, w[i].dstBinding, &w[i].pBufferInfo[0]);
		}
	}
	pthread_mutex_unlock(&g_rvc);
	d->UpdateDescriptorSets(device, nw, w, nc, c);
}

static struct tmpl *
tmpl_of(uint64_t h)
{
	for (int i = 0; i < g_ntmpl; i++) {
		if (g_tmpl[i].handle == h) {
			return &g_tmpl[i];
		}
	}
	return NULL;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_CreateDescriptorUpdateTemplate(VkDevice device,
                                 const VkDescriptorUpdateTemplateCreateInfo *ci,
                                 const VkAllocationCallbacks *a,
                                 VkDescriptorUpdateTemplate *out)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->CreateDescriptorUpdateTemplate(device, ci, a, out);
	if (r == VK_SUCCESS) {
		pthread_mutex_lock(&g_rvc);
		if (g_ntmpl < 256) {
			struct tmpl *t = &g_tmpl[g_ntmpl++];
			memset(t, 0, sizeof(*t));
			t->handle = (uint64_t)*out;
			t->type = ci->templateType;
			t->set = ci->set;
			t->count = ci->descriptorUpdateEntryCount < 16 ? ci->descriptorUpdateEntryCount : 16;
			memcpy(t->e, ci->pDescriptorUpdateEntries, sizeof(t->e[0]) * t->count);
		}
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

static void
tmpl_buffers(const struct tmpl *t, const void *data, struct binding *b0, struct binding *b4, uint64_t set)
{
	for (uint32_t i = 0; i < t->count; i++) {
		const VkDescriptorUpdateTemplateEntry *e = &t->e[i];
		if (!is_buffer_type(e->descriptorType) || e->dstArrayElement != 0 || e->descriptorCount < 1) {
			continue;
		}
		const VkDescriptorBufferInfo *bi =
		    (const VkDescriptorBufferInfo *)((const uint8_t *)data + e->offset);
		if (set != 0) {
			note_set_buffer(set, e->dstBinding, bi);
		}
		struct binding *dst = e->dstBinding == 0 ? b0 : e->dstBinding == 4 ? b4 : NULL;
		if (dst != NULL) {
			dst->buffer = (uint64_t)bi->buffer;
			dst->offset = (int64_t)bi->offset;
			dst->range = (int64_t)bi->range;
		}
	}
}

static VKAPI_ATTR void VKAPI_CALL
h_UpdateDescriptorSetWithTemplate(VkDevice device, VkDescriptorSet set, VkDescriptorUpdateTemplate t, const void *data)
{
	struct dev_fns *d = dev_of(KEY(device));
	pthread_mutex_lock(&g_rvc);
	struct tmpl *tp = tmpl_of((uint64_t)t);
	if (tp != NULL) {
		struct binding b0 = {0}, b4 = {0};
		tmpl_buffers(tp, data, &b0, &b4, (uint64_t)set);
	}
	pthread_mutex_unlock(&g_rvc);
	d->UpdateDescriptorSetWithTemplate(device, set, t, data);
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi)
{
	struct dev_fns *d = dev_of(KEY(cb));
	pthread_mutex_lock(&g_rvc);
	struct cmd *c = cmd_of(cb);
	const uint64_t keep = c->cb;
	memset(c, 0, sizeof(*c));
	c->cb = keep;
	pthread_mutex_unlock(&g_rvc);
	return d->BeginCommandBuffer(cb, bi);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p)
{
	struct dev_fns *d = dev_of(KEY(cb));
	if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS) {
		pthread_mutex_lock(&g_rvc);
		cmd_of(cb)->pipeline = (uint64_t)p;
		pthread_mutex_unlock(&g_rvc);
	}
	d->CmdBindPipeline(cb, bp, p);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdBindDescriptorSets(VkCommandBuffer cb,
                        VkPipelineBindPoint bp,
                        VkPipelineLayout layout,
                        uint32_t first,
                        uint32_t n,
                        const VkDescriptorSet *sets,
                        uint32_t ndyn,
                        const uint32_t *dyn)
{
	struct dev_fns *d = dev_of(KEY(cb));
	if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS && first == 0 && n > 0) {
		pthread_mutex_lock(&g_rvc);
		struct cmd *c = cmd_of(cb);
		const uint64_t set = (uint64_t)sets[0];
		struct kv *s = tfind(&g_sets, set);
		struct kv *l = s != NULL ? tfind(&g_layouts, (uint64_t)s->a) : NULL;
		const int64_t dynmask = l != NULL ? l->a : 0;
		struct kv *b0 = tfind(&g_bind0, set), *b4 = tfind(&g_bind4, set);
		memset(&c->set0_b0, 0, sizeof(c->set0_b0));
		memset(&c->set0_b4, 0, sizeof(c->set0_b4));
		// Dynamic offsets go to the set's dynamic bindings in binding order (set 0 first).
		uint32_t di = 0;
		for (int bnd = 0; bnd < 63 && di < ndyn; bnd++) {
			if (!(dynmask & ((int64_t)1 << bnd))) {
				continue;
			}
			if (bnd == 0 && b0 != NULL) {
				c->set0_b0.offset = dyn[di];
			}
			if (bnd == 4 && b4 != NULL) {
				c->set0_b4.offset = dyn[di];
			}
			di++;
		}
		if (b0 != NULL) {
			c->set0_b0.buffer = (uint64_t)b0->a;
			c->set0_b0.offset += b0->b;
			c->set0_b0.range = b0->c;
		}
		if (b4 != NULL) {
			c->set0_b4.buffer = (uint64_t)b4->a;
			c->set0_b4.offset += b4->b;
			c->set0_b4.range = b4->c;
		}
		pthread_mutex_unlock(&g_rvc);
	}
	d->CmdBindDescriptorSets(cb, bp, layout, first, n, sets, ndyn, dyn);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdPushDescriptorSetKHR(VkCommandBuffer cb,
                          VkPipelineBindPoint bp,
                          VkPipelineLayout layout,
                          uint32_t set,
                          uint32_t n,
                          const VkWriteDescriptorSet *w)
{
	struct dev_fns *d = dev_of(KEY(cb));
	if (bp == VK_PIPELINE_BIND_POINT_GRAPHICS && set == 0) {
		pthread_mutex_lock(&g_rvc);
		struct cmd *c = cmd_of(cb);
		for (uint32_t i = 0; i < n; i++) {
			if (!is_buffer_type(w[i].descriptorType) || w[i].pBufferInfo == NULL) {
				continue;
			}
			struct binding *dst = w[i].dstBinding == 0 ? &c->set0_b0 : w[i].dstBinding == 4 ? &c->set0_b4 : NULL;
			if (dst != NULL) {
				dst->buffer = (uint64_t)w[i].pBufferInfo[0].buffer;
				dst->offset = (int64_t)w[i].pBufferInfo[0].offset;
				dst->range = (int64_t)w[i].pBufferInfo[0].range;
			}
		}
		pthread_mutex_unlock(&g_rvc);
	}
	d->CmdPushDescriptorSetKHR(cb, bp, layout, set, n, w);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdPushDescriptorSetWithTemplateKHR(VkCommandBuffer cb,
                                      VkDescriptorUpdateTemplate t,
                                      VkPipelineLayout layout,
                                      uint32_t set,
                                      const void *data)
{
	struct dev_fns *d = dev_of(KEY(cb));
	if (set == 0) {
		pthread_mutex_lock(&g_rvc);
		struct tmpl *tp = tmpl_of((uint64_t)t);
		if (tp != NULL) {
			struct cmd *c = cmd_of(cb);
			tmpl_buffers(tp, data, &c->set0_b0, &c->set0_b4, 0);
		}
		pthread_mutex_unlock(&g_rvc);
	}
	d->CmdPushDescriptorSetWithTemplateKHR(cb, t, layout, set, data);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdPushConstants(VkCommandBuffer cb,
                   VkPipelineLayout layout,
                   VkShaderStageFlags st,
                   uint32_t off,
                   uint32_t size,
                   const void *v)
{
	struct dev_fns *d = dev_of(KEY(cb));
	pthread_mutex_lock(&g_rvc);
	struct cmd *c = cmd_of(cb);
	if (off + size <= sizeof(c->pc)) {
		memcpy(c->pc + off, v, size);
		if (off + size > c->pc_size) {
			c->pc_size = off + size;
		}
	}
	pthread_mutex_unlock(&g_rvc);
	d->CmdPushConstants(cb, layout, st, off, size, v);
}

static double g_last_detail_log;

//! Twice a second: one upload into a mesh vertex buffer, with its size and offset (the vertex count it carries).
static void
note_upload(const char *how, uint64_t dst, int64_t off, int64_t size, uint64_t src)
{
	if (tfind(&g_meshbufs, dst) == NULL) {
		return;
	}
	const double t = now_s();
	// Every upload for the first 300, then twice a second.
	static int all_logged = 0;
	if (all_logged >= 300 && t - g_last_detail_log < 0.5) {
		return;
	}
	all_logged++;
	g_last_detail_log = t;
	struct kv *b = tfind(&g_buffers, dst);
	fprintf(g_out, "upload t=%.3f %s into vertex buffer %#llx (size %lld): offset %lld, %lld bytes (%lld vertices of 20 "
	               "bytes), source %#llx\n",
	        t, how, (unsigned long long)dst, (long long)(b != NULL ? b->c : -1), (long long)off, (long long)size,
	        (long long)(size / 20), (unsigned long long)src);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdUpdateBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize size, const void *data)
{
	struct dev_fns *d = dev_of(KEY(cb));
	pthread_mutex_lock(&g_rvc);
	struct cmd *c = cmd_of(cb);
	if (c->ncopies < 16) {
		c->copies[c->ncopies++] = (uint64_t)b;
	}
	if (tfind(&g_meshbufs, (uint64_t)b) != NULL && c->nseq < 63) {
		c->seq[c->nseq++] = 'C';
	}
	note_upload("vkCmdUpdateBuffer", (uint64_t)b, (int64_t)off, (int64_t)size, 0);
	// The uploaded vertices themselves (20 bytes each: xyz + 2 floats), a few from the top, middle and bottom rows
	// of a 64-wide grid, once per buffer every 2 s.
	{
		static double last[4];
		static uint64_t who[4];
		int slot = -1;
		for (int i = 0; i < 4; i++) {
			if (who[i] == (uint64_t)b || who[i] == 0) {
				slot = i;
				break;
			}
		}
		const double tn = now_s();
		if (slot >= 0 && tfind(&g_meshbufs, (uint64_t)b) != NULL && off == 0 && size >= 20 * 3072 &&
		    tn - last[slot] >= 2.0) {
			who[slot] = (uint64_t)b;
			last[slot] = tn;
			const float *v = (const float *)data;
			const int idx[] = {0, 32, 64 * 12, 64 * 23 + 32, 64 * 24 + 32, 64 * 30 + 32, 64 * 40, 64 * 47 + 63};
			fprintf(g_out, "vertices t=%.3f buffer %#llx:", tn, (unsigned long long)b);
			for (unsigned k = 0; k < sizeof(idx) / sizeof(idx[0]); k++) {
				const float *p = v + 5 * idx[k];
				fprintf(g_out, " [%d] %.3f %.3f %.3f|%.2f %.2f", idx[k], p[0], p[1], p[2], p[3], p[4]);
			}
			fprintf(g_out, "\n");
		}
	}
	remember_update((uint64_t)b, (int64_t)off, (uint32_t)size, data);
	if (size <= RVC_BLOCK) {
		c->last_upd.buffer = (uint64_t)b;
		c->last_upd.offset = (int64_t)off;
		c->last_upd.size = (uint32_t)size;
		memcpy(c->last_upd.data, data, size);
		c->nupd = 1;
	}
	pthread_mutex_unlock(&g_rvc);
	d->CmdUpdateBuffer(cb, b, off, size, data);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy *r)
{
	struct dev_fns *d = dev_of(KEY(cb));
	pthread_mutex_lock(&g_rvc);
	struct cmd *c = cmd_of(cb);
	if (c->ncopies < 16) {
		c->copies[c->ncopies++] = (uint64_t)dst;
	}
	if (tfind(&g_meshbufs, (uint64_t)dst) != NULL && c->nseq < 63) {
		c->seq[c->nseq++] = 'C';
	}
	for (uint32_t i = 0; i < n; i++) {
		if (i > 0) {
			g_last_detail_log = 0; // every region of the same copy
		}
		note_upload("vkCmdCopyBuffer", (uint64_t)dst, (int64_t)r[i].dstOffset, (int64_t)r[i].size, (uint64_t)src);
	}
	pthread_mutex_unlock(&g_rvc);
	d->CmdCopyBuffer(cb, src, dst, n, r);
}

//! A barrier that orders transfer writes before vertex input reads (global, or on a capture draw's vertex buffer).
static void
note_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 src, VkPipelineStageFlags2 dst, int covers_mesh)
{
	const VkPipelineStageFlags2 vin = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT |
	                                  VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	const VkPipelineStageFlags2 xfer = VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT |
	                                   VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT | VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
	if ((src & xfer) && (dst & vin) && covers_mesh) {
		pthread_mutex_lock(&g_rvc);
		struct cmd *c = cmd_of(cb);
		if (c->nseq < 63) {
			c->seq[c->nseq++] = 'B';
		}
		pthread_mutex_unlock(&g_rvc);
	}
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdPipelineBarrier(VkCommandBuffer cb,
                     VkPipelineStageFlags src,
                     VkPipelineStageFlags dst,
                     VkDependencyFlags dep,
                     uint32_t nm,
                     const VkMemoryBarrier *m,
                     uint32_t nb,
                     const VkBufferMemoryBarrier *b,
                     uint32_t ni,
                     const VkImageMemoryBarrier *im)
{
	struct dev_fns *d = dev_of(KEY(cb));
	int covers = nm > 0;
	pthread_mutex_lock(&g_rvc);
	for (uint32_t i = 0; i < nb && !covers; i++) {
		covers = tfind(&g_meshbufs, (uint64_t)b[i].buffer) != NULL;
	}
	pthread_mutex_unlock(&g_rvc);
	note_barrier(cb, src, dst, covers);
	d->CmdPipelineBarrier(cb, src, dst, dep, nm, m, nb, b, ni, im);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfo *di)
{
	struct dev_fns *d = dev_of(KEY(cb));
	VkPipelineStageFlags2 src = 0, dst = 0;
	int covers = 0;
	pthread_mutex_lock(&g_rvc);
	for (uint32_t i = 0; i < di->memoryBarrierCount; i++) {
		src |= di->pMemoryBarriers[i].srcStageMask;
		dst |= di->pMemoryBarriers[i].dstStageMask;
		covers = 1;
	}
	for (uint32_t i = 0; i < di->bufferMemoryBarrierCount; i++) {
		if (tfind(&g_meshbufs, (uint64_t)di->pBufferMemoryBarriers[i].buffer) != NULL) {
			src |= di->pBufferMemoryBarriers[i].srcStageMask;
			dst |= di->pBufferMemoryBarriers[i].dstStageMask;
			covers = 1;
		}
	}
	pthread_mutex_unlock(&g_rvc);
	note_barrier(cb, src, dst, covers);
	d->CmdPipelineBarrier2(cb, di);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdBindVertexBuffers(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *off)
{
	struct dev_fns *d = dev_of(KEY(cb));
	if (first == 0 && n > 0) {
		pthread_mutex_lock(&g_rvc);
		struct cmd *c = cmd_of(cb);
		c->vbuf = (uint64_t)b[0];
		c->voff = (int64_t)off[0];
		pthread_mutex_unlock(&g_rvc);
	}
	d->CmdBindVertexBuffers(cb, first, n, b, off);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkIndexType t)
{
	struct dev_fns *d = dev_of(KEY(cb));
	pthread_mutex_lock(&g_rvc);
	struct cmd *c = cmd_of(cb);
	c->ibuf = (uint64_t)b;
	c->ioff = (int64_t)off;
	c->itype = (int)t;
	pthread_mutex_unlock(&g_rvc);
	d->CmdBindIndexBuffer(cb, b, off, t);
}

static void
record_draw(VkCommandBuffer cb, uint32_t count, uint32_t first, uint32_t vfirst, int indexed)
{
	pthread_mutex_lock(&g_rvc);
	struct cmd *c = cmd_of(cb);
	struct kv *p = tfind(&g_pipelines, c->pipeline);
	if (p != NULL && c->ndraws < RVC_MAX_DRAWS) {
		struct draw *dr = &c->draws[c->ndraws++];
		dr->vs = (int)p->a;
		dr->ps = (int)p->b;
		dr->b0 = c->set0_b0;
		dr->b4 = c->set0_b4;
		dr->vbuf = c->vbuf;
		dr->voff = c->voff;
		dr->ibuf = c->ibuf;
		dr->ioff = c->ioff;
		dr->itype = c->itype;
		dr->count = count;
		dr->first = first;
		dr->vfirst = vfirst;
		dr->indexed = indexed;
		dr->pc_size = c->pc_size;
		memcpy(dr->pc, c->pc, sizeof(dr->pc));
		struct kv *mb = tput(&g_meshbufs, c->vbuf);
		if (mb != NULL) {
			mb->d++;
		}
		if (c->nseq < 63) {
			c->seq[c->nseq++] = 'D';
		}
		const struct upd *u = &c->last_upd;
		if (c->nupd && u->buffer == dr->b0.buffer && u->offset <= dr->b0.offset &&
		    dr->b0.offset + 388 <= u->offset + (int64_t)u->size) {
			memcpy(dr->block, u->data + (dr->b0.offset - u->offset), 388);
			dr->has_block = 1;
		} else {
			dr->has_block = 0;
		}
	}
	pthread_mutex_unlock(&g_rvc);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdDraw(VkCommandBuffer cb, uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi)
{
	struct dev_fns *d = dev_of(KEY(cb));
	record_draw(cb, vc, fv, fv, 0);
	d->CmdDraw(cb, vc, ic, fv, fi);
}

static VKAPI_ATTR void VKAPI_CALL
h_CmdDrawIndexed(VkCommandBuffer cb, uint32_t ixc, uint32_t ic, uint32_t fix, int32_t vo, uint32_t fi)
{
	struct dev_fns *d = dev_of(KEY(cb));
	record_draw(cb, ixc, fix, (uint32_t)vo, 1);
	d->CmdDrawIndexed(cb, ixc, ic, fix, vo, fi);
}

//! The CPU's view of @p buffer at @p offset (mapped memory), NULL if it isn't mapped.
static const uint8_t *
mapped_at(uint64_t buffer, int64_t offset, int64_t *size_left)
{
	struct kv *b = tfind(&g_buffers, buffer);
	if (b == NULL || b->a == 0) {
		return NULL;
	}
	struct kv *m = tfind(&g_mapped, (uint64_t)b->a);
	if (m == NULL || m->a == 0) {
		return NULL;
	}
	if (size_left != NULL) {
		*size_left = b->c - offset;
	}
	return (const uint8_t *)(uintptr_t)(m->a + b->b + offset);
}

static void
dump_block(const char *what, const uint8_t *p)
{
	const float *f = (const float *)p;
	fprintf(g_out, "  %s:\n", what);
	for (int m = 0; m < 4; m++) {
		fprintf(g_out, "    M%d", m);
		for (int i = 0; i < 16; i++) {
			fprintf(g_out, " %.6g", f[m * 16 + i]);
		}
		fprintf(g_out, "\n");
	}
	fprintf(g_out, "    u4 %.6g %.6g %.6g %.6g  u5 %.6g %.6g %.6g %.6g\n", f[64], f[65], f[66], f[67], f[68], f[69],
	        f[70], f[71]);
	fprintf(g_out, "    u6 %.6g %.6g  u7 %.6g %.6g  u8 %.6g %.6g  u9 %.6g %.6g  u10 %.6g %.6g  u11 %.6g %.6g\n", f[72],
	        f[73], f[74], f[75], f[76], f[77], f[78], f[79], f[80], f[81], f[82], f[83]);
	fprintf(g_out, "    u12 %.6g  u13 %.6g  u14 %.6g  u15 %.6g\n", f[84], f[85], f[86], f[87]);
	fprintf(g_out, "    u16 %.6g %.6g  u17 %.6g %.6g  u18 %.6g %.6g  u19 %.6g %.6g  u20 %u\n", f[88], f[89], f[90],
	        f[91], f[92], f[93], f[94], f[95], ((const uint32_t *)p)[96]);
}

static void
dump_binding(struct cmd *c, const char *what, const struct binding *b)
{
	if (b->buffer == 0) {
		fprintf(g_out, "  %s: not bound (or not seen)\n", what);
		return;
	}
	for (int i = c->nupd - 1; i >= 0; i--) {
		const struct upd *u = &c->last_upd;
		if (u->buffer == b->buffer && u->offset <= b->offset && b->offset + 388 <= u->offset + (int64_t)u->size) {
			char t[96];
			snprintf(t, sizeof(t), "%s (buffer %#llx +%lld, from vkCmdUpdateBuffer)", what,
			         (unsigned long long)b->buffer, (long long)b->offset);
			dump_block(t, u->data + (b->offset - u->offset));
			return;
		}
	}
	for (int i = 0; i < g_nlastupd; i++) {
		const struct upd *u = &g_lastupd[i];
		if (u->buffer == b->buffer && u->offset <= b->offset && b->offset + 388 <= u->offset + (int64_t)u->size) {
			char t2[128];
			snprintf(t2, sizeof(t2), "%s (buffer %#llx +%lld, latest vkCmdUpdateBuffer from another command buffer)",
			         what, (unsigned long long)b->buffer, (long long)b->offset);
			dump_block(t2, u->data + (b->offset - u->offset));
			return;
		}
	}
	int64_t left = 0;
	const uint8_t *p = mapped_at(b->buffer, b->offset, &left);
	char t[96];
	snprintf(t, sizeof(t), "%s (buffer %#llx +%lld range %lld)", what, (unsigned long long)b->buffer,
	         (long long)b->offset, (long long)b->range);
	if (p == NULL || left < 388) {
		fprintf(g_out, "  %s: not mapped\n", t);
		return;
	}
	dump_block(t, p);
}

static void
dump_vertices(const struct draw *dr)
{
	int64_t left = 0;
	const uint8_t *v = mapped_at(dr->vbuf, dr->voff, &left);
	fprintf(g_out, "  vertex buffer %#llx +%lld (%s), index buffer %#llx +%lld type %d, %s %u from %u\n",
	        (unsigned long long)dr->vbuf, (long long)dr->voff, v != NULL ? "mapped" : "not mapped",
	        (unsigned long long)dr->ibuf, (long long)dr->ioff, dr->itype, dr->indexed ? "indices" : "vertices",
	        dr->count, dr->first);
	if (v != NULL) {
		const int n = (int)(left / 20 < 6 ? left / 20 : 6);
		for (int i = 0; i < n; i++) {
			const float *f = (const float *)(v + 20 * i);
			fprintf(g_out, "    v%d %.4f %.4f %.4f | %.4f %.4f\n", i, f[0], f[1], f[2], f[3], f[4]);
		}
	}
	if (dr->pc_size > 0) {
		fprintf(g_out, "  push constants %u bytes:", dr->pc_size);
		for (uint32_t i = 0; i + 4 <= dr->pc_size && i < 64; i += 4) {
			fprintf(g_out, " %.6g", *(const float *)(dr->pc + i));
		}
		fprintf(g_out, "\n");
	}
}

static void
count_uploads(const VkCommandBuffer *cbs, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		for (int k = 0; k < g_ncmds; k++) {
			struct cmd *c = &g_cmds[k];
			if (c->cb != (uint64_t)(uintptr_t)cbs[i]) {
				continue;
			}
			for (int j = 0; j < c->ncopies; j++) {
				struct kv *mb = tfind(&g_meshbufs, c->copies[j]);
				if (mb == NULL) {
					continue;
				}
				mb->a++;
				int drawn_here = 0;
				for (int q = 0; q < c->ndraws; q++) {
					drawn_here |= c->draws[q].vbuf == c->copies[j];
				}
				if (drawn_here) {
					mb->b++;
				} else {
					mb->c++;
				}
			}
		}
	}
}

static double g_last_upload_log;
static double g_last_seq_log;

static void
on_submit(const VkCommandBuffer *cbs, uint32_t n)
{
	pthread_mutex_lock(&g_rvc);
	const double t = now_s();
	count_uploads(cbs, n);
	if (t - g_last_seq_log >= 1.0) {
		for (uint32_t i = 0; i < n; i++) {
			for (int k = 0; k < g_ncmds; k++) {
				struct cmd *c = &g_cmds[k];
				if (c->cb == (uint64_t)(uintptr_t)cbs[i] && memchr(c->seq, 'C', (size_t)c->nseq) != NULL) {
					c->seq[c->nseq] = '\0';
					fprintf(g_out, "sequence t=%.3f cb %#llx: %s (C upload into a mesh buffer, B barrier transfer->vertex "
					               "input, D draw)\n",
					        t, (unsigned long long)c->cb, c->seq);
					g_last_seq_log = t;
				}
			}
		}
	}
	if (t - g_last_upload_log >= 1.0) {
		g_last_upload_log = t;
		for (int i = 0; i < g_meshbufs.n; i++) {
			struct kv *mb = &g_meshbufs.e[i];
			fprintf(g_out, "uploads t=%.3f vertex buffer %#llx: %lld uploads (%lld in a command buffer that draws it, "
			               "%lld elsewhere), %lld draws in the last second\n",
			        t, (unsigned long long)mb->k, (long long)mb->a, (long long)mb->b, (long long)mb->c,
			        (long long)mb->d);
			mb->a = mb->b = mb->c = mb->d = 0;
		}
		fflush(g_out);
	}
	// Once a second, every submit of the next 30 ms (both eyes' passes, whatever command buffers they're in).
	static double window_end = 0;
	if (t - g_last_log >= 1.0 || t < window_end) {
		int any = 0;
		for (uint32_t i = 0; i < n; i++) {
			struct cmd *c = NULL;
			for (int k = 0; k < g_ncmds; k++) {
				if (g_cmds[k].cb == (uint64_t)(uintptr_t)cbs[i]) {
					c = &g_cmds[k];
				}
			}
			if (c == NULL || c->ndraws == 0) {
				continue;
			}
			for (int k = 0; k < c->ndraws && k < 16; k++) {
				const struct draw *dr = &c->draws[k];
				fprintf(g_out, "draw t=%.3f cb %#llx #%d: vs %s, ps %s\n", t, (unsigned long long)c->cb, k,
				        dr->vs ? k_shaders[dr->vs - 1] : "-", dr->ps ? k_shaders[dr->ps - 1] : "-");
				if (dr->has_block) {
					char t2[128];
					snprintf(t2, sizeof(t2), "binding 0 (vertex constants) (buffer %#llx +%lld, the update before this draw)",
					         (unsigned long long)dr->b0.buffer, (long long)dr->b0.offset);
					dump_block(t2, dr->block);
				} else {
					dump_binding(c, "binding 0 (vertex constants)", &dr->b0);
				}
				if (dr->b4.buffer != dr->b0.buffer || dr->b4.offset != dr->b0.offset) {
					dump_binding(c, "binding 4 (pixel constants)", &dr->b4);
				} else {
					fprintf(g_out, "  binding 4: the same block\n");
				}
				dump_vertices(dr);
				any = 1;
				g_logged_draws++;
			}
		}
		if (any) {
			if (t >= window_end) {
				g_last_log = t;
				window_end = t + 0.03;
			}
			fflush(g_out);
		}
	}
	pthread_mutex_unlock(&g_rvc);
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f)
{
	struct dev_fns *d = dev_of(KEY(q));
	for (uint32_t i = 0; i < n; i++) {
		on_submit(s[i].pCommandBuffers, s[i].commandBufferCount);
	}
	return d->QueueSubmit(q, n, s, f);
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_QueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f)
{
	struct dev_fns *d = dev_of(KEY(q));
	for (uint32_t i = 0; i < n; i++) {
		VkCommandBuffer cbs[16];
		uint32_t m = s[i].commandBufferInfoCount < 16 ? s[i].commandBufferInfoCount : 16;
		for (uint32_t k = 0; k < m; k++) {
			cbs[k] = s[i].pCommandBufferInfos[k].commandBuffer;
		}
		on_submit(cbs, m);
	}
	return d->QueueSubmit2(q, n, s, f);
}

// --- the headset picture: one presented frame every 2 s, read back and saved (quarter size, PPM) ---------------

struct swap
{
	uint64_t handle;
	VkExtent2D extent;
	VkFormat format;
	uint32_t n;
	VkImage images[8];
};
static struct swap g_swaps[8];
static int g_nswaps;
static struct table g_queues; // queue -> family index
static double g_last_grab;
static int g_grabs;

static VKAPI_ATTR void VKAPI_CALL
h_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *q)
{
	struct dev_fns *d = dev_of(KEY(device));
	d->GetDeviceQueue(device, family, index, q);
	pthread_mutex_lock(&g_rvc);
	struct kv *e = tput(&g_queues, (uint64_t)(uintptr_t)*q);
	if (e != NULL) {
		e->a = family;
	}
	pthread_mutex_unlock(&g_rvc);
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a,
                     VkSwapchainKHR *out)
{
	struct dev_fns *d = dev_of(KEY(device));
	// Read-back needs the images as copy sources; asked for in addition (measurement only).
	VkSwapchainCreateInfoKHR c = *ci;
	c.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	VkResult r = d->CreateSwapchainKHR(device, &c, a, out);
	int with_src = 1;
	if (r != VK_SUCCESS) {
		with_src = 0;
		r = d->CreateSwapchainKHR(device, ci, a, out);
	}
	if (r == VK_SUCCESS) {
		pthread_mutex_lock(&g_rvc);
		if (g_nswaps < 8 && with_src) {
			struct swap *w = &g_swaps[g_nswaps++];
			memset(w, 0, sizeof(*w));
			w->handle = (uint64_t)*out;
			w->extent = ci->imageExtent;
			w->format = ci->imageFormat;
		}
		fprintf(g_out, "# swapchain %#llx %ux%u format %d, %s\n", (unsigned long long)*out, ci->imageExtent.width,
		        ci->imageExtent.height, (int)ci->imageFormat,
		        with_src ? "readable (transfer source added)" : "not readable");
		fflush(g_out);
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_GetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR sc, uint32_t *n, VkImage *images)
{
	struct dev_fns *d = dev_of(KEY(device));
	VkResult r = d->GetSwapchainImagesKHR(device, sc, n, images);
	if ((r == VK_SUCCESS || r == VK_INCOMPLETE) && images != NULL) {
		pthread_mutex_lock(&g_rvc);
		for (int i = 0; i < g_nswaps; i++) {
			if (g_swaps[i].handle == (uint64_t)sc) {
				g_swaps[i].n = *n < 8 ? *n : 8;
				memcpy(g_swaps[i].images, images, sizeof(VkImage) * g_swaps[i].n);
			}
		}
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

struct grab
{
	VkDevice device;
	uint32_t family;
	VkCommandPool pool;
	VkCommandBuffer cb;
	VkFence fence;
	VkSemaphore done;
	VkBuffer buf;
	VkDeviceMemory mem;
	void *ptr;
	VkDeviceSize size;
};
static struct grab g_grab;

static int
grab_setup(struct dev_fns *d, uint32_t family, VkDeviceSize size)
{
	struct grab *g = &g_grab;
	if (g->device == d->device && g->family == family && g->size >= size) {
		return 1;
	}
	if (g->device != VK_NULL_HANDLE) {
		return 0; // one device and queue family only (enough for a measurement)
	}
	g->device = d->device;
	g->family = family;
	VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
	                               VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
	if (d->CreateCommandPool(d->device, &pci, NULL, &g->pool) != VK_SUCCESS) {
		return 0;
	}
	VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g->pool,
	                                   VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
	if (d->AllocateCommandBuffers(d->device, &cai, &g->cb) != VK_SUCCESS) {
		return 0;
	}
	if (d->set_data != NULL) {
		d->set_data(d->device, g->cb);
	}
	VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
	d->CreateFence(d->device, &fci, NULL, &g->fence);
	VkSemaphoreCreateInfo sci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0};
	d->CreateSemaphore(d->device, &sci, NULL, &g->done);
	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
	                          VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
	if (d->CreateBuffer(d->device, &bci, NULL, &g->buf) != VK_SUCCESS) {
		return 0;
	}
	VkMemoryRequirements req;
	d->GetBufferMemoryRequirements(d->device, g->buf, &req);
	uint32_t type = UINT32_MAX;
	for (uint32_t i = 0; i < d->mp.memoryTypeCount; i++) {
		const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
		if ((req.memoryTypeBits & (1u << i)) && (d->mp.memoryTypes[i].propertyFlags & want) == want) {
			type = i;
			break;
		}
	}
	if (type == UINT32_MAX) {
		return 0;
	}
	VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
	if (d->AllocateMemory(d->device, &mai, NULL, &g->mem) != VK_SUCCESS) {
		return 0;
	}
	d->BindBufferMemory(d->device, g->buf, g->mem, 0);
	if (d->MapMemory(d->device, g->mem, 0, VK_WHOLE_SIZE, 0, &g->ptr) != VK_SUCCESS) {
		return 0;
	}
	g->size = size;
	return 1;
}

static void
save_ppm(const struct swap *w, const uint8_t *px)
{
	char path[700];
	snprintf(path, sizeof(path), "%s.frame%02d.ppm", g_path, g_grabs);
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return;
	}
	const uint32_t W = w->extent.width / 4, H = w->extent.height / 4;
	fprintf(f, "P6\n%u %u\n255\n", W, H);
	const int bgr = w->format == VK_FORMAT_B8G8R8A8_UNORM || w->format == VK_FORMAT_B8G8R8A8_SRGB;
	for (uint32_t y = 0; y < H; y++) {
		for (uint32_t x = 0; x < W; x++) {
			const uint8_t *p = px + ((size_t)(y * 4) * w->extent.width + x * 4) * 4;
			uint8_t rgb[3] = {bgr ? p[2] : p[0], p[1], bgr ? p[0] : p[2]};
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
	fprintf(g_out, "frame t=%.3f saved %s (%ux%u, quarter of %ux%u)\n", now_s(), path, W, H, w->extent.width,
	        w->extent.height);
	fflush(g_out);
}

static VKAPI_ATTR VkResult VKAPI_CALL
h_QueuePresentKHR(VkQueue q, const VkPresentInfoKHR *pi)
{
	struct dev_fns *d = dev_of(KEY(q));
	pthread_mutex_lock(&g_rvc);
	const double t = now_s();
	struct swap *w = NULL;
	uint32_t idx = 0;
	if (t - g_last_grab >= 2.0 && g_grabs < 30 && pi->swapchainCount > 0) {
		for (int i = 0; i < g_nswaps; i++) {
			if (g_swaps[i].handle == (uint64_t)pi->pSwapchains[0] && g_swaps[i].n > 0 &&
			    g_swaps[i].format != VK_FORMAT_UNDEFINED) {
				w = &g_swaps[i];
				idx = pi->pImageIndices[0];
			}
		}
	}
	struct kv *qe = tfind(&g_queues, (uint64_t)(uintptr_t)q);
	const uint32_t family = qe != NULL ? (uint32_t)qe->a : 0;
	const VkDeviceSize size = w != NULL ? (VkDeviceSize)w->extent.width * w->extent.height * 4 : 0;
	if (w == NULL || idx >= w->n || !grab_setup(d, family, size)) {
		pthread_mutex_unlock(&g_rvc);
		return d->QueuePresentKHR(q, pi);
	}
	g_last_grab = t;
	struct grab *g = &g_grab;
	d->ResetCommandBuffer(g->cb, 0);
	VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
	                               VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
	d->BeginCommandBuffer(g->cb, &bi);
	VkImageMemoryBarrier to = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_READ_BIT,
	                           VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
	                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
	                           w->images[idx], {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
	d->CmdPipelineBarrier(g->cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
	                      1, &to);
	VkBufferImageCopy region = {0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0},
	                            {w->extent.width, w->extent.height, 1}};
	d->CmdCopyImageToBuffer(g->cb, w->images[idx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g->buf, 1, &region);
	VkImageMemoryBarrier back = to;
	back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	back.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
	back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	back.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	d->CmdPipelineBarrier(g->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0,
	                      NULL, 1, &back);
	d->EndCommandBuffer(g->cb);
	VkPipelineStageFlags stages[8];
	const uint32_t nwait = pi->waitSemaphoreCount < 8 ? pi->waitSemaphoreCount : 8;
	for (uint32_t i = 0; i < nwait; i++) {
		stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	}
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, nwait, pi->pWaitSemaphores, stages, 1, &g->cb, 1, &g->done};
	d->ResetFences(d->device, 1, &g->fence);
	VkResult r = d->QueueSubmit(q, 1, &si, g->fence);
	if (r != VK_SUCCESS) {
		pthread_mutex_unlock(&g_rvc);
		return d->QueuePresentKHR(q, pi);
	}
	VkPresentInfoKHR p2 = *pi;
	p2.waitSemaphoreCount = 1;
	p2.pWaitSemaphores = &g->done;
	const struct swap copy = *w;
	pthread_mutex_unlock(&g_rvc);
	r = d->QueuePresentKHR(q, &p2);
	if (d->WaitForFences(d->device, 1, &g->fence, VK_TRUE, 200000000ULL) == VK_SUCCESS) {
		pthread_mutex_lock(&g_rvc);
		save_ppm(&copy, (const uint8_t *)g->ptr);
		g_grabs++;
		pthread_mutex_unlock(&g_rvc);
	}
	return r;
}

PFN_vkVoidFunction
rvc_device_proc(VkDevice device, const char *name)
{
	if (g_on != 1) {
		return NULL;
	}
	struct dev_fns *d = device != VK_NULL_HANDLE ? dev_of(KEY(device)) : NULL;
#define HOOK(n)                                                                                                        \
	if (strcmp(name, "vk" #n) == 0) {                                                                              \
		return (d == NULL || d->n != NULL) ? (PFN_vkVoidFunction)h_##n : NULL;                                 \
	}
	HOOK(CreateShaderModule)
	HOOK(CreateGraphicsPipelines)
	HOOK(CreateBuffer)
	HOOK(BindBufferMemory)
	HOOK(BindBufferMemory2)
	HOOK(MapMemory)
	HOOK(UnmapMemory)
	HOOK(CreateDescriptorSetLayout)
	HOOK(AllocateDescriptorSets)
	HOOK(UpdateDescriptorSets)
	HOOK(CreateDescriptorUpdateTemplate)
	HOOK(UpdateDescriptorSetWithTemplate)
	HOOK(BeginCommandBuffer)
	HOOK(CmdBindPipeline)
	HOOK(CmdBindDescriptorSets)
	HOOK(CmdPushDescriptorSetKHR)
	HOOK(CmdPushDescriptorSetWithTemplateKHR)
	HOOK(CmdPushConstants)
	HOOK(CmdUpdateBuffer)
	HOOK(CmdCopyBuffer)
	HOOK(CmdPipelineBarrier)
	HOOK(CmdPipelineBarrier2)
	HOOK(CmdBindVertexBuffers)
	HOOK(CmdBindIndexBuffer)
	HOOK(CmdDraw)
	HOOK(CmdDrawIndexed)
	HOOK(QueueSubmit)
	HOOK(QueueSubmit2)
	HOOK(GetDeviceQueue)
	HOOK(CreateSwapchainKHR)
	HOOK(GetSwapchainImagesKHR)
	HOOK(QueuePresentKHR)
#undef HOOK
	// The aliases (KHR and core names of the same functions).
	if (strcmp(name, "vkCreateDescriptorUpdateTemplateKHR") == 0) {
		return (PFN_vkVoidFunction)h_CreateDescriptorUpdateTemplate;
	}
	if (strcmp(name, "vkUpdateDescriptorSetWithTemplateKHR") == 0) {
		return (PFN_vkVoidFunction)h_UpdateDescriptorSetWithTemplate;
	}
	if (strcmp(name, "vkBindBufferMemory2KHR") == 0) {
		return (PFN_vkVoidFunction)h_BindBufferMemory2;
	}
	if (strcmp(name, "vkCmdPipelineBarrier2KHR") == 0) {
		return (PFN_vkVoidFunction)h_CmdPipelineBarrier2;
	}
	if (strcmp(name, "vkQueueSubmit2KHR") == 0) {
		return (PFN_vkVoidFunction)h_QueueSubmit2;
	}
	if (strcmp(name, "vkCmdPushDescriptorSet") == 0) {
		return (PFN_vkVoidFunction)h_CmdPushDescriptorSetKHR;
	}
	if (strcmp(name, "vkCmdPushDescriptorSetWithTemplate") == 0) {
		return (PFN_vkVoidFunction)h_CmdPushDescriptorSetWithTemplateKHR;
	}
	return NULL;
}
