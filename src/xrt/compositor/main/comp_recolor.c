// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Colour for the camera pictures (RECOLOR_CAMERA=1), from psvr2-recolor.
 *
 * Brightness is always the current picture's; its colours are looked up in the room's map the program learns and locks.
 * Nothing waits for the program: without it the picture is grey.
 * Everything but comp_recolor_want is the source's thread's.
 * @ingroup comp_main
 */

#include "comp_recolor.h"
#include "comp_recolor_fine.h"
#include "comp_recolor_chroma_gpu.h"
#include "comp_recolor_shm.h"

#include "os/os_time.h"
#include "math/m_api.h"
#include "util/u_debug.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_time.h"

#include "shaders/recolor.comp.h"
#include "shaders/recolor_clean.comp.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dlfcn.h>

extern char **environ;

DEBUG_GET_ONCE_BOOL_OPTION(recolor_camera, "RECOLOR_CAMERA", false)
//! For tests without a mixed reality game: every camera picture.
DEBUG_GET_ONCE_BOOL_OPTION(recolor_always, "RECOLOR_ALWAYS", false)
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_hz, "RECOLOR_HZ", 20.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_vivid, "RECOLOR_VIVID", 1.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_lift, "RECOLOR_LIFT", 1.0f)
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_sharp, "RECOLOR_SHARP", 0.6f)
//! How many pictures the grain is averaged over, 1: none.
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_clean, "RECOLOR_CLEAN", 8.0f)
//! The picture straightened on the GPU, this many times as fine as the ordinary one (1, 1.5, 2) and lined up. 0: not.
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_fine, "RECOLOR_FINE", 2.0f)
//! Fine only: how far away things are taken to be when the head moves, metres (0: turning only), and tiles lined up too.
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_depth, "RECOLOR_DEPTH", 1.2f)
DEBUG_GET_ONCE_BOOL_OPTION(recolor_tiles, "RECOLOR_TILES", false)
DEBUG_GET_ONCE_FLOAT_OPTION(recolor_lens, "RECOLOR_LENS", 0.6f)
DEBUG_GET_ONCE_OPTION(recolor_hands, "RECOLOR_HANDS", "skin")
DEBUG_GET_ONCE_OPTION(recolor_program, "RECOLOR_PROGRAM", NULL)
/*!
 * Diagnostics: once a second, the colour strength shown (32 x 16 points of the colour picture read back, a and b times
 * the strength shown; average and the weakest picture) next to how fast the head turned and moved.
 */
DEBUG_GET_ONCE_BOOL_OPTION(recolor_trace, "RECOLOR_TRACE", false)
#define PROBE_X 32
#define PROBE_Y 16
//! Tests: instead of the picture, where each pixel's colour comes from (the shaders' debug output).
DEBUG_GET_ONCE_BOOL_OPTION(recolor_debug, "RECOLOR_DEBUG", false)

#define MAX_SETS 8
#define GAP_NS (100 * (int64_t)U_TIME_1MS_IN_NS) //!< After this the cleaned picture starts over.
#define WANT_NS (1 * (int64_t)U_TIME_1S_IN_NS)  //!< Colour goes on this long after the last frame that wanted it.
#define STOP_NS (60 * (int64_t)U_TIME_1S_IN_NS) //!< And the program this long.
#define FADE_NS (500 * (int64_t)U_TIME_1MS_IN_NS)
#define LOG_NS (10 * (int64_t)U_TIME_1S_IN_NS)
#define MAX_STARTS 3
#define STALE_NS (5 * (int64_t)U_TIME_1S_IN_NS) //!< The last colour stays this long without a new one.
//! Behind the room's map in the GPU's buffer: a vec4 (live_ok), both cameras' orientation, then per pixel of the small
//! pictures a and b of both eyes (the shaders' live_look).
#define LIVE_VEC4 (3 + RECOLOR_SIZE * RECOLOR_SIZE)
#define PICTURE_NS (20 * (int64_t)U_TIME_1MS_IN_NS) //!< Up to the next camera picture, and a little more.

struct push
{
	float turn[2][4];
	float angles[2];
	float strength, vivid;
	int32_t size[2];
	float lift, sharp;
	float moving[2];
	float margin[2];
	float black, white, gamma, amount;
	float noise;
	int32_t step, apart;
	float lens;
	int32_t debug;
};

struct push_clean
{
	float turn[2][4], was[2][4];
	float angles[2];
	float noise, most;
	int32_t valid, step, coded, tiles;
	float move[2][4];
};

struct comp_recolor
{
	struct vk_bundle *vk;
	int64_t wanted_ns; //!< Atomic.

	struct recolor_shm *shm;
	int shm_fd, event_fd;
	pid_t pid;
	int starts;
	bool failed;

	VkSampler sampler;
	VkDescriptorSetLayout set_layout;
	VkDescriptorPool sets;
	VkPipelineLayout layout;
	VkPipeline pipeline;

	// The cleaned picture: one is the last one, the other is written.
	VkDescriptorSetLayout clean_set_layout;
	VkDescriptorSet clean_set;
	VkPipelineLayout clean_layout;
	VkPipeline clean_pipeline;
	VkImage clean[2];
	VkDeviceMemory clean_memory[2];
	VkImageView clean_view[2];
	int clean_last;
	struct comp_recolor_fine *fine;
	//! The coloured pictures as chroma for the SteamVR driver (comp_recolor_chroma.h), made when first asked for.
	struct comp_recolor_chroma *chroma;
	bool chroma_tried;
	uint32_t w, h; //!< Of the pictures made, both eyes.
	VkBuffer no_motion; //!< Bound where there are no tiles.
	VkDeviceMemory no_motion_memory;
	bool clean_there; //!< Both images have their layout.
	int64_t clean_ns; //!< When the last one was drawn.
	float clean_turn[2][4];
	float clean_at[2][3];

	VkBuffer buffer;
	VkDeviceMemory buffer_memory;
	float *mapped;

	uint32_t have; //!< The map in the buffer.
	uint32_t runs;
	float learned, unknown;
	float black, white, gamma, amount;
	float noise; //!< Of the camera, perceptual.
	float strength;
	bool fresh; //!< A map since colour was wanted.
	bool done;  //!< The last picture was coloured.
	int64_t last_ns, sent_ns;

	// Diagnostics, per 10 s: how old the colour shown was, and why a picture had none while colour was wanted.
	int64_t guessed_ns; //!< The picture the newest map's guess was made from.
	double age_ms, age_worst_ms;
	uint32_t aged; //!< Pictures whose colour was older than 150 ms.
	uint32_t program_down, grey_no_colour;
	int64_t map_ns; //!< When the newest map came.

	// RECOLOR_TRACE
	VkBuffer probe;
	VkDeviceMemory probe_memory;
	uint16_t *probe_map;
	bool probed; //!< The last draw copied the points.
	double trace_sum, trace_min, trace_turn, trace_move;
	uint32_t trace_n;
	int64_t trace_ns, trace_last_ns;
	struct xrt_pose trace_last;

	int64_t log_ns;
	uint32_t pictures, maps, coloured;
	uint32_t sent;
	double light, over;
	double prepare_ms, gpu_ms, model_ms, worst_ms;
	//! What the GPU itself took for the coloured pictures (timestamps), without waiting for its turn; 0: not measured.
	double work_ms;
	uint32_t worked;
	VkQueryPool timer;
};

static bool
make_pipeline(struct comp_recolor *rc)
{
	struct vk_bundle *vk = rc->vk;
	VkShaderModule shader = VK_NULL_HANDLE;
	const VkShaderModuleCreateInfo si = {
	    .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
	    .codeSize = sizeof(shaders_recolor_comp),
	    .pCode = shaders_recolor_comp,
	};
	const VkDescriptorSetLayoutBinding b[4] = {
	    {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	};
	const VkDescriptorSetLayoutBinding cb[4] = {
	    {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	    {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
	};
	const VkDescriptorSetLayoutCreateInfo cli = {
	    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 4, .pBindings = cb};
	const VkShaderModuleCreateInfo csi = {
	    .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
	    .codeSize = sizeof(shaders_recolor_clean_comp),
	    .pCode = shaders_recolor_clean_comp,
	};
	const VkPushConstantRange crange = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct push_clean)};
	VkShaderModule cshader = VK_NULL_HANDLE;
	const VkDescriptorSetLayoutCreateInfo li = {
	    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 4, .pBindings = b};
	const struct vk_descriptor_pool_info pi = {
	    .sampler_per_descriptor_count = 2,
	    .storage_image_per_descriptor_count = 1,
	    .storage_buffer_per_descriptor_count = 1,
	    .descriptor_count = MAX_SETS,
	};
	const VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct push)};
	const VkDeviceSize size = sizeof(rc->shm->map[0].room) + LIVE_VEC4 * 4 * sizeof(float);
	bool ok = vk_create_sampler(vk, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, &rc->sampler) == VK_SUCCESS &&
	          vk->vkCreateDescriptorSetLayout(vk->device, &li, NULL, &rc->set_layout) == VK_SUCCESS &&
	          vk_create_descriptor_pool(vk, &pi, &rc->sets) == VK_SUCCESS &&
	          vk->vkCreateShaderModule(vk->device, &si, NULL, &shader) == VK_SUCCESS;
	const VkPipelineLayoutCreateInfo ci = {
	    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
	    .setLayoutCount = 1,
	    .pSetLayouts = &rc->set_layout,
	    .pushConstantRangeCount = 1,
	    .pPushConstantRanges = &range,
	};
	ok = ok && vk->vkCreatePipelineLayout(vk->device, &ci, NULL, &rc->layout) == VK_SUCCESS &&
	     vk_create_compute_pipeline(vk, VK_NULL_HANDLE, shader, rc->layout, NULL, &rc->pipeline) == VK_SUCCESS &&
	     comp_recolor_buffer(vk, size, &rc->buffer, &rc->buffer_memory, (void **)&rc->mapped);
	ok = ok && vk->vkCreateDescriptorSetLayout(vk->device, &cli, NULL, &rc->clean_set_layout) == VK_SUCCESS &&
	     vk->vkCreateShaderModule(vk->device, &csi, NULL, &cshader) == VK_SUCCESS;
	const VkPipelineLayoutCreateInfo cci = {
	    .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
	    .setLayoutCount = 1,
	    .pSetLayouts = &rc->clean_set_layout,
	    .pushConstantRangeCount = 1,
	    .pPushConstantRanges = &crange,
	};
	ok = ok && vk->vkCreatePipelineLayout(vk->device, &cci, NULL, &rc->clean_layout) == VK_SUCCESS &&
	     vk_create_compute_pipeline(vk, VK_NULL_HANDLE, cshader, rc->clean_layout, NULL, &rc->clean_pipeline) ==
	         VK_SUCCESS &&
	     vk_create_descriptor_set(vk, rc->sets, rc->clean_set_layout, &rc->clean_set) == VK_SUCCESS &&
	     vk_buffer_init(vk, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, &rc->no_motion,
	                    &rc->no_motion_memory) == VK_SUCCESS;
	if (cshader != VK_NULL_HANDLE) {
		vk->vkDestroyShaderModule(vk->device, cshader, NULL);
	}
	if (shader != VK_NULL_HANDLE) {
		vk->vkDestroyShaderModule(vk->device, shader, NULL);
	}
	return ok;
}

static void
stop_program(struct comp_recolor *rc)
{
	if (rc->pid > 0) {
		kill(rc->pid, SIGKILL); // it holds nothing but its own memory
		waitpid(rc->pid, NULL, 0);
		rc->pid = 0;
	}
}

//! An address in this module, for finding the recolor program next to it (dladdr).
static const char recolor_start_program_marker = 0;

static bool
start_program(struct comp_recolor *rc)
{
	if (rc->starts >= MAX_STARTS) {
		U_LOG_W("Recolor: the program ended %d times, grey from now on", rc->starts);
		rc->failed = true;
		return false;
	}
	rc->starts++;
	char path[PATH_MAX + 64], exe[PATH_MAX];
	const char *given = debug_get_option_recolor_program();
	if (given != NULL) {
		snprintf(path, sizeof(path), "%s", given);
	} else {
		/*
		 * Next to the module this compositor is in: monado-service itself, or the SteamVR driver's library (direct
		 * mode, where the program running is SteamVR's vrserver): the driver folder's bin/linux64 has its own copy.
		 * In a build tree, monado-service's is in targets/recolor.
		 */
		Dl_info info;
		if (dladdr(&recolor_start_program_marker, &info) == 0 || info.dli_fname == NULL) {
			return false;
		}
		snprintf(exe, sizeof(exe), "%s", info.dli_fname);
		char *slash = strrchr(exe, '/');
		if (slash == NULL) {
			return false;
		}
		*slash = '\0';
		snprintf(path, sizeof(path), "%s/psvr2-recolor", exe);
		if (access(path, X_OK) != 0) {
			snprintf(path, sizeof(path), "%s/../recolor/psvr2-recolor", exe);
		}
	}
	memset(rc->shm, 0, offsetof(struct recolor_shm, map));
	rc->shm->magic = RECOLOR_MAGIC;
	rc->have = 0; // the colour shown so far stays (fresh) until the new program's first map replaces it
	rc->runs = 0;

	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
	// Through high numbers first: either may already be 3 or 4.
	posix_spawn_file_actions_adddup2(&fa, rc->shm_fd, 100);
	posix_spawn_file_actions_adddup2(&fa, rc->event_fd, 101);
	posix_spawn_file_actions_adddup2(&fa, 100, RECOLOR_SHM_FD);
	posix_spawn_file_actions_adddup2(&fa, 101, RECOLOR_EVENT_FD);
	posix_spawn_file_actions_addclosefrom_np(&fa, RECOLOR_EVENT_FD + 1);
	char parent[16];
	snprintf(parent, sizeof(parent), "%d", (int)getpid());
	char *argv[] = {path, parent, NULL};
	const int ret = posix_spawn(&rc->pid, path, &fa, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&fa);
	if (ret != 0) {
		U_LOG_W("Recolor: %s didn't start: %s", path, strerror(ret));
		rc->pid = 0;
		return false;
	}
	U_LOG_I("Recolor: started %s (%d)", path, (int)rc->pid);
	return true;
}

//! Whether it's there.
static bool
program_runs(struct comp_recolor *rc)
{
	int status = 0;
	if (rc->pid > 0 && waitpid(rc->pid, &status, WNOHANG) == rc->pid) {
		U_LOG_W("Recolor: the program ended (%s %d), the picture is grey",
		        WIFEXITED(status) ? "exit" : "signal", WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
		rc->pid = 0;
	}
	return rc->pid > 0 || (!rc->failed && start_program(rc));
}

static int
compare_floats(const void *a, const void *b)
{
	const float x = *(const float *)a, y = *(const float *)b;
	return x < y ? -1 : x > y ? 1 : 0;
}

//! The camera's noise (perceptual, one sigma): what differs between pixels 3 apart, the middle one of many places.
static float
noise_of(const struct xrt_passthrough_frame *f)
{
	float d[2048];
	uint32_t n = 0;
	for (uint32_t i = 0; i < 64; i++) {
		const uint16_t *row = f->pixels + (size_t)(f->height / 4 + i * f->height / 128) * f->width * 2;
		for (uint32_t k = 0; k < 32; k++) {
			const uint16_t *c = row + (k & 1) * f->width + f->width / 4 + k * f->width / 64;
			if (c[-3] > 0 && c[0] > 0 && c[3] > 0) {
				d[n++] = fabsf(powf(c[-3] / 65535.0f, 1 / 2.4f) - 2 * powf(c[0] / 65535.0f, 1 / 2.4f) +
				               powf(c[3] / 65535.0f, 1 / 2.4f));
			}
		}
	}
	if (n < 100) {
		return 0.01f;
	}
	qsort(d, n, sizeof(float), compare_floats);
	return CLAMP(d[n / 2] * 1.055f * 1.4826f / 2.4495f, 0.002f, 0.05f);
}

//! The small copy for the program, if it has time for one.
static void
send_picture(struct comp_recolor *rc, const struct xrt_passthrough_frame *f, int64_t now)
{
	struct recolor_shm *s = rc->shm;
	const int64_t period = (int64_t)(U_TIME_1S_IN_NS / CLAMP(debug_get_float_option_recolor_hz(), 1.0f, 120.0f));
	if (__atomic_load_n(&s->ready, __ATOMIC_ACQUIRE) == 0 || __atomic_load_n(&s->busy, __ATOMIC_ACQUIRE) != 0 ||
	    now - rc->sent_ns < period * 9 / 10 || f->width % RECOLOR_SIZE != 0 || f->height % RECOLOR_SIZE != 0 ||
	    f->pixels == NULL) {
		return;
	}
	rc->sent_ns = now;
	if (rc->noise <= 0 || rc->amount < 1) { // locked with the rest
		const float n = noise_of(f);
		rc->noise = rc->noise <= 0 ? n : rc->noise + (n - rc->noise) * 0.05f;
	}
	const uint32_t kx = f->width / RECOLOR_SIZE, ky = f->height / RECOLOR_SIZE;
	const float scale = 1.0f / (65535.0f * kx * ky);
	for (uint32_t eye = 0; eye < 2; eye++) {
		for (uint32_t y = 0; y < RECOLOR_SIZE; y++) {
			uint32_t sum[RECOLOR_SIZE] = {0};
			for (uint32_t r = 0; r < ky; r++) {
				const uint16_t *src = f->pixels + (size_t)(y * ky + r) * f->width * 2 + eye * f->width;
				for (uint32_t x = 0; x < RECOLOR_SIZE; x++) {
					for (uint32_t c = 0; c < kx; c++) {
						sum[x] += src[x * kx + c];
					}
				}
			}
			for (uint32_t x = 0; x < RECOLOR_SIZE; x++) {
				s->y[eye][y * RECOLOR_SIZE + x] = sum[x] * scale;
			}
		}
		memcpy(s->q[eye], &f->poses[eye].orientation, sizeof(s->q[eye]));
	}
	float sum = 0;
	uint32_t over = 0;
	const float white = rc->white > 0 ? powf(rc->white, 2.4f) : 1;
	for (uint32_t i = 0; i < RECOLOR_SIZE * RECOLOR_SIZE; i += 7) {
		sum += s->y[0][i] + s->y[1][i];
		over += (s->y[0][i] > white) + (s->y[1][i] > white);
	}
	rc->sent++;
	rc->light += sum / (2.0f * RECOLOR_SIZE * RECOLOR_SIZE / 7);
	rc->over += over / (2.0f * RECOLOR_SIZE * RECOLOR_SIZE / 7);
	__atomic_store_n(&s->busy, 1, __ATOMIC_RELEASE);
	const uint64_t one = 1;
	if (write(rc->event_fd, &one, sizeof(one)) != sizeof(one)) {
		__atomic_store_n(&s->busy, 0, __ATOMIC_RELEASE);
	}
}

static void
take_map(struct comp_recolor *rc)
{
	const uint32_t count = __atomic_load_n(&rc->shm->count, __ATOMIC_ACQUIRE);
	if (count == rc->have) {
		return;
	}
	const struct recolor_map *m = &rc->shm->map[count & 1];
	memcpy(rc->mapped, m->room, sizeof(m->room));
	float *live = rc->mapped + sizeof(m->room) / sizeof(float);
	live[0] = m->live_ok;
	live[1] = live[2] = live[3] = 0;
	memcpy(live + 4, m->live_q, sizeof(m->live_q));
	for (uint32_t i = 0; i < RECOLOR_SIZE * RECOLOR_SIZE; i++) {
		float *o = live + 12 + 4 * i;
		o[0] = m->live[0][0][i];
		o[1] = m->live[0][1][i];
		o[2] = m->live[1][0][i];
		o[3] = m->live[1][1][i];
	}
	rc->learned = m->learned;
	rc->unknown = m->unknown;
	rc->black = m->black;
	rc->white = m->white;
	rc->gamma = m->gamma;
	rc->amount = m->amount;
	rc->model_ms += m->ms;
	rc->have = count;
	rc->fresh = true;
	rc->map_ns = os_monotonic_get_ns();
	rc->guessed_ns = rc->sent_ns; // taken before the next picture is sent: the map is the last sent one's
	rc->maps++;
}

static bool
make_clean(struct comp_recolor *rc, uint32_t w, uint32_t h)
{
	struct vk_bundle *vk = rc->vk;
	const VkExtent2D e = {w, h};
	const VkFormat f = VK_FORMAT_R16G16B16A16_SFLOAT;
	const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	for (int i = 0; i < 2; i++) {
		if (rc->clean_view[i] != VK_NULL_HANDLE) {
			continue;
		}
		if (vk_create_image_simple(vk, e, f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT,
		                           &rc->clean_memory[i], &rc->clean[i]) != VK_SUCCESS ||
		    vk_create_view(vk, rc->clean[i], VK_IMAGE_VIEW_TYPE_2D, f, r, &rc->clean_view[i]) != VK_SUCCESS) {
			return false;
		}
	}
	return true;
}

static bool
make_image(struct comp_recolor *rc, struct comp_recolor_image *o, uint32_t w, uint32_t h)
{
	struct vk_bundle *vk = rc->vk;
	if (o->set != VK_NULL_HANDLE) {
		return true;
	}
	const VkExtent2D e = {w, h};
	const VkFormat f = VK_FORMAT_R16G16B16A16_SFLOAT;
	const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	if (vk_create_image_simple(vk, e, f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT, &o->memory,
	                           &o->image) != VK_SUCCESS ||
	    vk_create_view(vk, o->image, VK_IMAGE_VIEW_TYPE_2D, f, r, &o->view) != VK_SUCCESS ||
	    vk_create_descriptor_set(vk, rc->sets, rc->set_layout, &o->set) != VK_SUCCESS) {
		return false;
	}
	const VkDescriptorImageInfo in = {rc->sampler, rc->clean_view[0], VK_IMAGE_LAYOUT_GENERAL}; // set by every draw
	const VkDescriptorImageInfo out = {VK_NULL_HANDLE, o->view, VK_IMAGE_LAYOUT_GENERAL};
	const VkDescriptorBufferInfo buf = {rc->buffer, 0, VK_WHOLE_SIZE};
	VkWriteDescriptorSet ws[3] = {0};
	for (int i = 0; i < 3; i++) {
		ws[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		ws[i].dstSet = o->set;
		ws[i].dstBinding = i;
		ws[i].descriptorCount = 1;
	}
	ws[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	ws[0].pImageInfo = &in;
	ws[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	ws[1].pBufferInfo = &buf;
	ws[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	ws[2].pImageInfo = &out;
	vk->vkUpdateDescriptorSets(vk->device, 3, ws, 0, NULL);
	return true;
}

static bool
draw(struct comp_recolor *rc,
     struct vk_cmd_pool *pool,
     const struct xrt_passthrough_frame *f,
     VkImageView grey,
     struct comp_recolor_image *o)
{
	struct vk_bundle *vk = rc->vk;
	const bool skin = strcmp(debug_get_option_recolor_hands(), "grey") != 0;
	struct push p = {
	    .angles = {f->horizontal_angle, f->vertical_angle},
	    .strength = rc->strength,
	    .vivid = debug_get_float_option_recolor_vivid(),
	    .size = {RECOLOR_ROOM_W, RECOLOR_ROOM_H},
	    .lift = debug_get_float_option_recolor_lift(),
	    .sharp = debug_get_float_option_recolor_sharp(),
	    .moving = {skin ? 11.0f : 0.0f, skin ? 13.0f : 0.0f},
	    .margin = {0.05f, 0.13f},
	    .black = rc->black,
	    .white = rc->white,
	    .gamma = rc->gamma,
	    .amount = rc->amount,
	    .noise = rc->noise,
	    .step = (int32_t)((rc->w + f->width) / (2 * f->width)),
	    .apart = rc->fine != NULL,
	    .lens = debug_get_float_option_recolor_lens(),
	    .debug = debug_get_bool_option_recolor_debug(),
	};
	for (int eye = 0; eye < 2; eye++) {
		memcpy(p.turn[eye], &f->poses[eye].orientation, sizeof(p.turn[eye]));
	}
	const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	const int64_t now = os_monotonic_get_ns();
	const int last = rc->clean_last, next = 1 - last;
	struct push_clean c = {
	    .angles = {f->horizontal_angle, f->vertical_angle},
	    .noise = rc->noise > 0 ? rc->noise : 0.01f,
	    .most = CLAMP(debug_get_float_option_recolor_clean(), 1.0f, 64.0f),
	    .valid = rc->clean_there && rc->clean_ns != 0 && now - rc->clean_ns < GAP_NS,
	    .step = p.step,
	    .coded = rc->fine != NULL,
	    .tiles = rc->fine != NULL && debug_get_bool_option_recolor_tiles() ? RECOLOR_TILES : 0,
	};
	for (int eye = 0; eye < 2 && rc->fine != NULL; eye++) {
		const float at[3] = {f->poses[eye].position.x, f->poses[eye].position.y, f->poses[eye].position.z};
		for (int i = 0; i < 3; i++) {
			c.move[eye][i] = at[i] - rc->clean_at[eye][i];
		}
		c.move[eye][3] = debug_get_float_option_recolor_depth();
	}
	memcpy(c.turn, p.turn, sizeof(c.turn));
	memcpy(c.was, rc->clean_turn, sizeof(c.was));
	const VkDescriptorImageInfo infos[4] = {
	    {rc->sampler, rc->fine != NULL ? comp_recolor_fine_view(rc->fine) : grey,
	     rc->fine != NULL ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
	    {rc->sampler, rc->clean_view[last], VK_IMAGE_LAYOUT_GENERAL},
	    {VK_NULL_HANDLE, rc->clean_view[next], VK_IMAGE_LAYOUT_GENERAL},
	    {rc->sampler, rc->clean_view[next], VK_IMAGE_LAYOUT_GENERAL},
	};
	VkWriteDescriptorSet ws[4] = {0};
	for (int i = 0; i < 4; i++) { // nothing of ours is running: every draw waits for its end
		ws[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		ws[i].dstSet = i < 3 ? rc->clean_set : o->set;
		ws[i].dstBinding = i < 3 ? i : 0;
		ws[i].descriptorCount = 1;
		ws[i].descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		ws[i].pImageInfo = &infos[i];
	}
	vk->vkUpdateDescriptorSets(vk->device, 4, ws, 0, NULL);
	const VkDescriptorImageInfo colours = {
	    rc->sampler, rc->fine != NULL ? comp_recolor_fine_colour_view(rc->fine) : rc->clean_view[next],
	    VK_IMAGE_LAYOUT_GENERAL};
	const VkWriteDescriptorSet wc = {
	    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
	    .dstSet = o->set,
	    .dstBinding = 3,
	    .descriptorCount = 1,
	    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
	    .pImageInfo = &colours,
	};
	vk->vkUpdateDescriptorSets(vk->device, 1, &wc, 0, NULL);
	const VkDescriptorBufferInfo tiles = {rc->fine != NULL ? comp_recolor_fine_motion(rc->fine) : rc->no_motion, 0,
	                                      VK_WHOLE_SIZE};
	const VkWriteDescriptorSet wt = {
	    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
	    .dstSet = rc->clean_set,
	    .dstBinding = 3,
	    .descriptorCount = 1,
	    .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
	    .pBufferInfo = &tiles,
	};
	vk->vkUpdateDescriptorSets(vk->device, 1, &wt, 0, NULL);
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	vk_cmd_pool_lock(pool);
	VkResult ret =
	    vk_cmd_pool_create_and_begin_cmd_buffer_locked(vk, pool, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, &cmd);
	if (ret != VK_SUCCESS) {
		vk_cmd_pool_unlock(pool);
		return false;
	}
	if (rc->timer != VK_NULL_HANDLE) {
		vk->vkCmdResetQueryPool(cmd, rc->timer, 0, 2);
		vk->vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, rc->timer, 0);
	}
	vk_cmd_image_barrier_locked(vk, cmd, o->image, 0, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
	                            VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
	                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, r);
	for (int i = 0; i < 2 && !rc->clean_there; i++) {
		vk_cmd_image_barrier_locked(vk, cmd, rc->clean[i], 0, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
		                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
		                            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, r);
	}
	if (rc->fine != NULL) {
		comp_recolor_fine_before(rc->fine, cmd, f, c.turn, c.was, c.noise, c.valid != 0, c.tiles != 0);
	}
	vk->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rc->clean_pipeline);
	vk->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rc->clean_layout, 0, 1, &rc->clean_set, 0, NULL);
	vk->vkCmdPushConstants(cmd, rc->clean_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
	vk->vkCmdDispatch(cmd, (rc->w + 7) / 8, (rc->h + 7) / 8, 1);
	vk_cmd_image_barrier_locked(vk, cmd, rc->clean[next], VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
	                            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
	                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, r);
	if (rc->fine != NULL) {
		if (c.tiles != 0) {
			comp_recolor_fine_after(rc->fine, cmd, rc->clean_view[next]);
		}
		struct
		{
			float turn[2][4];
			float angles[2];
			int32_t size[2];
			float noise;
			int32_t debug;
		} pc = {.angles = {p.angles[0], p.angles[1]}, .size = {p.size[0], p.size[1]}, .noise = p.noise, .debug = p.debug};
		memcpy(pc.turn, p.turn, sizeof(pc.turn));
		comp_recolor_fine_colours(rc->fine, cmd, rc->clean_view[next], rc->buffer, &pc, sizeof(pc));
		rc->probed = false;
		if (debug_get_bool_option_recolor_trace() &&
		    (rc->probe != VK_NULL_HANDLE ||
		     comp_recolor_buffer(vk, PROBE_X * PROBE_Y * 8, &rc->probe, &rc->probe_memory, (void **)&rc->probe_map))) {
			uint32_t cw, ch;
			VkImage colour = comp_recolor_fine_colour_image(rc->fine, &cw, &ch);
			const VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
			                            .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
			                            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
			vk->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0,
			                         NULL, 0, NULL);
			VkBufferImageCopy regions[PROBE_X * PROBE_Y];
			for (uint32_t k = 0; k < PROBE_X * PROBE_Y; k++) {
				regions[k] = (VkBufferImageCopy){
				    .bufferOffset = k * 8,
				    .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
				    .imageOffset = {(int32_t)(((k % PROBE_X) + 0.5f) / PROBE_X * cw),
				                    (int32_t)(((k / PROBE_X) + 0.5f) / PROBE_Y * ch), 0},
				    .imageExtent = {1, 1, 1},
				};
			}
			vk->vkCmdCopyImageToBuffer(cmd, colour, VK_IMAGE_LAYOUT_GENERAL, rc->probe, PROBE_X * PROBE_Y, regions);
			rc->probed = true;
		}
	}
	vk->vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rc->pipeline);
	vk->vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, rc->layout, 0, 1, &o->set, 0, NULL);
	vk->vkCmdPushConstants(cmd, rc->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(p), &p);
	vk->vkCmdDispatch(cmd, (rc->w + 7) / 8, (rc->h + 7) / 8, 1);
	vk_cmd_image_barrier_locked(vk, cmd, o->image, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
	                            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, r);
	if (rc->timer != VK_NULL_HANDLE) {
		vk->vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, rc->timer, 1);
	}
	ret = vk_cmd_pool_end_submit_wait_and_free_cmd_buffer_locked(vk, pool, cmd);
	vk_cmd_pool_unlock(pool);
	uint64_t ticks[2] = {0, 0};
	if (ret == VK_SUCCESS && rc->timer != VK_NULL_HANDLE &&
	    vk->vkGetQueryPoolResults(vk->device, rc->timer, 0, 2, sizeof(ticks), ticks, sizeof(ticks[0]),
	                              VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
	    ticks[1] > ticks[0]) {
		rc->work_ms += (double)(ticks[1] - ticks[0]) * vk->features.timestamp_period * 1e-6;
		rc->worked++;
	}
	if (ret == VK_SUCCESS) {
		rc->clean_there = true;
		rc->clean_last = next;
		rc->clean_ns = now;
		memcpy(rc->clean_turn, p.turn, sizeof(rc->clean_turn));
		for (int eye = 0; eye < 2; eye++) {
			const float at[3] = {f->poses[eye].position.x, f->poses[eye].position.y, f->poses[eye].position.z};
			memcpy(rc->clean_at[eye], at, sizeof(at));
		}
	}
	return ret == VK_SUCCESS;
}

static float
half_to_float(uint16_t h)
{
	const uint32_t e = (h >> 10) & 31, m = h & 1023;
	const float v = e == 0 ? m / 1024.0f / 16384.0f : e == 31 ? INFINITY : ldexpf(1.0f + m / 1024.0f, (int)e - 15);
	return (h & 0x8000) ? -v : v;
}

//! RECOLOR_TRACE: this picture's colour strength (0 when grey) and the head's movement, logged once a second.
static void
trace(struct comp_recolor *rc, const struct xrt_passthrough_frame *f, int64_t now, bool done)
{
	if (!debug_get_bool_option_recolor_trace()) {
		return;
	}
	double strength = 0;
	if (done && rc->probed) {
		for (uint32_t k = 0; k < PROBE_X * PROBE_Y; k++) {
			strength += hypotf(half_to_float(rc->probe_map[k * 4]), half_to_float(rc->probe_map[k * 4 + 1]));
		}
		strength *= debug_get_float_option_recolor_vivid() * rc->strength / (PROBE_X * PROBE_Y);
	}
	const struct xrt_pose p = f->poses[0];
	if (rc->trace_last_ns != 0) {
		const float dt = (now - rc->trace_last_ns) * 1e-9f;
		const struct xrt_quat a = rc->trace_last.orientation, b = p.orientation;
		const float dot = fminf(1.0f, fabsf(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w));
		const struct xrt_vec3 d = {p.position.x - rc->trace_last.position.x, p.position.y - rc->trace_last.position.y,
		                           p.position.z - rc->trace_last.position.z};
		if (dt > 0) {
			rc->trace_turn += 2 * acosf(dot) * 57.29578f;
			rc->trace_move += sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
		}
	}
	rc->trace_last = p;
	rc->trace_last_ns = now;
	rc->trace_sum += strength;
	rc->trace_min = rc->trace_n == 0 ? strength : MIN(rc->trace_min, strength);
	rc->trace_n++;
	if (rc->trace_ns == 0) {
		rc->trace_ns = now;
	}
	const double s = (now - rc->trace_ns) * 1e-9;
	if (s >= 1.0) {
		U_LOG_I("Recolor trace: colour shown %.1f (weakest picture %.1f), head turning %.0f deg/s, moving %.2f m/s, %u pictures",
		        rc->trace_sum / rc->trace_n, rc->trace_min, rc->trace_turn / s, rc->trace_move / s, rc->trace_n);
		rc->trace_sum = rc->trace_turn = rc->trace_move = 0;
		rc->trace_n = 0;
		rc->trace_ns = now;
	}
}

static void
log_numbers(struct comp_recolor *rc, int64_t now)
{
	if (rc->log_ns == 0) {
		rc->log_ns = now;
	}
	if (now - rc->log_ns < LOG_NS) {
		return;
	}
	const double s = (now - rc->log_ns) * 1e-9;
	const uint32_t runs = __atomic_load_n(&rc->shm->runs, __ATOMIC_RELAXED);
	U_LOG_I("Recolor: camera noise %.4f, mean light %.4f, above the white level %.1f%%; curve: black %.2f white %.2f gamma %.2f",
	        rc->noise, rc->sent > 0 ? rc->light / rc->sent : 0, rc->sent > 0 ? rc->over / rc->sent * 100 : 0, rc->black,
	        rc->white, rc->gamma);
	rc->sent = 0;
	rc->light = rc->over = 0;
	U_LOG_I("Recolor: %.1f pictures/s, %.1f coloured/s; the model ran %.1f times/s, %.0f%% of what's in view is locked, %.1f%% new; "
	        "added to a picture: small copy %.2f ms, GPU %.2f ms (the GPU itself working %.2f ms, the rest waiting for it and its answer), at worst "
	        "%.2f ms; a round of the program %.1f ms; pictures %ux%u",
	        rc->pictures / s, rc->coloured / s, (runs - rc->runs) / s, rc->learned * 100, rc->unknown * 100,
	        rc->pictures > 0 ? rc->prepare_ms / rc->pictures : 0, rc->coloured > 0 ? rc->gpu_ms / rc->coloured : 0,
	        rc->worked > 0 ? rc->work_ms / rc->worked : 0, rc->worst_ms, rc->maps > 0 ? rc->model_ms / rc->maps : 0,
	        rc->w, rc->h);
	rc->work_ms = 0;
	rc->worked = 0;
	U_LOG_I("Recolor: colour shown %.0f ms old on average, at worst %.0f ms, %u pictures older than 150 ms; %u pictures "
	        "while the program was down (the last colour kept); grey while wanted: %u (no colour yet, or fading)",
	        rc->coloured > 0 ? rc->age_ms / rc->coloured : 0, rc->age_worst_ms, rc->aged, rc->program_down,
	        rc->grey_no_colour);
	rc->age_ms = rc->age_worst_ms = 0;
	rc->aged = rc->program_down = rc->grey_no_colour = 0;
	rc->runs = runs;
	rc->pictures = rc->maps = rc->coloured = 0;
	rc->prepare_ms = rc->gpu_ms = rc->model_ms = rc->worst_ms = 0;
	rc->log_ns = now;
}

struct comp_recolor *
comp_recolor_create(struct vk_bundle *vk)
{
	if (!debug_get_bool_option_recolor_camera()) {
		return NULL;
	}
	struct comp_recolor *rc = U_TYPED_CALLOC(struct comp_recolor);
	rc->vk = vk;
	const VkQueryPoolCreateInfo qi = {
	    .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2};
	if (vk->features.timestamp_period > 0 && vk->vkCreateQueryPool(vk->device, &qi, NULL, &rc->timer) != VK_SUCCESS) {
		rc->timer = VK_NULL_HANDLE; // only the time with the wait is said
	}
	rc->shm_fd = memfd_create("psvr2-recolor", MFD_CLOEXEC);
	rc->event_fd = eventfd(0, EFD_CLOEXEC);
	bool ok = rc->shm_fd >= 0 && rc->event_fd >= 0 && ftruncate(rc->shm_fd, sizeof(struct recolor_shm)) == 0;
	if (ok) {
		void *m = mmap(NULL, sizeof(struct recolor_shm), PROT_READ | PROT_WRITE, MAP_SHARED, rc->shm_fd, 0);
		rc->shm = m == MAP_FAILED ? NULL : m;
	}
	ok = rc->shm != NULL && make_pipeline(rc);
	if (!ok) {
		U_LOG_W("Recolor: couldn't be set up, the picture is grey");
		comp_recolor_destroy(&rc);
		return NULL;
	}
	U_LOG_I("Recolor: settings HZ=%g VIVID=%g LIFT=%g SHARP=%g CLEAN=%g FINE=%g DEPTH=%g TILES=%d LENS=%g HANDS=%s", debug_get_float_option_recolor_hz(),
	        debug_get_float_option_recolor_vivid(), debug_get_float_option_recolor_lift(),
	        debug_get_float_option_recolor_sharp(), debug_get_float_option_recolor_clean(),
	        debug_get_float_option_recolor_fine(), debug_get_float_option_recolor_depth(),
	        (int)debug_get_bool_option_recolor_tiles(), debug_get_float_option_recolor_lens(), debug_get_option_recolor_hands());
	U_LOG_I("Recolor: on (%s)", debug_get_bool_option_recolor_always() ? "every camera picture, RECOLOR_ALWAYS"
	                                                                   : "for apps that ask for the room");
	return rc;
}

void
comp_recolor_want(struct comp_recolor *rc, bool mixed, bool room)
{
	if (rc != NULL && (mixed || (room && debug_get_bool_option_recolor_always()))) {
		__atomic_store_n(&rc->wanted_ns, (int64_t)os_monotonic_get_ns(), __ATOMIC_RELAXED);
	}
}

bool
comp_recolor_run(struct comp_recolor *rc,
                 struct vk_cmd_pool *pool,
                 const struct xrt_passthrough_frame *f,
                 VkImageView grey_view,
                 struct comp_recolor_image *out)
{
	if (rc == NULL) {
		return false;
	}
	const int64_t now = os_monotonic_get_ns();
	const int64_t wanted = __atomic_load_n(&rc->wanted_ns, __ATOMIC_RELAXED);
	const bool want = wanted != 0 && now - wanted < WANT_NS;
	if (!want) {
		if (rc->strength > 0) {
			__atomic_add_fetch(&rc->shm->reset, 1, __ATOMIC_RELEASE); // the next time it starts over
		}
		rc->strength = 0;
		rc->have = __atomic_load_n(&rc->shm->count, __ATOMIC_ACQUIRE);
		rc->fresh = false;
		if (now - wanted > STOP_NS) {
			stop_program(rc);
		}
		return false;
	}
	// The program down (it ended and is started again, the model loading, or it failed for good): the last colour, already
	// on the GPU, stays. Not for ever: with no new one for STALE_NS it fades to grey, and says so.
	const bool running = program_runs(rc);
	if (running) {
		take_map(rc);
		send_picture(rc, f, now);
	} else {
		rc->program_down++;
	}
	if (rc->fresh && rc->map_ns != 0 && now - rc->map_ns > STALE_NS) {
		U_LOG_W("Recolor: no new colour for %.0f s (the program %s), the picture goes grey", STALE_NS * 1e-9,
		        running ? "is slow" : rc->failed ? "failed" : "isn't running");
		rc->fresh = false;
	}
	const int64_t prepared = os_monotonic_get_ns();
	rc->pictures++;
	rc->prepare_ms += (prepared - now) * 1e-6;

	// In and out over half a second.
	const bool good = rc->fresh;
	const float step = rc->last_ns != 0 ? CLAMP((now - rc->last_ns) / (float)FADE_NS, 0.0f, 1.0f) : 0.0f;
	rc->strength = CLAMP(rc->strength + (good ? step : -step), 0.0f, 1.0f);
	rc->last_ns = now;

	bool done = false;
	if (rc->fresh && rc->strength > 0) {
		const float want_fine = CLAMP(debug_get_float_option_recolor_fine(), 0.0f, 2.0f);
		if (rc->w == 0) { // once: the images are made for it
			rc->w = f->width * 2;
			rc->h = f->height;
			if (want_fine >= 1 && f->raw[0] != NULL && f->raw[1] != NULL && f->lens[0] != NULL && f->lens[1] != NULL) {
				const uint32_t w = (uint32_t)(want_fine * 2) * f->width, h = (uint32_t)(want_fine * 2) * f->height / 2;
				rc->fine = comp_recolor_fine_create(rc->vk, f, w, h);
				rc->w = rc->fine != NULL ? w : rc->w;
				rc->h = rc->fine != NULL ? h : rc->h;
			}
			U_LOG_I("Recolor: pictures %ux%u, %s", rc->w, rc->h,
			        rc->fine == NULL                         ? "as they come"
			        : debug_get_bool_option_recolor_tiles() ? "straightened on the GPU, tiles lined up"
			                                                : "straightened on the GPU, moved with the head");
		}
		done = make_clean(rc, rc->w, rc->h) && make_image(rc, out, rc->w, rc->h) &&
		       draw(rc, pool, f, grey_view, out);
		// The SteamVR driver's pictures (which SteamVR draws itself) get this picture's colour as their chroma.
		if (done && comp_recolor_chroma_wanted()) {
			if (rc->chroma == NULL && !rc->chroma_tried) {
				rc->chroma_tried = true;
				rc->chroma = comp_recolor_chroma_create(rc->vk, f);
			}
			comp_recolor_chroma_run(rc->chroma, pool, out->view, f->exposure_ns);
		}
		const int64_t end = os_monotonic_get_ns();
		rc->coloured += done ? 1 : 0;
		rc->gpu_ms += (end - prepared) * 1e-6;
		rc->worst_ms = MAX(rc->worst_ms, (end - now) * 1e-6);
	}
	rc->done = done;
	trace(rc, f, now, done);
	if (!done) {
		rc->grey_no_colour++;
	} else if (rc->guessed_ns != 0) {
		const double age = (now - rc->guessed_ns) * 1e-6;
		rc->age_ms += age;
		rc->age_worst_ms = MAX(rc->age_worst_ms, age);
		rc->aged += age > 150 ? 1 : 0;
	}
	log_numbers(rc, now);
	return done;
}

bool
comp_recolor_raw_next(struct comp_recolor *rc)
{
	if (rc == NULL || !rc->done || rc->fine == NULL) {
		return false;
	}
	// The program would take a small copy from the next one: that needs the straightened pixels, as always.
	const struct recolor_shm *s = rc->shm;
	const int64_t period = (int64_t)(U_TIME_1S_IN_NS / CLAMP(debug_get_float_option_recolor_hz(), 1.0f, 120.0f));
	const int64_t next = os_monotonic_get_ns() + PICTURE_NS;
	const bool wants = __atomic_load_n(&s->ready, __ATOMIC_ACQUIRE) != 0 && __atomic_load_n(&s->busy, __ATOMIC_ACQUIRE) == 0 &&
	                   next - rc->sent_ns >= period * 9 / 10;
	return !wants;
}

void
comp_recolor_image_destroy(struct comp_recolor *rc, struct comp_recolor_image *o)
{
	if (rc == NULL) {
		return;
	}
	struct vk_bundle *vk = rc->vk;
	if (o->view != VK_NULL_HANDLE) {
		vk->vkDestroyImageView(vk->device, o->view, NULL);
	}
	if (o->image != VK_NULL_HANDLE) {
		vk->vkDestroyImage(vk->device, o->image, NULL);
	}
	if (o->memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, o->memory, NULL);
	}
	U_ZERO(o);
}

void
comp_recolor_destroy(struct comp_recolor **rc_ptr)
{
	struct comp_recolor *rc = *rc_ptr;
	if (rc == NULL) {
		return;
	}
	*rc_ptr = NULL;
	struct vk_bundle *vk = rc->vk;
	if (rc->timer != VK_NULL_HANDLE) {
		vk->vkDestroyQueryPool(vk->device, rc->timer, NULL);
	}
	stop_program(rc);
	if (rc->pipeline != VK_NULL_HANDLE) {
		vk->vkDestroyPipeline(vk->device, rc->pipeline, NULL);
	}
	if (rc->layout != VK_NULL_HANDLE) {
		vk->vkDestroyPipelineLayout(vk->device, rc->layout, NULL);
	}
	for (int i = 0; i < 2; i++) {
		if (rc->clean_view[i] != VK_NULL_HANDLE) {
			vk->vkDestroyImageView(vk->device, rc->clean_view[i], NULL);
		}
		if (rc->clean[i] != VK_NULL_HANDLE) {
			vk->vkDestroyImage(vk->device, rc->clean[i], NULL);
		}
		if (rc->clean_memory[i] != VK_NULL_HANDLE) {
			vk->vkFreeMemory(vk->device, rc->clean_memory[i], NULL);
		}
	}
	if (rc->clean_pipeline != VK_NULL_HANDLE) {
		vk->vkDestroyPipeline(vk->device, rc->clean_pipeline, NULL);
	}
	if (rc->clean_layout != VK_NULL_HANDLE) {
		vk->vkDestroyPipelineLayout(vk->device, rc->clean_layout, NULL);
	}
	if (rc->clean_set_layout != VK_NULL_HANDLE) {
		vk->vkDestroyDescriptorSetLayout(vk->device, rc->clean_set_layout, NULL);
	}
	if (rc->sets != VK_NULL_HANDLE) {
		vk->vkDestroyDescriptorPool(vk->device, rc->sets, NULL);
	}
	if (rc->set_layout != VK_NULL_HANDLE) {
		vk->vkDestroyDescriptorSetLayout(vk->device, rc->set_layout, NULL);
	}
	if (rc->sampler != VK_NULL_HANDLE) {
		vk->vkDestroySampler(vk->device, rc->sampler, NULL);
	}
	if (rc->buffer != VK_NULL_HANDLE) {
		vk->vkDestroyBuffer(vk->device, rc->buffer, NULL);
	}
	if (rc->buffer_memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, rc->buffer_memory, NULL);
	}
	comp_recolor_fine_destroy(&rc->fine);
	comp_recolor_chroma_destroy(&rc->chroma);
	if (rc->probe != VK_NULL_HANDLE) {
		vk->vkDestroyBuffer(vk->device, rc->probe, NULL);
	}
	if (rc->probe_memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, rc->probe_memory, NULL);
	}
	if (rc->no_motion != VK_NULL_HANDLE) {
		vk->vkDestroyBuffer(vk->device, rc->no_motion, NULL);
	}
	if (rc->no_motion_memory != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, rc->no_motion_memory, NULL);
	}
	if (rc->shm != NULL) {
		munmap(rc->shm, sizeof(struct recolor_shm));
	}
	if (rc->shm_fd >= 0) {
		close(rc->shm_fd);
	}
	if (rc->event_fd >= 0) {
		close(rc->event_fd);
	}
	free(rc);
}
