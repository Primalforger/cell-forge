#pragma once

#include "cpu_rasterizer.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cellforge::rsx {

// One physical device reported by the Vulkan loader. `supports_graphics` is
// true when at least one queue family can accept graphics work.
struct VulkanDeviceInfo
{
	u32 index = 0;
	std::string name;
	u32 api_version = 0;
	bool supports_graphics = false;
};

struct VulkanFrame
{
	bool valid = false;
	u32 width = 0;
	u32 height = 0;
	// Row-major RGBA8 with the first row at the top, matching CpuRasterResult.
	std::vector<u8> rgba8;
	std::string device_name;
	std::vector<std::string> errors;
};

// Enumerates every physical device visible to the loader. Empty when the
// backend was compiled out or no Vulkan runtime/device is available.
std::vector<VulkanDeviceInfo> enumerate_vulkan_devices();

// Renders an independent triangle list through a headless Vulkan pipeline.
// The pipeline uses the same homogeneous clip positions, top-left-origin
// viewport, perspective-correct color interpolation, and RGBA8 output as the
// CPU reference rasterizer. Set CELLFORGE_VULKAN_DEVICE to a device index or a
// name substring to override the default discrete-GPU-first selection.
std::optional<VulkanFrame> render_triangle_list_vulkan(
    std::span<const CpuRasterVertex> vertices, const CpuRasterConfig& config);

} // namespace cellforge::rsx
