#include "vulkan_backend.h"

#if defined(CELLFORGE_ENABLE_VULKAN)

#include "vulkan_triangle_shaders.h"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>

namespace cellforge::rsx {
namespace {

constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;

struct Vertex
{
	float position[4];
	float color[4];
};

static_assert(sizeof(Vertex) == 32, "Vulkan triangle vertices must stay tightly packed");

struct DeviceCandidate
{
	VkPhysicalDevice device = VK_NULL_HANDLE;
	u32 index = 0;
	u32 queue_family = 0;
	VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
	VulkanDeviceInfo info;
};

struct VulkanObjects
{
	VkInstance instance = VK_NULL_HANDLE;
	VkPhysicalDevice physical = VK_NULL_HANDLE;
	VkDevice device = VK_NULL_HANDLE;
	VkQueue queue = VK_NULL_HANDLE;
	VkCommandPool command_pool = VK_NULL_HANDLE;
	VkBuffer vertex_buffer = VK_NULL_HANDLE;
	VkDeviceMemory vertex_memory = VK_NULL_HANDLE;
	VkBuffer readback_buffer = VK_NULL_HANDLE;
	VkDeviceMemory readback_memory = VK_NULL_HANDLE;
	VkImage image = VK_NULL_HANDLE;
	VkDeviceMemory image_memory = VK_NULL_HANDLE;
	VkImageView image_view = VK_NULL_HANDLE;
	VkRenderPass render_pass = VK_NULL_HANDLE;
	VkFramebuffer framebuffer = VK_NULL_HANDLE;
	VkShaderModule vertex_shader = VK_NULL_HANDLE;
	VkShaderModule fragment_shader = VK_NULL_HANDLE;
	VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
	VkPipeline pipeline = VK_NULL_HANDLE;
	VkFence fence = VK_NULL_HANDLE;

	~VulkanObjects() { destroy(); }

	void destroy()
	{
		if (device != VK_NULL_HANDLE)
		{
			vkDeviceWaitIdle(device);
			if (fence != VK_NULL_HANDLE) vkDestroyFence(device, fence, nullptr);
			if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, pipeline, nullptr);
			if (pipeline_layout != VK_NULL_HANDLE)
				vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
			if (vertex_shader != VK_NULL_HANDLE)
				vkDestroyShaderModule(device, vertex_shader, nullptr);
			if (fragment_shader != VK_NULL_HANDLE)
				vkDestroyShaderModule(device, fragment_shader, nullptr);
			if (framebuffer != VK_NULL_HANDLE)
				vkDestroyFramebuffer(device, framebuffer, nullptr);
			if (render_pass != VK_NULL_HANDLE)
				vkDestroyRenderPass(device, render_pass, nullptr);
			if (image_view != VK_NULL_HANDLE) vkDestroyImageView(device, image_view, nullptr);
			if (image != VK_NULL_HANDLE) vkDestroyImage(device, image, nullptr);
			if (image_memory != VK_NULL_HANDLE) vkFreeMemory(device, image_memory, nullptr);
			if (vertex_buffer != VK_NULL_HANDLE) vkDestroyBuffer(device, vertex_buffer, nullptr);
			if (vertex_memory != VK_NULL_HANDLE) vkFreeMemory(device, vertex_memory, nullptr);
			if (readback_buffer != VK_NULL_HANDLE)
				vkDestroyBuffer(device, readback_buffer, nullptr);
			if (readback_memory != VK_NULL_HANDLE)
				vkFreeMemory(device, readback_memory, nullptr);
			if (command_pool != VK_NULL_HANDLE)
				vkDestroyCommandPool(device, command_pool, nullptr);
			vkDestroyDevice(device, nullptr);
		}
		if (instance != VK_NULL_HANDLE) vkDestroyInstance(instance, nullptr);
	}
};

bool create_instance(VkInstance& instance, std::string& error)
{
	VkApplicationInfo application{};
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "CellForge";
	application.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
	application.pEngineName = "CellForge";
	application.engineVersion = VK_MAKE_VERSION(0, 1, 0);
	application.apiVersion = VK_API_VERSION_1_0;

	VkInstanceCreateInfo create{};
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;

	const VkResult result = vkCreateInstance(&create, nullptr, &instance);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateInstance failed with VkResult " + std::to_string(result);
		return false;
	}
	return true;
}

bool gather_devices(VkInstance instance, std::vector<DeviceCandidate>& out, std::string& error)
{
	u32 count = 0;
	VkResult result = vkEnumeratePhysicalDevices(instance, &count, nullptr);
	if (result != VK_SUCCESS)
	{
		error = "vkEnumeratePhysicalDevices failed with VkResult " + std::to_string(result);
		return false;
	}
	if (count == 0) return true;

	std::vector<VkPhysicalDevice> devices(count);
	result = vkEnumeratePhysicalDevices(instance, &count, devices.data());
	if (result != VK_SUCCESS)
	{
		error = "vkEnumeratePhysicalDevices failed with VkResult " + std::to_string(result);
		return false;
	}

	for (u32 index = 0; index < count; ++index)
	{
		VkPhysicalDeviceProperties properties{};
		vkGetPhysicalDeviceProperties(devices[index], &properties);

		u32 family_count = 0;
		vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &family_count, nullptr);
		std::vector<VkQueueFamilyProperties> families(family_count);
		vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &family_count, families.data());

		u32 graphics_family = 0;
		bool graphics = false;
		for (u32 family = 0; family < family_count; ++family)
		{
			if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0)
			{
				graphics_family = family;
				graphics = true;
				break;
			}
		}

		DeviceCandidate candidate;
		candidate.device = devices[index];
		candidate.index = index;
		candidate.queue_family = graphics_family;
		candidate.type = properties.deviceType;
		candidate.info.index = index;
		candidate.info.name = properties.deviceName;
		candidate.info.api_version = properties.apiVersion;
		candidate.info.supports_graphics = graphics;
		out.push_back(std::move(candidate));
	}
	return true;
}

u32 device_type_rank(VkPhysicalDeviceType type)
{
	switch (type)
	{
	case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 0;
	case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 1;
	case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 2;
	case VK_PHYSICAL_DEVICE_TYPE_CPU: return 3;
	default: return 4;
	}
}

const DeviceCandidate* select_device(std::vector<DeviceCandidate>& candidates, std::string& error)
{
	if (candidates.empty())
	{
		error = "no Vulkan physical devices were reported";
		return nullptr;
	}

	if (const char* requested = std::getenv("CELLFORGE_VULKAN_DEVICE"); requested != nullptr && *requested != '\0')
	{
		char* end = nullptr;
		const unsigned long index = std::strtoul(requested, &end, 10);
		if (end != nullptr && *end == '\0')
		{
			for (const DeviceCandidate& candidate : candidates)
			{
				if (candidate.index == index && candidate.info.supports_graphics)
					return &candidate;
			}
		}
		else
		{
			for (const DeviceCandidate& candidate : candidates)
			{
				if (candidate.info.supports_graphics &&
				    candidate.info.name.find(requested) != std::string::npos)
					return &candidate;
			}
		}
		error = std::string("CELLFORGE_VULKAN_DEVICE did not match a graphics device: ") + requested;
		return nullptr;
	}

	std::stable_sort(candidates.begin(), candidates.end(),
	                 [](const DeviceCandidate& left, const DeviceCandidate& right) {
		                 const u32 left_rank = device_type_rank(left.type);
		                 const u32 right_rank = device_type_rank(right.type);
		                 if (left_rank != right_rank) return left_rank < right_rank;
		                 return left.index < right.index;
	                 });

	for (const DeviceCandidate& candidate : candidates)
	{
		if (candidate.info.supports_graphics) return &candidate;
	}

	error = "no Vulkan device exposes a graphics queue";
	return nullptr;
}

u32 find_memory_type(VkPhysicalDevice physical, u32 type_bits, VkMemoryPropertyFlags properties)
{
	VkPhysicalDeviceMemoryProperties memory{};
	vkGetPhysicalDeviceMemoryProperties(physical, &memory);
	for (u32 index = 0; index < memory.memoryTypeCount; ++index)
	{
		if ((type_bits & (1u << index)) != 0 &&
		    (memory.memoryTypes[index].propertyFlags & properties) == properties)
		{
			return index;
		}
	}
	return std::numeric_limits<u32>::max();
}

bool create_buffer(VulkanObjects& objects, VkDeviceSize size, VkBufferUsageFlags usage,
                   VkMemoryPropertyFlags properties, VkBuffer& buffer,
                   VkDeviceMemory& memory, std::string& error)
{
	VkBufferCreateInfo create{};
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = size;
	create.usage = usage;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	VkResult result = vkCreateBuffer(objects.device, &create, nullptr, &buffer);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateBuffer failed with VkResult " + std::to_string(result);
		return false;
	}

	VkMemoryRequirements requirements{};
	vkGetBufferMemoryRequirements(objects.device, buffer, &requirements);
	const u32 type = find_memory_type(objects.physical, requirements.memoryTypeBits, properties);
	if (type == std::numeric_limits<u32>::max())
	{
		error = "no Vulkan memory type matches the requested buffer properties";
		return false;
	}

	VkMemoryAllocateInfo allocate{};
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(objects.device, &allocate, nullptr, &memory);
	if (result != VK_SUCCESS)
	{
		error = "vkAllocateMemory failed for a buffer with VkResult " + std::to_string(result);
		return false;
	}

	result = vkBindBufferMemory(objects.device, buffer, memory, 0);
	if (result != VK_SUCCESS)
	{
		error = "vkBindBufferMemory failed with VkResult " + std::to_string(result);
		return false;
	}
	return true;
}

bool create_image(VulkanObjects& objects, u32 width, u32 height, std::string& error)
{
	VkImageCreateInfo create{};
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = kColorFormat;
	create.extent.width = width;
	create.extent.height = height;
	create.extent.depth = 1;
	create.mipLevels = 1;
	create.arrayLayers = 1;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

	VkResult result = vkCreateImage(objects.device, &create, nullptr, &objects.image);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateImage failed with VkResult " + std::to_string(result);
		return false;
	}

	VkMemoryRequirements requirements{};
	vkGetImageMemoryRequirements(objects.device, objects.image, &requirements);
	const u32 type = find_memory_type(objects.physical, requirements.memoryTypeBits,
	                                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	if (type == std::numeric_limits<u32>::max())
	{
		error = "no Vulkan device-local memory type matches the color image";
		return false;
	}

	VkMemoryAllocateInfo allocate{};
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(objects.device, &allocate, nullptr, &objects.image_memory);
	if (result != VK_SUCCESS)
	{
		error = "vkAllocateMemory failed for the color image with VkResult " +
		        std::to_string(result);
		return false;
	}

	result = vkBindImageMemory(objects.device, objects.image, objects.image_memory, 0);
	if (result != VK_SUCCESS)
	{
		error = "vkBindImageMemory failed with VkResult " + std::to_string(result);
		return false;
	}
	return true;
}

bool create_shader_module(VulkanObjects& objects, const u32* code, std::size_t words,
                          VkShaderModule& module, std::string& error)
{
	VkShaderModuleCreateInfo create{};
	create.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	create.codeSize = words * sizeof(u32);
	create.pCode = code;

	const VkResult result = vkCreateShaderModule(objects.device, &create, nullptr, &module);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateShaderModule failed with VkResult " + std::to_string(result);
		return false;
	}
	return true;
}

bool create_objects(VulkanObjects& objects, const DeviceCandidate& selected, u32 width, u32 height,
                    std::span<const CpuRasterVertex> vertices, std::string& error)
{
	objects.physical = selected.device;

	const float priority = 1.0f;
	VkDeviceQueueCreateInfo queue_create{};
	queue_create.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue_create.queueFamilyIndex = selected.queue_family;
	queue_create.queueCount = 1;
	queue_create.pQueuePriorities = &priority;

	VkDeviceCreateInfo device_create{};
	device_create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device_create.queueCreateInfoCount = 1;
	device_create.pQueueCreateInfos = &queue_create;

	VkResult result = vkCreateDevice(objects.physical, &device_create, nullptr, &objects.device);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateDevice failed with VkResult " + std::to_string(result);
		return false;
	}
	vkGetDeviceQueue(objects.device, selected.queue_family, 0, &objects.queue);

	VkCommandPoolCreateInfo pool_create{};
	pool_create.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool_create.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	pool_create.queueFamilyIndex = selected.queue_family;
	result = vkCreateCommandPool(objects.device, &pool_create, nullptr, &objects.command_pool);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateCommandPool failed with VkResult " + std::to_string(result);
		return false;
	}

	const VkDeviceSize vertex_bytes = static_cast<VkDeviceSize>(vertices.size()) * sizeof(Vertex);
	if (!create_buffer(objects, vertex_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
	                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
	                   objects.vertex_buffer, objects.vertex_memory, error))
	{
		return false;
	}

	void* mapped = nullptr;
	result = vkMapMemory(objects.device, objects.vertex_memory, 0, vertex_bytes, 0, &mapped);
	if (result != VK_SUCCESS)
	{
		error = "vkMapMemory failed for the vertex buffer with VkResult " +
		        std::to_string(result);
		return false;
	}
	Vertex* destination = static_cast<Vertex*>(mapped);
	for (std::size_t index = 0; index < vertices.size(); ++index)
	{
		for (u32 component = 0; component < 4; ++component)
		{
			destination[index].position[component] = vertices[index].position[component];
			destination[index].color[component] = vertices[index].color[component];
		}
		// The CPU reference maps NDC y to a top-left-origin target. Vulkan's
		// standard viewport maps +y downward, so flip the clip-space y here
		// instead of relying on a negative viewport height (Vulkan 1.1).
		destination[index].position[1] = -destination[index].position[1];
	}
	vkUnmapMemory(objects.device, objects.vertex_memory);

	const VkDeviceSize pixel_bytes = static_cast<VkDeviceSize>(width) * height * 4;
	if (!create_buffer(objects, pixel_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
	                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
	                   objects.readback_buffer, objects.readback_memory, error))
	{
		return false;
	}

	if (!create_image(objects, width, height, error)) return false;

	VkImageViewCreateInfo view_create{};
	view_create.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_create.image = objects.image;
	view_create.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_create.format = kColorFormat;
	view_create.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_create.subresourceRange.baseMipLevel = 0;
	view_create.subresourceRange.levelCount = 1;
	view_create.subresourceRange.baseArrayLayer = 0;
	view_create.subresourceRange.layerCount = 1;
	result = vkCreateImageView(objects.device, &view_create, nullptr, &objects.image_view);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateImageView failed with VkResult " + std::to_string(result);
		return false;
	}

	VkAttachmentDescription attachment{};
	attachment.format = kColorFormat;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

	VkAttachmentReference color_reference{};
	color_reference.attachment = 0;
	color_reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	VkSubpassDescription subpass{};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color_reference;

	VkRenderPassCreateInfo render_pass_create{};
	render_pass_create.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	render_pass_create.attachmentCount = 1;
	render_pass_create.pAttachments = &attachment;
	render_pass_create.subpassCount = 1;
	render_pass_create.pSubpasses = &subpass;
	result = vkCreateRenderPass(objects.device, &render_pass_create, nullptr,
	                            &objects.render_pass);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateRenderPass failed with VkResult " + std::to_string(result);
		return false;
	}

	VkFramebufferCreateInfo framebuffer_create{};
	framebuffer_create.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer_create.renderPass = objects.render_pass;
	framebuffer_create.attachmentCount = 1;
	framebuffer_create.pAttachments = &objects.image_view;
	framebuffer_create.width = width;
	framebuffer_create.height = height;
	framebuffer_create.layers = 1;
	result = vkCreateFramebuffer(objects.device, &framebuffer_create, nullptr,
	                             &objects.framebuffer);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateFramebuffer failed with VkResult " + std::to_string(result);
		return false;
	}

	if (!create_shader_module(objects, shaders::kTriangleVertexSpirv,
	                          sizeof(shaders::kTriangleVertexSpirv) /
	                              sizeof(shaders::kTriangleVertexSpirv[0]),
	                          objects.vertex_shader, error))
	{
		return false;
	}
	if (!create_shader_module(objects, shaders::kTriangleFragmentSpirv,
	                          sizeof(shaders::kTriangleFragmentSpirv) /
	                              sizeof(shaders::kTriangleFragmentSpirv[0]),
	                          objects.fragment_shader, error))
	{
		return false;
	}

	VkPipelineLayoutCreateInfo layout_create{};
	layout_create.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	result = vkCreatePipelineLayout(objects.device, &layout_create, nullptr,
	                                &objects.pipeline_layout);
	if (result != VK_SUCCESS)
	{
		error = "vkCreatePipelineLayout failed with VkResult " + std::to_string(result);
		return false;
	}

	VkPipelineShaderStageCreateInfo stages[2]{};
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = objects.vertex_shader;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = objects.fragment_shader;
	stages[1].pName = "main";

	VkVertexInputBindingDescription binding{};
	binding.binding = 0;
	binding.stride = sizeof(Vertex);
	binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

	VkVertexInputAttributeDescription attributes[2]{};
	attributes[0].location = 0;
	attributes[0].binding = 0;
	attributes[0].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	attributes[0].offset = offsetof(Vertex, position);
	attributes[1].location = 1;
	attributes[1].binding = 0;
	attributes[1].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	attributes[1].offset = offsetof(Vertex, color);

	VkPipelineVertexInputStateCreateInfo vertex_input{};
	vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	vertex_input.vertexBindingDescriptionCount = 1;
	vertex_input.pVertexBindingDescriptions = &binding;
	vertex_input.vertexAttributeDescriptionCount = 2;
	vertex_input.pVertexAttributeDescriptions = attributes;

	VkPipelineInputAssemblyStateCreateInfo input_assembly{};
	input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	input_assembly.primitiveRestartEnable = VK_FALSE;

	VkViewport viewport{};
	viewport.x = 0.0f;
	viewport.y = 0.0f;
	viewport.width = static_cast<float>(width);
	viewport.height = static_cast<float>(height);
	viewport.minDepth = 0.0f;
	viewport.maxDepth = 1.0f;

	VkRect2D scissor{};
	scissor.offset = {0, 0};
	scissor.extent = {width, height};

	VkPipelineViewportStateCreateInfo viewport_state{};
	viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport_state.viewportCount = 1;
	viewport_state.pViewports = &viewport;
	viewport_state.scissorCount = 1;
	viewport_state.pScissors = &scissor;

	VkPipelineRasterizationStateCreateInfo rasterization{};
	rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	rasterization.depthClampEnable = VK_FALSE;
	rasterization.rasterizerDiscardEnable = VK_FALSE;
	rasterization.polygonMode = VK_POLYGON_MODE_FILL;
	rasterization.cullMode = VK_CULL_MODE_NONE;
	rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	rasterization.depthBiasEnable = VK_FALSE;
	rasterization.lineWidth = 1.0f;

	VkPipelineMultisampleStateCreateInfo multisample{};
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	multisample.sampleShadingEnable = VK_FALSE;

	VkPipelineColorBlendAttachmentState blend_attachment{};
	blend_attachment.blendEnable = VK_FALSE;
	blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
	                                  VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

	VkPipelineColorBlendStateCreateInfo color_blend{};
	color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	color_blend.logicOpEnable = VK_FALSE;
	color_blend.attachmentCount = 1;
	color_blend.pAttachments = &blend_attachment;

	VkGraphicsPipelineCreateInfo pipeline_create{};
	pipeline_create.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	pipeline_create.stageCount = 2;
	pipeline_create.pStages = stages;
	pipeline_create.pVertexInputState = &vertex_input;
	pipeline_create.pInputAssemblyState = &input_assembly;
	pipeline_create.pViewportState = &viewport_state;
	pipeline_create.pRasterizationState = &rasterization;
	pipeline_create.pMultisampleState = &multisample;
	pipeline_create.pColorBlendState = &color_blend;
	pipeline_create.layout = objects.pipeline_layout;
	pipeline_create.renderPass = objects.render_pass;
	pipeline_create.subpass = 0;

	result = vkCreateGraphicsPipelines(objects.device, VK_NULL_HANDLE, 1, &pipeline_create,
	                                   nullptr, &objects.pipeline);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateGraphicsPipelines failed with VkResult " + std::to_string(result);
		return false;
	}

	VkFenceCreateInfo fence_create{};
	fence_create.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(objects.device, &fence_create, nullptr, &objects.fence);
	if (result != VK_SUCCESS)
	{
		error = "vkCreateFence failed with VkResult " + std::to_string(result);
		return false;
	}

	return true;
}

bool record_and_submit(VulkanObjects& objects, u32 width, u32 height,
                       std::span<const CpuRasterVertex> vertices, const CpuRasterConfig& config,
                       std::string& error)
{
	VkCommandBufferAllocateInfo allocate{};
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = objects.command_pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1;

	VkCommandBuffer command = VK_NULL_HANDLE;
	VkResult result = vkAllocateCommandBuffers(objects.device, &allocate, &command);
	if (result != VK_SUCCESS)
	{
		error = "vkAllocateCommandBuffers failed with VkResult " + std::to_string(result);
		return false;
	}

	VkCommandBufferBeginInfo begin{};
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(command, &begin);
	if (result != VK_SUCCESS)
	{
		error = "vkBeginCommandBuffer failed with VkResult " + std::to_string(result);
		return false;
	}

	VkClearValue clear{};
	for (u32 component = 0; component < 4; ++component)
		clear.color.float32[component] = static_cast<float>(config.clear_rgba[component]) / 255.0f;

	VkRenderPassBeginInfo render_pass_begin{};
	render_pass_begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	render_pass_begin.renderPass = objects.render_pass;
	render_pass_begin.framebuffer = objects.framebuffer;
	render_pass_begin.renderArea.offset = {0, 0};
	render_pass_begin.renderArea.extent = {width, height};
	render_pass_begin.clearValueCount = 1;
	render_pass_begin.pClearValues = &clear;

	vkCmdBeginRenderPass(command, &render_pass_begin, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, objects.pipeline);
	const VkDeviceSize offset = 0;
	vkCmdBindVertexBuffers(command, 0, 1, &objects.vertex_buffer, &offset);
	vkCmdDraw(command, static_cast<u32>(vertices.size()), 1, 0, 0);
	vkCmdEndRenderPass(command);

	VkBufferImageCopy region{};
	region.bufferOffset = 0;
	region.bufferRowLength = 0;
	region.bufferImageHeight = 0;
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.mipLevel = 0;
	region.imageSubresource.baseArrayLayer = 0;
	region.imageSubresource.layerCount = 1;
	region.imageOffset = {0, 0, 0};
	region.imageExtent = {width, height, 1};
	vkCmdCopyImageToBuffer(command, objects.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	                       objects.readback_buffer, 1, &region);

	VkBufferMemoryBarrier barrier{};
	barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.buffer = objects.readback_buffer;
	barrier.offset = 0;
	barrier.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
	                     0, nullptr, 1, &barrier, 0, nullptr);

	result = vkEndCommandBuffer(command);
	if (result != VK_SUCCESS)
	{
		error = "vkEndCommandBuffer failed with VkResult " + std::to_string(result);
		return false;
	}

	VkSubmitInfo submit{};
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1;
	submit.pCommandBuffers = &command;
	result = vkQueueSubmit(objects.queue, 1, &submit, objects.fence);
	if (result != VK_SUCCESS)
	{
		error = "vkQueueSubmit failed with VkResult " + std::to_string(result);
		return false;
	}

	result = vkWaitForFences(objects.device, 1, &objects.fence, VK_TRUE,
	                         std::numeric_limits<u64>::max());
	if (result != VK_SUCCESS)
	{
		error = "vkWaitForFences failed with VkResult " + std::to_string(result);
		return false;
	}
	return true;
}

} // namespace

std::vector<VulkanDeviceInfo> enumerate_vulkan_devices()
{
	std::vector<VulkanDeviceInfo> devices;
	VkInstance instance = VK_NULL_HANDLE;
	std::string error;
	if (!create_instance(instance, error)) return devices;

	std::vector<DeviceCandidate> candidates;
	if (gather_devices(instance, candidates, error))
	{
		devices.reserve(candidates.size());
		for (const DeviceCandidate& candidate : candidates) devices.push_back(candidate.info);
	}

	vkDestroyInstance(instance, nullptr);
	return devices;
}

std::optional<VulkanFrame> render_triangle_list_vulkan(
    std::span<const CpuRasterVertex> vertices, const CpuRasterConfig& config)
{
	VulkanFrame frame;
	frame.width = config.width;
	frame.height = config.height;

	if (config.width == 0 || config.height == 0 || config.width > 8192 || config.height > 8192)
	{
		frame.errors.emplace_back("Vulkan raster target dimensions are zero or exceed the bound");
		return frame;
	}
	if (vertices.empty() || vertices.size() % 3 != 0)
	{
		frame.errors.emplace_back("Vulkan triangle-list vertex count must be a non-zero multiple of three");
		return frame;
	}

	const u64 pixel_bytes =
	    static_cast<u64>(config.width) * static_cast<u64>(config.height) * 4ull;
	if (pixel_bytes > std::numeric_limits<std::size_t>::max())
	{
		frame.errors.emplace_back("Vulkan raster target byte size overflows the host size type");
		return frame;
	}

	VulkanObjects objects;
	std::string error;
	if (!create_instance(objects.instance, error))
	{
		frame.errors.push_back(std::move(error));
		return frame;
	}

	std::vector<DeviceCandidate> candidates;
	if (!gather_devices(objects.instance, candidates, error))
	{
		frame.errors.push_back(std::move(error));
		return frame;
	}
	const DeviceCandidate* selected = select_device(candidates, error);
	if (selected == nullptr)
	{
		frame.errors.push_back(std::move(error));
		return frame;
	}
	frame.device_name = selected->info.name;

	if (!create_objects(objects, *selected, config.width, config.height, vertices, error))
	{
		frame.errors.push_back(std::move(error));
		return frame;
	}
	if (!record_and_submit(objects, config.width, config.height, vertices, config, error))
	{
		frame.errors.push_back(std::move(error));
		return frame;
	}

	void* mapped = nullptr;
	const VkResult result = vkMapMemory(objects.device, objects.readback_memory, 0,
	                                   static_cast<VkDeviceSize>(pixel_bytes), 0, &mapped);
	if (result != VK_SUCCESS)
	{
		frame.errors.emplace_back("vkMapMemory failed for the readback buffer with VkResult " +
		                          std::to_string(result));
		return frame;
	}
	frame.rgba8.resize(static_cast<std::size_t>(pixel_bytes));
	std::memcpy(frame.rgba8.data(), mapped, frame.rgba8.size());
	vkUnmapMemory(objects.device, objects.readback_memory);

	frame.valid = true;
	return frame;
}

} // namespace cellforge::rsx

#else

namespace cellforge::rsx {

std::vector<VulkanDeviceInfo> enumerate_vulkan_devices() { return {}; }

std::optional<VulkanFrame> render_triangle_list_vulkan(
    std::span<const CpuRasterVertex>, const CpuRasterConfig& config)
{
	VulkanFrame frame;
	frame.width = config.width;
	frame.height = config.height;
	frame.errors.emplace_back("Vulkan backend is disabled in this build");
	return frame;
}

} // namespace cellforge::rsx

#endif
