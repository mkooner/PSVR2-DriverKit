// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
// Test for the Room View capture (trial targets/steamvr_psvr2/room_view_capture.c): draws with SteamVR's own
// tracked_camera_reprojection_vs/ps, constants in a mapped buffer bound with dynamic offsets, a mapped vertex buffer,
// known values; the capture's log must show them. Linked to libvulkan; run by capture_test.sh (as "vrcompositor").
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x)                                                                                                       \
	do {                                                                                                           \
		VkResult r_ = (x);                                                                                     \
		if (r_ != VK_SUCCESS) {                                                                                \
			fprintf(stderr, "%s failed: %d\n", #x, r_);                                                    \
			exit(1);                                                                                       \
		}                                                                                                      \
	} while (0)

static void *
slurp(const char *p, size_t *n)
{
	FILE *f = fopen(p, "rb");
	if (!f) {
		fprintf(stderr, "no %s\n", p);
		exit(1);
	}
	fseek(f, 0, SEEK_END);
	*n = (size_t)ftell(f);
	fseek(f, 0, SEEK_SET);
	void *b = malloc(*n);
	if (fread(b, 1, *n, f) != *n) {
		exit(1);
	}
	fclose(f);
	return b;
}

static uint32_t
mem_type(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want)
{
	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(pd, &mp);
	for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
		if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
			return i;
		}
	}
	exit(2);
}

static VkDeviceMemory
alloc_for(VkDevice d, VkPhysicalDevice pd, VkMemoryRequirements req, VkMemoryPropertyFlags want)
{
	VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size,
	                           mem_type(pd, req.memoryTypeBits, want)};
	VkDeviceMemory m;
	CHECK(vkAllocateMemory(d, &ai, NULL, &m));
	return m;
}

int
main(int argc, char **argv)
{
	if (argc < 2) {
		return 2;
	}
	const char *sdir = argv[1];
	VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "capture_test", 1, NULL, 0, VK_API_VERSION_1_1};
	VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
	VkInstance inst;
	CHECK(vkCreateInstance(&ici, NULL, &inst));
	uint32_t n = 1;
	VkPhysicalDevice pd;
	vkEnumeratePhysicalDevices(inst, &n, &pd);
	float prio = 1;
	VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio};
	VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL};
	VkDevice d;
	CHECK(vkCreateDevice(pd, &dci, NULL, &d));
	VkQueue q;
	vkGetDeviceQueue(d, 0, 0, &q);

	char p[1024];
	size_t vn, pn;
	snprintf(p, sizeof(p), "%s/tracked_camera_reprojection_vs.spv", sdir);
	void *vsb = slurp(p, &vn);
	snprintf(p, sizeof(p), "%s/tracked_camera_reprojection_ps.spv", sdir);
	void *psb = slurp(p, &pn);
	VkShaderModule vs, ps;
	VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, vn, vsb};
	CHECK(vkCreateShaderModule(d, &smi, NULL, &vs));
	smi.codeSize = pn;
	smi.pCode = psb;
	CHECK(vkCreateShaderModule(d, &smi, NULL, &ps));

	// Set 0: 0 vertex constants, 4 pixel constants (dynamic UBOs), 9 and 10 images, 25 sampler.
	VkDescriptorSetLayoutBinding b[5] = {
	    {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
	    {4, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
	    {9, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
	    {10, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
	    {25, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
	};
	VkDescriptorSetLayoutCreateInfo dli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 5, b};
	VkDescriptorSetLayout dsl;
	CHECK(vkCreateDescriptorSetLayout(d, &dli, NULL, &dsl));
	VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &dsl, 0, NULL};
	VkPipelineLayout pl;
	CHECK(vkCreatePipelineLayout(d, &pli, NULL, &pl));

	// Render target 64x64.
	VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
	                        {64, 64, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
	                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE,
	                        0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
	VkImage img, tex;
	CHECK(vkCreateImage(d, &ic, NULL, &img));
	CHECK(vkCreateImage(d, &ic, NULL, &tex));
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(d, img, &req);
	VkDeviceMemory im = alloc_for(d, pd, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	vkBindImageMemory(d, img, im, 0);
	vkGetImageMemoryRequirements(d, tex, &req);
	VkDeviceMemory tm = alloc_for(d, pd, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	vkBindImageMemory(d, tex, tm, 0);
	VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, img, VK_IMAGE_VIEW_TYPE_2D,
	                             VK_FORMAT_R8G8B8A8_UNORM, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
	VkImageView iv, tv;
	CHECK(vkCreateImageView(d, &vci, NULL, &iv));
	vci.image = tex;
	CHECK(vkCreateImageView(d, &vci, NULL, &tv));
	VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
	VkSampler smp;
	CHECK(vkCreateSampler(d, &sci, NULL, &smp));

	VkAttachmentDescription ad = {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
	                              VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
	                              VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
	                              VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkAttachmentReference ar = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription sd = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &ar, NULL, NULL, 0, NULL};
	VkRenderPassCreateInfo rpi = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &ad, 1, &sd, 0, NULL};
	VkRenderPass rp;
	CHECK(vkCreateRenderPass(d, &rpi, NULL, &rp));
	VkFramebufferCreateInfo fbi = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, rp, 1, &iv, 64, 64, 1};
	VkFramebuffer fb;
	CHECK(vkCreateFramebuffer(d, &fbi, NULL, &fb));

	VkPipelineShaderStageCreateInfo st[2] = {
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "VS_MAIN", NULL},
	    {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps, "PS_MAIN",
	     NULL}};
	VkVertexInputBindingDescription vb = {0, 20, VK_VERTEX_INPUT_RATE_VERTEX};
	VkVertexInputAttributeDescription va[2] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
	                                           {1, 0, VK_FORMAT_R32G32_SFLOAT, 12}};
	VkPipelineVertexInputStateCreateInfo vis = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1,
	                                            &vb, 2, va};
	VkPipelineInputAssemblyStateCreateInfo ias = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0,
	                                              VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
	VkViewport vp = {0, 0, 64, 64, 0, 1};
	VkRect2D sc = {{0, 0}, {64, 64}};
	VkPipelineViewportStateCreateInfo vps = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp,
	                                         1, &sc};
	VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	rs.lineWidth = 1;
	VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineColorBlendAttachmentState cba = {0};
	cba.colorWriteMask = 0xf;
	VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	cbs.attachmentCount = 1;
	cbs.pAttachments = &cba;
	VkGraphicsPipelineCreateInfo gpi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	gpi.stageCount = 2;
	gpi.pStages = st;
	gpi.pVertexInputState = &vis;
	gpi.pInputAssemblyState = &ias;
	gpi.pViewportState = &vps;
	gpi.pRasterizationState = &rs;
	gpi.pMultisampleState = &ms;
	gpi.pColorBlendState = &cbs;
	gpi.layout = pl;
	gpi.renderPass = rp;
	VkPipeline pipe;
	CHECK(vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));

	// Constants: a mapped ring buffer, the block at offset 512 (vertex) and 1024 (pixel), dynamic offsets.
	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 4096, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
	                          VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
	VkBuffer ub, vbuf;
	CHECK(vkCreateBuffer(d, &bci, NULL, &ub));
	vkGetBufferMemoryRequirements(d, ub, &req);
	VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	VkDeviceMemory um = alloc_for(d, pd, req, hv);
	vkBindBufferMemory(d, ub, um, 0);
	float *u;
	CHECK(vkMapMemory(d, um, 0, VK_WHOLE_SIZE, 0, (void **)&u));
	memset(u, 0, 4096);
	for (int i = 0; i < 97; i++) {
		u[128 + i] = 1000.0f + i; // vertex block at 512: 1000, 1001, ...
		u[256 + i] = 2000.0f + i; // pixel block at 1024: 2000, 2001, ...
	}
	bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
	CHECK(vkCreateBuffer(d, &bci, NULL, &vbuf));
	vkGetBufferMemoryRequirements(d, vbuf, &req);
	VkDeviceMemory vm = alloc_for(d, pd, req, hv);
	vkBindBufferMemory(d, vbuf, vm, 0);
	float *v;
	CHECK(vkMapMemory(d, vm, 0, VK_WHOLE_SIZE, 0, (void **)&v));
	const float tri[15] = {-1.5f, 1.25f, -2.0f, 0, 0, 0.5f, 1.0f, -2.0f, 1, 0, 0.0f, 0.0f, -2.0f, 0, 1};
	memcpy(v, tri, sizeof(tri));

	VkDescriptorPoolSize ps_[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2},
	                               {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2},
	                               {VK_DESCRIPTOR_TYPE_SAMPLER, 1}};
	VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 3, ps_};
	VkDescriptorPool dp;
	CHECK(vkCreateDescriptorPool(d, &dpi, NULL, &dp));
	VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dsl};
	VkDescriptorSet ds;
	CHECK(vkAllocateDescriptorSets(d, &dai, &ds));
	VkDescriptorBufferInfo dbi = {ub, 0, 400};
	VkDescriptorImageInfo dii = {VK_NULL_HANDLE, tv, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
	VkDescriptorImageInfo dsi = {smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
	VkWriteDescriptorSet w[5] = {
	    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, NULL, &dbi,
	     NULL},
	    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 4, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, NULL, &dbi,
	     NULL},
	    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 9, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &dii, NULL, NULL},
	    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 10, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &dii, NULL, NULL},
	    {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, ds, 25, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &dsi, NULL, NULL},
	};
	vkUpdateDescriptorSets(d, 5, w, 0, NULL);

	VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0};
	VkCommandPool cp;
	CHECK(vkCreateCommandPool(d, &cpi, NULL, &cp));
	VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp,
	                                   VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
	VkCommandBuffer cb;
	CHECK(vkAllocateCommandBuffers(d, &cai, &cb));
	VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	CHECK(vkBeginCommandBuffer(cb, &cbi));
	VkImageMemoryBarrier imb = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_SHADER_READ_BIT,
	                            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	                            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, tex,
	                            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
	vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0,
	                     NULL, 1, &imb);
	VkClearValue cv = {{{0, 0, 0, 0}}};
	VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, rp, fb, {{0, 0}, {64, 64}}, 1, &cv};
	vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
	const uint32_t dyn[2] = {512, 1024};
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 2, dyn);
	VkDeviceSize zero = 0;
	vkCmdBindVertexBuffers(cb, 0, 1, &vbuf, &zero);
	vkCmdDraw(cb, 3, 1, 0, 0);
	vkCmdEndRenderPass(cb);
	// As SteamVR does: the constants rewritten with vkCmdUpdateBuffer before each draw (non-dynamic offset 0).
	static float upd[2][100];
	for (int k = 0; k < 2; k++) {
		for (int i = 0; i < 100; i++) {
			upd[k][i] = (k == 0 ? 3000.0f : 4000.0f) + i;
		}
	}
	for (int k = 0; k < 2; k++) {
		vkCmdUpdateBuffer(cb, ub, 2048, 400, upd[k]);
		VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
		                      VK_ACCESS_UNIFORM_READ_BIT};
		vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1, &mb, 0,
		                     NULL, 0, NULL);
		VkRenderPassBeginInfo rb2 = rbi;
		vkCmdBeginRenderPass(cb, &rb2, VK_SUBPASS_CONTENTS_INLINE);
		vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
		const uint32_t dyn2[2] = {2048, 2048};
		vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 2, dyn2);
		vkCmdBindVertexBuffers(cb, 0, 1, &vbuf, &zero);
		vkCmdDraw(cb, 3, 1, 0, 0);
		vkCmdEndRenderPass(cb);
	}
	CHECK(vkEndCommandBuffer(cb));
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
	CHECK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
	CHECK(vkQueueWaitIdle(q));
	vkDeviceWaitIdle(d);
	vkDestroyDevice(d, NULL);
	vkDestroyInstance(inst, NULL);
	printf("drew\n");
	return 0;
}
