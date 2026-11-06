#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>

#include "cpu_rasterizer.h"
#include "vulkan_backend.h"

using namespace cellforge::rsx;

namespace {

CpuRasterVertex vertex_w(float x_ndc, float y_ndc, float w, std::array<float, 4> color)
{
	return {{x_ndc * w, y_ndc * w, 0.f, w}, color};
}

bool has_graphics_device()
{
	const auto devices = enumerate_vulkan_devices();
	return std::any_of(devices.begin(), devices.end(),
	                   [](const VulkanDeviceInfo& device) { return device.supports_graphics; });
}

void expect_matches_cpu(const CpuRasterResult& cpu, const VulkanFrame& gpu, int max_delta,
                        std::size_t max_differing_pixels)
{
	ASSERT_TRUE(gpu.valid) << (gpu.errors.empty() ? "" : gpu.errors[0]);
	ASSERT_EQ(cpu.width, gpu.width);
	ASSERT_EQ(cpu.height, gpu.height);
	ASSERT_EQ(cpu.rgba8.size(), gpu.rgba8.size());

	std::size_t differing_pixels = 0;
	int worst_delta = 0;
	for (std::size_t offset = 0; offset < cpu.rgba8.size(); offset += 4)
	{
		int pixel_delta = 0;
		for (std::size_t channel = 0; channel < 4; ++channel)
		{
			const int delta = std::abs(static_cast<int>(cpu.rgba8[offset + channel]) -
			                           static_cast<int>(gpu.rgba8[offset + channel]));
			pixel_delta = std::max(pixel_delta, delta);
		}
		if (pixel_delta > max_delta)
		{
			++differing_pixels;
			worst_delta = std::max(worst_delta, pixel_delta);
		}
	}

	EXPECT_LE(differing_pixels, max_differing_pixels)
	    << "worst channel delta " << worst_delta << " on device " << gpu.device_name;
}

TEST(RsxVulkanBackend, EnumeratesPhysicalDevicesWithGraphicsQueues)
{
	const auto devices = enumerate_vulkan_devices();
	if (devices.empty()) GTEST_SKIP() << "No Vulkan runtime or physical device is available";

	const bool any_graphics =
	    std::any_of(devices.begin(), devices.end(),
	                [](const VulkanDeviceInfo& device) { return device.supports_graphics; });
	EXPECT_TRUE(any_graphics);

	for (const VulkanDeviceInfo& device : devices)
	{
		EXPECT_FALSE(device.name.empty());
	}
}

TEST(RsxVulkanBackend, MatchesCpuReferenceForFixtureTriangle)
{
	if (!has_graphics_device()) GTEST_SKIP() << "No Vulkan device exposes a graphics queue";

	CpuRasterConfig config{4, 4};
	const std::array<CpuRasterVertex, 3> triangle{
	    vertex_w(-1.f, 1.f, 1.f, {1.f, 0.f, 0.f, 1.f}),
	    vertex_w(1.f, 1.f, 2.f, {0.f, 1.f, 0.f, 1.f}),
	    vertex_w(-1.f, -1.f, 4.f, {0.f, 0.f, 1.f, 1.f}),
	};

	const CpuRasterResult cpu = rasterize_triangle_list(triangle, config);
	ASSERT_TRUE(cpu.valid) << (cpu.errors.empty() ? "" : cpu.errors[0]);
	EXPECT_EQ(cpu.covered_pixels, 6u);

	const auto gpu = render_triangle_list_vulkan(triangle, config);
	ASSERT_TRUE(gpu.has_value());
	expect_matches_cpu(cpu, *gpu, 2, 1);
}

TEST(RsxVulkanBackend, MatchesCpuReferenceForCapturedFirstFrameTriangle)
{
	if (!has_graphics_device()) GTEST_SKIP() << "No Vulkan device exposes a graphics queue";

	CpuRasterConfig config{1280, 720};
	const std::array<CpuRasterVertex, 3> triangle{
	    CpuRasterVertex{{-0.5625f, -1.f, 3.0008f, 5.f}, {0.f, 1.f, 0.f, 0.f}},
	    CpuRasterVertex{{0.5625f, -1.f, 3.0008f, 5.f}, {0.f, 0.f, 1.f, 0.f}},
	    CpuRasterVertex{{-0.5625f, 1.f, 3.0008f, 5.f}, {1.f, 0.f, 0.f, 0.f}},
	};

	const CpuRasterResult cpu = rasterize_triangle_list(triangle, config);
	ASSERT_TRUE(cpu.valid) << (cpu.errors.empty() ? "" : cpu.errors[0]);
	EXPECT_EQ(cpu.covered_pixels, 10296u);

	const auto gpu = render_triangle_list_vulkan(triangle, config);
	ASSERT_TRUE(gpu.has_value());
	const std::size_t allowed_differing =
	    (static_cast<std::size_t>(config.width) * config.height) / 10000;
	expect_matches_cpu(cpu, *gpu, 2, allowed_differing);
}

} // namespace
