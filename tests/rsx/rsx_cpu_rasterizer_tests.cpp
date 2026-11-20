#include <gtest/gtest.h>

#include <array>
#include <string>
#include <vector>

#include "cpu_rasterizer.h"

using namespace cellforge::rsx;

namespace {

CpuRasterVertex vertex(float x, float y, std::array<float, 4> color)
{
	return {{x, y, 0.f, 1.f}, color};
}

CpuRasterVertex vertex_w(float x_ndc, float y_ndc, float w, std::array<float, 4> color)
{
	return {{x_ndc * w, y_ndc * w, 0.f, w}, color};
}

std::array<CpuRasterVertex, 3> fixture_triangle()
{
	// Clip-space positions map to the top-left, top-right, and bottom-left
	// corners of a 4x4 target. CCW in the rasterizer's top-left screen space.
	return {
		vertex_w(-1.f, 1.f, 1.f, {1.f, 0.f, 0.f, 1.f}),
		vertex_w(1.f, 1.f, 2.f, {0.f, 1.f, 0.f, 1.f}),
		vertex_w(-1.f, -1.f, 4.f, {0.f, 0.f, 1.f, 1.f}),
	};
}

std::array<u8, 4> pixel(const CpuRasterResult& image, u32 x, u32 y)
{
	const std::size_t offset = (static_cast<std::size_t>(y) * image.width + x) * 4;
	return {image.rgba8[offset], image.rgba8[offset + 1], image.rgba8[offset + 2], image.rgba8[offset + 3]};
}

TEST(RsxCpuRasterizer, CoversPixelCentersAndPerspectiveInterpolatesColor)
{
	CpuRasterConfig config;
	config.width = 4;
	config.height = 4;
	const auto triangle = fixture_triangle();
	const auto result = rasterize_triangle_list(triangle, config);
	ASSERT_TRUE(result.valid) << (result.errors.empty() ? "" : result.errors[0]);
	EXPECT_EQ(result.covered_pixels, 6u);
	EXPECT_EQ(result.input_triangles, 1u);
	EXPECT_EQ(result.clipped_triangles, 1u);
	EXPECT_EQ(pixel(result, 0, 0), (std::array<u8, 4>{227, 19, 9, 255}));
	EXPECT_EQ(pixel(result, 3, 3), (std::array<u8, 4>{0, 0, 0, 0}));
}

TEST(RsxCpuRasterizer, QuadListExpandsToTwoTriangles)
{
	CpuRasterConfig config{4, 4};
	const std::array<CpuRasterVertex, 4> quad{
		vertex_w(-1.f, -1.f, 1.f, {1.f, 0.f, 0.f, 1.f}),
		vertex_w(1.f, -1.f, 1.f, {0.f, 1.f, 0.f, 1.f}),
		vertex_w(1.f, 1.f, 1.f, {0.f, 0.f, 1.f, 1.f}),
		vertex_w(-1.f, 1.f, 1.f, {1.f, 1.f, 0.f, 1.f}),
	};
	const auto result = rasterize_quad_list(quad, config);
	ASSERT_TRUE(result.valid) << (result.errors.empty() ? "" : result.errors[0]);
	EXPECT_EQ(result.input_triangles, 2u);
	EXPECT_EQ(result.covered_pixels, 16u);
	EXPECT_EQ(pixel(result, 0, 0)[3], 255);

	const std::array<CpuRasterVertex, 3> truncated{quad[0], quad[1], quad[2]};
	const auto invalid = rasterize_quad_list(truncated, config);
	EXPECT_FALSE(invalid.valid);
	ASSERT_FALSE(invalid.errors.empty());
}

TEST(RsxCpuRasterizer, PerPixelFragmentShaderInterpolatesAttributesAndSuppliesWindowPosition)
{
	CpuRasterConfig config{4, 4};
	std::array<CpuRasterVertex, 4> quad{
		vertex_w(-1.f, -1.f, 1.f, {1.f, 0.f, 0.f, 1.f}),
		vertex_w(1.f, -1.f, 1.f, {0.f, 1.f, 0.f, 1.f}),
		vertex_w(1.f, 1.f, 1.f, {0.f, 0.f, 1.f, 1.f}),
		vertex_w(-1.f, 1.f, 1.f, {1.f, 1.f, 0.f, 1.f}),
	};
	const std::array<float, 4> u_values{0.f, 1.f, 1.f, 0.f};
	for (std::size_t i = 0; i < quad.size(); ++i)
	{
		quad[i].attributes.values[4] = {u_values[i], 0.f, 0.f, 1.f};
		quad[i].attributes.valid.set(4);
	}
	ShaderVec4 wpos_at_1_2{};
	config.fragment_shader = [&wpos_at_1_2](const CpuFragmentAttributes& attributes, u32 x, u32 y) {
		if (x == 1 && y == 2) wpos_at_1_2 = attributes.values[0];
		return ShaderVec4{attributes.values[4][0], 0.f, 0.f, 1.f};
	};
	const auto result = rasterize_quad_list(quad, config);
	ASSERT_TRUE(result.valid) << (result.errors.empty() ? "" : result.errors[0]);
	EXPECT_EQ(result.covered_pixels, 16u);
	EXPECT_LT(pixel(result, 0, 0)[0], 80);
	EXPECT_GT(pixel(result, 3, 0)[0], 180);
	EXPECT_EQ(pixel(result, 0, 0)[3], 255);
	EXPECT_FLOAT_EQ(wpos_at_1_2[0], 1.5f);
	EXPECT_FLOAT_EQ(wpos_at_1_2[1], 2.5f);
	EXPECT_FLOAT_EQ(wpos_at_1_2[2], 0.f);
	EXPECT_FLOAT_EQ(wpos_at_1_2[3], 1.f);
}

TEST(RsxCpuRasterizer, WindingDoesNotChangeCoverageOrPixels)
{
	CpuRasterConfig config{4, 4};
	auto forward = fixture_triangle();
	auto reverse = forward;
	std::swap(reverse[1], reverse[2]);
	const auto a = rasterize_triangle_list(forward, config);
	const auto b = rasterize_triangle_list(reverse, config);
	ASSERT_TRUE(a.valid);
	ASSERT_TRUE(b.valid);
	EXPECT_EQ(a.covered_pixels, b.covered_pixels);
	EXPECT_EQ(a.rgba8, b.rgba8);
}

TEST(RsxCpuRasterizer, HomogeneousClippingAndScissorStayInsideTarget)
{
	CpuRasterConfig config{4, 4};
	config.scissor = CpuScissorRect{1, 1, 2, 2};
	const std::array<CpuRasterVertex, 3> partly_outside{
		vertex(-2.f, 1.f, {1.f, 0.f, 0.f, 1.f}),
		vertex(0.5f, 1.f, {0.f, 1.f, 0.f, 1.f}),
		vertex(0.f, -0.5f, {0.f, 0.f, 1.f, 1.f}),
	};
	const auto result = rasterize_triangle_list(partly_outside, config);
	ASSERT_TRUE(result.valid);
	EXPECT_GT(result.covered_pixels, 0u);
	EXPECT_LE(result.covered_pixels, 4u);
	EXPECT_EQ(pixel(result, 0, 0), config.clear_rgba);
	EXPECT_EQ(pixel(result, 3, 3), config.clear_rgba);
}

TEST(RsxCpuRasterizer, InvalidInputAndOversizedTargetsAreRejected)
{
	CpuRasterConfig too_large{8192, 8192};
	const auto no_vertices = rasterize_triangle_list({}, too_large);
	EXPECT_FALSE(no_vertices.valid);
	EXPECT_NE(no_vertices.errors[0].find("exceed"), std::string::npos);

	CpuRasterConfig valid_config{4, 4};
	const std::array<CpuRasterVertex, 2> incomplete{};
	const auto incomplete_result = rasterize_triangle_list(incomplete, valid_config);
	EXPECT_FALSE(incomplete_result.valid);
	EXPECT_NE(incomplete_result.errors[0].find("multiple of three"), std::string::npos);
}

TEST(RsxCpuRasterizer, RSXDepthClipRejectsTrianglesBelowNegativeWRange)
{
	CpuRasterConfig config{4, 4};
	auto outside = fixture_triangle();
	for (auto& v : outside) v.position[2] = -1.1f * v.position[3];
	const auto result = rasterize_triangle_list(outside, config);
	ASSERT_TRUE(result.valid);
	EXPECT_EQ(result.covered_pixels, 0u);
	EXPECT_EQ(result.discarded_triangles, 1u);

	auto near_plane = fixture_triangle();
	for (auto& v : near_plane) v.position[2] = -v.position[3];
	const auto accepted = rasterize_triangle_list(near_plane, config);
	ASSERT_TRUE(accepted.valid);
	EXPECT_EQ(accepted.covered_pixels, 6u);
}

} // namespace
