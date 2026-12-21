// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Theater feed, in vrcompositor (display mode order layer): Steam's theater screen shown with our own capture of
 *         the game's window (theater_capture.h) at the game's rate, instead of Steam's 30 pictures a second.
 *
 * Steam's client hands SteamVR the screen as an overlay with two images it fills in turn. SteamVR's compositor builds an
 * image's smaller levels in a pass it labels for debugging tools, "MIP Gen (<filter>) <overlay key>"; that names the
 * image that is on show. Before each of the compositor's submits, on the same queue, a new game picture is copied into
 * that image, the smaller levels are rebuilt from it, and it's left as the compositor's own pass leaves it.
 *
 * Active only inside vrcompositor and only while ~/.local/state/psvr2-driverkit/theater-feed exists (written by the driver
 * at its start): first line the overlay key's start, second line (optional, tests) the window (tcap_start).
 * Otherwise every call is handed through untouched.
 */

#include "theater_feed.h"
#include "theater_feed_shaders.inc"

#include "theater_capture.h"

#include <fcntl.h>
#include <linux/dma-buf.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TF_DEVICES 8
#define TF_IMAGES 4096
#define TF_GONE_NS 3000000000 //!< no new picture of Steam's and no window of the game's for this long: the screen is gone
#define TF_CMDS 64

struct tf_dev
{
	void *key;
	PFN_vkCreateImage create_image;
	PFN_vkDestroyImage destroy_image;
	PFN_vkCmdBeginDebugUtilsLabelEXT begin;
	PFN_vkCmdEndDebugUtilsLabelEXT end;
	PFN_vkCmdPipelineBarrier barrier;
	PFN_vkCmdPipelineBarrier2 barrier2;
	PFN_vkBeginCommandBuffer begin_cb;
	PFN_vkGetDeviceQueue get_queue;
	PFN_vkGetDeviceQueue2 get_queue2;
	PFN_vkQueueSubmit submit;
	PFN_vkQueueSubmit2 submit2;
	PFN_vkQueueSubmit2 submit2_khr;
};

struct tf_image
{
	uint64_t handle;
	uint32_t w, h, mips, layers;
	VkFormat format;
	VkImageUsageFlags usage;
	int screen; //!< it was the theater screen's picture
};

struct tf_cmd
{
	void *cmd;
	int depth;      // >0: inside the screen's "MIP Gen" label (nesting depth)
	int has_target; // the command buffer processes the screen's picture (its queue shows the screen)
};

//! Our own writes into the screen's picture: per device, a command pool and a few command buffers with fences.
#define TF_RING 4
#define TF_TARGETS 8 //!< the screen's images with a framebuffer of ours
struct tf_gpu
{
	void *key;
	VkDevice device;
	PFN_vkSetDeviceLoaderData set_data;
	PFN_vkCreateCommandPool create_pool;
	PFN_vkAllocateCommandBuffers alloc_cbs;
	PFN_vkBeginCommandBuffer begin_cb;
	PFN_vkEndCommandBuffer end_cb;
	PFN_vkCmdPipelineBarrier barrier;
	PFN_vkCmdBlitImage blit;
	PFN_vkQueueSubmit submit;
	PFN_vkCreateFence create_fence;
	PFN_vkGetFenceStatus fence_status;
	PFN_vkResetFences reset_fences;
	PFN_vkAllocateMemory alloc_mem;
	PFN_vkCreateSemaphore create_sem;
	PFN_vkWaitForFences wait_fences;
	PFN_vkCreateImage create_image;
	PFN_vkDestroyImage destroy_image;
	PFN_vkGetImageMemoryRequirements image_reqs;
	PFN_vkGetMemoryFdPropertiesKHR fd_props;
	PFN_vkBindImageMemory bind_image;
	PFN_vkFreeMemory free_mem;
	PFN_vkCreateRenderPass create_rp;
	PFN_vkCreateShaderModule create_shader;
	PFN_vkCreatePipelineLayout create_layout;
	PFN_vkCreateGraphicsPipelines create_pipelines;
	PFN_vkCreateImageView create_view;
	PFN_vkCreateFramebuffer create_fb;
	PFN_vkCmdBeginRenderPass begin_rp;
	PFN_vkCmdEndRenderPass end_rp;
	PFN_vkCmdBindPipeline bind_pipeline;
	PFN_vkCmdSetViewport set_viewport;
	PFN_vkCmdSetScissor set_scissor;
	PFN_vkCmdDraw draw;
	PFN_vkImportSemaphoreFdKHR import_sem_fd;
	PFN_vkCmdCopyImage copy_image;
	// The alpha pass: makes level 0 opaque after the window's picture is copied in (X11 windows carry alpha 0).
	VkFormat opaque_format;
	VkRenderPass opaque_rp;
	VkPipeline opaque_pipe;
	VkPipelineLayout opaque_layout;
	struct
	{
		uint64_t img;
		VkImageView view;
		VkFramebuffer fb;
		int64_t last_ns;
	} opaque[TF_TARGETS];
	PFN_vkDestroyFramebuffer destroy_fb;
	PFN_vkDestroyImageView destroy_view;
	PFN_vkDestroyRenderPass destroy_rp;
	PFN_vkDestroyPipeline destroy_pipeline;
	PFN_vkDestroyPipelineLayout destroy_layout;
	PFN_vkDestroyShaderModule destroy_shader;
	PFN_vkDestroySemaphore destroy_sem;
	PFN_vkDestroyFence destroy_fence;
	PFN_vkDestroyCommandPool destroy_pool;
	PFN_vkGetMemoryFdKHR mem_fd;
	PFN_vkGetImageDrmFormatModifierPropertiesEXT image_modifier;
	PFN_vkGetImageSubresourceLayout subresource_layout;
	VkPhysicalDeviceMemoryProperties mp;
	VkCommandPool pool;
	uint32_t pool_family;
	VkCommandBuffer cb[TF_RING];
	VkFence fence[TF_RING];
	int used[TF_RING];   //!< submitted, its fence not seen signalled yet
	int own[TF_RING];    //!< the capture's buffer it reads (0: none), given back once it's done
	uint32_t own_gen[TF_RING];
	int ready;
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_on = 0;
static char g_key[128];
static int64_t g_window_ns = 10000000000; //!< how often the counts are logged (present-rate file: every second)
static int64_t g_screen_seen_ns = 0; //!< when the screen last got a picture
static char g_screen[128]; //!< the screen's full key as last seen in its "MIP Gen" label (ends in the app ID)
static char g_target[128]; //!< second line of the trigger file: the game window ("class=<part>"), else STEAM_GAME
static struct tf_dev g_dev[TF_DEVICES];
static struct tf_image g_img[TF_IMAGES];
static int g_nimg = 0;
static struct tf_cmd g_cmd[TF_CMDS];
static tf_log_fn g_log = NULL;
static PFN_vkCmdBeginDebugUtilsLabelEXT g_begin_any = NULL;
static PFN_vkCmdEndDebugUtilsLabelEXT g_end_any = NULL;
static struct tf_gpu g_gpu[TF_DEVICES];
//! The screen's picture as the compositor last processed it (the app's shared image with its mip chain).
static uint64_t g_cur = 0;
static void *g_feed_key = NULL; //!< the device the capture runs for
static void *g_queue = NULL; //!< the queue whose submits process (and show) the screen
struct tf_queue
{
	void *queue;
	void *dev_key;
	uint32_t family;
};
static struct tf_queue g_queues[32];
static uint32_t g_writes = 0;  //!< our writes in the current second
static int64_t g_sec_ns = 0;
static int g_watch = 0;         //!< only to say when the screen is up (the driver's gamepad): nothing is captured or written
static int g_screen_images = 0; //!< the screen's images there are
static int64_t g_screen_next_ns = 0;
static char g_screen_file[512]; //!< there while the screen is up (the driver looks)

static void
read_trigger(void)
{
	char comm[64] = {0};
	FILE *f = fopen("/proc/self/comm", "r");
	if (f != NULL) {
		if (fgets(comm, sizeof(comm), f) == NULL) {
			comm[0] = '\0';
		}
		fclose(f);
	}
	comm[strcspn(comm, "\n")] = '\0';
	if (strcmp(comm, "vrcompositor") != 0) {
		return;
	}
	const char *home = getenv("HOME");
	if (home == NULL) {
		return;
	}
	char path[512];
	snprintf(path, sizeof(path), "%s/.local/state/psvr2-driverkit/theater-feed", home);
	f = fopen(path, "r");
	if (f == NULL) {
		return;
	}
	if (fgets(g_key, sizeof(g_key), f) == NULL) {
		g_key[0] = '\0';
	}
	if (fgets(g_target, sizeof(g_target), f) == NULL) {
		g_target[0] = '\0';
	}
	g_target[strcspn(g_target, "\n")] = '\0';
	char mode[32] = "";
	g_watch = fgets(mode, sizeof(mode), f) != NULL && strncmp(mode, "watch", 5) == 0;
	fclose(f);
	snprintf(g_screen_file, sizeof(g_screen_file), "%s/.local/state/psvr2-driverkit/theater-screen", home);
	unlink(g_screen_file); // a last session's
	g_key[strcspn(g_key, "\n")] = '\0';
	g_on = g_key[0] != '\0';
	snprintf(path, sizeof(path), "%s/.local/state/psvr2-driverkit/present-rate", home);
	if (access(path, F_OK) == 0) {
		g_window_ns = 1000000000;
	}
}

static int
active(void)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;
	pthread_once(&once, read_trigger);
	return g_on;
}

/*!
 * Whether Steam's theater screen shows the game @p game_id (SteamGameId) now: the layer in SteamVR's compositor keeps the
 * screen's file (screen_tell) with its key, "valve.steam.desktopgame.<app ID>", and touches it every second.
 */
static int
game_in_theater(const char *home, const char *game_id)
{
	// A game added to Steam by hand: SteamGameId is 64 bits, the app ID in the screen's key is the upper half.
	unsigned long long id = strtoull(game_id, NULL, 10);
	if (id > 0xffffffffull) {
		id >>= 32;
	}
	char path[512], want[64], key[160] = "";
	snprintf(path, sizeof(path), "%s/.local/state/psvr2-driverkit/theater-screen", home);
	snprintf(want, sizeof(want), "valve.steam.desktopgame.%llu\n", id);
	struct stat st;
	FILE *f = id != 0 ? fopen(path, "re") : NULL;
	if (f == NULL) {
		return 0;
	}
	const int fresh = fstat(fileno(f), &st) == 0 && llabs((long long)(time(NULL) - st.st_mtime)) <= 3;
	const int same = fgets(key, sizeof(key), f) != NULL && strcmp(key, want) == 0;
	fclose(f);
	return fresh && same;
}

void
tf_game_unpaced(tf_log_fn log)
{
	const char *home = getenv("HOME");
	const char *id = getenv("SteamGameId");
	if (home == NULL || id == NULL || getenv("SteamStreamingAllowGameVsync") != NULL || !game_in_theater(home, id)) {
		return;
	}
	char path[512];
	snprintf(path, sizeof(path), "%s/.local/state/psvr2-driverkit/theater-feed", home);
	// (With "watch" on its third line only the gamepad is on: games are left as they are.)
	char line1[128], line2[128], line3[32] = "";
	FILE *f = fopen(path, "re");
	const int on = f != NULL && fgets(line1, sizeof(line1), f) != NULL &&
	               (fgets(line2, sizeof(line2), f) == NULL || fgets(line3, sizeof(line3), f) == NULL ||
	                strncmp(line3, "watch", 5) != 0);
	if (f != NULL) {
		fclose(f);
	}
	if (!on || setenv("SteamStreamingAllowGameVsync", "1", 0) != 0) {
		return;
	}
	if (log != NULL) {
		char line[128];
		snprintf(line, sizeof(line), "tf game %s: in theater mode, not held to the rate of Steam's capture", id);
		log(line);
	}
}

static int64_t
now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static void *
key_of(const void *dispatchable)
{
	return *(void *const *)dispatchable;
}

static struct tf_dev *
dev_for(void *key, int add)
{
	for (int i = 0; i < TF_DEVICES; i++) {
		if (g_dev[i].key == key) {
			return &g_dev[i];
		}
	}
	for (int i = 0; add && i < TF_DEVICES; i++) {
		if (g_dev[i].key == NULL) {
			g_dev[i].key = key;
			return &g_dev[i];
		}
	}
	return NULL;
}

static const struct tf_image *
image_info(uint64_t h)
{
	for (int i = g_nimg - 1; i >= 0; i--) {
		if (g_img[i].handle == h) {
			return &g_img[i];
		}
	}
	return NULL;
}

static struct tf_cmd *
cmd_state(void *cmd, int add)
{
	for (int i = 0; i < TF_CMDS; i++) {
		if (g_cmd[i].cmd == cmd) {
			return &g_cmd[i];
		}
	}
	// A new one: a free entry, else the next in turn (its command buffer was freed without being recorded again).
	static int next = 0;
	for (int i = 0; add && i < TF_CMDS; i++) {
		if (g_cmd[i].cmd == NULL) {
			next = i;
			break;
		}
	}
	if (add) {
		struct tf_cmd *c = &g_cmd[next];
		next = (next + 1) % TF_CMDS;
		memset(c, 0, sizeof(*c));
		c->cmd = cmd;
		return c;
	}
	return NULL;
}

//! Whether @p cmd is inside the screen's "MIP Gen" label now. Lock held.
static int
in_target(VkCommandBuffer cmd)
{
	const struct tf_cmd *c = cmd_state(cmd, 0);
	return c != NULL && c->depth > 0;
}

static void
logf_locked(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static char g_pending[64][256];
static int g_npending = 0;

static void
logf_locked(const char *fmt, ...)
{
	if (g_npending >= 64) {
		return;
	}
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(g_pending[g_npending++], sizeof(g_pending[0]), fmt, ap);
	va_end(ap);
}

//! Hands the queued lines to the log, outside the lock.
static void
flush_log(void)
{
	char lines[64][256];
	int n;
	tf_log_fn log;
	pthread_mutex_lock(&g_lock);
	n = g_npending;
	memcpy(lines, g_pending, sizeof(lines[0]) * (size_t)n);
	g_npending = 0;
	log = g_log;
	pthread_mutex_unlock(&g_lock);
	for (int i = 0; log != NULL && i < n; i++) {
		log(lines[i]);
	}
}

static void
describe(char *out, size_t size, uint64_t image)
{
	const struct tf_image *im = image_info(image);
	if (im != NULL) {
		snprintf(out, size, "img %llx %ux%u mips %u layers %u fmt %d usage 0x%x", (unsigned long long)image, im->w,
		         im->h, im->mips, im->layers, im->format, im->usage);
	} else {
		snprintf(out, size, "img %llx (unknown)", (unsigned long long)image);
	}
}

/*!
 * The screen's file for the driver's gamepad (theater_screen.hpp): there while the screen's images are, with its key and
 * whether a picture of Steam's or a window of the game was there just now. Written when that changes and touched every
 * second: a compositor that crashed leaves an old one behind. Lock held.
 */
static void
screen_tell(int there, int seen, int64_t t)
{
	static char told[160];
	static int64_t touched_ns = 0;
	char now[160] = "";
	if (there) {
		snprintf(now, sizeof(now), "%s\n%d\n", g_screen, seen);
	}
	if (strcmp(now, told) == 0) {
		if (there && t - touched_ns >= 1000000000) {
			touched_ns = t;
			utimensat(AT_FDCWD, g_screen_file, NULL, 0);
		}
		return;
	}
	if ((now[0] != '\0') != (told[0] != '\0')) {
		logf_locked("tf feed: %s: the screen's images are %s", g_screen, there ? "there" : "gone");
	}
	memcpy(told, now, sizeof(told));
	touched_ns = t;
	if (!there) {
		unlink(g_screen_file);
		return;
	}
	char tmp[520];
	snprintf(tmp, sizeof(tmp), "%s.new", g_screen_file);
	FILE *f = fopen(tmp, "w");
	if (f != NULL) {
		const int ok = fputs(now, f) >= 0;
		if (fclose(f) == 0 && ok) {
			rename(tmp, g_screen_file);
		}
	}
}

static VKAPI_ATTR VkResult VKAPI_CALL
tf_CreateImage(VkDevice device, const VkImageCreateInfo *info, const VkAllocationCallbacks *alloc, VkImage *out)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(device), 0);
	PFN_vkCreateImage next = d != NULL ? d->create_image : NULL;
	pthread_mutex_unlock(&g_lock);
	if (next == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	const VkResult r = next(device, info, alloc, out);
	if (r == VK_SUCCESS && info != NULL) {
		pthread_mutex_lock(&g_lock);
		struct tf_image *im = &g_img[g_nimg < TF_IMAGES ? g_nimg++ : TF_IMAGES - 1];
		im->handle = (uint64_t)*out;
		im->w = info->extent.width;
		im->h = info->extent.height;
		im->mips = info->mipLevels;
		im->layers = info->arrayLayers;
		im->format = info->format;
		im->usage = info->usage;
		im->screen = 0;
		pthread_mutex_unlock(&g_lock);
	}
	return r;
}

static void
target_free(struct tf_gpu *g, int slot);
static struct tf_gpu *
gpu_for(void *key);
static void
ring_wait(struct tf_gpu *g);

//! The compositor destroys an image: nothing of ours refers to it any more (Steam's screen gets new ones on a resize).
static VKAPI_ATTR void VKAPI_CALL
tf_DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *alloc)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(device), 0);
	PFN_vkDestroyImage next = d != NULL ? d->destroy_image : NULL;
	const uint64_t h = (uint64_t)image;
	if (h != 0) {
		for (int i = 0; i < g_nimg; i++) {
			if (g_img[i].handle == h) {
				g_screen_images -= g_img[i].screen;
				g_img[i] = g_img[--g_nimg];
				break;
			}
		}
		if (g_cur == h) {
			g_cur = 0;
		}
		struct tf_gpu *g = gpu_for(key_of(device));
		for (int i = 0; g != NULL && i < TF_TARGETS; i++) {
			if (g->opaque[i].img == h) {
				ring_wait(g);
				target_free(g, i);
			}
		}
	}
	pthread_mutex_unlock(&g_lock);
	if (next != NULL) {
		next(device, image, alloc);
	}
}

static void
label_begin(VkCommandBuffer cmd, const char *name)
{
	pthread_mutex_lock(&g_lock);
	const int ours = name != NULL && strncmp(name, "MIP Gen (", 9) == 0 && strstr(name, g_key) != NULL;
	struct tf_cmd *c = cmd_state(cmd, ours); // only command buffers that process the screen are followed
	if (c != NULL) {
		if (c->depth > 0) {
			c->depth++;
		} else if (ours) {
			const char *k = strstr(name, g_key);
			size_t len = strcspn(k, " ");
			if (len >= sizeof(g_screen)) {
				len = sizeof(g_screen) - 1;
			}
			memcpy(g_screen, k, len);
			g_screen[len] = '\0';
			g_screen_seen_ns = now_ns();
			c->depth = 1;
			c->has_target = 1;
		}
	}
	pthread_mutex_unlock(&g_lock);
}

static VKAPI_ATTR void VKAPI_CALL
tf_CmdBeginDebugUtilsLabelEXT(VkCommandBuffer cmd, const VkDebugUtilsLabelEXT *info)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(cmd), 0);
	PFN_vkCmdBeginDebugUtilsLabelEXT next = d != NULL && d->begin != NULL ? d->begin : g_begin_any;
	pthread_mutex_unlock(&g_lock);
	label_begin(cmd, info != NULL ? info->pLabelName : NULL);
	if (next != NULL) {
		next(cmd, info);
	}
	flush_log();
}

static VKAPI_ATTR void VKAPI_CALL
tf_CmdEndDebugUtilsLabelEXT(VkCommandBuffer cmd)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(cmd), 0);
	PFN_vkCmdEndDebugUtilsLabelEXT next = d != NULL && d->end != NULL ? d->end : g_end_any;
	struct tf_cmd *c = cmd_state(cmd, 0);
	if (c != NULL && c->depth > 0) {
		c->depth--;
	}
	pthread_mutex_unlock(&g_lock);
	if (next != NULL) {
		next(cmd);
	}
	flush_log();
}

//! A barrier inside the screen's label: its image is the screen's picture now. Lock held.
static void
note_picture(VkCommandBuffer cmd, uint64_t image)
{
	if (!in_target(cmd)) {
		return;
	}
	struct tf_image *im = NULL;
	for (int i = 0; i < g_nimg && im == NULL; i++) {
		im = g_img[i].handle == image ? &g_img[i] : NULL;
	}
	if (im == NULL || im->mips < 2) {
		return;
	}
	g_cur = image;
	if (!im->screen) {
		im->screen = 1;
		char d[160];
		describe(d, sizeof(d), image);
		logf_locked("tf feed: screen picture buffer %s", d);
		g_screen_images++;
	}
}

static VKAPI_ATTR void VKAPI_CALL
tf_CmdPipelineBarrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags dep,
                      uint32_t nmem, const VkMemoryBarrier *mem, uint32_t nbuf, const VkBufferMemoryBarrier *buf,
                      uint32_t nimg, const VkImageMemoryBarrier *img)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(cmd), 0);
	PFN_vkCmdPipelineBarrier next = d != NULL ? d->barrier : NULL;
	if (in_target(cmd)) {
		for (uint32_t i = 0; i < nimg; i++) {
			note_picture(cmd, (uint64_t)img[i].image);
		}
	}
	pthread_mutex_unlock(&g_lock);
	if (next != NULL) {
		next(cmd, src, dst, dep, nmem, mem, nbuf, buf, nimg, img);
	}
	flush_log();
}

static VKAPI_ATTR void VKAPI_CALL
tf_CmdPipelineBarrier2(VkCommandBuffer cmd, const VkDependencyInfo *info)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(cmd), 0);
	PFN_vkCmdPipelineBarrier2 next = d != NULL ? d->barrier2 : NULL;
	if (in_target(cmd) && info != NULL) {
		for (uint32_t i = 0; i < info->imageMemoryBarrierCount; i++) {
			note_picture(cmd, (uint64_t)info->pImageMemoryBarriers[i].image);
		}
	}
	pthread_mutex_unlock(&g_lock);
	if (next != NULL) {
		next(cmd, info);
	}
	flush_log();
}

static struct tf_gpu *
gpu_for(void *key)
{
	for (int i = 0; i < TF_DEVICES; i++) {
		if (g_gpu[i].key == key) {
			return &g_gpu[i];
		}
	}
	return NULL;
}

void
tf_device_created(VkDevice device,
                  PFN_vkGetDeviceProcAddr gdpa,
                  PFN_vkSetDeviceLoaderData set_data,
                  const VkPhysicalDeviceMemoryProperties *mp)
{
	if (device == VK_NULL_HANDLE || gdpa == NULL || !active()) {
		return;
	}
	pthread_mutex_lock(&g_lock);
	struct tf_gpu *g = NULL;
	for (int i = 0; i < TF_DEVICES && g == NULL; i++) {
		if (g_gpu[i].key == NULL) {
			g = &g_gpu[i];
		}
	}
	if (g != NULL) {
		memset(g, 0, sizeof(*g));
		g->key = key_of(device);
		g->device = device;
		g->set_data = set_data;
		g->create_pool = (PFN_vkCreateCommandPool)gdpa(device, "vkCreateCommandPool");
		g->alloc_cbs = (PFN_vkAllocateCommandBuffers)gdpa(device, "vkAllocateCommandBuffers");
		g->begin_cb = (PFN_vkBeginCommandBuffer)gdpa(device, "vkBeginCommandBuffer");
		g->end_cb = (PFN_vkEndCommandBuffer)gdpa(device, "vkEndCommandBuffer");
		g->barrier = (PFN_vkCmdPipelineBarrier)gdpa(device, "vkCmdPipelineBarrier");
		g->blit = (PFN_vkCmdBlitImage)gdpa(device, "vkCmdBlitImage");
		g->submit = (PFN_vkQueueSubmit)gdpa(device, "vkQueueSubmit");
		g->create_fence = (PFN_vkCreateFence)gdpa(device, "vkCreateFence");
		g->fence_status = (PFN_vkGetFenceStatus)gdpa(device, "vkGetFenceStatus");
		g->reset_fences = (PFN_vkResetFences)gdpa(device, "vkResetFences");
		g->alloc_mem = (PFN_vkAllocateMemory)gdpa(device, "vkAllocateMemory");
		g->create_sem = (PFN_vkCreateSemaphore)gdpa(device, "vkCreateSemaphore");
		g->wait_fences = (PFN_vkWaitForFences)gdpa(device, "vkWaitForFences");
		g->create_image = (PFN_vkCreateImage)gdpa(device, "vkCreateImage");
		g->destroy_image = (PFN_vkDestroyImage)gdpa(device, "vkDestroyImage");
		g->image_reqs = (PFN_vkGetImageMemoryRequirements)gdpa(device, "vkGetImageMemoryRequirements");
		g->fd_props = (PFN_vkGetMemoryFdPropertiesKHR)gdpa(device, "vkGetMemoryFdPropertiesKHR");
		g->bind_image = (PFN_vkBindImageMemory)gdpa(device, "vkBindImageMemory");
		g->free_mem = (PFN_vkFreeMemory)gdpa(device, "vkFreeMemory");
		g->create_rp = (PFN_vkCreateRenderPass)gdpa(device, "vkCreateRenderPass");
		g->create_shader = (PFN_vkCreateShaderModule)gdpa(device, "vkCreateShaderModule");
		g->create_layout = (PFN_vkCreatePipelineLayout)gdpa(device, "vkCreatePipelineLayout");
		g->create_pipelines = (PFN_vkCreateGraphicsPipelines)gdpa(device, "vkCreateGraphicsPipelines");
		g->create_view = (PFN_vkCreateImageView)gdpa(device, "vkCreateImageView");
		g->create_fb = (PFN_vkCreateFramebuffer)gdpa(device, "vkCreateFramebuffer");
		g->begin_rp = (PFN_vkCmdBeginRenderPass)gdpa(device, "vkCmdBeginRenderPass");
		g->end_rp = (PFN_vkCmdEndRenderPass)gdpa(device, "vkCmdEndRenderPass");
		g->bind_pipeline = (PFN_vkCmdBindPipeline)gdpa(device, "vkCmdBindPipeline");
		g->set_viewport = (PFN_vkCmdSetViewport)gdpa(device, "vkCmdSetViewport");
		g->set_scissor = (PFN_vkCmdSetScissor)gdpa(device, "vkCmdSetScissor");
		g->draw = (PFN_vkCmdDraw)gdpa(device, "vkCmdDraw");
		g->import_sem_fd = (PFN_vkImportSemaphoreFdKHR)gdpa(device, "vkImportSemaphoreFdKHR");
		g->copy_image = (PFN_vkCmdCopyImage)gdpa(device, "vkCmdCopyImage");
		g->destroy_fb = (PFN_vkDestroyFramebuffer)gdpa(device, "vkDestroyFramebuffer");
		g->destroy_view = (PFN_vkDestroyImageView)gdpa(device, "vkDestroyImageView");
		g->destroy_rp = (PFN_vkDestroyRenderPass)gdpa(device, "vkDestroyRenderPass");
		g->destroy_pipeline = (PFN_vkDestroyPipeline)gdpa(device, "vkDestroyPipeline");
		g->destroy_layout = (PFN_vkDestroyPipelineLayout)gdpa(device, "vkDestroyPipelineLayout");
		g->destroy_shader = (PFN_vkDestroyShaderModule)gdpa(device, "vkDestroyShaderModule");
		g->destroy_sem = (PFN_vkDestroySemaphore)gdpa(device, "vkDestroySemaphore");
		g->destroy_fence = (PFN_vkDestroyFence)gdpa(device, "vkDestroyFence");
		g->destroy_pool = (PFN_vkDestroyCommandPool)gdpa(device, "vkDestroyCommandPool");
		g->mem_fd = (PFN_vkGetMemoryFdKHR)gdpa(device, "vkGetMemoryFdKHR");
		g->image_modifier = (PFN_vkGetImageDrmFormatModifierPropertiesEXT)gdpa(
		    device, "vkGetImageDrmFormatModifierPropertiesEXT");
		g->subresource_layout = (PFN_vkGetImageSubresourceLayout)gdpa(device, "vkGetImageSubresourceLayout");
		if (mp != NULL) {
			g->mp = *mp;
		}
		g->ready = g->create_pool && g->alloc_cbs && g->begin_cb && g->end_cb && g->barrier && g->blit &&
		           g->submit && g->create_fence && g->fence_status && g->reset_fences && g->wait_fences &&
		           g->create_image && g->destroy_image && g->image_reqs && g->alloc_mem && g->free_mem &&
		           g->bind_image && g->copy_image && g->create_view && g->create_fb && g->create_rp &&
		           g->create_shader && g->create_layout && g->create_pipelines && g->begin_rp && g->end_rp &&
		           g->bind_pipeline && g->set_viewport && g->set_scissor && g->draw && g->destroy_fb &&
		           g->destroy_view && g->destroy_rp && g->destroy_pipeline && g->destroy_layout &&
		           g->destroy_shader && g->destroy_sem && g->destroy_fence && g->destroy_pool;
	}
	pthread_mutex_unlock(&g_lock);
}

static VKAPI_ATTR VkResult VKAPI_CALL
tf_BeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(cmd), 0);
	PFN_vkBeginCommandBuffer next = d != NULL ? d->begin_cb : NULL;
	struct tf_cmd *c = cmd_state(cmd, 0);
	if (c != NULL) {
		memset(c, 0, sizeof(*c)); // recorded anew
	}
	pthread_mutex_unlock(&g_lock);
	return next != NULL ? next(cmd, info) : VK_ERROR_INITIALIZATION_FAILED;
}

static void
note_queue(VkDevice device, uint32_t family, VkQueue queue)
{
	pthread_mutex_lock(&g_lock);
	for (int i = 0; i < 32; i++) {
		if (g_queues[i].queue == NULL || g_queues[i].queue == (void *)queue) {
			g_queues[i].queue = (void *)queue;
			g_queues[i].dev_key = key_of(device);
			g_queues[i].family = family;
			break;
		}
	}
	pthread_mutex_unlock(&g_lock);
}

static VKAPI_ATTR void VKAPI_CALL
tf_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *out)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(device), 0);
	PFN_vkGetDeviceQueue next = d != NULL ? d->get_queue : NULL;
	pthread_mutex_unlock(&g_lock);
	if (next != NULL) {
		next(device, family, index, out);
		if (out != NULL && *out != VK_NULL_HANDLE) {
			note_queue(device, family, *out);
		}
	}
}

static VKAPI_ATTR void VKAPI_CALL
tf_GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2 *info, VkQueue *out)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(device), 0);
	PFN_vkGetDeviceQueue2 next = d != NULL ? d->get_queue2 : NULL;
	pthread_mutex_unlock(&g_lock);
	if (next != NULL) {
		next(device, info, out);
		if (info != NULL && out != NULL && *out != VK_NULL_HANDLE) {
			note_queue(device, info->queueFamilyIndex, *out);
		}
	}
}

/*
 * The game's pictures (theater_capture.c, its own thread) as Vulkan images on the compositor's device. A window's come in
 * buffers made here and lent to the X server; the monitor's are the desktop's own buffers, imported once each (they cycle
 * through a few). Every new picture is copied into an image of ours, so a complete one is always at hand for the screen.
 */
struct tf_import
{
	uint64_t inode, modifier;
	uint32_t w, h;
	VkImage image;
	VkDeviceMemory mem;
	int dmabuf; //!< its fd: its pending-write fence is waited on before each copy
	int64_t last_ns;
};
#define TF_IMPORTS 16
static struct tf_import g_imp[TF_IMPORTS];

struct tf_stage
{
	VkImage image;
	VkDeviceMemory mem;
	uint32_t w, h;
	VkImageLayout layout;
	uint64_t seq;               //!< the picture in it
	VkSemaphore ready[TF_RING]; //!< per command buffer slot: the game buffer's writes done (a sync file)
};
static struct tf_stage g_stage;

//! The buffers the X server copies the game's window into.
struct tf_own
{
	VkImage image;
	VkDeviceMemory mem;
};
static struct tf_own g_own[TCAP_BUFS];
static uint32_t g_own_gen = 0;
static uint64_t g_export_mods[64]; //!< the layouts such buffers can be made in
static int g_nexport_mods = 0;
static uint32_t g_foreign = VK_QUEUE_FAMILY_EXTERNAL; //!< the owner of a buffer while others write it

static uint32_t g_new_pics = 0; //!< the game's new pictures copied in the current second

static uint32_t
pick_type(const struct tf_gpu *g, uint32_t bits, VkMemoryPropertyFlags want)
{
	for (uint32_t i = 0; i < g->mp.memoryTypeCount; i++) {
		if ((bits & (1u << i)) && (g->mp.memoryTypes[i].propertyFlags & want) == want) {
			return i;
		}
	}
	return UINT32_MAX;
}

//! Our GPU work finished (before images it uses are destroyed). Lock held.
static void
ring_wait(struct tf_gpu *g)
{
	for (int i = 0; i < TF_RING; i++) {
		if (g->used[i]) {
			g->wait_fences(g->device, 1, &g->fence[i], VK_TRUE, 2000000000ULL);
		}
	}
}

//! Finished copies: the capture's buffers they read are free again. Lock held.
static void
ring_done(struct tf_gpu *g)
{
	for (int i = 0; i < TF_RING; i++) {
		if (g->used[i] && g->own[i] > 0 && g->fence_status(g->device, g->fence[i]) == VK_SUCCESS) {
			tcap_release(g->own_gen[i], g->own[i]);
			g->own[i] = 0;
		}
	}
}

//! Our framebuffer on one of the screen's images, once our GPU work is done. Lock held.
static void
target_free(struct tf_gpu *g, int slot)
{
	if (g->opaque[slot].fb != VK_NULL_HANDLE) {
		g->destroy_fb(g->device, g->opaque[slot].fb, NULL);
	}
	if (g->opaque[slot].view != VK_NULL_HANDLE) {
		g->destroy_view(g->device, g->opaque[slot].view, NULL);
	}
	memset(&g->opaque[slot], 0, sizeof(g->opaque[slot]));
}

static void
own_free(struct tf_gpu *g)
{
	for (int i = 0; i < TCAP_BUFS; i++) {
		if (g_own[i].image != VK_NULL_HANDLE) {
			g->destroy_image(g->device, g_own[i].image, NULL);
		}
		if (g_own[i].mem != VK_NULL_HANDLE) {
			g->free_mem(g->device, g_own[i].mem, NULL);
		}
		memset(&g_own[i], 0, sizeof(g_own[i]));
	}
	g_own_gen = 0;
}

/*!
 * One buffer for the X server to copy the window into: exportable, in one of @p mods (the driver picks, *mod is what it
 * picked). 1 when made; *fd is its dmabuf. Lock held.
 */
static int
own_make_one(struct tf_gpu *g, const struct tcap_want *want, const uint64_t *mods, int nmods, struct tf_own *o, int *fd,
             uint64_t *mod, VkSubresourceLayout *layout)
{
	VkImageDrmFormatModifierListCreateInfoEXT ml = {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_LIST_CREATE_INFO_EXT, NULL,
	                                                (uint32_t)nmods, mods};
	VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &ml,
	                                       VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
	// sRGB: the window's bytes are already gamma-encoded, like the screen's picture.
	VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
	                        &ext,
	                        0,
	                        VK_IMAGE_TYPE_2D,
	                        VK_FORMAT_B8G8R8A8_SRGB,
	                        {want->w, want->h, 1},
	                        1,
	                        1,
	                        VK_SAMPLE_COUNT_1_BIT,
	                        VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
	                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
	                        VK_SHARING_MODE_EXCLUSIVE,
	                        0,
	                        NULL,
	                        VK_IMAGE_LAYOUT_UNDEFINED};
	if (g->create_image(g->device, &ic, NULL, &o->image) != VK_SUCCESS) {
		o->image = VK_NULL_HANDLE;
		return 0;
	}
	VkMemoryRequirements req;
	g->image_reqs(g->device, o->image, &req);
	const uint32_t type = pick_type(g, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, o->image, VK_NULL_HANDLE};
	VkExportMemoryAllocateInfo ex = {VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, &ded,
	                                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
	VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ex, req.size, type};
	VkMemoryGetFdInfoKHR gf = {VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, NULL, VK_NULL_HANDLE,
	                           VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
	VkImageDrmFormatModifierPropertiesEXT mp = {VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_PROPERTIES_EXT};
	if (type == UINT32_MAX || g->alloc_mem(g->device, &ma, NULL, &o->mem) != VK_SUCCESS) {
		o->mem = VK_NULL_HANDLE;
		return 0;
	}
	gf.memory = o->mem;
	if (g->bind_image(g->device, o->image, o->mem, 0) != VK_SUCCESS ||
	    g->image_modifier(g->device, o->image, &mp) != VK_SUCCESS || g->mem_fd(g->device, &gf, fd) != VK_SUCCESS) {
		*fd = -1;
		return 0;
	}
	*mod = mp.drmFormatModifier;
	const VkImageSubresource sr = {VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0};
	g->subresource_layout(g->device, o->image, &sr, layout);
	return 1;
}

//! A command buffer slot of ours that's free, ready to record; -1 when all are still on the GPU. Lock held.
static int
ring_slot(struct tf_gpu *g, const struct tf_queue *q);

/*!
 * The set of buffers the capture asked for (theater_capture.h): made, handed to the X server's side of the ownership, and
 * given to the capture. On the screen's queue. Lock held.
 */
static void
own_make(struct tf_gpu *g, const struct tf_queue *q)
{
	struct tcap_want want;
	if (!tcap_wanted(&want)) {
		return;
	}
	const int64_t t = now_ns();
	ring_wait(g);
	ring_done(g);
	own_free(g);
	uint64_t mods[64];
	int n = 0;
	for (int i = 0; i < want.n_modifiers; i++) {
		for (int k = 0; k < g_nexport_mods; k++) {
			if (g_export_mods[k] == want.modifiers[i]) {
				mods[n++] = want.modifiers[i];
			}
		}
	}
	int slot = -1;
	if (want.w == 0 || n == 0 || g->mem_fd == NULL || g->image_modifier == NULL || g->subresource_layout == NULL ||
	    (slot = ring_slot(g, q)) < 0) {
		tcap_give(want.gen, NULL, 0, 0, 0);
		if (want.w != 0) {
			logf_locked("tf feed: no buffers for the game's window (%d layouts shared)", n);
		}
		return;
	}
	int fds[TCAP_BUFS];
	uint64_t mod = 0;
	VkSubresourceLayout layout = {0};
	int made = 0;
	for (; made < TCAP_BUFS; made++) {
		fds[made] = -1;
		// The first picks the layout; the others get the same.
		if (!own_make_one(g, &want, made == 0 ? mods : &mod, made == 0 ? n : 1, &g_own[made], &fds[made], &mod, &layout)) {
			break;
		}
	}
	// Into the layout they keep, and the X server's (a foreign owner's) from here.
	VkCommandBuffer cb = g->cb[slot];
	VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	VkImageMemoryBarrier b[TCAP_BUFS];
	for (int i = 0; i < made; i++) {
		b[i] = (VkImageMemoryBarrier){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
		                              NULL,
		                              0,
		                              0,
		                              VK_IMAGE_LAYOUT_UNDEFINED,
		                              VK_IMAGE_LAYOUT_GENERAL,
		                              q->family,
		                              g_foreign,
		                              g_own[i].image,
		                              {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
	}
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cb;
	int ok = made == TCAP_BUFS && g->begin_cb(cb, &bi) == VK_SUCCESS;
	if (ok) {
		g->barrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL,
		           TCAP_BUFS, b);
		ok = g->end_cb(cb) == VK_SUCCESS && g->submit((VkQueue)q->queue, 1, &si, g->fence[slot]) == VK_SUCCESS;
	}
	if (ok) {
		g->used[slot] = 1;
		g->wait_fences(g->device, 1, &g->fence[slot], VK_TRUE, 2000000000ULL);
		g_own_gen = want.gen;
		tcap_give(want.gen, fds, mod, (uint32_t)layout.rowPitch, (uint32_t)layout.offset);
	} else {
		for (int i = 0; i < TCAP_BUFS && i <= made; i++) {
			if (fds[i] >= 0) {
				close(fds[i]);
			}
		}
		own_free(g);
		tcap_give(want.gen, NULL, 0, 0, 0);
	}
	logf_locked("tf feed: %d buffers %ux%u for the game's window (layout %#llx) %s, %.1f ms", TCAP_BUFS, want.w, want.h,
	            (unsigned long long)mod, ok ? "made" : "NOT made", (double)(now_ns() - t) / 1e6);
}

static void
import_free(struct tf_gpu *g, struct tf_import *m)
{
	if (m->image != VK_NULL_HANDLE) {
		g->destroy_image(g->device, m->image, NULL);
	}
	if (m->mem != VK_NULL_HANDLE) {
		g->free_mem(g->device, m->mem, NULL);
	}
	if (m->dmabuf >= 0) {
		close(m->dmabuf);
	}
	memset(m, 0, sizeof(*m));
	m->dmabuf = -1;
}

//! @p pic's buffer as an image: imported before, or now. Takes pic->fd. Lock held.
static struct tf_import *
import_picture(struct tf_gpu *g, struct tcap_picture *pic)
{
	const int64_t t = now_ns();
	struct tf_import *old = NULL;
	for (int i = 0; i < TF_IMPORTS; i++) {
		struct tf_import *m = &g_imp[i];
		if (m->image != VK_NULL_HANDLE && m->inode == pic->inode && m->w == pic->w && m->h == pic->h &&
		    m->modifier == pic->modifier && pic->inode != 0) {
			close(pic->fd);
			m->last_ns = t;
			return m;
		}
		if (old == NULL || m->last_ns < old->last_ns) {
			old = m;
		}
	}
	if (old->image != VK_NULL_HANDLE) {
		ring_wait(g);
		import_free(g, old);
	}
	struct tf_import *m = old;
	memset(m, 0, sizeof(*m));
	m->dmabuf = -1;
	if (g->fd_props == NULL) {
		close(pic->fd);
		return NULL;
	}
	VkSubresourceLayout plane = {pic->offset, 0, pic->stride, 0, 0};
	VkImageDrmFormatModifierExplicitCreateInfoEXT mod = {
	    VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, NULL, pic->modifier, 1, &plane};
	VkExternalMemoryImageCreateInfo ext = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &mod,
	                                       VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
	// sRGB: the window's bytes are already gamma-encoded, like the screen's picture.
	VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
	                        &ext,
	                        0,
	                        VK_IMAGE_TYPE_2D,
	                        VK_FORMAT_B8G8R8A8_SRGB,
	                        {pic->w, pic->h, 1},
	                        1,
	                        1,
	                        VK_SAMPLE_COUNT_1_BIT,
	                        VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
	                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
	                        VK_SHARING_MODE_EXCLUSIVE,
	                        0,
	                        NULL,
	                        VK_IMAGE_LAYOUT_UNDEFINED};
	VkResult r = g->create_image(g->device, &ic, NULL, &m->image);
	VkMemoryFdPropertiesKHR fp = {VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR, NULL, 0};
	if (r == VK_SUCCESS) {
		r = g->fd_props(g->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, pic->fd, &fp);
	}
	VkMemoryRequirements req = {0};
	uint32_t type = UINT32_MAX;
	if (r == VK_SUCCESS) {
		g->image_reqs(g->device, m->image, &req);
		type = pick_type(g, req.memoryTypeBits & fp.memoryTypeBits, 0);
		r = type == UINT32_MAX ? VK_ERROR_FORMAT_NOT_SUPPORTED : VK_SUCCESS;
	}
	const int give = r == VK_SUCCESS ? dup(pic->fd) : -1; // Vulkan takes this one over
	if (r == VK_SUCCESS) {
		VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, m->image,
		                                     VK_NULL_HANDLE};
		VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, &ded,
		                               VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, give};
		VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, req.size, type};
		r = g->alloc_mem(g->device, &ma, NULL, &m->mem);
		if (r != VK_SUCCESS && give >= 0) {
			close(give);
		}
	}
	if (r == VK_SUCCESS) {
		r = g->bind_image(g->device, m->image, m->mem, 0);
	}
	static uint32_t imported = 0;
	if (r != VK_SUCCESS || imported < 8) {
		logf_locked("tf feed: game buffer %ux%u (window %#x, modifier %#llx) %s", pic->w, pic->h, pic->win,
		            (unsigned long long)pic->modifier, r == VK_SUCCESS ? "imported" : "NOT imported");
		imported++;
	}
	if (r != VK_SUCCESS) {
		close(pic->fd);
		import_free(g, m);
		return NULL;
	}
	m->inode = pic->inode;
	m->modifier = pic->modifier;
	m->w = pic->w;
	m->h = pic->h;
	m->dmabuf = pic->fd;
	m->last_ns = t;
	return m;
}

//! Our image for the game's pictures at this size (made again when the size changes). Lock held.
static int
stage_for(struct tf_gpu *g, uint32_t w, uint32_t h)
{
	if (g_stage.image != VK_NULL_HANDLE && g_stage.w == w && g_stage.h == h) {
		return 1;
	}
	if (g_stage.image != VK_NULL_HANDLE) {
		ring_wait(g);
		g->destroy_image(g->device, g_stage.image, NULL);
		g->free_mem(g->device, g_stage.mem, NULL);
		g_stage.image = VK_NULL_HANDLE;
		g_stage.mem = VK_NULL_HANDLE;
	}
	VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
	                        NULL,
	                        0,
	                        VK_IMAGE_TYPE_2D,
	                        VK_FORMAT_B8G8R8A8_SRGB,
	                        {w, h, 1},
	                        1,
	                        1,
	                        VK_SAMPLE_COUNT_1_BIT,
	                        VK_IMAGE_TILING_OPTIMAL,
	                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
	                        VK_SHARING_MODE_EXCLUSIVE,
	                        0,
	                        NULL,
	                        VK_IMAGE_LAYOUT_UNDEFINED};
	if (g->create_image(g->device, &ic, NULL, &g_stage.image) != VK_SUCCESS) {
		g_stage.image = VK_NULL_HANDLE;
		return 0;
	}
	VkMemoryRequirements req;
	g->image_reqs(g->device, g_stage.image, &req);
	const uint32_t type = pick_type(g, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	VkMemoryAllocateInfo ma = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
	if (type == UINT32_MAX || g->alloc_mem(g->device, &ma, NULL, &g_stage.mem) != VK_SUCCESS ||
	    g->bind_image(g->device, g_stage.image, g_stage.mem, 0) != VK_SUCCESS) {
		g->destroy_image(g->device, g_stage.image, NULL);
		g_stage.image = VK_NULL_HANDLE;
		return 0;
	}
	g_stage.w = w;
	g_stage.h = h;
	g_stage.layout = VK_IMAGE_LAYOUT_UNDEFINED;
	g_stage.seq = 0;
	return 1;
}

/*!
 * The game's newest picture, when there is a newer one, copied into our image in @p cb (command buffer @p slot): after
 * the game's (or the X server's) writes to that buffer, whose fence this submit waits on (*out_wait). Lock held.
 */
static void
stage_update(struct tf_gpu *g, VkCommandBuffer cb, int slot, int *out_wait)
{
	struct tcap_picture pic;
	if (!tcap_take(g_stage.seq, &pic)) {
		return;
	}
	const uint64_t seq = pic.seq;
	if (pic.own > 0 && pic.gen != g_own_gen) {
		tcap_release(pic.gen, pic.own); // from a set that's gone
		return;
	}
	if (!stage_for(g, pic.w, pic.h)) {
		if (pic.own > 0) {
			tcap_release(pic.gen, pic.own);
		} else {
			close(pic.fd);
		}
		return;
	}
	struct tf_import *m = pic.own > 0 ? NULL : import_picture(g, &pic);
	if (pic.own == 0 && m == NULL) {
		return;
	}
	const VkImage from = m != NULL ? m->image : g_own[pic.own - 1].image;
	if (m == NULL) {
		g->own[slot] = pic.own; // back to the capture once this command buffer is done
		g->own_gen[slot] = pic.gen;
	}
	// The X server's copies are complete when they come; a monitor buffer's writes may still run on the GPU.
	if (m != NULL && g->import_sem_fd != NULL && m->dmabuf >= 0) {
		struct dma_buf_export_sync_file ex = {DMA_BUF_SYNC_READ, -1};
		if (ioctl(m->dmabuf, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &ex) == 0 && ex.fd >= 0) {
			if (g_stage.ready[slot] == VK_NULL_HANDLE) {
				VkSemaphoreCreateInfo sc = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0};
				if (g->create_sem(g->device, &sc, NULL, &g_stage.ready[slot]) != VK_SUCCESS) {
					g_stage.ready[slot] = VK_NULL_HANDLE;
				}
			}
			VkImportSemaphoreFdInfoKHR is = {VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, NULL,
			                                 g_stage.ready[slot], VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
			                                 VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, ex.fd};
			if (g_stage.ready[slot] != VK_NULL_HANDLE && g->import_sem_fd(g->device, &is) == VK_SUCCESS) {
				*out_wait = 1;
			} else {
				close(ex.fd);
			}
		}
	}
	const VkImageSubresourceRange one = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	VkImageMemoryBarrier b[2] = {{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}};
	// Ours from the X server or the desktop (a foreign owner), its contents kept.
	b[0].srcQueueFamilyIndex = g_foreign;
	b[0].dstQueueFamilyIndex = g->pool_family;
	b[0].image = from;
	b[0].subresourceRange = one;
	b[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
	b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	b[0].srcAccessMask = 0;
	b[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	b[1] = b[0];
	b[1].srcQueueFamilyIndex = b[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b[1].image = g_stage.image;
	b[1].oldLayout = g_stage.layout;
	b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	b[1].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	b[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	g->barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, b);
	VkImageCopy cp = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
	                  {0, 0, 0},
	                  {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
	                  {0, 0, 0},
	                  {pic.w, pic.h, 1}};
	g->copy_image(cb, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_stage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
	b[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	b[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	b[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	// And back to its owner.
	b[0].srcQueueFamilyIndex = g->pool_family;
	b[0].dstQueueFamilyIndex = g_foreign;
	b[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	b[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
	b[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	b[0].dstAccessMask = 0;
	g->barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
	           0, NULL, 0, NULL, 2, b);
	g_stage.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	g_stage.seq = seq;
	g_new_pics++;
}

//! The alpha pass's objects (our GPU work done). Lock held.
static void
opaque_free(struct tf_gpu *g)
{
	for (int i = 0; i < TF_TARGETS; i++) {
		target_free(g, i);
	}
	if (g->opaque_pipe != VK_NULL_HANDLE) {
		g->destroy_pipeline(g->device, g->opaque_pipe, NULL);
	}
	if (g->opaque_layout != VK_NULL_HANDLE) {
		g->destroy_layout(g->device, g->opaque_layout, NULL);
	}
	if (g->opaque_rp != VK_NULL_HANDLE) {
		g->destroy_rp(g->device, g->opaque_rp, NULL);
	}
	g->opaque_pipe = VK_NULL_HANDLE;
	g->opaque_layout = VK_NULL_HANDLE;
	g->opaque_rp = VK_NULL_HANDLE;
}

//! The alpha pass's render pass and pipeline for @p format (level 0 kept in TRANSFER_DST before and after). Lock held.
static int
opaque_setup(struct tf_gpu *g, VkFormat format)
{
	if (g->opaque_pipe != VK_NULL_HANDLE && g->opaque_format == format) {
		return 1;
	}
	if (g->opaque_rp != VK_NULL_HANDLE) { // another format
		ring_wait(g);
		opaque_free(g);
	}
	VkAttachmentDescription at = {0,
	                              format,
	                              VK_SAMPLE_COUNT_1_BIT,
	                              VK_ATTACHMENT_LOAD_OP_LOAD,
	                              VK_ATTACHMENT_STORE_OP_STORE,
	                              VK_ATTACHMENT_LOAD_OP_DONT_CARE,
	                              VK_ATTACHMENT_STORE_OP_DONT_CARE,
	                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
	                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL};
	VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription sub = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ref, NULL, NULL, 0, NULL};
	VkSubpassDependency dep[2] = {
	    {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
	     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
	    {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
	     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, 0}};
	VkRenderPassCreateInfo rc = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &at, 1, &sub, 2, dep};
	if (g->create_rp(g->device, &rc, NULL, &g->opaque_rp) != VK_SUCCESS) {
		g->opaque_rp = VK_NULL_HANDLE;
		return 0;
	}
	VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
	VkShaderModuleCreateInfo sv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tf_opaque_vert),
	                               tf_opaque_vert};
	VkShaderModuleCreateInfo sf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof(tf_opaque_frag),
	                               tf_opaque_frag};
	VkPipelineLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL};
	int ok = g->create_shader(g->device, &sv, NULL, &vs) == VK_SUCCESS;
	ok = ok && g->create_shader(g->device, &sf, NULL, &fs) == VK_SUCCESS;
	ok = ok && g->create_layout(g->device, &lc, NULL, &g->opaque_layout) == VK_SUCCESS;
	VkPipelineShaderStageCreateInfo st[2] = {
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", NULL},
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", NULL}};
	VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
	                                             VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
	VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1,
	                                        NULL};
	VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineColorBlendAttachmentState ba = {0};
	ba.colorWriteMask = VK_COLOR_COMPONENT_A_BIT; // only alpha: the picture's colours stay as copied
	VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	cb.attachmentCount = 1;
	cb.pAttachments = &ba;
	const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
	VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
	VkGraphicsPipelineCreateInfo pc = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	pc.stageCount = 2;
	pc.pStages = st;
	pc.pVertexInputState = &vi;
	pc.pInputAssemblyState = &ia;
	pc.pViewportState = &vp;
	pc.pRasterizationState = &rs;
	pc.pMultisampleState = &ms;
	pc.pColorBlendState = &cb;
	pc.pDynamicState = &ds;
	pc.layout = g->opaque_layout;
	pc.renderPass = g->opaque_rp;
	ok = ok && g->create_pipelines(g->device, VK_NULL_HANDLE, 1, &pc, NULL, &g->opaque_pipe) == VK_SUCCESS;
	if (vs != VK_NULL_HANDLE) {
		g->destroy_shader(g->device, vs, NULL);
	}
	if (fs != VK_NULL_HANDLE) {
		g->destroy_shader(g->device, fs, NULL);
	}
	if (!ok) {
		opaque_free(g);
		return 0;
	}
	g->opaque_format = format;
	return 1;
}

/*!
 * Our framebuffer on the screen's image (its slot), made when there's none; the oldest makes room. -1: it can't be made.
 * Before any recording: it may wait for our GPU work. Lock held.
 */
static int
opaque_target(struct tf_gpu *g, const struct tf_image *im)
{
	const VkImageUsageFlags need =
	    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	if ((im->usage & need) != need || !opaque_setup(g, im->format)) {
		return -1;
	}
	int slot = 0;
	for (int i = 0; i < TF_TARGETS; i++) {
		if (g->opaque[i].img == im->handle) {
			g->opaque[i].last_ns = now_ns();
			return i;
		}
		if (g->opaque[i].last_ns < g->opaque[slot].last_ns) {
			slot = i;
		}
	}
	if (g->opaque[slot].img != 0) {
		ring_wait(g);
		target_free(g, slot);
	}
	VkImageViewCreateInfo vc = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
	                            NULL,
	                            0,
	                            (VkImage)im->handle,
	                            VK_IMAGE_VIEW_TYPE_2D,
	                            im->format,
	                            {0},
	                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
	if (g->create_view(g->device, &vc, NULL, &g->opaque[slot].view) != VK_SUCCESS) {
		g->opaque[slot].view = VK_NULL_HANDLE;
		return -1;
	}
	VkFramebufferCreateInfo fc = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, g->opaque_rp, 1,
	                              &g->opaque[slot].view, im->w, im->h, 1};
	if (g->create_fb(g->device, &fc, NULL, &g->opaque[slot].fb) != VK_SUCCESS) {
		g->opaque[slot].fb = VK_NULL_HANDLE;
		target_free(g, slot);
		return -1;
	}
	g->opaque[slot].img = im->handle;
	g->opaque[slot].last_ns = now_ns();
	return slot;
}

//! Level 0 (in TRANSFER_DST, before and after) made opaque. Lock held.
static void
opaque_pass(struct tf_gpu *g, VkCommandBuffer cb, const struct tf_image *im, int target)
{
	VkRenderPassBeginInfo bi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, g->opaque_rp, g->opaque[target].fb,
	                            {{0, 0}, {im->w, im->h}}, 0, NULL};
	g->begin_rp(cb, &bi, VK_SUBPASS_CONTENTS_INLINE);
	g->bind_pipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g->opaque_pipe);
	VkViewport v = {0, 0, (float)im->w, (float)im->h, 0, 1};
	VkRect2D sc = {{0, 0}, {im->w, im->h}};
	g->set_viewport(cb, 0, 1, &v);
	g->set_scissor(cb, 0, 1, &sc);
	g->draw(cb, 3, 1, 0, 0);
	g->end_rp(cb);
}

//! The buffer layouts this GPU imports (and makes) as dmabufs to copy from, by the queries the import rules require.
static void
find_layouts(VkPhysicalDevice pd, PFN_vkGetPhysicalDeviceFormatProperties2 props,
             PFN_vkGetPhysicalDeviceImageFormatProperties2 image_props)
{
	VkDrmFormatModifierPropertiesEXT m[64];
	VkDrmFormatModifierPropertiesListEXT list = {VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT, NULL, 64, m};
	VkFormatProperties2 p = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &list, {0, 0, 0}};
	props(pd, VK_FORMAT_B8G8R8A8_SRGB, &p);
	uint64_t ok[64];
	int n = 0;
	g_nexport_mods = 0;
	for (uint32_t i = 0; i < list.drmFormatModifierCount; i++) {
		if (m[i].drmFormatModifierPlaneCount != 1 ||
		    !(m[i].drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) {
			continue;
		}
		VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi = {
		    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT, NULL, m[i].drmFormatModifier,
		    VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
		VkPhysicalDeviceExternalImageFormatInfo ei = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, &mi,
		                                              VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
		VkPhysicalDeviceImageFormatInfo2 q = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
		                                      &ei,
		                                      VK_FORMAT_B8G8R8A8_SRGB,
		                                      VK_IMAGE_TYPE_2D,
		                                      VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
		                                      VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		                                      0};
		VkExternalImageFormatProperties ep = {VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
		VkImageFormatProperties2 ip = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, &ep};
		if (image_props(pd, &q, &ip) != VK_SUCCESS) {
			continue;
		}
		const VkExternalMemoryFeatureFlags f = ep.externalMemoryProperties.externalMemoryFeatures;
		if (f & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) {
			ok[n++] = m[i].drmFormatModifier;
		}
		if (f & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) {
			g_export_mods[g_nexport_mods++] = m[i].drmFormatModifier;
		}
	}
	tcap_set_layouts(ok, n);
}

const char **
tf_device_extensions(VkPhysicalDevice pd, VkInstance instance, PFN_vkGetInstanceProcAddr gipa, VkDeviceCreateInfo *info)
{
	if (gipa == NULL || !tf_wants_import()) {
		return NULL;
	}
	PFN_vkEnumerateDeviceExtensionProperties enum_ext =
	    (PFN_vkEnumerateDeviceExtensionProperties)gipa(instance, "vkEnumerateDeviceExtensionProperties");
	PFN_vkGetPhysicalDeviceFormatProperties2 props =
	    (PFN_vkGetPhysicalDeviceFormatProperties2)gipa(instance, "vkGetPhysicalDeviceFormatProperties2");
	PFN_vkGetPhysicalDeviceImageFormatProperties2 image_props =
	    (PFN_vkGetPhysicalDeviceImageFormatProperties2)gipa(instance, "vkGetPhysicalDeviceImageFormatProperties2");
	if (props == NULL || image_props == NULL) {
		props = (PFN_vkGetPhysicalDeviceFormatProperties2)gipa(instance, "vkGetPhysicalDeviceFormatProperties2KHR");
		image_props = (PFN_vkGetPhysicalDeviceImageFormatProperties2)gipa(
		    instance, "vkGetPhysicalDeviceImageFormatProperties2KHR");
	}
	static const char *const want[] = {"VK_KHR_external_memory",         "VK_KHR_external_memory_fd",
	                                   "VK_EXT_external_memory_dma_buf", "VK_KHR_image_format_list",
	                                   "VK_EXT_image_drm_format_modifier", "VK_EXT_queue_family_foreign",
	                                   "VK_KHR_external_semaphore",      "VK_KHR_external_semaphore_fd"};
	const uint32_t nwant = sizeof(want) / sizeof(want[0]);
	uint32_t count = 0;
	if (enum_ext == NULL || props == NULL || image_props == NULL || enum_ext(pd, NULL, &count, NULL) != VK_SUCCESS ||
	    count == 0) {
		return NULL;
	}
	VkExtensionProperties *have = calloc(count, sizeof(*have));
	const char **names = calloc(info->enabledExtensionCount + nwant, sizeof(*names));
	if (have == NULL || names == NULL || enum_ext(pd, NULL, &count, have) != VK_SUCCESS) {
		free(have);
		free(names);
		return NULL;
	}
	uint32_t n = info->enabledExtensionCount;
	memcpy(names, info->ppEnabledExtensionNames, sizeof(*names) * n);
	int foreign = 0;
	for (uint32_t w = 0; w < nwant; w++) {
		int on = 0, can = 0;
		for (uint32_t i = 0; i < n; i++) {
			on |= strcmp(names[i], want[w]) == 0;
		}
		for (uint32_t i = 0; i < count; i++) {
			can |= strcmp(have[i].extensionName, want[w]) == 0;
		}
		if (!on && can) {
			names[n++] = want[w];
		}
		foreign |= (on || can) && strcmp(want[w], "VK_EXT_queue_family_foreign") == 0;
	}
	free(have);
	info->enabledExtensionCount = n;
	info->ppEnabledExtensionNames = names;
	pthread_mutex_lock(&g_lock);
	g_foreign = foreign ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_EXTERNAL;
	find_layouts(pd, props, image_props);
	pthread_mutex_unlock(&g_lock);
	return names;
}

int
tf_wants_import(void)
{
	return active() && !g_watch;
}

static int
ring_slot(struct tf_gpu *g, const struct tf_queue *q)
{
	if (g->pool == VK_NULL_HANDLE) {
		VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
		pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		pc.queueFamilyIndex = q->family;
		if (g->create_pool(g->device, &pc, NULL, &g->pool) != VK_SUCCESS) {
			g->pool = VK_NULL_HANDLE;
			g->ready = 0;
			return -1;
		}
		g->pool_family = q->family;
		VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
		ca.commandPool = g->pool;
		ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		ca.commandBufferCount = TF_RING;
		int ok = g->alloc_cbs(g->device, &ca, g->cb) == VK_SUCCESS;
		for (int i = 0; ok && i < TF_RING; i++) {
			if (g->set_data != NULL) {
				g->set_data(g->device, g->cb[i]);
			}
			VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
			ok = g->create_fence(g->device, &fc, NULL, &g->fence[i]) == VK_SUCCESS;
		}
		if (!ok) {
			g->ready = 0;
			return -1;
		}
	}
	if (q->family != g->pool_family) {
		return -1;
	}
	ring_done(g);
	for (int i = 0; i < TF_RING; i++) {
		if (g->used[i] && g->fence_status(g->device, g->fence[i]) != VK_SUCCESS) {
			continue;
		}
		if (g->used[i]) {
			g->reset_fences(g->device, 1, &g->fence[i]);
			g->used[i] = 0; // until it's submitted again
		}
		return i;
	}
	return -1;
}

static const struct tf_queue *
queue_info(VkQueue queue)
{
	for (int i = 0; i < 32; i++) {
		if (g_queues[i].queue == (void *)queue) {
			return &g_queues[i];
		}
	}
	return NULL;
}

/*!
 * Our frame into the screen's picture, on @p queue ahead of the compositor's submit: the game's newest picture
 * into level 0, the smaller levels rebuilt from it, everything left shader-readable as the compositor's own mip
 * pass leaves it. Lock held; the submit itself goes to the next layer (not through our hooks).
 */
static void
write_frame(VkQueue queue)
{
	const struct tf_image *im = image_info(g_cur);
	const struct tf_queue *q = queue_info(queue);
	struct tf_gpu *g = q != NULL ? gpu_for(q->dev_key) : NULL;
	if (im == NULL || g == NULL || !g->ready) {
		return;
	}
	if (g_stage.seq == 0 && tcap_seq() == 0) {
		return; // nothing captured yet: Steam's picture stays
	}
	// Without the alpha pass the screen would be see-through (X11 windows carry alpha 0): then Steam's picture stays.
	const int target = opaque_target(g, im);
	if (target < 0) {
		static int told = 0;
		if (!told) {
			told = 1;
			logf_locked("tf feed: can't write into the screen's picture (format %d, usage %#x): not feeding", im->format,
			            im->usage);
		}
		return;
	}
	const int slot = ring_slot(g, q);
	if (slot < 0) {
		return; // all still on the GPU: skip this one
	}
	VkCommandBuffer cb = g->cb[slot];
	VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (g->begin_cb(cb, &bi) != VK_SUCCESS) {
		return;
	}
	int wait_ready = 0;
	stage_update(g, cb, slot, &wait_ready);
	if (g_stage.image == VK_NULL_HANDLE || g_stage.seq == 0) {
		g->end_cb(cb); // no picture of ours yet
		return;
	}
	const VkImage image = (VkImage)g_cur;
	VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = image;
	b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	b.subresourceRange.layerCount = 1;
	// Whole chain to transfer destination (contents dropped: every level is written again below).
	b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	b.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	b.subresourceRange.baseMipLevel = 0;
	b.subresourceRange.levelCount = im->mips;
	g->barrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
	// The last complete picture, scaled into level 0, made opaque.
	VkImageBlit bl = {0};
	bl.srcSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	bl.srcOffsets[1] = (VkOffset3D){(int32_t)g_stage.w, (int32_t)g_stage.h, 1};
	bl.dstSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	// Steam keeps its screens' pictures bottom-up (drawn with OpenGL, shown with flipped texture bounds): so are ours
	// there. Any other program's screen: top-down.
	const int bottom_up = strncmp(g_screen, "valve.steam.", 12) == 0;
	bl.dstOffsets[0] = (VkOffset3D){0, bottom_up ? (int32_t)im->h : 0, 0};
	bl.dstOffsets[1] = (VkOffset3D){(int32_t)im->w, bottom_up ? 0 : (int32_t)im->h, 1};
	g->blit(cb, g_stage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
	        &bl, VK_FILTER_LINEAR);
	opaque_pass(g, cb, im, target);
	int32_t w = (int32_t)im->w, h = (int32_t)im->h;
	for (uint32_t m = 1; m < im->mips; m++) {
		b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
		b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		b.subresourceRange.baseMipLevel = m - 1;
		b.subresourceRange.levelCount = 1;
		g->barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
		const int32_t nw = w > 1 ? w / 2 : 1, nh = h > 1 ? h / 2 : 1;
		VkImageBlit bl = {0};
		bl.srcSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1};
		bl.srcOffsets[1] = (VkOffset3D){w, h, 1};
		bl.dstSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
		bl.dstOffsets[1] = (VkOffset3D){nw, nh, 1};
		g->blit(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
		        VK_FILTER_LINEAR);
		w = nw;
		h = nh;
	}
	// Back to shader-readable, as the compositor's mip pass leaves it.
	VkImageMemoryBarrier e[2] = {b, b};
	e[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	e[0].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	e[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	e[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	e[0].subresourceRange.baseMipLevel = 0;
	e[0].subresourceRange.levelCount = im->mips - 1;
	e[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	e[1].newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	e[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	e[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	e[1].subresourceRange.baseMipLevel = im->mips - 1;
	e[1].subresourceRange.levelCount = 1;
	g->barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2, e);
	int ok = g->end_cb(cb) == VK_SUCCESS;
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cb;
	const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
	if (wait_ready) {
		si.waitSemaphoreCount = 1;
		si.pWaitSemaphores = &g_stage.ready[slot];
		si.pWaitDstStageMask = &wait_stage;
	}
	ok = ok && g->submit(queue, 1, &si, g->fence[slot]) == VK_SUCCESS;
	if (ok) {
		g->used[slot] = 1;
		g_writes++;
		return;
	}
	// Nothing of it ran: the capture's buffer goes back, and our image's contents and layout aren't what was recorded.
	if (g->own[slot] > 0) {
		tcap_release(g->own_gen[slot], g->own[slot]);
		g->own[slot] = 0;
	}
	g_stage.layout = VK_IMAGE_LAYOUT_UNDEFINED;
	g_stage.seq = 0;
}

/*!
 * What the driver needs to know whether the screen shows a game. SteamVR keeps the screen's images after the game has ended
 * (Hades, 2026-12-20: the controllers' buttons went on to a game that wasn't there), so they aren't enough. Lock held.
 */
static void
screen_check(int64_t t)
{
	if (t < g_screen_next_ns) {
		return;
	}
	g_screen_next_ns = t + 200000000;
	screen_tell(g_screen_images > 0, t - g_screen_seen_ns < TF_GONE_NS || tcap_has_window(), t);
}

/*!
 * Whether the game is drawing: a window that stopped for a quarter second (or never drew) covers nothing, Steam's picture
 * shows. Steam's own pictures may stop (its capture of a game that flips its frames can get nothing); the screen then keeps
 * its last image, so ours go on as long as that image exists (tf_DestroyImage). Lock held.
 */
static int
game_draws(int64_t t)
{
	const int64_t drew = tcap_last_draw_ns();
	return drew != 0 && t - drew < 250000000;
}

/*!
 * After a submit that processed a new picture of Steam's: ours over it. That submit takes the image over from Steam (it may
 * wait for Steam's drawing first), so only what comes after it is sure to be last. The write before it (before_submit)
 * covers a compositor that shows the picture in the same submit.
 */
static void
after_submit(VkQueue queue, int has_target)
{
	if (!has_target || g_watch) {
		return;
	}
	pthread_mutex_lock(&g_lock);
	if (g_cur != 0 && (void *)queue == g_queue && game_draws(now_ns())) {
		write_frame(queue);
	}
	pthread_mutex_unlock(&g_lock);
	flush_log();
}

//! Before each of the compositor's submits: notes the screen's queue, writes our frame when there's one.
static void
before_submit(VkQueue queue, int has_target)
{
	pthread_mutex_lock(&g_lock);
	if (has_target && g_queue != (void *)queue) {
		g_queue = (void *)queue;
		logf_locked("tf feed: screen processed on queue %p", (void *)queue);
	}
	const int64_t t = now_ns();
	screen_check(t);
	if (g_sec_ns == 0) {
		g_sec_ns = t;
	}
	if (t - g_sec_ns >= g_window_ns) {
		const double sec = (double)(t - g_sec_ns) / 1e9;
		const uint32_t drew = tcap_drawn_take();
		if (g_writes > 0 || drew > 0) {
			logf_locked("tf feed: %s: %.0f game pictures a second shown, %.0f drawn (%.0f s)",
			            g_screen[0] ? g_screen : g_key, g_new_pics / sec, drew / sec, sec);
		}
		g_new_pics = 0;
		g_writes = 0;
		g_sec_ns = t;
		// The monitor's buffers that no picture used for a while: let go.
		struct tf_gpu *g = gpu_for(key_of(queue));
		for (int i = 0; g != NULL && g->ready && i < TF_IMPORTS; i++) {
			if (g_imp[i].image != VK_NULL_HANDLE && t - g_imp[i].last_ns > 2000000000) {
				ring_wait(g);
				import_free(g, &g_imp[i]);
			}
		}
	}
	if (!g_watch && g_cur != 0 && (void *)queue == g_queue) {
		tcap_start(g_target, g_log);
		g_feed_key = key_of(queue);
		tcap_set_screen(g_screen, g_screen_seen_ns);
		const struct tf_queue *q = queue_info(queue);
		struct tf_gpu *g = q != NULL ? gpu_for(q->dev_key) : NULL;
		if (g != NULL && g->ready) {
			ring_done(g);
			own_make(g, q);
		}
		// Each new game picture; and, while the game draws, every new picture of Steam's too (it must not show).
		if (game_draws(t) && (has_target || tcap_seq() > g_stage.seq)) {
			write_frame(queue);
		}
	}
	pthread_mutex_unlock(&g_lock);
	flush_log();
}

static int
batch_has_target(uint32_t n, const VkSubmitInfo *s)
{
	int found = 0;
	pthread_mutex_lock(&g_lock);
	for (uint32_t i = 0; i < n && !found; i++) {
		for (uint32_t k = 0; k < s[i].commandBufferCount && !found; k++) {
			const struct tf_cmd *c = cmd_state(s[i].pCommandBuffers[k], 0);
			found = c != NULL && c->has_target;
		}
	}
	pthread_mutex_unlock(&g_lock);
	return found;
}

void
tf_device_destroyed(VkDevice device)
{
	if (device == VK_NULL_HANDLE || !active()) {
		return;
	}
	pthread_mutex_lock(&g_lock);
	struct tf_gpu *g = gpu_for(key_of(device));
	if (g_feed_key != NULL && g_feed_key == key_of(device)) {
		tcap_stop(); // its threads don't take our lock
		g_feed_key = NULL;
	}
	if (g != NULL && g->pool != VK_NULL_HANDLE) { // the one our frames went through
		ring_wait(g);
		opaque_free(g);
		own_free(g);
		for (int i = 0; i < TF_IMPORTS; i++) {
			if (g_imp[i].image != VK_NULL_HANDLE) {
				import_free(g, &g_imp[i]);
			}
		}
		if (g_stage.image != VK_NULL_HANDLE) {
			g->destroy_image(g->device, g_stage.image, NULL);
			g->free_mem(g->device, g_stage.mem, NULL);
		}
		for (int i = 0; i < TF_RING; i++) {
			if (g_stage.ready[i] != VK_NULL_HANDLE) {
				g->destroy_sem(g->device, g_stage.ready[i], NULL);
			}
			if (g->fence[i] != VK_NULL_HANDLE) {
				g->destroy_fence(g->device, g->fence[i], NULL);
			}
		}
		memset(&g_stage, 0, sizeof(g_stage));
		g->destroy_pool(g->device, g->pool, NULL);
		g_cur = 0;
		g_queue = NULL;
	}
	g_screen_images = 0;
	screen_tell(0, 0, 0);
	for (int i = 0; i < 32; i++) {
		if (g_queues[i].dev_key == key_of(device)) {
			memset(&g_queues[i], 0, sizeof(g_queues[i]));
		}
	}
	if (g != NULL) {
		memset(g, 0, sizeof(*g));
	}
	struct tf_dev *d = dev_for(key_of(device), 0);
	if (d != NULL) {
		memset(d, 0, sizeof(*d));
	}
	pthread_mutex_unlock(&g_lock);
}

static VKAPI_ATTR VkResult VKAPI_CALL
tf_QueueSubmit(VkQueue queue, uint32_t n, const VkSubmitInfo *s, VkFence fence)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(queue), 0);
	PFN_vkQueueSubmit next = d != NULL ? d->submit : NULL;
	pthread_mutex_unlock(&g_lock);
	if (next == NULL) {
		return VK_ERROR_DEVICE_LOST;
	}
	const int has_target = batch_has_target(n, s);
	before_submit(queue, has_target);
	const VkResult r = next(queue, n, s, fence);
	if (r == VK_SUCCESS) {
		after_submit(queue, has_target);
	}
	return r;
}

static VkResult
submit2(VkQueue queue, uint32_t n, const VkSubmitInfo2 *s, VkFence fence, int khr)
{
	pthread_mutex_lock(&g_lock);
	const struct tf_dev *d = dev_for(key_of(queue), 0);
	PFN_vkQueueSubmit2 next = d != NULL ? (khr ? d->submit2_khr : d->submit2) : NULL;
	int found = 0;
	for (uint32_t i = 0; i < n && !found; i++) {
		for (uint32_t k = 0; k < s[i].commandBufferInfoCount && !found; k++) {
			const struct tf_cmd *c = cmd_state(s[i].pCommandBufferInfos[k].commandBuffer, 0);
			found = c != NULL && c->has_target;
		}
	}
	pthread_mutex_unlock(&g_lock);
	if (next == NULL) {
		return VK_ERROR_DEVICE_LOST;
	}
	before_submit(queue, found);
	const VkResult r = next(queue, n, s, fence);
	if (r == VK_SUCCESS) {
		after_submit(queue, found);
	}
	return r;
}

static VKAPI_ATTR VkResult VKAPI_CALL
tf_QueueSubmit2(VkQueue queue, uint32_t n, const VkSubmitInfo2 *s, VkFence fence)
{
	return submit2(queue, n, s, fence, 0);
}

static VKAPI_ATTR VkResult VKAPI_CALL
tf_QueueSubmit2KHR(VkQueue queue, uint32_t n, const VkSubmitInfo2 *s, VkFence fence)
{
	return submit2(queue, n, s, fence, 1);
}

PFN_vkVoidFunction
tf_device_proc(VkDevice device, const char *name, PFN_vkVoidFunction inner, tf_log_fn log)
{
	if (inner == NULL || device == VK_NULL_HANDLE || name == NULL || !active()) {
		return inner;
	}
	PFN_vkVoidFunction ours = NULL;
	pthread_mutex_lock(&g_lock);
	if (log != NULL) {
		g_log = log;
	}
	struct tf_dev *d = dev_for(key_of(device), 1);
#define TF_HOOK(fn, field, type, wrapper)                                                                              \
	else if (strcmp(name, fn) == 0)                                                                                \
	{                                                                                                              \
		d->field = (type)inner;                                                                                \
		ours = (PFN_vkVoidFunction)wrapper;                                                                    \
	}
	if (d == NULL) {
	}
	TF_HOOK("vkCreateImage", create_image, PFN_vkCreateImage, tf_CreateImage)
	TF_HOOK("vkDestroyImage", destroy_image, PFN_vkDestroyImage, tf_DestroyImage)
	TF_HOOK("vkCmdBeginDebugUtilsLabelEXT", begin, PFN_vkCmdBeginDebugUtilsLabelEXT, tf_CmdBeginDebugUtilsLabelEXT)
	TF_HOOK("vkCmdEndDebugUtilsLabelEXT", end, PFN_vkCmdEndDebugUtilsLabelEXT, tf_CmdEndDebugUtilsLabelEXT)
	TF_HOOK("vkCmdPipelineBarrier", barrier, PFN_vkCmdPipelineBarrier, tf_CmdPipelineBarrier)
	TF_HOOK("vkCmdPipelineBarrier2", barrier2, PFN_vkCmdPipelineBarrier2, tf_CmdPipelineBarrier2)
	TF_HOOK("vkCmdPipelineBarrier2KHR", barrier2, PFN_vkCmdPipelineBarrier2, tf_CmdPipelineBarrier2)
	TF_HOOK("vkBeginCommandBuffer", begin_cb, PFN_vkBeginCommandBuffer, tf_BeginCommandBuffer)
	TF_HOOK("vkGetDeviceQueue", get_queue, PFN_vkGetDeviceQueue, tf_GetDeviceQueue)
	TF_HOOK("vkGetDeviceQueue2", get_queue2, PFN_vkGetDeviceQueue2, tf_GetDeviceQueue2)
	TF_HOOK("vkQueueSubmit", submit, PFN_vkQueueSubmit, tf_QueueSubmit)
	TF_HOOK("vkQueueSubmit2", submit2, PFN_vkQueueSubmit2, tf_QueueSubmit2)
	TF_HOOK("vkQueueSubmit2KHR", submit2_khr, PFN_vkQueueSubmit2, tf_QueueSubmit2KHR)
#undef TF_HOOK
	pthread_mutex_unlock(&g_lock);
	return ours != NULL ? ours : inner;
}

PFN_vkVoidFunction
tf_instance_proc(const char *name, PFN_vkVoidFunction inner, tf_log_fn log)
{
	if (inner == NULL || name == NULL || !active()) {
		return inner;
	}
	PFN_vkVoidFunction ours = NULL;
	pthread_mutex_lock(&g_lock);
	if (log != NULL) {
		g_log = log;
	}
	if (strcmp(name, "vkCmdBeginDebugUtilsLabelEXT") == 0) {
		g_begin_any = (PFN_vkCmdBeginDebugUtilsLabelEXT)inner;
		ours = (PFN_vkVoidFunction)tf_CmdBeginDebugUtilsLabelEXT;
	} else if (strcmp(name, "vkCmdEndDebugUtilsLabelEXT") == 0) {
		g_end_any = (PFN_vkCmdEndDebugUtilsLabelEXT)inner;
		ours = (PFN_vkVoidFunction)tf_CmdEndDebugUtilsLabelEXT;
	}
	pthread_mutex_unlock(&g_lock);
	return ours != NULL ? ours : inner;
}
