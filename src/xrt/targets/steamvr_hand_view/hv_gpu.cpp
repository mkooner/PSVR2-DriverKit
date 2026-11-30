// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
#include "hv_gpu.hpp"

#include "shaders/hand.vert.h"
#include "shaders/hand.frag.h"

#include <cstddef>
#include <cstring>

namespace hv {

namespace {
constexpr float kOutlineM = 0.0011f;

struct Push
{
	float clip[16];
	float eye[4], color[4], look[4], glow[4];
};
static_assert(sizeof(Push) == 128); // what every Vulkan GPU has

std::vector<const char *>
names(const std::vector<std::string> &list)
{
	std::vector<const char *> out;
	for (const std::string &s : list) {
		out.push_back(s.c_str());
	}
	return out;
}
} // namespace

#define VK(call)                                                                                                       \
	do {                                                                                                           \
		const VkResult vk_result = call;                                                                       \
		if (vk_result != VK_SUCCESS) {                                                                         \
			return fail(#call, vk_result);                                                                 \
		}                                                                                                      \
	} while (0)

bool
Gpu::fail(const char *what, VkResult r)
{
	error = std::string(what).substr(0, 60) + " (" + std::to_string((int)r) + ")";
	return false;
}

int
Gpu::memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const
{
	VkPhysicalDeviceMemoryProperties m;
	vkGetPhysicalDeviceMemoryProperties(physical, &m);
	for (uint32_t i = 0; i < m.memoryTypeCount; i++) {
		if ((bits & (1u << i)) && (m.memoryTypes[i].propertyFlags & flags) == flags) {
			return (int)i;
		}
	}
	return -1;
}

bool
Gpu::makeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer &out)
{
	VkBufferCreateInfo b = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	b.size = size;
	b.usage = usage;
	VK(vkCreateBuffer(device, &b, nullptr, &out.buffer));
	VkMemoryRequirements need;
	vkGetBufferMemoryRequirements(device, out.buffer, &need);
	const int type = memoryType(need.memoryTypeBits,
	                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (type < 0) {
		return fail("no host memory");
	}
	VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	a.allocationSize = need.size;
	a.memoryTypeIndex = (uint32_t)type;
	VK(vkAllocateMemory(device, &a, nullptr, &out.memory));
	VK(vkBindBufferMemory(device, out.buffer, out.memory, 0));
	VK(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.map));
	return true;
}

bool
Gpu::makeTarget(VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples, VkImageAspectFlags aspect,
                Target &out)
{
	VkImageCreateInfo i = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	i.imageType = VK_IMAGE_TYPE_2D;
	i.format = format;
	i.extent = {m_px * 2, m_px, 1};
	i.mipLevels = i.arrayLayers = 1;
	i.samples = samples;
	i.usage = usage;
	VK(vkCreateImage(device, &i, nullptr, &out.image));
	VkMemoryRequirements need;
	vkGetImageMemoryRequirements(device, out.image, &need);
	const int type = memoryType(need.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (type < 0) {
		return fail("no device memory");
	}
	VkMemoryAllocateInfo a = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	a.allocationSize = need.size;
	a.memoryTypeIndex = (uint32_t)type;
	VK(vkAllocateMemory(device, &a, nullptr, &out.memory));
	VK(vkBindImageMemory(device, out.image, out.memory, 0));
	VkImageViewCreateInfo v = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
	v.image = out.image;
	v.viewType = VK_IMAGE_VIEW_TYPE_2D;
	v.format = format;
	v.subresourceRange = {aspect, 0, 1, 0, 1};
	VK(vkCreateImageView(device, &v, nullptr, &out.view));
	return true;
}

void
Gpu::drop(Target &t)
{
	vkDestroyImageView(device, t.view, nullptr);
	vkDestroyImage(device, t.image, nullptr);
	vkFreeMemory(device, t.memory, nullptr);
	t = {};
}

void
Gpu::dropSized()
{
	vkDeviceWaitIdle(device);
	for (auto &hand : m_frames) {
		for (Frame &f : hand) {
			vkDestroyFramebuffer(device, f.framebuffer, nullptr);
			f.framebuffer = VK_NULL_HANDLE;
			drop(f.color);
			drop(f.multi);
			drop(f.depth);
			f.used = false;
		}
	}
	vkDestroyPipeline(device, m_pipeline, nullptr);
	vkDestroyPipeline(device, m_outline, nullptr);
	m_outline = VK_NULL_HANDLE;
	vkDestroyRenderPass(device, m_pass, nullptr);
	m_pipeline = VK_NULL_HANDLE;
	m_pass = VK_NULL_HANDLE;
}

Gpu::~Gpu()
{
	if (device != VK_NULL_HANDLE) {
		dropSized();
		for (auto &hand : m_frames) {
			for (Frame &f : hand) {
				vkDestroyFence(device, f.fence, nullptr);
				vkDestroyBuffer(device, f.bones.buffer, nullptr);
				vkFreeMemory(device, f.bones.memory, nullptr);
			}
		}
		for (Buffer *b : {&m_vertices[0], &m_vertices[1], &m_indices[0], &m_indices[1]}) {
			vkDestroyBuffer(device, b->buffer, nullptr);
			vkFreeMemory(device, b->memory, nullptr);
		}
		vkDestroyShaderModule(device, m_vert, nullptr);
		vkDestroyShaderModule(device, m_frag, nullptr);
		vkDestroyQueryPool(device, m_times, nullptr);
		vkDestroyPipelineLayout(device, m_layout, nullptr);
		vkDestroyDescriptorPool(device, m_sets, nullptr);
		vkDestroyDescriptorSetLayout(device, m_set_layout, nullptr);
		vkDestroyCommandPool(device, m_pool, nullptr);
		vkDestroyDevice(device, nullptr);
	}
	if (instance != VK_NULL_HANDLE) {
		vkDestroyInstance(instance, nullptr);
	}
}

bool
Gpu::init(const Wants &wants)
{
	VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.pApplicationName = "psvr2-hand-view";
	app.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo ic = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	ic.pApplicationInfo = &app;
	const std::vector<const char *> ie = names(wants.instance_extensions);
	ic.enabledExtensionCount = (uint32_t)ie.size();
	ic.ppEnabledExtensionNames = ie.data();
	VK(vkCreateInstance(&ic, nullptr, &instance));

	physical = wants.device ? wants.device(instance) : VK_NULL_HANDLE;
	if (physical == VK_NULL_HANDLE) {
		uint32_t n = 0;
		vkEnumeratePhysicalDevices(instance, &n, nullptr);
		std::vector<VkPhysicalDevice> all(n);
		vkEnumeratePhysicalDevices(instance, &n, all.data());
		for (VkPhysicalDevice d : all) {
			VkPhysicalDeviceProperties p;
			vkGetPhysicalDeviceProperties(d, &p);
			if (physical == VK_NULL_HANDLE || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
				physical = d;
			}
			if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
				break;
			}
		}
	}
	if (physical == VK_NULL_HANDLE) {
		return fail("no GPU");
	}
	VkPhysicalDeviceProperties props;
	vkGetPhysicalDeviceProperties(physical, &props);
	name = props.deviceName;
	m_tick_ns = props.limits.timestampPeriod;

	uint32_t n = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
	std::vector<VkQueueFamilyProperties> families(n);
	vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, families.data());
	for (family = 0; family < n && !(families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT);) {
		family++;
	}
	if (family == n) {
		return fail("no graphics queue");
	}
	if (families[family].timestampValidBits == 0) {
		m_tick_ns = 0;
	}
	const float priority = 1;
	VkDeviceQueueCreateInfo qc = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
	qc.queueFamilyIndex = family;
	qc.queueCount = 1;
	qc.pQueuePriorities = &priority;
	const std::vector<std::string> list =
	    wants.device_extensions ? wants.device_extensions(physical) : std::vector<std::string>{};
	const std::vector<const char *> de = names(list);
	VkDeviceCreateInfo dc = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
	dc.queueCreateInfoCount = 1;
	dc.pQueueCreateInfos = &qc;
	dc.enabledExtensionCount = (uint32_t)de.size();
	dc.ppEnabledExtensionNames = de.data();
	VK(vkCreateDevice(physical, &dc, nullptr, &device));
	vkGetDeviceQueue(device, family, 0, &queue);

	VkFormatProperties fp;
	vkGetPhysicalDeviceFormatProperties(physical, m_depth, &fp);
	if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
		m_depth = VK_FORMAT_D16_UNORM;
	}

	VkCommandPoolCreateInfo pc = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pc.queueFamilyIndex = family;
	VK(vkCreateCommandPool(device, &pc, nullptr, &m_pool));
	VkDescriptorSetLayoutBinding bind = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
	VkDescriptorSetLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
	lc.bindingCount = 1;
	lc.pBindings = &bind;
	VK(vkCreateDescriptorSetLayout(device, &lc, nullptr, &m_set_layout));
	VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2 * kRing};
	VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
	dp.maxSets = 2 * kRing;
	dp.poolSizeCount = 1;
	dp.pPoolSizes = &ps;
	VK(vkCreateDescriptorPool(device, &dp, nullptr, &m_sets));
	VkPushConstantRange range = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
	VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	pl.setLayoutCount = 1;
	pl.pSetLayouts = &m_set_layout;
	pl.pushConstantRangeCount = 1;
	pl.pPushConstantRanges = &range;
	VK(vkCreatePipelineLayout(device, &pl, nullptr, &m_layout));
	if (m_tick_ns > 0) {
		VkQueryPoolCreateInfo q = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
		q.queryType = VK_QUERY_TYPE_TIMESTAMP;
		q.queryCount = 2 * kRing * 2;
		VK(vkCreateQueryPool(device, &q, nullptr, &m_times));
	}
	VkShaderModuleCreateInfo sc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	sc.codeSize = sizeof(shaders_hand_vert);
	sc.pCode = shaders_hand_vert;
	VK(vkCreateShaderModule(device, &sc, nullptr, &m_vert));
	sc.codeSize = sizeof(shaders_hand_frag);
	sc.pCode = shaders_hand_frag;
	VK(vkCreateShaderModule(device, &sc, nullptr, &m_frag));

	for (int hand = 0; hand < 2; hand++) {
		const Mesh mesh = buildMesh(hand == 0);
		const size_t vb = mesh.vertices.size() * sizeof(Vertex), ib = mesh.indices.size() * sizeof(uint32_t);
		if (!makeBuffer(vb, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, m_vertices[hand]) ||
		    !makeBuffer(ib, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, m_indices[hand])) {
			return false;
		}
		std::memcpy(m_vertices[hand].map, mesh.vertices.data(), vb);
		std::memcpy(m_indices[hand].map, mesh.indices.data(), ib);
		m_count[hand] = (uint32_t)mesh.indices.size();
		for (Frame &f : m_frames[hand]) {
			if (!makeBuffer(sizeof(Bone) * kBones, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, f.bones)) {
				return false;
			}
			VkDescriptorSetAllocateInfo sa = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
			sa.descriptorPool = m_sets;
			sa.descriptorSetCount = 1;
			sa.pSetLayouts = &m_set_layout;
			VK(vkAllocateDescriptorSets(device, &sa, &f.set));
			VkDescriptorBufferInfo bi = {f.bones.buffer, 0, VK_WHOLE_SIZE};
			VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
			w.dstSet = f.set;
			w.descriptorCount = 1;
			w.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
			w.pBufferInfo = &bi;
			vkUpdateDescriptorSets(device, 1, &w, 0, nullptr);
			VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
			ca.commandPool = m_pool;
			ca.commandBufferCount = 1;
			VK(vkAllocateCommandBuffers(device, &ca, &f.cmd));
			VkFenceCreateInfo fc = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
			VK(vkCreateFence(device, &fc, nullptr, &f.fence));
		}
	}
	return true;
}

bool
Gpu::setQuality(int px, int samples)
{
	dropSized();
	m_px = (uint32_t)px;
	VkPhysicalDeviceProperties p;
	vkGetPhysicalDeviceProperties(physical, &p);
	const VkSampleCountFlags can = p.limits.framebufferColorSampleCounts & p.limits.framebufferDepthSampleCounts;
	m_samples = samples >= 4 && (can & VK_SAMPLE_COUNT_4_BIT) ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
	const bool multi = m_samples != VK_SAMPLE_COUNT_1_BIT;
	const VkImageUsageFlags shared =
	    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

	VkAttachmentDescription at[3] = {};
	at[0].format = kFormat;
	at[0].samples = m_samples;
	at[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	at[0].storeOp = multi ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
	at[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	at[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	at[0].finalLayout = multi ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	at[1] = at[0];
	at[1].format = m_depth;
	at[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	at[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	at[2] = at[0];
	at[2].samples = VK_SAMPLE_COUNT_1_BIT;
	at[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	at[2].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	at[2].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	VkAttachmentReference color = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkAttachmentReference depth = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
	VkAttachmentReference resolve = {2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkSubpassDescription sub = {};
	sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sub.colorAttachmentCount = 1;
	sub.pColorAttachments = &color;
	sub.pResolveAttachments = multi ? &resolve : nullptr;
	sub.pDepthStencilAttachment = &depth;
	// Before: SteamVR's copy of the last use of this image. After: its copy of this one.
	VkSubpassDependency dep[2] = {};
	dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dep[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	dep[0].dstStageMask =
	    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
	dep[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
	dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
	VkRenderPassCreateInfo rp = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	rp.attachmentCount = multi ? 3 : 2;
	rp.pAttachments = at;
	rp.subpassCount = 1;
	rp.pSubpasses = &sub;
	rp.dependencyCount = 2;
	rp.pDependencies = dep;
	VK(vkCreateRenderPass(device, &rp, nullptr, &m_pass));
	if (!makePipeline()) {
		return false;
	}
	for (auto &hand : m_frames) {
		for (Frame &f : hand) {
			if (!makeTarget(kFormat, shared, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_ASPECT_COLOR_BIT, f.color) ||
			    !makeTarget(m_depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, m_samples,
			                VK_IMAGE_ASPECT_DEPTH_BIT, f.depth) ||
			    (multi && !makeTarget(kFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, m_samples,
			                          VK_IMAGE_ASPECT_COLOR_BIT, f.multi))) {
				return false;
			}
			const VkImageView views[3] = {multi ? f.multi.view : f.color.view, f.depth.view, f.color.view};
			VkFramebufferCreateInfo fb = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
			fb.renderPass = m_pass;
			fb.attachmentCount = rp.attachmentCount;
			fb.pAttachments = views;
			fb.width = m_px * 2;
			fb.height = m_px;
			fb.layers = 1;
			VK(vkCreateFramebuffer(device, &fb, nullptr, &f.framebuffer));
		}
	}
	return true;
}

bool
Gpu::makePipeline()
{
	VkPipelineShaderStageCreateInfo stage[2] = {};
	for (int i = 0; i < 2; i++) {
		stage[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stage[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
		stage[i].module = i == 0 ? m_vert : m_frag;
		stage[i].pName = "main";
	}
	VkVertexInputBindingDescription vb = {0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
	const VkVertexInputAttributeDescription va[5] = {
	    {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, pos)},
	    {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
	    {2, 0, VK_FORMAT_R8G8B8A8_UINT, offsetof(Vertex, bone)},
	    {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, weight)},
	    {4, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, fade)},
	};
	VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	vi.vertexBindingDescriptionCount = 1;
	vi.pVertexBindingDescriptions = &vb;
	vi.vertexAttributeDescriptionCount = 5;
	vi.pVertexAttributeDescriptions = va;
	VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	vs.viewportCount = vs.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	rs.cullMode = VK_CULL_MODE_BACK_BIT;
	rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; // the clip space has y down, as Vulkan's
	rs.lineWidth = 1;
	VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	ms.rasterizationSamples = m_samples;
	// Only the surface nearest the eye, so a translucent hand doesn't show its own inside.
	VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
	ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;
	ds.depthCompareOp = VK_COMPARE_OP_LESS;
	VkPipelineColorBlendAttachmentState ba = {};
	ba.colorWriteMask = 0xf;
	VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	cb.attachmentCount = 1;
	cb.pAttachments = &ba;
	const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
	VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
	dy.dynamicStateCount = 2;
	dy.pDynamicStates = dyn;
	VkGraphicsPipelineCreateInfo gp = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	gp.stageCount = 2;
	gp.pStages = stage;
	gp.pVertexInputState = &vi;
	gp.pInputAssemblyState = &ia;
	gp.pViewportState = &vs;
	gp.pRasterizationState = &rs;
	gp.pMultisampleState = &ms;
	gp.pDepthStencilState = &ds;
	gp.pColorBlendState = &cb;
	gp.pDynamicState = &dy;
	gp.layout = m_layout;
	gp.renderPass = m_pass;
	VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gp, nullptr, &m_pipeline));
	rs.cullMode = VK_CULL_MODE_FRONT_BIT;
	VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gp, nullptr, &m_outline));
	return true;
}

bool
Gpu::draw(int hand, const Bone bones[kBones], const float clip[2][16], const V eye[2], const Look &look, Image &out)
{
	const int i = m_next[hand];
	m_next[hand] = (i + 1) % kRing;
	Frame &f = m_frames[hand][i];
	const uint32_t query = (uint32_t)(hand * kRing + i) * 2;
	if (f.used) {
		VK(vkWaitForFences(device, 1, &f.fence, VK_TRUE, 1000000000ull));
		uint64_t t[2];
		if (m_times != VK_NULL_HANDLE && vkGetQueryPoolResults(device, m_times, query, 2, sizeof(t), t, 8,
		                                                       VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
			m_gpu_ms = (float)(t[1] - t[0]) * m_tick_ns * 1e-6f;
		}
		VK(vkResetFences(device, 1, &f.fence));
		f.used = false;
	}
	std::memcpy(f.bones.map, bones, sizeof(Bone) * kBones);

	VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	VK(vkBeginCommandBuffer(f.cmd, &begin));
	if (m_times != VK_NULL_HANDLE) {
		vkCmdResetQueryPool(f.cmd, m_times, query, 2);
		vkCmdWriteTimestamp(f.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_times, query);
	}
	VkClearValue clear[3] = {};
	clear[1].depthStencil.depth = 1;
	VkRenderPassBeginInfo rb = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	rb.renderPass = m_pass;
	rb.framebuffer = f.framebuffer;
	rb.renderArea.extent = {m_px * 2, m_px};
	rb.clearValueCount = 3;
	rb.pClearValues = clear;
	vkCmdBeginRenderPass(f.cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
	vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_layout, 0, 1, &f.set, 0, nullptr);
	const VkDeviceSize zero = 0;
	vkCmdBindVertexBuffers(f.cmd, 0, 1, &m_vertices[hand].buffer, &zero);
	vkCmdBindIndexBuffer(f.cmd, m_indices[hand].buffer, 0, VK_INDEX_TYPE_UINT32);
	for (int e = 0; e < 2; e++) {
		const VkViewport vp = {(float)(e * (int)m_px), 0, (float)m_px, (float)m_px, 0, 1};
		const VkRect2D sc = {{e * (int)m_px, 0}, {m_px, m_px}};
		vkCmdSetViewport(f.cmd, 0, 1, &vp);
		vkCmdSetScissor(f.cmd, 0, 1, &sc);
		Push p = {};
		std::memcpy(p.clip, clip[e], sizeof(p.clip));
		p.eye[0] = eye[e].x, p.eye[1] = eye[e].y, p.eye[2] = eye[e].z;
		p.color[0] = look.rgb[0], p.color[1] = look.rgb[1], p.color[2] = look.rgb[2], p.color[3] = look.shown;
		p.look[0] = look.opacity, p.look[1] = look.tips ? 1.0f : 0.0f, p.look[2] = look.wrist ? 1.0f : 0.0f;
		p.look[3] = (float)look.style;
		std::memcpy(p.glow, look.glow, sizeof(p.glow));
		if (look.style == 2) {
			// The back of a slightly larger hand: seen only around the hand itself, the same width everywhere.
			p.eye[3] = kOutlineM;
			vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_outline);
			vkCmdPushConstants(f.cmd, m_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
			                   sizeof(p), &p);
			vkCmdDrawIndexed(f.cmd, m_count[hand], 1, 0, 0, 0);
			vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
			p.eye[3] = 0;
		}
		vkCmdPushConstants(f.cmd, m_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(p), &p);
		vkCmdDrawIndexed(f.cmd, m_count[hand], 1, 0, 0, 0);
	}
	vkCmdEndRenderPass(f.cmd);
	if (m_times != VK_NULL_HANDLE) {
		vkCmdWriteTimestamp(f.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_times, query + 1);
	}
	VK(vkEndCommandBuffer(f.cmd));
	VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	s.commandBufferCount = 1;
	s.pCommandBuffers = &f.cmd;
	VK(vkQueueSubmit(queue, 1, &s, f.fence));
	f.used = true;
	out = {f.color.image, m_px * 2, m_px};
	return true;
}

bool
Gpu::read(int hand, std::vector<uint8_t> &rgba)
{
	Frame &f = m_frames[hand][(m_next[hand] + kRing - 1) % kRing];
	const VkDeviceSize bytes = (VkDeviceSize)m_px * 2 * m_px * 4;
	Buffer b;
	if (!makeBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, b)) {
		return false;
	}
	VkCommandBuffer cmd;
	VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	ca.commandPool = m_pool;
	ca.commandBufferCount = 1;
	VK(vkAllocateCommandBuffers(device, &ca, &cmd));
	VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	VK(vkBeginCommandBuffer(cmd, &begin));
	VkBufferImageCopy c = {};
	c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	c.imageExtent = {m_px * 2, m_px, 1};
	vkCmdCopyImageToBuffer(cmd, f.color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.buffer, 1, &c);
	VK(vkEndCommandBuffer(cmd));
	VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	s.commandBufferCount = 1;
	s.pCommandBuffers = &cmd;
	VK(vkQueueSubmit(queue, 1, &s, VK_NULL_HANDLE));
	VK(vkQueueWaitIdle(queue));
	rgba.resize((size_t)bytes);
	std::memcpy(rgba.data(), b.map, rgba.size());
	vkFreeCommandBuffers(device, m_pool, 1, &cmd);
	vkDestroyBuffer(device, b.buffer, nullptr);
	vkFreeMemory(device, b.memory, nullptr);
	return true;
}

} // namespace hv
