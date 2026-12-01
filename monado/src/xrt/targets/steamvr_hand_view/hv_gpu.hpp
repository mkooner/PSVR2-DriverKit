// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Draws the hands with Vulkan, each into a texture with the left eye's half and the right eye's.
 */
#pragma once

#include "hv_model.hpp"
#include "hv_model_file.hpp"

#include <vulkan/vulkan.h>

#include <functional>
#include <string>
#include <vector>

namespace hv {

struct Look
{
	float rgb[3];
	float opacity; //!< the hand's own
	float shown;   //!< 0 to 1: coming and going
	bool tips, wrist;
	float glow[4]; //!< the fingertips' signal: color, strength
	int style; //!< its place in kProfiles (hv_config.hpp); 2 shadow and 7 ink have an outline
};

class Gpu
{
public:
	struct Wants
	{
		std::vector<std::string> instance_extensions;
		//! SteamVR's GPU and the extensions it needs on it; unset: any GPU, none.
		std::function<VkPhysicalDevice(VkInstance)> device;
		std::function<std::vector<std::string>(VkPhysicalDevice)> device_extensions;
	};
	struct Image
	{
		VkImage image;
		uint32_t width, height;
	};

	~Gpu();
	bool init(const Wants &wants);
	//! (Re)makes the textures; false: no memory.
	bool setQuality(int px, int samples);
	//! Draws one hand; the image is in TRANSFER_SRC_OPTIMAL after it. Doesn't wait for the GPU. False: the GPU is gone.
	bool draw(int hand, const Bone bones[kBones], const float clip[2][16], const V eye[2], const Look &look, Image &out);
	//! A hand's controller, before @ref setQuality. @p rgba: its picture, w x h.
	bool setModel(int hand, const ModelMesh &mesh, const uint8_t *rgba, uint32_t w, uint32_t h);
	bool hasModel(int hand) const { return m_models[hand].count != 0; }
	//! As @ref draw: the controller, standing at @p pos turned by @p turned. @p up: the world's, for the light.
	bool drawModel(int hand, const M3 &turned, V pos, const float clip[2][16], const V eye[2], V up, float shown,
	               Image &out);
	//! What was last drawn for @p hand, RGBA (the snapshot and the tests). Waits.
	bool read(int hand, std::vector<uint8_t> &rgba);
	//! Milliseconds the GPU took over the last draw known to be done; < 0: not known.
	float gpuMs() const { return m_gpu_ms; }
	std::string error, name;
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice physical = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	uint32_t family = 0;
	static constexpr VkFormat kFormat = VK_FORMAT_R8G8B8A8_UNORM;

private:
	static constexpr int kRing = 3;
	struct Buffer
	{
		VkBuffer buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		void *map = nullptr;
	};
	struct Target
	{
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
	};
	struct Frame
	{
		Target color, multi, depth;
		VkFramebuffer framebuffer = VK_NULL_HANDLE;
		Buffer bones;
		VkDescriptorSet set = VK_NULL_HANDLE;
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		VkFence fence = VK_NULL_HANDLE;
		bool used = false;
	};

	struct Model
	{
		Buffer vertices, indices;
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		VkDescriptorSet set = VK_NULL_HANDLE;
		uint32_t count = 0;
	};

	bool fail(const char *what, VkResult r = VK_SUCCESS);
	int memoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
	bool makeBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Buffer &out);
	bool makeTarget(VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples, VkImageAspectFlags aspect,
	                Target &out);
	void drop(Target &t);
	void dropSized();
	bool makePipeline();
	bool makeModelLayout();
	bool makeModelPipeline();
	//! On the GPU's own memory: a controller has far more vertices than a hand, read for both eyes every refresh.
	bool makeStatic(const void *data, VkDeviceSize size, VkBufferUsageFlags usage, Buffer &out);
	bool runNow(const std::function<void(VkCommandBuffer)> &record);
	//! The next frame of @p hand, its last use over, its commands begun and the render pass open.
	bool begin(int hand, Frame *&f, uint32_t &query);
	bool end(Frame &f, uint32_t query, Image &out);

	VkCommandPool m_pool = VK_NULL_HANDLE;
	VkDescriptorPool m_sets = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_set_layout = VK_NULL_HANDLE;
	VkPipelineLayout m_layout = VK_NULL_HANDLE;
	VkQueryPool m_times = VK_NULL_HANDLE;
	VkShaderModule m_vert = VK_NULL_HANDLE, m_frag = VK_NULL_HANDLE;
	VkRenderPass m_pass = VK_NULL_HANDLE;
	VkPipeline m_pipeline = VK_NULL_HANDLE, m_outline = VK_NULL_HANDLE;
	VkFormat m_depth = VK_FORMAT_D32_SFLOAT;
	VkSampleCountFlagBits m_samples = VK_SAMPLE_COUNT_1_BIT;
	Buffer m_vertices[2], m_indices[2];
	uint32_t m_count[2] = {};
	Model m_models[2];
	VkSampler m_sampler = VK_NULL_HANDLE;
	VkDescriptorPool m_model_sets = VK_NULL_HANDLE;
	VkDescriptorSetLayout m_model_set_layout = VK_NULL_HANDLE;
	VkPipelineLayout m_model_layout = VK_NULL_HANDLE;
	VkShaderModule m_model_vert = VK_NULL_HANDLE, m_model_frag = VK_NULL_HANDLE;
	VkPipeline m_model_pipeline = VK_NULL_HANDLE;
	Frame m_frames[2][kRing];
	int m_next[2] = {};
	uint32_t m_px = 0;
	float m_tick_ns = 0, m_gpu_ms = -1;
};

} // namespace hv
