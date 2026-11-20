#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <vector>

#include "cpu_rasterizer.h"
#include "render_state.h"

using namespace cellforge::rsx;

namespace {

CpuRasterVertex vertex_z(float x, float y, float z, std::array<float, 4> color)
{
	return {{x, y, z, 1.f}, color};
}

std::array<CpuRasterVertex, 3> triangle_z(float z, std::array<float, 4> color)
{
	return {
		vertex_z(-1.f, 1.f, z, color),
		vertex_z(1.f, 1.f, z, color),
		vertex_z(-1.f, -1.f, z, color),
	};
}

std::array<u8, 4> pixel(const CpuRasterResult& image, u32 x, u32 y)
{
	const std::size_t offset = (static_cast<std::size_t>(y) * image.width + x) * 4;
	return {image.rgba8[offset], image.rgba8[offset + 1], image.rgba8[offset + 2], image.rgba8[offset + 3]};
}

void observe(PipelineState& state, u32 reg, u32 value)
{
	RegisterPair pair;
	pair.set(reg, value);
	state.observe(pair);
}

TEST(RsxCpuRasterizer, ViewportTransformReproducesDefaultMapping)
{
	CpuRasterConfig default_config{4, 4};
	CpuRasterConfig viewport_config{4, 4};
	CpuViewportTransform viewport;
	viewport.offset = {2.f, 2.f, 0.f, 0.f};
	viewport.scale = {2.f, -2.f, 1.f, 1.f};
	viewport_config.viewport = viewport;

	const auto triangle = triangle_z(0.5f, {1.f, 0.f, 0.f, 1.f});
	const auto default_result = rasterize_triangle_list(triangle, default_config);
	const auto viewport_result = rasterize_triangle_list(triangle, viewport_config);
	ASSERT_TRUE(default_result.valid);
	ASSERT_TRUE(viewport_result.valid);
	EXPECT_EQ(viewport_result.covered_pixels, default_result.covered_pixels);
	EXPECT_EQ(viewport_result.rgba8, default_result.rgba8);
}

TEST(RsxCpuRasterizer, DepthTestRejectsFartherFragmentsAndWritesDepth)
{
	CpuRasterConfig config{4, 4};
	config.depth.test_enabled = true;
	config.depth.write_enabled = true;
	config.depth.function = CpuCompareFunction::less;

	const auto near_triangle = triangle_z(0.25f, {0.f, 1.f, 0.f, 1.f});
	const auto far_triangle = triangle_z(0.75f, {1.f, 0.f, 0.f, 1.f});
	std::vector<CpuRasterVertex> near_then_far(near_triangle.begin(), near_triangle.end());
	near_then_far.insert(near_then_far.end(), far_triangle.begin(), far_triangle.end());
	auto result = rasterize_triangle_list(near_then_far, config);
	ASSERT_TRUE(result.valid);
	ASSERT_EQ(result.depth.size(), 16u);
	EXPECT_EQ(pixel(result, 1, 1), (std::array<u8, 4>{0, 255, 0, 255}));
	EXPECT_FLOAT_EQ(result.depth[1 * 4 + 1], 0.25f);

	std::vector<CpuRasterVertex> far_then_near(far_triangle.begin(), far_triangle.end());
	far_then_near.insert(far_then_near.end(), near_triangle.begin(), near_triangle.end());
	result = rasterize_triangle_list(far_then_near, config);
	ASSERT_TRUE(result.valid);
	EXPECT_EQ(pixel(result, 1, 1), (std::array<u8, 4>{0, 255, 0, 255}));
	EXPECT_FLOAT_EQ(result.depth[1 * 4 + 1], 0.25f);
}

TEST(RsxCpuRasterizer, StencilTestCanRejectOrAcceptFragments)
{
	CpuRasterConfig config{4, 4};
	config.stencil.enabled = true;
	config.stencil.reference = 1;
	config.stencil.read_mask = 0xff;
	config.stencil.write_mask = 0xff;
	config.stencil.front.function = CpuCompareFunction::equal;

	const auto triangle = triangle_z(0.5f, {1.f, 0.f, 0.f, 1.f});
	auto result = rasterize_triangle_list(triangle, config);
	ASSERT_TRUE(result.valid);
	ASSERT_EQ(result.stencil.size(), 16u);
	EXPECT_EQ(result.covered_pixels, 0u);

	config.clear_stencil_buffer = true;
	config.clear_stencil = 1;
	result = rasterize_triangle_list(triangle, config);
	ASSERT_TRUE(result.valid);
	EXPECT_EQ(result.covered_pixels, 6u);
	EXPECT_EQ(result.stencil[1 * 4 + 1], 1);
}

TEST(RsxCpuRasterizer, SourceAlphaBlendingAndColorMaskAreApplied)
{
	CpuRasterConfig config{4, 4};
	config.clear_rgba = {0, 0, 255, 255};
	config.blend.enabled = true;
	config.blend.source_rgb = CpuBlendFactor::source_alpha;
	config.blend.source_alpha = CpuBlendFactor::source_alpha;
	config.blend.destination_rgb = CpuBlendFactor::one_minus_source_alpha;
	config.blend.destination_alpha = CpuBlendFactor::one_minus_source_alpha;
	config.blend.equation_rgb = CpuBlendEquation::add;
	config.blend.equation_alpha = CpuBlendEquation::add;

	const auto triangle = triangle_z(0.5f, {1.f, 0.f, 0.f, 128.f / 255.f});
	const auto result = rasterize_triangle_list(triangle, config);
	ASSERT_TRUE(result.valid);
	const auto blended = pixel(result, 1, 1);
	EXPECT_EQ(blended[0], 128);
	EXPECT_EQ(blended[1], 0);
	EXPECT_EQ(blended[2], 127);
	EXPECT_EQ(blended[3], 191);

	CpuRasterConfig masked{4, 4};
	masked.blend.write_mask = {true, false, false, true};
	const auto masked_result = rasterize_triangle_list(
		triangle_z(0.5f, {1.f, 1.f, 1.f, 1.f}), masked);
	ASSERT_TRUE(masked_result.valid);
	EXPECT_EQ(pixel(masked_result, 1, 1), (std::array<u8, 4>{255, 0, 0, 255}));
}

TEST(RsxCpuRasterizer, ClearRectIsIndependentOfScissor)
{
	CpuRasterConfig config{4, 4};
	config.clear_rgba = {9, 8, 7, 6};
	config.clear_rect = CpuScissorRect{1, 1, 2, 2};
	config.scissor = CpuScissorRect{0, 0, 1, 1};
	const auto result = rasterize_triangle_list({}, config);
	ASSERT_TRUE(result.valid);
	EXPECT_EQ(pixel(result, 1, 1), (std::array<u8, 4>{9, 8, 7, 6}));
	EXPECT_EQ(pixel(result, 2, 2), (std::array<u8, 4>{9, 8, 7, 6}));
	EXPECT_EQ(pixel(result, 0, 0), (std::array<u8, 4>{0, 0, 0, 0}));
	EXPECT_EQ(pixel(result, 3, 3), (std::array<u8, 4>{0, 0, 0, 0}));
}

TEST(RsxRenderState, DecodesSurfaceViewportAndScissor)
{
	PipelineState state;
	observe(state, 0x0200, (100u << 16) | 10u);
	observe(state, 0x0204, (50u << 16) | 7u);
	observe(state, 0x0208, 0x48u);
	EXPECT_TRUE(state.surface.clip_horizontal_seen);
	EXPECT_EQ(state.surface.clip_x(), 10u);
	EXPECT_EQ(state.surface.clip_width(), 100u);
	EXPECT_EQ(state.surface.clip_y(), 7u);
	EXPECT_EQ(state.surface.clip_height(), 50u);
	EXPECT_EQ(state.surface.color_format, SurfaceColorFormat::a8r8g8b8);
	EXPECT_EQ(state.surface.depth_format, SurfaceDepthFormat::z24s8);

	observe(state, 0x0a00, (640u << 16) | 1u);
	observe(state, 0x0a04, (360u << 16) | 2u);
	observe(state, 0x0a20, std::bit_cast<u32>(640.f));
	observe(state, 0x0a24, std::bit_cast<u32>(360.f));
	observe(state, 0x0a28, std::bit_cast<u32>(0.5f));
	observe(state, 0x0a2c, std::bit_cast<u32>(0.f));
	observe(state, 0x0a30, std::bit_cast<u32>(640.f));
	observe(state, 0x0a34, std::bit_cast<u32>(-360.f));
	observe(state, 0x0a38, std::bit_cast<u32>(0.5f));
	observe(state, 0x0a3c, std::bit_cast<u32>(0.f));
	EXPECT_TRUE(state.viewport.xy_transform_seen());
	EXPECT_TRUE(state.viewport.z_transform_seen());
	EXPECT_EQ(state.viewport.origin_x, 1u);
	EXPECT_EQ(state.viewport.width, 640u);
	EXPECT_EQ(state.viewport.origin_y, 2u);
	EXPECT_EQ(state.viewport.height, 360u);
	EXPECT_FLOAT_EQ(state.viewport.offset[0], 640.f);
	EXPECT_FLOAT_EQ(state.viewport.scale[1], -360.f);

	observe(state, 0x08c0, (100u << 16) | 5u);
	observe(state, 0x08c4, (50u << 16) | 3u);
	EXPECT_TRUE(state.scissor.seen());
	EXPECT_EQ(state.scissor.origin_x, 5u);
	EXPECT_EQ(state.scissor.origin_y, 3u);
	EXPECT_EQ(state.scissor.width, 100u);
	EXPECT_EQ(state.scissor.height, 50u);
}

TEST(RsxRenderState, DecodesBlendStencilDepthAndClear)
{
	PipelineState state;
	observe(state, 0x0310, 1);
	observe(state, 0x0314, 0x03030302u);
	observe(state, 0x0318, 0x03010300u);
	observe(state, 0x0320, 0x80078006u);
	observe(state, 0x0324, (1u << 16) | (1u << 8) | 1u);
	observe(state, 0x031c, 0x11223344u);
	EXPECT_TRUE(state.blend.enabled);
	EXPECT_EQ(state.blend.source_rgb, CpuBlendFactor::source_alpha);
	EXPECT_EQ(state.blend.source_alpha, CpuBlendFactor::one_minus_source_alpha);
	EXPECT_EQ(state.blend.destination_rgb, CpuBlendFactor::source_color);
	EXPECT_EQ(state.blend.destination_alpha, CpuBlendFactor::one_minus_source_color);
	EXPECT_EQ(state.blend.equation_rgb, CpuBlendEquation::add);
	EXPECT_EQ(state.blend.equation_alpha, CpuBlendEquation::minimum);
	EXPECT_EQ(state.blend.color, (std::array<float, 4>{0x22 / 255.f, 0x33 / 255.f, 0x44 / 255.f, 0x11 / 255.f}));
	EXPECT_EQ(state.blend.color_write_mask, (std::array<bool, 4>{true, true, true, false}));

	observe(state, 0x0328, 1);
	observe(state, 0x032c, 0x0f);
	observe(state, 0x0330, 0x0203u);
	observe(state, 0x0334, 3);
	observe(state, 0x0338, 0x0f);
	observe(state, 0x033c, 0x1e01u);
	observe(state, 0x0340, 0x1e02u);
	observe(state, 0x0344, 0x1e03u);
	observe(state, 0x0348, 1);
	observe(state, 0x0350, 0x0204u);
	observe(state, 0x0354, 4);
	observe(state, 0x035c, 0x150au);
	EXPECT_TRUE(state.stencil.test_enabled);
	EXPECT_TRUE(state.stencil.two_sided);
	EXPECT_EQ(state.stencil.mask, 0x0f);
	EXPECT_EQ(state.stencil.front.function, CpuCompareFunction::less_or_equal);
	EXPECT_EQ(state.stencil.front.reference, 3);
	EXPECT_EQ(state.stencil.front.fail, CpuStencilOperation::replace);
	EXPECT_EQ(state.stencil.front.zfail, CpuStencilOperation::increment);
	EXPECT_EQ(state.stencil.front.zpass, CpuStencilOperation::decrement);
	EXPECT_EQ(state.stencil.back.function, CpuCompareFunction::greater);
	EXPECT_EQ(state.stencil.back.reference, 4);
	EXPECT_EQ(state.stencil.back.fail, CpuStencilOperation::invert);

	observe(state, 0x0a74, 1);
	observe(state, 0x0a70, 1);
	observe(state, 0x0a6c, 0x0201u);
	observe(state, 0x0380, 1);
	observe(state, 0x0384, std::bit_cast<u32>(0.25f));
	observe(state, 0x0388, std::bit_cast<u32>(0.75f));
	EXPECT_TRUE(state.depth.test_enabled);
	EXPECT_TRUE(state.depth.write_enabled);
	EXPECT_EQ(state.depth.function, CpuCompareFunction::less);
	EXPECT_TRUE(state.depth.bounds_test_enabled);
	EXPECT_FLOAT_EQ(state.depth.bounds_min, 0.25f);
	EXPECT_FLOAT_EQ(state.depth.bounds_max, 0.75f);

	observe(state, 0x1d90, 0x11223344u);
	observe(state, 0x1d8c, 0x11223344u);
	observe(state, 0x1d94, 0xf3u);
	observe(state, 0x1d98, (100u << 16) | 10u);
	observe(state, 0x1d9c, (50u << 16) | 7u);
	EXPECT_EQ(state.clear.color, (std::array<u8, 4>{0x22, 0x33, 0x44, 0x11}));
	EXPECT_EQ(state.clear.stencil, 0x44);
	EXPECT_EQ(state.clear.z16, 0x3344u);
	EXPECT_EQ(state.clear.z24, 0x112233u);
	EXPECT_TRUE(state.clear.clear_color());
	EXPECT_TRUE(state.clear.clear_depth());
	EXPECT_TRUE(state.clear.clear_stencil());
	EXPECT_EQ(state.clear.rect_x(), 10u);
	EXPECT_EQ(state.clear.rect_y(), 7u);
	EXPECT_EQ(state.clear.rect_width(), 100u);
	EXPECT_EQ(state.clear.rect_height(), 50u);
}

} // namespace
