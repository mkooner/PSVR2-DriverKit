// Copyright 2026, PSVR2-DriverKit contributors (macOS port)
// SPDX-License-Identifier: BSL-1.0
/*
 * WP-18: the same frame drawn with Metal or with Vulkan, to compare how long the hand-over to the driver holds the app up.
 *
 *   speed_app RUNTIME metal|vulkan COPIES SECONDS
 *   speed_app RUNTIME metal|vulkan COPIES reuse ROUNDS FILE    (WP-23: when does the app get a picture back? See reuse_round)
 *
 * For each eye one command buffer that copies a whole picture COPIES times into the driver's; no shaders, so the GPU does the
 * same work with either. The app never waits for its GPU itself. The first 3 s are left out. Exit code: 0 done, 1 failed.
 */
#define XR_USE_GRAPHICS_API_METAL
#define XR_USE_GRAPHICS_API_VULKAN
#define XR_USE_TIMESPEC
#include <time.h>
#include <vulkan/vulkan.h>

#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include "xr_app.h"

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#define MAX_FRAMES 20000
#define SLOTS 8 // Command buffers for each eye; far more than frames can be on their way.

#define VK(call) NEED((call) == VK_SUCCESS, "line %d: %s", __LINE__, #call)

struct eye
{
	XrSwapchain chain;
	uint32_t width, height;
	XrSwapchainImageMetalKHR metal[8];
	XrSwapchainImageVulkanKHR vulkan[8];
	VkCommandBuffer commands[SLOTS];
	VkFence fences[SLOTS];
};

static struct eye eyes[2];
static int copies;
static uint32_t image_count; // Of each eye's swapchain.

static id<MTLCommandQueue> queue;
static id<MTLTexture> source;

static VkInstance vk_instance;
static VkPhysicalDevice vk_gpu;
static VkDevice vk_device;
static VkQueue vk_queue;
static VkCommandPool vk_pool;
static VkImage vk_source;

static double
now_ms(void)
{
	return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}

static double
cpu_ms(void)
{
	struct rusage u;
	getrusage(RUSAGE_SELF, &u);
	return (double)(u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1e3 + (double)(u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e3;
}

static void
vk_open(XrSystemId system)
{
	XrGraphicsRequirementsVulkanKHR needs = {.type = XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
	CALL(xrGetVulkanGraphicsRequirements2KHR, instance, system, &needs);
	const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2};
	const char *const names[] = {VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME};
	const VkInstanceCreateInfo vk_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
	                                      .flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR,
	                                      .pApplicationInfo = &app,
	                                      .enabledExtensionCount = 1,
	                                      .ppEnabledExtensionNames = names};
	const XrVulkanInstanceCreateInfoKHR xr_info = {.type = XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR,
	                                               .systemId = system,
	                                               .pfnGetInstanceProcAddr = vkGetInstanceProcAddr,
	                                               .vulkanCreateInfo = &vk_info};
	VkResult res = VK_SUCCESS;
	CALL(xrCreateVulkanInstanceKHR, instance, &xr_info, &vk_instance, &res);
	VK(res);
	const XrVulkanGraphicsDeviceGetInfoKHR gpu = {
	    .type = XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR, .systemId = system, .vulkanInstance = vk_instance};
	CALL(xrGetVulkanGraphicsDevice2KHR, instance, &gpu, &vk_gpu);

	const float one = 1;
	const VkDeviceQueueCreateInfo queues = {
	    .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &one};
	const char *const device_names[] = {"VK_KHR_portability_subset"};
	const VkDeviceCreateInfo device = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
	                                   .queueCreateInfoCount = 1,
	                                   .pQueueCreateInfos = &queues,
	                                   .enabledExtensionCount = 1,
	                                   .ppEnabledExtensionNames = device_names};
	const XrVulkanDeviceCreateInfoKHR xr_device = {.type = XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR,
	                                               .systemId = system,
	                                               .pfnGetInstanceProcAddr = vkGetInstanceProcAddr,
	                                               .vulkanPhysicalDevice = vk_gpu,
	                                               .vulkanCreateInfo = &device};
	CALL(xrCreateVulkanDeviceKHR, instance, &xr_device, &vk_device, &res);
	VK(res);
	vkGetDeviceQueue(vk_device, 0, 0, &vk_queue);
	const VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
	                                      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
	VK(vkCreateCommandPool(vk_device, &pool, NULL, &vk_pool));
}

static void
vk_layout(VkCommandBuffer commands, VkImage image, VkImageLayout from, VkImageLayout to)
{
	const VkImageMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
	                                      .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
	                                      .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
	                                      .oldLayout = from,
	                                      .newLayout = to,
	                                      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
	                                      .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
	                                      .image = image,
	                                      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
	vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
	                     NULL, 1, &barrier);
}

static VkCommandBuffer
vk_begin(struct eye *e, int slot)
{
	VK(vkWaitForFences(vk_device, 1, &e->fences[slot], VK_TRUE, UINT64_MAX));
	VK(vkResetFences(vk_device, 1, &e->fences[slot]));
	const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
	                                        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
	VK(vkBeginCommandBuffer(e->commands[slot], &begin));
	return e->commands[slot];
}

static void
vk_submit(struct eye *e, int slot)
{
	VK(vkEndCommandBuffer(e->commands[slot]));
	const VkSubmitInfo submit = {
	    .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &e->commands[slot]};
	VK(vkQueueSubmit(vk_queue, 1, &submit, e->fences[slot]));
}

// The picture that is copied, one colour, as large as an eye's.
static void
make_source(bool vulkan)
{
	const uint32_t w = eyes[0].width, h = eyes[0].height;
	if (!vulkan) {
		MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB
		                                                                             width:w
		                                                                            height:h
		                                                                         mipmapped:NO];
		d.storageMode = MTLStorageModePrivate;
		d.usage = MTLTextureUsageRenderTarget;
		source = [queue.device newTextureWithDescriptor:d];
		id<MTLCommandBuffer> commands = [queue commandBuffer];
		MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
		pass.colorAttachments[0].texture = source;
		pass.colorAttachments[0].loadAction = MTLLoadActionClear;
		pass.colorAttachments[0].storeAction = MTLStoreActionStore;
		pass.colorAttachments[0].clearColor = MTLClearColorMake(0.2, 0.5, 0.8, 1);
		[[commands renderCommandEncoderWithDescriptor:pass] endEncoding];
		[commands commit];
		return;
	}
	for (int i = 0; i < 2; i++) {
		const VkCommandBufferAllocateInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
		                                          .commandPool = vk_pool,
		                                          .commandBufferCount = SLOTS};
		VK(vkAllocateCommandBuffers(vk_device, &info, eyes[i].commands));
		for (int k = 0; k < SLOTS; k++) {
			const VkFenceCreateInfo fence = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
			VK(vkCreateFence(vk_device, &fence, NULL, &eyes[i].fences[k]));
		}
	}
	const VkImageCreateInfo info = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
	                                .imageType = VK_IMAGE_TYPE_2D,
	                                .format = VK_FORMAT_R8G8B8A8_SRGB,
	                                .extent = {w, h, 1},
	                                .mipLevels = 1,
	                                .arrayLayers = 1,
	                                .samples = VK_SAMPLE_COUNT_1_BIT,
	                                .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
	                                         VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
	VK(vkCreateImage(vk_device, &info, NULL, &vk_source));
	VkMemoryRequirements needs;
	vkGetImageMemoryRequirements(vk_device, vk_source, &needs);
	VkPhysicalDeviceMemoryProperties types;
	vkGetPhysicalDeviceMemoryProperties(vk_gpu, &types);
	uint32_t type = 0;
	while ((needs.memoryTypeBits >> type & 1) == 0 ||
	       (types.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0) {
		NEED(++type < types.memoryTypeCount, "no memory type");
	}
	const VkMemoryAllocateInfo memory = {
	    .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = needs.size, .memoryTypeIndex = type};
	VkDeviceMemory mem;
	VK(vkAllocateMemory(vk_device, &memory, NULL, &mem));
	VK(vkBindImageMemory(vk_device, vk_source, mem, 0));
	VkCommandBuffer commands = vk_begin(&eyes[0], 0);
	const VkClearColorValue colour = {.float32 = {0.2f, 0.5f, 0.8f, 1}};
	const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	vk_layout(commands, vk_source, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	vkCmdClearColorImage(commands, vk_source, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &colour, 1, &all);
	vk_layout(commands, vk_source, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
	vk_submit(&eyes[0], 0);
}

static void
draw(bool vulkan, struct eye *e, uint32_t image, int slot)
{
	if (!vulkan) {
		id<MTLCommandBuffer> commands = [queue commandBuffer];
		id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
		for (int i = 0; i < copies; i++) {
			[blit copyFromTexture:source toTexture:(__bridge id<MTLTexture>)e->metal[image].texture];
		}
		[blit endEncoding];
		[commands commit];
		return;
	}
	const VkImage target = e->vulkan[image].image;
	VkCommandBuffer commands = vk_begin(e, slot);
	const VkImageCopy whole = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
	                           .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
	                           .extent = {e->width, e->height, 1}};
	vk_layout(commands, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	for (int i = 0; i < copies; i++) {
		vkCmdCopyImage(commands, vk_source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target,
		               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &whole);
	}
	vk_layout(commands, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
	vk_submit(e, slot);
}

// Takes the next picture of an eye, waits for it, and draws in it. Returns which one it was.
static uint32_t
take(struct eye *e)
{
	uint32_t image = 0;
	CALL(xrAcquireSwapchainImage, e->chain, NULL, &image);
	const XrSwapchainImageWaitInfo wait = {.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION};
	CALL(xrWaitSwapchainImage, e->chain, &wait);
	return image;
}

// One more frame with the pictures released last, drawn or not. Returns its display time as the driver's log has it.
static long long
submit(XrSession session, XrSpace space, const XrCompositionLayerProjectionView *views)
{
	XrFrameState state = {.type = XR_TYPE_FRAME_STATE};
	CALL(xrWaitFrame, session, NULL, &state);
	CALL(xrBeginFrame, session, NULL);
	const XrCompositionLayerProjection projection = {
	    .type = XR_TYPE_COMPOSITION_LAYER_PROJECTION, .space = space, .viewCount = 2, .views = views};
	// The left eye's picture a second time in the same frame.
	const XrCompositionLayerQuad quad = {.type = XR_TYPE_COMPOSITION_LAYER_QUAD,
	                                     .space = space,
	                                     .subImage = views[0].subImage,
	                                     .pose = {{0, 0, 0, 1}, {0, 0, -2}},
	                                     .size = {0.5f, 0.5f}};
	const XrCompositionLayerBaseHeader *layers[] = {(const XrCompositionLayerBaseHeader *)&projection,
	                                                (const XrCompositionLayerBaseHeader *)&quad};
	const XrFrameEndInfo end = {.type = XR_TYPE_FRAME_END_INFO,
	                            .displayTime = state.predictedDisplayTime,
	                            .environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE,
	                            .layerCount = 2,
	                            .layers = layers};
	CALL(xrEndFrame, session, &end);
	struct timespec at;
	CALL(xrConvertTimeToTimespecTimeKHR, instance, state.predictedDisplayTime, &at);
	return at.tv_sec * 1000000000LL + at.tv_nsec;
}

static void
draw_unseen(bool vulkan, uint32_t images[2])
{
	static int slot = 0;
	slot = (slot + 1) % SLOTS;
	for (int i = 0; i < 2; i++) {
		images[i] = take(&eyes[i]);
		draw(vulkan, &eyes[i], images[i], slot);
		CALL(xrReleaseSwapchainImage, eyes[i].chain, NULL);
	}
}

/*
 * Frame X is shown twice without being drawn again and stays on the display, because this app then sends nothing for 60 ms or more.
 * Meanwhile it draws pictures without showing them; the driver has others to give, so that must not take long. Then it sends a
 * newer frame and draws on until it has X's pictures back. FILE gets X's two display times, when the app got the first of its
 * pictures, and when it sent the newer frame.
 */
static void
reuse_round(bool vulkan, XrSession session, XrSpace space, const XrCompositionLayerProjectionView *views, FILE *file)
{
	uint32_t shown[2], other[2];
	draw_unseen(vulkan, shown);
	const long long first = submit(session, space, views);
	const long long second = submit(session, space, views);
	usleep(60000);
	double back = 0;
	const double before = now_ms();
	for (uint32_t i = 0; i < 2 * image_count; i++) {
		draw_unseen(vulkan, other);
		if (back == 0 && (other[0] == shown[0] || other[1] == shown[1])) {
			back = now_ms();
		}
	}
	const double took = now_ms() - before;
	NEED(took < 200, "%u pictures that aren't shown took %.1f ms to get and draw", 2 * image_count, took);
	const double sent = now_ms();
	submit(session, space, views);
	for (uint32_t i = 0; back == 0; i++) {
		NEED(i < 100, "the driver keeps the picture");
		usleep(1000);
		draw_unseen(vulkan, other);
		if (other[0] == shown[0] || other[1] == shown[1]) {
			back = now_ms();
		}
	}
	fprintf(file, "%lld,%lld,%.0f,%.0f\n", first, second, back * 1e6, sent * 1e6);
	submit(session, space, views);
}

// The app takes every picture, also the one on the display, and sends no newer frame: the driver has to give it back after a while.
static void
take_all(void)
{
	const double before = now_ms();
	for (uint32_t i = 0; i < image_count; i++) {
		uint32_t image = 0;
		CALL(xrAcquireSwapchainImage, eyes[0].chain, NULL, &image);
	}
	for (uint32_t i = 0; i < image_count; i++) {
		const XrSwapchainImageWaitInfo wait = {.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO, .timeout = XR_INFINITE_DURATION};
		CALL(xrWaitSwapchainImage, eyes[0].chain, &wait);
		CALL(xrReleaseSwapchainImage, eyes[0].chain, NULL);
	}
	const double took = now_ms() - before;
	printf("asked for every picture, also the one on the display, without sending a newer one: got them after %.1f ms\n", took);
	NEED(took < 1000, "that is too long");
}

static int
compare(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y;
}

static void
print(const char *name, double *ms, int n)
{
	double sum = 0;
	for (int i = 0; i < n; i++) {
		sum += ms[i];
	}
	qsort(ms, (size_t)n, sizeof(*ms), compare);
	printf("%s=%.2f/%.2f/%.2f ", name, sum / n, ms[n / 2], ms[n * 99 / 100]);
}

int
main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	const bool reuse = argc == 7 && strcmp(argv[4], "reuse") == 0;
	NEED(argc == 5 || reuse, "usage: see the top of speed_app.m");
	const bool vulkan = strcmp(argv[2], "vulkan") == 0;
	copies = atoi(argv[3]);
	const double seconds = atof(argv[4]);
	int rounds = reuse ? atoi(argv[5]) : 0;
	FILE *file = reuse ? fopen(argv[6], "w") : NULL;
	NEED(!reuse || file != NULL, "can't write %s", argv[6]);
	static double handover[MAX_FRAMES], interval[MAX_FRAMES], thread[MAX_FRAMES];

	@autoreleasepool {
		const XrSystemId system = make_instance(
		    argv[1], "speed_app", vulkan ? XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME : XR_KHR_METAL_ENABLE_EXTENSION_NAME);
		XrGraphicsBindingMetalKHR metal = {.type = XR_TYPE_GRAPHICS_BINDING_METAL_KHR};
		XrGraphicsBindingVulkanKHR vk = {.type = XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
		if (vulkan) {
			vk_open(system);
			vk.instance = vk_instance;
			vk.physicalDevice = vk_gpu;
			vk.device = vk_device;
		} else {
			XrGraphicsRequirementsMetalKHR gpu = {.type = XR_TYPE_GRAPHICS_REQUIREMENTS_METAL_KHR};
			CALL(xrGetMetalGraphicsRequirementsKHR, instance, system, &gpu);
			queue = [(__bridge id<MTLDevice>)gpu.metalDevice newCommandQueue];
			metal.commandQueue = (__bridge void *)queue;
		}
		const XrSessionCreateInfo info = {.type = XR_TYPE_SESSION_CREATE_INFO,
		                                  .next = vulkan ? (const void *)&vk : (const void *)&metal,
		                                  .systemId = system};
		XrSession session = XR_NULL_HANDLE;
		CALL(xrCreateSession, instance, &info, &session);
		const XrReferenceSpaceCreateInfo view = {.type = XR_TYPE_REFERENCE_SPACE_CREATE_INFO,
		                                         .referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL,
		                                         .poseInReferenceSpace.orientation.w = 1};
		XrSpace space = XR_NULL_HANDLE;
		CALL(xrCreateReferenceSpace, session, &view, &space);
		XrViewConfigurationView sizes[2] = {{.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}, {.type = XR_TYPE_VIEW_CONFIGURATION_VIEW}};
		uint32_t n = 0;
		CALL(xrEnumerateViewConfigurationViews, instance, system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &n, sizes);
		for (int i = 0; i < 2; i++) {
			struct eye *e = &eyes[i];
			e->width = sizes[i].recommendedImageRectWidth;
			e->height = sizes[i].recommendedImageRectHeight;
			const XrSwapchainCreateInfo chain = {
			    .type = XR_TYPE_SWAPCHAIN_CREATE_INFO,
			    .usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
			                  XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT,
			    .format = vulkan ? (int64_t)VK_FORMAT_R8G8B8A8_SRGB : (int64_t)MTLPixelFormatRGBA8Unorm_sRGB,
			    .sampleCount = 1,
			    .width = e->width,
			    .height = e->height,
			    .faceCount = 1,
			    .arraySize = 1,
			    .mipCount = 1,
			};
			CALL(xrCreateSwapchain, session, &chain, &e->chain);
			for (int k = 0; k < 8; k++) {
				e->metal[k].type = XR_TYPE_SWAPCHAIN_IMAGE_METAL_KHR;
				e->vulkan[k].type = XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR;
			}
			CALL(xrEnumerateSwapchainImages, e->chain, 8, &n,
			     vulkan ? (XrSwapchainImageBaseHeader *)e->vulkan : (XrSwapchainImageBaseHeader *)e->metal);
			image_count = n;
		}
		make_source(vulkan);

		PFN_xrPollEvent poll = NULL;
		get(instance, "xrPollEvent", (PFN_xrVoidFunction *)&poll);
		bool running = false, leaving = false, over = false;
		int slot = 0, count = 0, skipped = 0;
		double begin = 0, cpu = 0, last = 0;
		while (!over) {
			@autoreleasepool {
				XrEventDataBuffer event = {.type = XR_TYPE_EVENT_DATA_BUFFER};
				while (poll(instance, &event) == XR_SUCCESS) {
					const XrSessionState state = ((const XrEventDataSessionStateChanged *)&event)->state;
					if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED && state == XR_SESSION_STATE_READY) {
						const XrSessionBeginInfo go = {
						    .type = XR_TYPE_SESSION_BEGIN_INFO,
						    .primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO};
						CALL(xrBeginSession, session, &go);
						running = true;
					} else if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED && state == XR_SESSION_STATE_STOPPING) {
						CALL(xrEndSession, session);
						over = true;
						// Nothing shows them any more: each picture comes back at once.
						for (int i = 0; reuse && i < 2 * (int)image_count; i++) {
							const double asked = now_ms();
							take(&eyes[i % 2]);
							const double took = now_ms() - asked;
							NEED(took < 50, "after the session's end a picture took %.1f ms", took);
							CALL(xrReleaseSwapchainImage, eyes[i % 2].chain, NULL);
						}
					}
					event = (XrEventDataBuffer){.type = XR_TYPE_EVENT_DATA_BUFFER};
				}
				if (!running || over) {
					usleep(1000);
					continue;
				}
				XrFrameState state = {.type = XR_TYPE_FRAME_STATE};
				CALL(xrWaitFrame, session, NULL, &state);
				const double woke = now_ms();
				CALL(xrBeginFrame, session, NULL);
				double held_up = 0, t;
				XrCompositionLayerProjectionView projected[2];
				if (state.shouldRender) {
					const XrViewLocateInfo locate = {.type = XR_TYPE_VIEW_LOCATE_INFO,
					                                 .viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
					                                 .displayTime = state.predictedDisplayTime,
					                                 .space = space};
					XrViewState view_state = {.type = XR_TYPE_VIEW_STATE};
					XrView views[2] = {{.type = XR_TYPE_VIEW}, {.type = XR_TYPE_VIEW}};
					CALL(xrLocateViews, session, &locate, &view_state, 2, &n, views);
					slot = (slot + 1) % SLOTS;
					for (int i = 0; i < 2; i++) {
						struct eye *e = &eyes[i];
						uint32_t image = 0;
						CALL(xrAcquireSwapchainImage, e->chain, NULL, &image);
						const XrSwapchainImageWaitInfo wait = {.type = XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO,
						                                       .timeout = XR_INFINITE_DURATION};
						CALL(xrWaitSwapchainImage, e->chain, &wait);
						draw(vulkan, e, image, slot);
						t = now_ms();
						CALL(xrReleaseSwapchainImage, e->chain, NULL);
						held_up += now_ms() - t;
						projected[i] = (XrCompositionLayerProjectionView){
						    .type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW,
						    .pose = views[i].pose,
						    .fov = views[i].fov,
						    .subImage = {.swapchain = e->chain,
						                 .imageRect.extent = {(int32_t)e->width, (int32_t)e->height}}};
					}
				}
				const XrCompositionLayerProjection projection = {
				    .type = XR_TYPE_COMPOSITION_LAYER_PROJECTION, .space = space, .viewCount = 2, .views = projected};
				const XrCompositionLayerBaseHeader *layers[] = {(const XrCompositionLayerBaseHeader *)&projection};
				const XrFrameEndInfo end = {.type = XR_TYPE_FRAME_END_INFO,
				                            .displayTime = state.predictedDisplayTime,
				                            .environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE,
				                            .layerCount = state.shouldRender ? 1 : 0,
				                            .layers = layers};
				t = now_ms();
				CALL(xrEndFrame, session, &end);
				const double done = now_ms();
				held_up += done - t;
				if (leaving || !state.shouldRender) {
					continue;
				}
				if (begin == 0) {
					begin = done;
				}
				if (reuse && done - begin > 1000) {
					reuse_round(vulkan, session, space, projected, file);
					if (--rounds == 0) {
						usleep(60000);
						take_all();
						fclose(file);
						CALL(xrRequestExitSession, session);
						leaving = true;
					}
					continue;
				}
				if (done - begin < 3000) {
					skipped++;
					cpu = cpu_ms();
					last = woke;
					continue;
				}
				if (count < MAX_FRAMES) {
					handover[count] = held_up;
					thread[count] = done - woke;
					interval[count++] = woke - last;
					last = woke;
				}
				if (done - begin > 3000 + seconds * 1e3) {
					printf("%d frames after the first %d: ", count, skipped);
					double all = 0;
					for (int i = 0; i < count; i++) {
						all += interval[i];
					}
					cpu = (cpu_ms() - cpu) / all * 100;
					print("handover", handover, count);
					print("thread", thread, count);
					print("frame", interval, count);
					printf("cpu=%.1f\n", cpu);
					CALL(xrRequestExitSession, session);
					leaving = true;
				}
			}
		}
		if (vulkan) {
			vkDeviceWaitIdle(vk_device);
		}
		CALL(xrDestroySession, session);
		// Vulkan's own things go with the process.
		CALL(xrDestroyInstance, instance);
	}
	return 0;
}
