#include <gtest/gtest.h>

#include "primitive_assembler.h"

using namespace cellforge::rsx;

namespace {

AssembledPrimitives assemble(PrimitiveType type, std::vector<u32> src, bool restart = false, u32 restart_index = 0xFFFF)
{
	return assemble_primitives(type, src, IndexArrayType::u16, restart, restart_index);
}

} // namespace

TEST(PrimitiveAssembler, IsNativeMatchesReference)
{
	EXPECT_TRUE(is_primitive_native(PrimitiveType::points));
	EXPECT_TRUE(is_primitive_native(PrimitiveType::lines));
	EXPECT_TRUE(is_primitive_native(PrimitiveType::line_strip));
	EXPECT_TRUE(is_primitive_native(PrimitiveType::triangles));
	EXPECT_TRUE(is_primitive_native(PrimitiveType::triangle_strip));
	EXPECT_TRUE(is_primitive_native(PrimitiveType::quad_strip));

	EXPECT_FALSE(is_primitive_native(PrimitiveType::line_loop));
	EXPECT_FALSE(is_primitive_native(PrimitiveType::polygon));
	EXPECT_FALSE(is_primitive_native(PrimitiveType::triangle_fan));
	EXPECT_FALSE(is_primitive_native(PrimitiveType::quads));
}

TEST(PrimitiveAssembler, IndexCountMatchesReference)
{
	EXPECT_EQ(primitive_index_count(PrimitiveType::triangles, 9u), 9u);
	EXPECT_EQ(primitive_index_count(PrimitiveType::triangle_strip, 9u), 9u);
	EXPECT_EQ(primitive_index_count(PrimitiveType::line_loop, 4u), 5u);
	EXPECT_EQ(primitive_index_count(PrimitiveType::triangle_fan, 5u), 9u);
	EXPECT_EQ(primitive_index_count(PrimitiveType::polygon, 5u), 9u);
	EXPECT_EQ(primitive_index_count(PrimitiveType::quads, 8u), 12u);
	// Guard the underflow the reference leaves implicit.
	EXPECT_EQ(primitive_index_count(PrimitiveType::triangle_fan, 1u), 0u);
}

TEST(PrimitiveAssembler, NativePassesThroughUnchanged)
{
	const auto a = assemble(PrimitiveType::triangles, {0, 1, 2, 3, 4, 5});
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 3, 4, 5}));
	EXPECT_EQ(a.min_index, 0u);
	EXPECT_EQ(a.max_index, 5u);
}

TEST(PrimitiveAssembler, TriangleFanExpandsToTriangles)
{
	const auto a = assemble(PrimitiveType::triangle_fan, {0, 1, 2, 3});
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 0, 2, 3}));
	EXPECT_EQ(a.min_index, 0u);
	EXPECT_EQ(a.max_index, 3u);
}

TEST(PrimitiveAssembler, PolygonExpandsLikeAFan)
{
	const auto a = assemble(PrimitiveType::polygon, {10, 20, 30, 40});
	EXPECT_EQ(a.indices, (std::vector<u32>{10, 20, 30, 10, 30, 40}));
	EXPECT_EQ(a.min_index, 10u);
	EXPECT_EQ(a.max_index, 40u);
}

TEST(PrimitiveAssembler, QuadsExpandToTwoTriangles)
{
	const auto a = assemble(PrimitiveType::quads, {0, 1, 2, 3});
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 2, 3, 0}));
	// An incomplete trailing set is dropped.
	const auto b = assemble(PrimitiveType::quads, {0, 1, 2, 3, 4, 5});
	EXPECT_EQ(b.indices, (std::vector<u32>{0, 1, 2, 2, 3, 0}));
}

TEST(PrimitiveAssembler, LineLoopClosesTheLoop)
{
	// Non-indexed line loops are handed the sequential range 0..n-1.
	const auto a = assemble(PrimitiveType::line_loop, {0, 1, 2});
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 0}));
	// The closing index is not part of the bounds; here it is in range anyway.
	EXPECT_EQ(a.min_index, 0u);
	EXPECT_EQ(a.max_index, 2u);
}

TEST(PrimitiveAssembler, RestartSurvivesInAStrip)
{
	// A strip depends on the restart marker, so it is kept -- normalised to the
	// index limit -- to break the strip, and excluded from the bounds.
	const auto a = assemble(PrimitiveType::triangle_strip, {0, 1, 2, 0xFFFF, 3, 4, 5}, true, 0xFFFF);
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 0xFFFF, 3, 4, 5}));
	EXPECT_EQ(a.min_index, 0u);
	EXPECT_EQ(a.max_index, 5u);
}

TEST(PrimitiveAssembler, RestartIsDroppedForIndependentPrimitives)
{
	// Lines are independent, so a restart marker carries no information and is
	// simply removed.
	const auto a = assemble(PrimitiveType::lines, {0, 1, 0xFFFF, 2, 3}, true, 0xFFFF);
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 3}));
	EXPECT_EQ(a.min_index, 0u);
	EXPECT_EQ(a.max_index, 3u);
}

TEST(PrimitiveAssembler, FanRestartReAnchors)
{
	const auto a = assemble(PrimitiveType::triangle_fan, {0, 1, 2, 0xFFFF, 3, 4, 5}, true, 0xFFFF);
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 3, 4, 5}));
	EXPECT_EQ(a.min_index, 0u);
	EXPECT_EQ(a.max_index, 5u);
}

TEST(PrimitiveAssembler, U16RestartIsDisabledWhenUnrepresentable)
{
	// A 16-bit index can never equal 0x10000, so restart cannot trip and the
	// marker passes through as an ordinary index.
	const auto a = assemble_primitives(PrimitiveType::lines, {5, 6, 7}, IndexArrayType::u16, true, 0x10000);
	EXPECT_EQ(a.indices, (std::vector<u32>{5, 6, 7}));
	EXPECT_EQ(a.min_index, 5u);
	EXPECT_EQ(a.max_index, 7u);
}

TEST(PrimitiveAssembler, NoIndicesLeavesBoundsAtTheLimits)
{
	const auto a = assemble(PrimitiveType::triangles, {});
	EXPECT_TRUE(a.indices.empty());
	EXPECT_EQ(a.min_index, 0xFFFFu);
	EXPECT_EQ(a.max_index, 0u);
}
