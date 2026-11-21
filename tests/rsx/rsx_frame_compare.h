#pragma once

#include <array>
#include <cstddef>
#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

#include "../../src/rsx/cpu_rasterizer.h"
#include "../../src/rsx/vulkan_backend.h"

namespace cellforge::rsx {
namespace testutil {

struct FrameTolerance
{
	int max_delta = 0;
	std::size_t max_differing_pixels = 0;
};

struct FrameDiff
{
	bool valid = false;
	std::size_t differing_pixels = 0;
	int worst_delta = 0;
	std::string error;
};

inline CpuRasterVertex vertex_w(float x_ndc, float y_ndc, float w, std::array<float, 4> color)
{
	return {{x_ndc * w, y_ndc * w, 0.f, w}, color};
}

inline bool has_graphics_device()
{
	for (const VulkanDeviceInfo& device : enumerate_vulkan_devices())
	{
		if (device.supports_graphics)
		{
			return true;
		}
	}
	return false;
}

inline FrameDiff compare_frames(const CpuRasterResult& cpu, const VulkanFrame& gpu,
                                const FrameTolerance& tolerance)
{
	FrameDiff diff;
	if (!gpu.valid)
	{
		diff.error = gpu.errors.empty() ? "invalid Vulkan frame" : gpu.errors.front();
		return diff;
	}
	if (cpu.width != gpu.width || cpu.height != gpu.height || cpu.rgba8.size() != gpu.rgba8.size())
	{
		diff.error = "CPU and GPU frame dimensions differ";
		return diff;
	}

	diff.valid = true;
	for (std::size_t offset = 0; offset < cpu.rgba8.size(); offset += 4)
	{
		int pixel_delta = 0;
		for (std::size_t channel = 0; channel < 4; ++channel)
		{
			const int delta = std::abs(static_cast<int>(cpu.rgba8[offset + channel]) -
			                           static_cast<int>(gpu.rgba8[offset + channel]));
			pixel_delta = pixel_delta < delta ? delta : pixel_delta;
		}
		if (pixel_delta > tolerance.max_delta)
		{
			++diff.differing_pixels;
			diff.worst_delta = diff.worst_delta < pixel_delta ? pixel_delta : diff.worst_delta;
		}
	}
	return diff;
}

inline void expect_frames_match(const char* tag, const CpuRasterResult& cpu, const VulkanFrame& gpu,
                                const FrameTolerance& tolerance)
{
	const FrameDiff diff = compare_frames(cpu, gpu, tolerance);
	ASSERT_TRUE(diff.valid) << tag << ": " << diff.error;
	EXPECT_LE(diff.differing_pixels, tolerance.max_differing_pixels)
	    << tag << ": worst channel delta " << diff.worst_delta << " on device " << gpu.device_name;
}

template <typename RenderGpu>
void expect_cpu_reference_match(const char* tag, const CpuRasterResult& cpu, RenderGpu&& render_gpu,
                                const FrameTolerance& tolerance)
{
	ASSERT_TRUE(cpu.valid) << tag << ": " << (cpu.errors.empty() ? "" : cpu.errors.front());
	auto gpu = render_gpu();
	ASSERT_TRUE(gpu.has_value()) << tag << ": accelerator returned no frame";
	expect_frames_match(tag, cpu, *gpu, tolerance);
}

template <std::size_t N>
void expect_cpu_vulkan_match(const char* tag, const std::array<CpuRasterVertex, N>& vertices,
                             const CpuRasterConfig& config, const FrameTolerance& tolerance)
{
	if (!has_graphics_device())
	{
		GTEST_SKIP() << "No Vulkan device exposes a graphics queue";
	}
	const std::span<const CpuRasterVertex> view(vertices.data(), vertices.size());
	const CpuRasterResult cpu = rasterize_triangle_list(view, config);
	expect_cpu_reference_match(tag, cpu,
	                           [&]() { return render_triangle_list_vulkan(view, config); }, tolerance);
}

}
}
