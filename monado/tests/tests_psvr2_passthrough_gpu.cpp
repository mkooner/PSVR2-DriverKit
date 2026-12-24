// Copyright 2026, Mehrab Kooner
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  The passthrough's background on the GPU: the real upload and layer shader, read back. Needs Vulkan, no headset.
 */
#include "catch_amalgamated.hpp" // first: X11 defines None and Always

#include "xrt/xrt_device.h"
#include "xrt/xrt_passthrough.h"
#include "xrt/xrt_space.h"

#include "math/m_api.h"
#include "os/os_time.h"
#include "util/u_extension_list.h"
#include "util/u_misc.h"
#include "vk/vk_cmd.h"
#include "vk/vk_helpers.h"
#include "vk/vk_cmd_pool.h"
#include "simulated/simulated_interface.h"

#include "main/comp_passthrough.h"
#include "main/comp_sky_image.h"
#include "xrt/xrt_config_have.h"
#include "render/render_interface.h"
#include "util/comp_layer_accum.h"
#include "util/comp_render.h"
#include "util/comp_swapchain.h"
#include "util/comp_vulkan.h"

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace {

//! Pixels of a rendered view, 90 degrees.
const uint32_t kSize = getenv("RECOLOR_VIEW") != nullptr ? (uint32_t)atoi(getenv("RECOLOR_VIEW")) : 512;

struct FakeSource
{
	xrt_passthrough_source base = {};
	xrt_passthrough_sink_t sink = nullptr;
	void *user = nullptr;
	int alive = 0;
	FakeSource()
	{
		base.set_sink = [](xrt_passthrough_source *s, xrt_passthrough_sink_t k, void *u) {
			((FakeSource *)s)->sink = k;
			((FakeSource *)s)->user = u;
		};
		base.keep_alive = [](xrt_passthrough_source *s) { ((FakeSource *)s)->alive++; };
		base.get_button_presses = [](xrt_passthrough_source *) -> uint32_t { return 0; };
	}
};

struct Gpu
{
	vk_bundle vk = {};
	xrt_device *xdev = nullptr;
	render_shaders shaders = {};
	render_resources rr = {};
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE, buffer_memory = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE;
	VkBuffer buffer = VK_NULL_HANDLE;
	vk_cmd_pool pool = {};
	FakeSource source;
	comp_passthrough *cp = nullptr;

	bool
	init()
	{
		static const char *none[] = {nullptr};
		static const char *inst[] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
		u_extension_list *ri = u_extension_list_create_from_array(none, 0);
		u_extension_list *oi = u_extension_list_create_from_array(inst, 1);
		u_extension_list *rd = u_extension_list_create_from_array(none, 0);
		u_extension_list *od = u_extension_list_create_from_array(none, 0);
		comp_vulkan_arguments a = {};
		a.required_instance_version = VK_MAKE_VERSION(1, 0, 0);
		a.get_instance_proc_address = vkGetInstanceProcAddr;
		a.required_instance_extensions = ri;
		a.optional_instance_extensions = oi;
		a.required_device_extensions = rd;
		a.optional_device_extensions = od;
		a.log_level = U_LOGGING_WARN;
		a.only_compute_queue = true; // as monado-service
		a.selected_gpu_index = -1;
		a.client_gpu_index = -1;
		comp_vulkan_results res = {};
		const bool ok = comp_vulkan_init_bundle(&vk, &a, &res);
		u_extension_list_destroy(&ri);
		u_extension_list_destroy(&oi);
		u_extension_list_destroy(&rd);
		u_extension_list_destroy(&od);
		return ok;
	}

	void
	setup()
	{
		const xrt_pose centre = {{0, 0, 0, 1}, {0, 1.6f, 0}};
		xdev = simulated_hmd_create(SIMULATED_MOVEMENT_STATIONARY, &centre);
		REQUIRE(xdev != nullptr);
		xdev->hmd->passthrough = &source.base;
		REQUIRE(render_shaders_load(&shaders, &vk));
		REQUIRE(render_resources_init(&rr, &shaders, &vk, xdev));
		REQUIRE(vk_cmd_pool_init(&vk, &pool, VK_COMMAND_POOL_CREATE_TRANSIENT_BIT) == VK_SUCCESS);
		const VkExtent2D e = {kSize, kSize};
		REQUIRE(vk_create_image_simple(&vk, e, VK_FORMAT_R8G8B8A8_UNORM,
		                               VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &memory,
		                               &image) == VK_SUCCESS);
		VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		REQUIRE(vk_create_view(&vk, image, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, r, &view) == VK_SUCCESS);
		// The test's own buffer: the passthrough's helper is part of what's tested.
		VkBufferCreateInfo bi = {};
		bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bi.size = kSize * kSize * 4;
		bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
		REQUIRE(vk.vkCreateBuffer(vk.device, &bi, nullptr, &buffer) == VK_SUCCESS);
		VkMemoryRequirements req;
		vk.vkGetBufferMemoryRequirements(vk.device, buffer, &req);
		VkMemoryAllocateInfo ai = {};
		ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		ai.allocationSize = req.size;
		REQUIRE(vk_get_memory_type(&vk, req.memoryTypeBits,
		                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		                           &ai.memoryTypeIndex));
		REQUIRE(vk.vkAllocateMemory(vk.device, &ai, nullptr, &buffer_memory) == VK_SUCCESS);
		REQUIRE(vk.vkBindBufferMemory(vk.device, buffer, buffer_memory, 0) == VK_SUCCESS);
		cp = comp_passthrough_create(&vk, xdev);
		REQUIRE(cp != nullptr);
		REQUIRE(source.sink != nullptr);
	}

	~Gpu()
	{
		if (vk.device == VK_NULL_HANDLE) {
			return;
		}
		vk.vkDeviceWaitIdle(vk.device);
		comp_passthrough_destroy(&cp);
		if (view != VK_NULL_HANDLE) {
			vk.vkDestroyImageView(vk.device, view, nullptr);
			vk.vkDestroyImage(vk.device, image, nullptr);
			vk.vkFreeMemory(vk.device, memory, nullptr);
		}
		if (buffer_memory != VK_NULL_HANDLE) {
			vk.vkDestroyBuffer(vk.device, buffer, nullptr);
			vk.vkFreeMemory(vk.device, buffer_memory, nullptr);
		}
		if (pool.pool != VK_NULL_HANDLE) {
			vk_cmd_pool_destroy(&vk, &pool);
		}
		if (rr.vk != nullptr) {
			render_resources_fini(&rr);
			render_shaders_fini(&shaders, &vk);
		}
		if (xdev != nullptr) {
			xrt_device_destroy(&xdev);
		}
		vk.vkDestroyDevice(vk.device, nullptr);
		vk.vkDestroyInstance(vk.instance, nullptr);
	}

	//! The layers as an eye at @p eye sees them, RGBA.
	std::vector<uint8_t>
	render(const std::vector<comp_layer> &layers, uint32_t view_index, const xrt_pose &eye)
	{
		const float q = (float)(M_PI / 4);
		const xrt_fov fov = {-q, q, q, -q};
		const render_viewport_data vp = {0, 0, kSize, kSize};
		xrt_normalized_rect pre;
		render_calc_uv_to_tangent_lengths_rect(&fov, &pre);
		const xrt_pose local = XRT_POSE_IDENTITY;
		const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		render_compute rc = {};
		REQUIRE(render_compute_init(&rc, &rr));
		REQUIRE(render_compute_begin(&rc));
		vk_cmd_image_barrier_locked(&vk, rr.cmd, image, 0, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
		                            VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, r);
		comp_render_cs_layer(&rc, view_index, layers.data(), (uint32_t)layers.size(), &pre, &eye, &eye, &local, image,
		                     view, &vp, true);
		vk_cmd_image_barrier_locked(&vk, rr.cmd, image, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
		                            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
		                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, r);
		VkBufferImageCopy copy = {};
		copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		copy.imageExtent = {kSize, kSize, 1};
		vk.vkCmdCopyImageToBuffer(rr.cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &copy);
		REQUIRE(render_compute_end(&rc));
		VkSubmitInfo si = {};
		si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		si.commandBufferCount = 1;
		si.pCommandBuffers = &rr.cmd;
		REQUIRE(vk.vkQueueSubmit(vk.main_queue->queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS);
		REQUIRE(vk.vkDeviceWaitIdle(vk.device) == VK_SUCCESS);
		render_compute_fini(&rc);

		std::vector<uint8_t> out(kSize * kSize * 4);
		void *p = nullptr;
		REQUIRE(vk.vkMapMemory(vk.device, buffer_memory, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS);
		memcpy(out.data(), p, out.size());
		vk.vkUnmapMemory(vk.device, buffer_memory);
		return out;
	}

	std::unique_ptr<comp_layer_accum>
	layers(xrt_background b)
	{
		auto cla = std::make_unique<comp_layer_accum>();
		memset(cla.get(), 0, sizeof(*cla));
		comp_passthrough_add_layers(cp, cla.get(), b, (int64_t)os_monotonic_get_ns());
		return cla;
	}
};

std::vector<comp_layer>
list(const comp_layer_accum &a)
{
	return std::vector<comp_layer>(a.layers, a.layers + a.layer_count);
}

//! What's @p right and @p up degrees from the middle of the view.
int
at(const std::vector<uint8_t> &img, float right, float up, int channel = 1)
{
	const float tx = tanf(right * (float)M_PI / 180), ty = tanf(up * (float)M_PI / 180);
	const int x = (int)((0.5f + 0.5f * tx) * kSize), y = (int)((0.5f - 0.5f * ty) * kSize);
	return img[4 * ((size_t)y * kSize + x) + channel];
}

int
srgb(float linear16)
{
	const float l = linear16 / 65535.0f;
	return (int)lroundf(255 * (l <= 0.0031308f ? 12.92f * l : 1.055f * powf(l, 1 / 2.4f) - 0.055f));
}

constexpr int kEye = 1024;
// Top left, top right, bottom left, bottom right, of the left and the right eye.
constexpr uint16_t kTone[2][4] = {{4000, 12000, 25000, 50000}, {60000, 30000, 8000, 1500}};

std::vector<uint16_t>
picture()
{
	std::vector<uint16_t> p(2 * kEye * kEye);
	for (int y = 0; y < kEye; y++) {
		for (int x = 0; x < 2 * kEye; x++) {
			const int eye = x / kEye;
			p[(size_t)y * 2 * kEye + x] = kTone[eye][(y >= kEye / 2 ? 2 : 0) + (x % kEye >= kEye / 2 ? 1 : 0)];
		}
	}
	return p;
}

xrt_passthrough_frame
frame_of(const std::vector<uint16_t> &p)
{
	xrt_passthrough_frame f = {};
	f.pixels = p.data();
	f.width = f.height = kEye;
	f.horizontal_angle = f.vertical_angle = (float)(M_PI * 150 / 180);
	f.poses[0] = {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}};
	f.poses[1] = {{0, 0, 0, 1}, {0.04f, 1.6f, 0}};
	f.exposure_ns = (int64_t)os_monotonic_get_ns();
	return f;
}

xrt_pose
turned(float left_deg, float up_deg, xrt_vec3 pos)
{
	xrt_quat yaw, pitch, q;
	const xrt_vec3 y = {0, 1, 0}, x = {1, 0, 0};
	math_quat_from_angle_vector(left_deg * (float)M_PI / 180, &y, &yaw);
	math_quat_from_angle_vector(up_deg * (float)M_PI / 180, &x, &pitch);
	math_quat_rotate(&yaw, &pitch, &q);
	return {q, pos};
}

#define NEED_GPU(G)                                                                                                    \
	Gpu G;                                                                                                             \
	if (!G.init()) {                                                                                                   \
		SUCCEED("no Vulkan here");                                                                                     \
		return;                                                                                                        \
	}                                                                                                                  \
	G.setup();

} // namespace

TEST_CASE("Passthrough GPU: each eye sees its own camera, the right way up and round")
{
	NEED_GPU(g);
	const auto p = picture();
	const auto f = frame_of(p);
	g.source.sink(g.source.user, &f);
	const auto cla = g.layers(XRT_BACKGROUND_CAMERA);
	REQUIRE(cla->layer_count == 2);
	CHECK(g.source.alive == 1);
	CHECK(g.source.base.shown_exposure_ns == f.exposure_ns); // the game may be covered from now on
	for (int eye = 0; eye < 2; eye++) {
		const auto img = g.render(list(*cla), eye, {{0, 0, 0, 1}, {eye == 0 ? -0.04f : 0.04f, 1.6f, 0}});
		CHECK(std::abs(at(img, -20, 20) - srgb(kTone[eye][0])) <= 2);
		CHECK(std::abs(at(img, 20, 20) - srgb(kTone[eye][1])) <= 2);
		CHECK(std::abs(at(img, -20, -20) - srgb(kTone[eye][2])) <= 2);
		CHECK(std::abs(at(img, 20, -20) - srgb(kTone[eye][3])) <= 2);
		CHECK(at(img, 20, 20, 0) == at(img, 20, 20, 2)); // grey
		CHECK(at(img, 20, 20, 3) == 255);                // opaque
	}
}

TEST_CASE("Passthrough GPU: the room stays where it was when the head has turned since the exposure")
{
	NEED_GPU(g);
	const auto p = picture();
	auto f = frame_of(p);
	g.source.sink(g.source.user, &f);
	const auto cla = g.layers(XRT_BACKGROUND_CAMERA);
	// Straight ahead at the exposure is 20 degrees to the right once the head has turned 20 to the left.
	auto img = g.render(list(*cla), 0, turned(20, 0, {-0.04f, 1.6f, 0}));
	CHECK(std::abs(at(img, 17, 10) - srgb(kTone[0][0])) <= 2);
	CHECK(std::abs(at(img, 23, 10) - srgb(kTone[0][1])) <= 2);
	// And 15 degrees down once it has tipped 15 up.
	img = g.render(list(*cla), 0, turned(0, 15, {-0.04f, 1.6f, 0}));
	CHECK(std::abs(at(img, -10, -12) - srgb(kTone[0][0])) <= 2);
	CHECK(std::abs(at(img, -10, -18) - srgb(kTone[0][2])) <= 2);
	// The room is 2 m away: 20 cm to the right, what was ahead is atan(0.2 / 2) = 5.7 degrees to the left.
	img = g.render(list(*cla), 0, {{0, 0, 0, 1}, {0.16f, 1.6f, 0}});
	CHECK(std::abs(at(img, -7.5f, 10) - srgb(kTone[0][0])) <= 2);
	CHECK(std::abs(at(img, -4.0f, 10) - srgb(kTone[0][1])) <= 2);
}

TEST_CASE("Passthrough GPU: a camera that looks down and outwards, as the headset's, lands there")
{
	NEED_GPU(g);
	const auto p = picture();
	auto f = frame_of(p);
	f.poses[0] = turned(17.3f, -28.6f, {-0.0395f, 1.6f, 0});
	g.source.sink(g.source.user, &f);
	const auto cla = g.layers(XRT_BACKGROUND_CAMERA);
	const auto img = g.render(list(*cla), 0, turned(17.3f, -28.6f, {-0.0395f, 1.6f, 0}));
	CHECK(std::abs(at(img, -3, 3) - srgb(kTone[0][0])) <= 2);
	CHECK(std::abs(at(img, 3, -3) - srgb(kTone[0][3])) <= 2);
	const auto ahead = g.render(list(*cla), 0, turned(0, 0, {-0.0395f, 1.6f, 0}));
	CHECK(std::abs(at(ahead, -22, -22) - srgb(kTone[0][0])) <= 2); // above and left of where the camera looks
	CHECK(std::abs(at(ahead, -5, -38) - srgb(kTone[0][3])) <= 2);
}

TEST_CASE("Passthrough GPU: pictures keep coming, the newest one shows")
{
	NEED_GPU(g);
	const auto p = picture();
	for (int n = 0; n < 12; n++) {
		std::vector<uint16_t> q(p.size(), (uint16_t)(3000 + 5000 * n));
		auto f = frame_of(q);
		g.source.sink(g.source.user, &f);
		const auto cla = g.layers(XRT_BACKGROUND_CAMERA);
		REQUIRE(cla->layer_count == 2);
		const auto img = g.render(list(*cla), 0, f.poses[0]);
		CHECK(std::abs(at(img, 10, 10) - srgb(3000.0f + 5000 * n)) <= 2);
	}
	// Cameras that stopped: not the old picture for ever.
	std::vector<uint16_t> q(p.size(), 30000);
	auto f = frame_of(q);
	f.exposure_ns -= 2000000000LL;
	g.source.sink(g.source.user, &f);
	CHECK(g.layers(XRT_BACKGROUND_CAMERA)->layer_count == 0);
	CHECK(g.layers(XRT_BACKGROUND_CAMERA_OR_SKY)->layer_count == (comp_sky_is_none(getenv("PSVR2_SKYBOX")) ? 0 : 1));
}

TEST_CASE("Passthrough GPU: nothing when nothing is asked for, and below the app's layers otherwise")
{
	NEED_GPU(g);
	const auto p = picture();
	auto f = frame_of(p);
	g.source.sink(g.source.user, &f);
	CHECK(g.layers(XRT_BACKGROUND_NONE)->layer_count == 0);
	CHECK(g.source.alive == 0);
	auto cla = std::make_unique<comp_layer_accum>();
	memset(cla.get(), 0, sizeof(*cla));
	cla->layer_count = 1;
	cla->layers[0].data.type = XRT_LAYER_QUAD;
	comp_passthrough_add_layers(g.cp, cla.get(), XRT_BACKGROUND_CAMERA, 0);
	REQUIRE(cla->layer_count == 3);
	CHECK(cla->layers[0].data.type == XRT_LAYER_EQUIRECT2);
	CHECK(cla->layers[1].data.type == XRT_LAYER_EQUIRECT2);
	CHECK(cla->layers[2].data.type == XRT_LAYER_QUAD);
}

static xrt_pose g_origin_in_stage;

//! As the space overseer: where the device's tracking origin is, whatever the device does.
static xrt_result_t
locate_origin(xrt_space_overseer *, xrt_space *, const xrt_pose *, int64_t, xrt_device *, xrt_space_relation *out)
{
	*out = {};
	out->pose = g_origin_in_stage;
	out->relation_flags = (xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
	                                                 XRT_SPACE_RELATION_POSITION_VALID_BIT);
	return XRT_SUCCESS;
}

TEST_CASE("Passthrough GPU: the sky and the terrace stay in place while the head moves, all the way round")
{
	NEED_GPU(g);
	if (comp_sky_is_none(getenv("PSVR2_SKYBOX"))) {
		return;
	}
	xrt_space_overseer xso = {};
	xrt_space stage = {};
	xso.semantic.stage = &stage;
	xso.locate_device = locate_origin;
	g.source.base.xso = &xso;
	g_origin_in_stage = turned(30, 0, {0.4f, 0.1f, -0.7f});
	xrt_pose want;
	math_pose_invert(&g_origin_in_stage, &want);

	// The headset turns and tips between frames; nothing of that is in where the layers are.
	static xrt_pose head;
	const auto keep = g.xdev->get_tracked_pose;
	g.xdev->get_tracked_pose = [](xrt_device *, xrt_input_name, int64_t, xrt_space_relation *out) -> xrt_result_t {
		*out = {};
		out->pose = head;
		out->relation_flags = (xrt_space_relation_flags)(XRT_SPACE_RELATION_ORIENTATION_VALID_BIT |
		                                                 XRT_SPACE_RELATION_POSITION_VALID_BIT);
		return XRT_SUCCESS;
	};
	std::vector<std::vector<uint8_t>> views;
	for (int yaw = 0; yaw < 360; yaw += 45) {
		head = turned((float)yaw, yaw % 90 == 0 ? 20.0f : -20.0f, {0.01f * yaw, 1.6f, -0.005f * yaw});
		const auto cla = g.layers(XRT_BACKGROUND_SKY);
		REQUIRE(cla->layer_count == 2);
		const xrt_pose &sky = cla->layers[0].data.equirect2.pose;
		CHECK(std::abs(sky.position.x - want.position.x) < 1e-4f);
		CHECK(std::abs(sky.position.y - want.position.y) < 1e-4f);
		CHECK(std::abs(sky.position.z - want.position.z) < 1e-4f);
		CHECK(std::abs(sky.orientation.x - want.orientation.x) < 1e-4f);
		CHECK(std::abs(sky.orientation.y - want.orientation.y) < 1e-4f);
		CHECK(std::abs(sky.orientation.z - want.orientation.z) < 1e-4f);
		CHECK(std::abs(sky.orientation.w - want.orientation.w) < 1e-4f);
		CHECK(std::abs(cla->layers[1].data.quad.pose.position.y - want.position.y) < 1e-4f);
		// There's sky in every direction, and it's a different part of it.
		const auto img = g.render(list(*cla), 0, turned((float)yaw, 0, {0, 1.6f, 0}));
		for (float x = -40; x <= 40; x += 8) {
			REQUIRE(at(img, x, 30, 3) == 255);
			REQUIRE(at(img, x, 3, 3) == 255);
		}
		for (const auto &other : views) {
			const bool differs = other != img; // not printed: a whole picture
			CHECK(differs);
		}
		views.push_back(img);
	}
	g.xdev->get_tracked_pose = keep;
}

TEST_CASE("Passthrough GPU: every sky can be chosen, with the terrace on the floor")
{
	NEED_GPU(g);
	// The stage is the headset's tracking origin here, as without a recenter: what's located is that origin.
	xrt_space_overseer xso = {};
	xrt_space stage = {};
	xso.semantic.stage = &stage;
	xso.locate_device = locate_origin;
	g_origin_in_stage = XRT_POSE_IDENTITY;
	if (comp_sky_is_none(getenv("PSVR2_SKYBOX"))) {
		// Nothing: black, and the room as ever.
		g.source.base.xso = &xso;
		CHECK(g.layers(XRT_BACKGROUND_SKY)->layer_count == 0);
		CHECK(g.layers(XRT_BACKGROUND_CAMERA_OR_SKY)->layer_count == 0);
		const auto p = picture();
		auto f = frame_of(p);
		g.source.sink(g.source.user, &f);
		CHECK(g.layers(XRT_BACKGROUND_CAMERA_OR_SKY)->layer_count == 2);
		CHECK(g.layers(XRT_BACKGROUND_SKY)->layer_count == 0);
		return;
	}
	CHECK(g.layers(XRT_BACKGROUND_SKY)->layer_count == 1); // the floor isn't known: the sky alone
	g.source.base.xso = &xso;
	const auto cla = g.layers(XRT_BACKGROUND_SKY);
	REQUIRE(cla->layer_count == 2);
	CHECK(g.source.alive == 0); // the sky doesn't need the cameras

	// What the driver chose by itself: the lake. Its sky is opaque, dark, and not one colour.
	const xrt_pose middle = {{0, 0, 0, 1}, {0, 1.6f, 0}};
	const auto img = g.render(list(*cla), 0, middle);
	int lo = 255, hi = 0;
	for (float x = -40; x <= 40; x += 2) {
		for (float y = 5; y <= 40; y += 2) {
			CHECK(at(img, x, y, 3) == 255);
			lo = std::min(lo, at(img, x, y, 1));
			hi = std::max(hi, at(img, x, y, 1));
		}
	}
	CHECK(hi > lo + 30);
	// Looking straight down at the terrace, 1.6 m below: the joint of the first ring, 0.75 m out, is 25.1 degrees.
	const auto down = g.render(list(*cla), 0, turned(0, -89.9f, {0, 1.6f, 0}));
	int joint = 255;
	for (float d = 24.4f; d < 25.9f; d += 0.1f) {
		joint = std::min(joint, at(down, d, 4, 1));
	}
	CHECK(joint < at(down, 20, 4, 1));
	// From 5 m away it's behind: not underfoot.
	const auto away = g.render(list(*cla), 0, turned(0, -89.9f, {5, 1.6f, 0}));
	CHECK(std::abs(at(away, 0, 5, 1) - at(down, 0, 5, 1)) + std::abs(at(away, 0, 5, 2) - at(down, 0, 5, 2)) > 2);
	if (const char *dir = getenv("PASSTHROUGH_TEST_IMAGES")) {
		const std::vector<std::pair<std::string, const std::vector<uint8_t> *>> all = {{"sky", &img}, {"floor", &down}};
		for (const auto &a : all) {
			FILE *f = fopen((std::string(dir) + "/" + a.first + ".ppm").c_str(), "wb");
			if (f != nullptr) {
				fprintf(f, "P6\n%u %u\n255\n", kSize, kSize);
				for (size_t i = 0; i < a.second->size(); i += 4) {
					fwrite(a.second->data() + i, 1, 3, f);
				}
				fclose(f);
			}
		}
	}
}

TEST_CASE("Passthrough: the sky pictures are there, 6144x3072, and the choice falls back to the lake")
{
	CHECK(std::string(comp_sky_find(nullptr)->name) == "lake");
	CHECK(std::string(comp_sky_find("")->name) == "lake");
	CHECK(std::string(comp_sky_find("no such sky")->name) == "lake");
	CHECK(comp_sky_get(COMP_SKY_COUNT) == nullptr);
	CHECK(comp_sky_is_none("none"));
	CHECK_FALSE(comp_sky_is_none("lake"));
	CHECK_FALSE(comp_sky_is_none(""));
	CHECK_FALSE(comp_sky_is_none(nullptr));
	std::vector<std::vector<uint8_t>> seen;
	for (uint32_t i = 0; i < COMP_SKY_COUNT; i++) {
		const comp_sky_choice *s = comp_sky_get(i);
		CHECK(comp_sky_find(s->name) == s);
		uint32_t w = 0, h = 0;
		uint8_t *rgba = comp_sky_load(s, &w, &h);
#ifdef XRT_HAVE_JPEG
		REQUIRE(rgba != nullptr);
		CHECK(w == 6144);
		CHECK(h == 3072);
		std::vector<uint8_t> some;
		double sum = 0;
		for (size_t p = 0; p < (size_t)w * h; p += 997) {
			some.push_back(rgba[4 * p + 1]);
			sum += rgba[4 * p + 1];
			REQUIRE(rgba[4 * p + 3] == 255);
		}
		CHECK(sum / some.size() > 5);  // not black
		CHECK(sum / some.size() < 90); // a night
		for (const auto &other : seen) {
			const bool differs = other != some;
			CHECK(differs);
		}
		seen.push_back(some);
		// No seam behind: the first and last columns meet.
		double seam = 0;
		for (uint32_t y = 0; y < h; y++) {
			seam += std::abs((int)rgba[4 * ((size_t)y * w) + 1] - (int)rgba[4 * ((size_t)y * w + w - 1) + 1]);
		}
		CHECK(seam / h < 6);
#else
		CHECK(rgba == nullptr);
#endif
		free(rgba);
	}
}

#ifdef _MSC_VER
// The header reads an int64_t with GCC's builtin; on x64 that's a single load.
#define __ATOMIC_RELAXED 0
#define __atomic_load_n(p, order) (*(const volatile int64_t *)(p))
#endif
#include "../src/xrt/state_trackers/steamvr_psvr2/ovrn_direct_room.hpp"

namespace {
//! A picture of SteamVR's as direct mode hands it over: an sRGB image of 4 x 4 plain squares, the view's 90 degrees.
struct Squares
{
	Gpu &g;
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory memory = VK_NULL_HANDLE;
	VkImageView view = VK_NULL_HANDLE, solid = VK_NULL_HANDLE;
	struct comp_swapchain sc = {};
	Squares(Gpu &gpu, const std::vector<std::array<uint8_t, 3>> &colours, uint8_t alpha) : g(gpu)
	{
		vk_bundle *vk = &g.vk;
		const VkExtent2D e = {256, 256};
		const VkFormat f = VK_FORMAT_R8G8B8A8_SRGB;
		const VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
		REQUIRE(vk_create_image_simple(vk, e, f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &memory, &image) ==
		        VK_SUCCESS);
		REQUIRE(vk_create_view(vk, image, VK_IMAGE_VIEW_TYPE_2D, f, r, &view) == VK_SUCCESS);
		const VkComponentMapping one = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B,
		                                VK_COMPONENT_SWIZZLE_ONE};
		REQUIRE(vk_create_view_swizzle(vk, image, VK_IMAGE_VIEW_TYPE_2D, f, r, one, &solid) == VK_SUCCESS);
		VkBufferCreateInfo bi = {};
		bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bi.size = 256 * 256 * 4;
		bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
		VkBuffer b = VK_NULL_HANDLE;
		VkDeviceMemory m = VK_NULL_HANDLE;
		REQUIRE(vk->vkCreateBuffer(vk->device, &bi, nullptr, &b) == VK_SUCCESS);
		VkMemoryRequirements req;
		vk->vkGetBufferMemoryRequirements(vk->device, b, &req);
		VkMemoryAllocateInfo ai = {};
		ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
		ai.allocationSize = req.size;
		REQUIRE(vk_get_memory_type(vk, req.memoryTypeBits,
		                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &ai.memoryTypeIndex));
		REQUIRE(vk->vkAllocateMemory(vk->device, &ai, nullptr, &m) == VK_SUCCESS);
		REQUIRE(vk->vkBindBufferMemory(vk->device, b, m, 0) == VK_SUCCESS);
		uint8_t *p = nullptr;
		REQUIRE(vk->vkMapMemory(vk->device, m, 0, VK_WHOLE_SIZE, 0, (void **)&p) == VK_SUCCESS);
		for (int y = 0; y < 256; y++) {
			for (int x = 0; x < 256; x++) {
				const auto &c = colours[(size_t)(y / 64 * 4 + x / 64)];
				const uint8_t px[4] = {c[0], c[1], c[2], alpha};
				memcpy(p + 4 * (y * 256 + x), px, 4);
			}
		}
		vk->vkUnmapMemory(vk->device, m);
		VkCommandBuffer cmd = VK_NULL_HANDLE;
		vk_cmd_pool_lock(&g.pool);
		REQUIRE(vk_cmd_pool_create_and_begin_cmd_buffer_locked(vk, &g.pool, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, &cmd) ==
		        VK_SUCCESS);
		vk_cmd_image_barrier_locked(vk, cmd, image, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
		                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		                            VK_PIPELINE_STAGE_TRANSFER_BIT, r);
		VkBufferImageCopy c = {};
		c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		c.imageExtent = {256, 256, 1};
		vk->vkCmdCopyBufferToImage(cmd, b, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
		vk_cmd_image_barrier_locked(vk, cmd, image, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
		                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, r);
		REQUIRE(vk_cmd_pool_end_submit_wait_and_free_cmd_buffer_locked(vk, &g.pool, cmd) == VK_SUCCESS);
		vk_cmd_pool_unlock(&g.pool);
		vk->vkDestroyBuffer(vk->device, b, nullptr);
		vk->vkFreeMemory(vk->device, m, nullptr);
		sc.images[0].views.alpha = &view;
		sc.images[0].views.no_alpha = &solid;
		sc.images[0].array_size = 1;
	}
	~Squares()
	{
		g.vk.vkDeviceWaitIdle(g.vk.device);
		g.vk.vkDestroyImageView(g.vk.device, view, nullptr);
		g.vk.vkDestroyImageView(g.vk.device, solid, nullptr);
		g.vk.vkDestroyImage(g.vk.device, image, nullptr);
		g.vk.vkFreeMemory(g.vk.device, memory, nullptr);
	}
	comp_layer
	layer(const xrt_pose &eye, bool keyed)
	{
		comp_layer l = {};
		l.sc_array[0] = l.sc_array[1] = &sc.base.base;
		l.data.type = XRT_LAYER_PROJECTION;
		l.data.view_count = 2;
		l.data.color_scale = {1, 1, 1, 1};
		const float q = (float)(M_PI / 4);
		for (int e = 0; e < 2; e++) {
			l.data.proj.v[e].fov = {-q, q, q, -q};
			l.data.proj.v[e].pose = eye;
			l.data.proj.v[e].sub.norm_rect = {0, 0, 1, 1};
		}
		if (keyed) {
			l.data.proj.chroma_key = ovrn::roomKey();
		}
		return l;
	}
	//! With SteamVR's background (sRGB 0..1) worked out of it (ovrn::roomUnmix).
	comp_layer
	unmixed(const xrt_pose &eye, const float key[3])
	{
		comp_layer l = layer(eye, false);
		l.data.proj.chroma_key = ovrn::roomUnmix(key);
		return l;
	}
};

float
lin(float s)
{
	return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
}
uint8_t
srgb8(float l)
{
	l = l < 0 ? 0 : (l > 1 ? 1 : l);
	const float s = l <= 0.0031308f ? l * 12.92f : 1.055f * powf(l, 1.0f / 2.4f) - 0.055f;
	return (uint8_t)(s * 255.0f + 0.5f);
}
//! What SteamVR stores: @p fg drawn at @p a over @p bg, blended in linear light, written as 8-bit sRGB.
std::array<uint8_t, 3>
over(std::array<float, 3> fg, float a, std::array<uint8_t, 3> bg)
{
	std::array<uint8_t, 3> out;
	for (int c = 0; c < 3; c++) {
		out[(size_t)c] = srgb8(a * lin(fg[(size_t)c]) + (1 - a) * lin(bg[(size_t)c] / 255.0f));
	}
	return out;
}
} // namespace

TEST_CASE("Direct mode: the key colour becomes the room, everything else stays, both eyes")
{
	NEED_GPU(g);
	const std::vector<std::array<uint8_t, 3>> c = {
	    {255, 0, 255}, {128, 0, 128}, {200, 8, 195}, {90, 0, 88},   // the key, dimmed too
	    {0, 0, 0},     {255, 255, 255}, {40, 45, 60}, {23, 26, 33}, // the dashboard's
	    {26, 159, 255}, {0, 120, 0},   {255, 60, 60}, {255, 200, 0}, {128, 128, 128}, {27, 40, 56}, {102, 192, 244}, {190, 238, 17}};
	const uint8_t alpha = GENERATE(255, 0, 100); // whatever SteamVR or a game left in it
	CAPTURE((int)alpha);
	Squares s(g, c, alpha);
	const uint16_t tone = 9000; // the room: plain grey
	const std::vector<uint16_t> p(2 * kEye * kEye, tone);
	const int room = srgb(tone);
	auto f = frame_of(p);
	for (int i = 0; i < 3; i++) {
		(void)g.layers(XRT_BACKGROUND_CAMERA);
		g.source.sink(g.source.user, &f);
	}
	for (uint32_t eye = 0; eye < 2; eye++) {
		const xrt_pose at_eye = {{0, 0, 0, 1}, {eye ? 0.04f : -0.04f, 1.6f, 0}};
		std::vector<comp_layer> layers = list(*g.layers(XRT_BACKGROUND_CAMERA));
		layers.push_back(s.layer(at_eye, true));
		const auto img = g.render(layers, eye, at_eye);
		for (int i = 0; i < 16; i++) {
			// The squares' centres; the view is 90 degrees as the picture.
			const size_t x = (size_t)(i % 4) * 128 + 64, y = (size_t)(i / 4) * 128 + 64, o = 4 * (y * kSize + x);
			CAPTURE(eye, i, (int)img[o], (int)img[o + 1], (int)img[o + 2], (int)c[i][0], (int)c[i][1], (int)c[i][2], room);
			for (int k = 0; k < 3; k++) {
				const int want = i < 4 ? room : c[(size_t)i][(size_t)k];
				CHECK(std::abs((int)img[o + (size_t)k] - want) <= (i < 4 ? 4 : 3));
			}
		}
		// Not keyed: SteamVR's picture as it is, the key colour and all.
		layers.back() = s.layer(at_eye, false);
		const auto plain = g.render(layers, eye, at_eye);
		const size_t o = 4 * (64 * kSize + 64);
		CHECK((int)plain[o] >= 250);
		CHECK((int)plain[o + 1] <= 5);
	}
}

TEST_CASE("Direct mode: what SteamVR draws over its background stays at its opacity (Playspace Setup's paint, laser)")
{
	NEED_GPU(g);
	// SteamVR's background as measured (253 1 253), with its Playspace Setup paint (light blue at 20 %), laser edges
	// (white 15 %, blue 30 %) and dashboard colours over it; a colour-range key cut the first three out with it.
	const std::array<uint8_t, 3> K = {253, 1, 253};
	struct Square
	{
		std::array<float, 3> fg;
		float a;
	};
	const std::vector<Square> sq = {
	    {{0, 0, 0}, 0.0f},          {{0.24f, 0.31f, 1.0f}, 0.2f}, {{1, 1, 1}, 0.15f},          {{0.3f, 0.5f, 1.0f}, 0.3f},
	    {{1, 1, 1}, 1.0f},          {{40 / 255.f, 45 / 255.f, 60 / 255.f}, 1.0f},            {{1, 1, 1}, 0.5f},
	    {{0.04f, 0.76f, 0.76f}, 1.0f}, {{26 / 255.f, 159 / 255.f, 1.0f}, 1.0f},              {{0, 120 / 255.f, 0}, 1.0f},
	    {{1, 60 / 255.f, 60 / 255.f}, 1.0f}, {{1, 200 / 255.f, 0}, 1.0f},                    {{0.5f, 0.5f, 0.5f}, 1.0f},
	    {{27 / 255.f, 40 / 255.f, 56 / 255.f}, 1.0f}, {{0.9f, 0.1f, 0.1f}, 0.6f},            {{0.24f, 0.31f, 1.0f}, 0.4f}};
	std::vector<std::array<uint8_t, 3>> c;
	for (const Square &q : sq) {
		c.push_back(over(q.fg, q.a, K));
	}
	Squares s(g, c, 255);
	const uint16_t tone = 9000; // the room: plain grey
	const std::vector<uint16_t> p(2 * kEye * kEye, tone);
	const float room_lin = lin(srgb(tone) / 255.0f);
	auto f = frame_of(p);
	for (int i = 0; i < 3; i++) {
		(void)g.layers(XRT_BACKGROUND_CAMERA);
		g.source.sink(g.source.user, &f);
	}
	const float key[3] = {K[0] / 255.0f, K[1] / 255.0f, K[2] / 255.0f};
	for (uint32_t eye = 0; eye < 2; eye++) {
		const xrt_pose at_eye = {{0, 0, 0, 1}, {eye ? 0.04f : -0.04f, 1.6f, 0}};
		std::vector<comp_layer> layers = list(*g.layers(XRT_BACKGROUND_CAMERA));
		layers.push_back(s.unmixed(at_eye, key));
		const auto img = g.render(layers, eye, at_eye);
		for (int i = 0; i < 16; i++) {
			const size_t x = (size_t)(i % 4) * 128 + 64, y = (size_t)(i / 4) * 128 + 64, o = 4 * (y * kSize + x);
			for (int k = 0; k < 3; k++) {
				// Drawn over the room at its own opacity, in linear light.
				const int want = srgb8(sq[(size_t)i].a * lin(sq[(size_t)i].fg[(size_t)k]) + (1 - sq[(size_t)i].a) * room_lin);
				CAPTURE(eye, i, k, (int)img[o + (size_t)k], want, (int)c[(size_t)i][(size_t)k]);
				if (i == 6) {
					// White at 50 %: outside the colour range's reach, which keeps it at ~76 % (never less visible
					// than the range key): at least its own opacity, at most opaque.
					const int opaque = srgb8(lin(sq[6].fg[(size_t)k]));
					CHECK((int)img[o + (size_t)k] >= want - 8);
					CHECK((int)img[o + (size_t)k] <= opaque + 3);
				} else {
					CHECK(std::abs((int)img[o + (size_t)k] - want) <= 8);
				}
			}
		}
	}
}

#ifdef XRT_FEATURE_RECOLOR_CAMERA
#include <thread>
// Run with RECOLOR_CAMERA=1 RECOLOR_FAKE=1 RECOLOR_PROGRAM=.../psvr2-recolor RECOLOR_HZ=60 RECOLOR_NEED=20 RECOLOR_LIFT=1 RECOLOR_VIVID=1
// RECOLOR_LOOK=0: "[recolor]" (the room's look, its tint out and its brightness curve, would change what's checked here).
namespace {
float
light(int c)
{
	const float s = c / 255.0f;
	return s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
}
float
luminance(const std::vector<uint8_t> &img, float right, float up)
{
	return 0.2126f * light(at(img, right, up, 0)) + 0.7152f * light(at(img, right, up, 1)) +
	       0.0722f * light(at(img, right, up, 2));
}
int
red(const std::vector<uint8_t> &img, float right, float up)
{
	return at(img, right, up, 0) - at(img, right, up, 1);
}
void
feed(Gpu &g, const std::vector<uint16_t> &p, xrt_background b, float left_deg, int n)
{
	for (int i = 0; i < n; i++) {
		(void)g.layers(b);
		auto f = frame_of(p);
		f.poses[0] = turned(left_deg, 0, {-0.04f, 1.6f, 0});
		f.poses[1] = turned(left_deg, 0, {0.04f, 1.6f, 0});
		g.source.sink(g.source.user, &f);
		std::this_thread::sleep_for(std::chrono::milliseconds(16));
	}
}
} // namespace

TEST_CASE("Recolor: brightness kept, colour stays where it is, off and failure are grey", "[.][recolor]")
{
	NEED_GPU(g);
	for (uint16_t tone : {(uint16_t)3000, (uint16_t)14000, (uint16_t)40000}) {
		const std::vector<uint16_t> p(2 * kEye * kEye, tone);
		std::this_thread::sleep_for(std::chrono::milliseconds(1200));
		feed(g, p, XRT_BACKGROUND_CAMERA, 0, 2); // not wanted: the room starts over
		feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 200);
		for (uint32_t eye = 0; eye < 2; eye++) {
			const auto img =
			    g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), eye, {{0, 0, 0, 1}, {eye ? 0.04f : -0.04f, 1.6f, 0}});
			CAPTURE(tone, eye, red(img, -20, 5), red(img, 20, 5), luminance(img, -20, 5), tone / 65535.0f);
			CHECK(red(img, -20, 5) > 10);
			CHECK(std::abs(red(img, 20, 5)) <= 2);
			CHECK(std::abs(luminance(img, -20, 5) - tone / 65535.0f) < 0.012f);
			CHECK(std::abs(luminance(img, 20, 5) - tone / 65535.0f) < 0.012f);
		}
	}
	// The head turns 20 degrees to the left: the edge of the colour stays in the room.
	const std::vector<uint16_t> p(2 * kEye * kEye, 14000);
	std::this_thread::sleep_for(std::chrono::milliseconds(1200));
	feed(g, p, XRT_BACKGROUND_CAMERA, 0, 2);
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 200);
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 20, 60);
	auto img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}});
	CAPTURE(red(img, -10, 5), red(img, 10, 5));
	CHECK(red(img, -10, 5) > 10);
	CHECK(std::abs(red(img, 10, 5)) <= 2);
	// Locked: not a single pixel changes any more.
	std::vector<uint8_t> was = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}});
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 20, 120);
	img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}});
	int changed = 0;
	for (size_t i = 0; i < img.size(); i++) {
		changed += std::abs(img[i] - was[i]) > 1 ? 1 : 0;
	}
	CHECK(changed == 0);
	// Something brighter comes into view: coloured by the newest guess, as all of the picture (the fake model's: red on
	// the left), the rest as it was.
	std::vector<uint16_t> hand = p;
	for (int y = 400; y < 620; y++) {
		for (int x = 400; x < 620; x++) {
			hand[(size_t)y * 2 * kEye + x] = 45000;
		}
	}
	feed(g, hand, XRT_BACKGROUND_CAMERA_MIXED, 20, 3);
	img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, turned(20, 0, {-0.04f, 1.6f, 0}));
	CAPTURE(red(img, 0, 0), red(img, -35, -20));
	CHECK(red(img, 0, 0) > 8);
	// It's gone again: no trail, from the first picture on.
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 20, 1);
	img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, turned(20, 0, {-0.04f, 1.6f, 0}));
	for (float x = -20; x <= 20; x += 5) {
		CAPTURE(x, luminance(img, x, 0));
		CHECK(std::abs(luminance(img, x, 0) - 14000 / 65535.0f) < 0.012f);
	}
	// Grain: the picture is cleaner than the camera's, and its mean is the same.
	auto rough = [](const std::vector<uint8_t> &im) {
		double s = 0, ss = 0;
		int n = 0;
		for (float y = -15; y <= 15; y += 0.5f) {
			for (float x = 27; x <= 39; x += 0.5f) {
				const double l = at(im, x, y, 1);
				s += l;
				ss += l * l;
				n++;
			}
		}
		return std::pair<double, double>(s / n, sqrt(ss / n - s / n * s / n));
	};
	uint32_t seed = 1;
	std::vector<uint16_t> grain(p.size());
	std::vector<uint8_t> last;
	for (int k = 0; k < 40; k++) {
		for (auto &q : grain) {
			float sum = 0;
			for (int i = 0; i < 4; i++) {
				seed = seed * 1664525u + 1013904223u;
				sum += (seed >> 16) / 65535.0f - 0.5f;
			}
			q = (uint16_t)(14000 + sum * 1200); // sigma about 690, 2 % of the brightness
		}
		feed(g, grain, XRT_BACKGROUND_CAMERA_MIXED, 20, 1);
	}
	const auto cleaned = rough(g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, turned(20, 0, {-0.04f, 1.6f, 0})));
	std::this_thread::sleep_for(std::chrono::milliseconds(1100));
	feed(g, grain, XRT_BACKGROUND_CAMERA, 20, 2);
	const auto camera = rough(g.render(list(*g.layers(XRT_BACKGROUND_CAMERA)), 0, turned(20, 0, {-0.04f, 1.6f, 0})));
	printf("grain: camera %.2f, cleaned %.2f; mean %.2f, %.2f\n", camera.second, cleaned.second, camera.first, cleaned.first);
	CHECK(cleaned.second < camera.second * 0.5);
	CHECK(std::abs(cleaned.first - camera.first) < 2);
	// Ordinary passthrough isn't coloured.
	std::this_thread::sleep_for(std::chrono::milliseconds(1100));
	feed(g, p, XRT_BACKGROUND_CAMERA, 0, 2);
	img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}});
	CHECK(red(img, -20, 5) == 0);
	CHECK(at(img, -20, 5) == Catch::Approx(srgb(14000)).margin(1));
	// The program is killed: the last colour stays while it's started again, never grey in between.
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 100);
	CHECK(system("pkill -KILL -x psvr2-recolor") == 0);
	for (int i = 0; i < 6; i++) {
		feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 1);
		img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}});
		CAPTURE(i);
		CHECK(red(img, -20, 5) > 10);
	}
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 150);
	img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}});
	CHECK(red(img, -20, 5) > 10);
}

// As [recolor]: the program fails for good (killed as often as it's started again): the last colour stays a while, then
// it goes grey rather than showing a colour that's ever older.
TEST_CASE("Recolor: the program fails for good: the last colour, then grey", "[.][recolorstale]")
{
	NEED_GPU(g);
	const std::vector<uint16_t> p(2 * kEye * kEye, 14000);
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 150);
	auto look = [&] { return g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}}); };
	CHECK(red(look(), -20, 5) > 10);
	for (int k = 0; k < 4; k++) { // three starts again at most, then it's given up
		(void)system("pkill -KILL -x psvr2-recolor");
		feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 10);
	}
	CHECK(red(look(), -20, 5) > 10); // still the last colour
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 360); // ~6 s
	CHECK(std::abs(red(look(), -20, 5)) <= 2);
	CHECK(std::abs(luminance(look(), -20, 5) - 14000 / 65535.0f) < 0.012f);
}

// With the brightness curve: RECOLOR_LOOK=1 RECOLOR_BRIGHT=0.40.
TEST_CASE("Recolor: bright things keep their detail", "[.][recolorcurve]")
{
	NEED_GPU(g);
	const std::vector<uint16_t> p(2 * kEye * kEye, 4500); // 0.28 perceptual, as a dim room
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 600);      // learned, and the curve locked
	for (uint32_t eye = 0; eye < 2; eye++) {
		int last = -1;
		for (float s : {0.1f, 0.2f, 0.28f, 0.35f, 0.4f, 0.49f, 0.55f, 0.66f, 0.75f, 0.85f, 0.95f, 1.0f}) {
			const float l = s <= 0.04045f ? s / 12.92f : powf((s + 0.055f) / 1.055f, 2.4f);
			feed(g, std::vector<uint16_t>(2 * kEye * kEye, (uint16_t)(l * 65535)), XRT_BACKGROUND_CAMERA_MIXED, 0, 12);
			const auto img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), eye,
			                          {{0, 0, 0, 1}, {eye ? 0.04f : -0.04f, 1.6f, 0}});
			const int y = (int)lroundf(255 * powf(luminance(img, 20, 5), 1 / 2.2f));
			printf("eye %u: camera %.2f shown %d of 255\n", eye, s, y);
			CHECK((y > last || s < 0.25f)); // below black it's black
			CHECK((s > 0.95f || y < 255));
			last = y;
		}
	}
}

TEST_CASE("Recolor: the program can't start: grey", "[.][recolornone]")
{
	NEED_GPU(g);
	const std::vector<uint16_t> p(2 * kEye * kEye, 14000);
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 60);
	const auto img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), 0, {{0, 0, 0, 1}, {-0.04f, 1.6f, 0}});
	CHECK(red(img, -20, 5) == 0);
	CHECK(at(img, -20, 5) == Catch::Approx(srgb(14000)).margin(1));
}

TEST_CASE("Recolor: the numbers, for 12 s", "[.][recolortime]")
{
	NEED_GPU(g);
	const auto p = picture();
	feed(g, p, XRT_BACKGROUND_CAMERA_MIXED, 0, 1100);
}

// The recording through the whole path at its own speed: RECOLOR_IN (u16, 2048x1024 a picture), RECOLOR_POSES (8 floats a
// picture), RECOLOR_OUT (512x512 RGBA of the right eye a picture).
TEST_CASE("Recolor: a recording, live", "[.][recolorlive]")
{
	NEED_GPU(g);
	FILE *in = fopen(getenv("RECOLOR_IN"), "rb"), *po = fopen(getenv("RECOLOR_POSES"), "rb"),
	     *out = fopen(getenv("RECOLOR_OUT"), "wb");
	REQUIRE((in && po && out));
	std::vector<uint16_t> p(2 * kEye * kEye);
	std::vector<std::vector<uint16_t>> all;
	while (fread(p.data(), 2, p.size(), in) == p.size()) {
		all.push_back(p);
	}
	std::vector<float> q(all.size() * 8);
	REQUIRE(fread(q.data(), 4, q.size(), po) == q.size());
	feed(g, all[0], XRT_BACKGROUND_CAMERA_MIXED, 0, 60); // the model loads
	std::this_thread::sleep_for(std::chrono::milliseconds(2500));
	int late = 0;
	auto next = std::chrono::steady_clock::now();
	for (size_t i = 0; i < all.size(); i++) {
		auto f = frame_of(all[i]);
		for (int e = 0; e < 2; e++) {
			memcpy(&f.poses[e].orientation, &q[i * 8 + e * 4], 16);
		}
		(void)g.layers(XRT_BACKGROUND_CAMERA_MIXED);
		g.source.sink(g.source.user, &f);
		for (int e = 0; e < 2; e++) {
			const auto img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), e, f.poses[e]);
			fwrite(img.data(), 1, img.size(), out);
		}
		next += std::chrono::microseconds(16667);
		late += std::chrono::steady_clock::now() > next ? 1 : 0;
		std::this_thread::sleep_until(next);
	}
	printf("%zu pictures, %d late\n", all.size(), late);
	fclose(out);
}

TEST_CASE("Recolor: a recording's own pictures, live", "[.][recolorfine]")
{
	// RECOLOR_VIEW pixels are 90 degrees; what's kept is the middle RECOLOR_KEEP of them.
	NEED_GPU(g);
	constexpr size_t stride = 1024, rows = 1016, points = 257;
	FILE *in = fopen(getenv("RECOLOR_IN"), "rb"), *raw = fopen(getenv("RECOLOR_RAW"), "rb"),
	     *le = fopen(getenv("RECOLOR_LENSFILE"), "rb"), *po = fopen(getenv("RECOLOR_POSES"), "rb"),
	     *out = fopen(getenv("RECOLOR_OUT"), "wb");
	REQUIRE((in && raw && le && po && out));
	const uint32_t keep = (uint32_t)atoi(getenv("RECOLOR_KEEP"));
	std::vector<float> lens(2 * 2 * points * points), q;
	REQUIRE(fread(lens.data(), 4, lens.size(), le) == lens.size());
	std::vector<uint16_t> p(2 * kEye * kEye);
	std::vector<uint8_t> b(2 * stride * rows);
	std::vector<std::vector<uint16_t>> all;
	std::vector<std::vector<uint8_t>> own;
	while (fread(p.data(), 2, p.size(), in) == p.size() && fread(b.data(), 1, b.size(), raw) == b.size()) {
		all.push_back(p);
		own.push_back(b);
	}
	q.resize(all.size() * 14);
	REQUIRE(fread(q.data(), 4, q.size(), po) == q.size());
	auto frame = [&](size_t i) {
		auto f = frame_of(all[i]);
		for (int e = 0; e < 2; e++) {
			memcpy(&f.poses[e].orientation, &q[i * 14 + e * 7], 16);
			memcpy(&f.poses[e].position, &q[i * 14 + e * 7 + 4], 12);
			f.raw[e] = own[i].data() + e * stride * rows;
			f.lens[e] = lens.data() + e * 2 * points * points;
		}
		f.raw_stride = stride;
		f.raw_size = rows;
		f.lens_size = points;
		return f;
	};
	for (int i = 0; i < 60; i++) {
		auto f = frame(0);
		(void)g.layers(XRT_BACKGROUND_CAMERA_MIXED);
		g.source.sink(g.source.user, &f);
		std::this_thread::sleep_for(std::chrono::milliseconds(16));
	}
	double ms = 0;
	// RECOLOR_PACE_MS: a picture this often at most (16.7: the headset's 60), so the model's own clock sees as many
	// pictures as live. 0: as fast as they're drawn.
	const double pace_ms = getenv("RECOLOR_PACE_MS") != nullptr ? atof(getenv("RECOLOR_PACE_MS")) : 0.0;
	auto next = std::chrono::steady_clock::now();
	for (size_t i = 0; i < all.size(); i++) {
		auto f = frame(i);
		(void)g.layers(XRT_BACKGROUND_CAMERA_MIXED);
		std::this_thread::sleep_until(next);
		next += std::chrono::microseconds((int64_t)(pace_ms * 1000));
		const auto t = std::chrono::steady_clock::now();
		f.exposure_ns = (int64_t)os_monotonic_get_ns();
		g.source.sink(g.source.user, &f);
		ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
		for (int e = 0; e < 2; e++) {
			const auto img = g.render(list(*g.layers(XRT_BACKGROUND_CAMERA_MIXED)), e, f.poses[e]);
			for (uint32_t y = 0; y < keep; y++) {
				fwrite(&img[(((size_t)(kSize - keep) / 2 + y) * kSize + (kSize - keep) / 2) * 4], 4, keep, out);
			}
		}
	}
	printf("%zu pictures, %.2f ms each\n", all.size(), ms / all.size());
	fclose(out);
}
#endif
