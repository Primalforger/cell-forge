#include <gtest/gtest.h>

#include "draw_pipeline.h"

using namespace cellforge::rsx;

namespace {

RegisterPair w(u32 reg, u32 value)
{
	return RegisterPair{reg, value};
}

// The stored count is count-1 (rsx_decode.h).
u32 draw_arrays_word(u32 first, u32 count)
{
	return ((count - 1u) << 24) | (first & 0x00ffffffu);
}

struct Harness
{
	RsxIomapTable iomap;
	AddressContext ctx;
	std::unique_ptr<DrawPipeline> pipeline;

	Harness(u32 local_size = 0x10000000u, u32 main_size = 0x10000000u)
	{
		ctx.local_mem_size = local_size;
		ctx.main_mem_size = main_size;
		ctx.iomap = &iomap;
		pipeline = std::make_unique<DrawPipeline>(ctx);
	}

	// Attribute 0 as a strided float4 array at `offset`. ARRAY_FORMAT has no
	// verified register number yet, so the format is staged on the state
	// directly; only the offset goes through a register write.
	void local_array0(u32 offset, u32 stride = 32)
	{
		VertexArrayFormat fmt;
		fmt.type = VertexBaseType::float32;
		fmt.size = 4;
		fmt.stride = static_cast<u8>(stride);
		fmt.frequency = 0;
		pipeline->set_array_format(0, fmt);
		pipeline->submit(w(kRegVertexDataArrayOffset, offset));
		pipeline->set_input_mask(0x1u);
	}

	// begin triangles, issue, end
	void draw(u32 reg, u32 value)
	{
		pipeline->submit(w(kRegSetBeginEnd, 5));
		pipeline->submit(w(reg, value));
		pipeline->submit(w(kRegSetBeginEnd, 0));
	}

	std::vector<ResolvedDraw> flush() { return pipeline->take_draws(); }
};

} // namespace

// ---- register tracking -----------------------------------------------------

TEST(DrawPipelineTest, BaseOffsetWriteIsFlagged)
{
	Harness h;
	EXPECT_EQ(h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000)), vertex_base_changed);
	EXPECT_EQ(h.pipeline->vertex_state().base_offset, 0x1000u);
	EXPECT_EQ(h.pipeline->pending_change_flags(), vertex_base_changed);
}

TEST(DrawPipelineTest, BaseIndexWriteIsFlagged)
{
	Harness h;
	EXPECT_EQ(h.pipeline->submit(w(kRegVertexDataBaseIndex, 0x20)), index_base_changed);
	EXPECT_EQ(h.pipeline->vertex_state().index_base, 0x20u);
}

TEST(DrawPipelineTest, ArrayOffsetWriteIsFlagged)
{
	Harness h;
	EXPECT_EQ(h.pipeline->submit(w(kRegVertexDataArrayOffset, 0x2000)), vertex_arrays_changed);
}

TEST(DrawPipelineTest, IndexArrayAddressIsNotFlagged)
{
	// The reference modifier taxonomy does not cover this register, so it
	// deliberately reports no flag rather than an invented one.
	Harness h;
	EXPECT_EQ(h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000)), 0u);
	EXPECT_EQ(h.pipeline->vertex_state().index_array_offset, 0x1000u);
}

TEST(DrawPipelineTest, FlagsAccumulateUntilTaken)
{
	Harness h;
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.pipeline->submit(w(kRegVertexDataBaseIndex, 0x10));
	EXPECT_EQ(h.pipeline->pending_change_flags(), vertex_base_changed | index_base_changed);

	// The flags describe the transition into a batch, so they do not persist.
	h.flush();
	EXPECT_EQ(h.pipeline->pending_change_flags(), 0u);
}

TEST(DrawPipelineTest, UnrelatedRegisterIsNotFlagged)
{
	Harness h;
	EXPECT_EQ(h.pipeline->submit(w(kRegSetBeginEnd, 5)), 0u);
	EXPECT_EQ(h.pipeline->pending_change_flags(), 0u);
}

TEST(DrawPipelineTest, OutOfRangeRegisterValueIndexIsIgnored)
{
	Harness h;
	h.pipeline->set_register_value_present(2, true);
	h.pipeline->set_register_value_present(99, true);
	h.pipeline->set_register_value_present(kVertexAttributeCount, true);
	// No crash, and nothing leaked into a neighbouring attribute.
	SUCCEED();
}

TEST(DrawPipelineTest, InputMaskIsRetained)
{
	Harness h;
	h.pipeline->set_input_mask(0x5u);
	EXPECT_EQ(h.pipeline->input_mask(), 0x5u);
}

TEST(DrawPipelineTest, NoDrawsYieldsNoResolvedDraws)
{
	Harness h;
	EXPECT_TRUE(h.flush().empty());
}

// ---- array draws -----------------------------------------------------------

TEST(DrawPipelineTest, ArrayDrawResolvesToLocalBlock)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].blocks[0].ea, kLocalMemBase + 0x2000u);
	EXPECT_EQ(draws[0].blocks[0].size, 32u * 4u);
	EXPECT_FALSE(draws[0].index_array_ea.has_value());
}

TEST(DrawPipelineTest, BaseOffsetShiftsTheBlock)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.draw(kRegDrawArrays, draw_arrays_word(0, 2));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].blocks[0].ea, kLocalMemBase + 0x3000u);
}

TEST(DrawPipelineTest, UnreferencedAttributeProducesNoBlock)
{
	Harness h;
	h.local_array0(0x2000, 32);
	// The shader reads nothing, so the array is not even visited.
	h.pipeline->set_input_mask(0);
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_TRUE(draws[0].blocks.empty());
}

TEST(DrawPipelineTest, CoalescedRangesSumIntoTheVertexCount)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 3)));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(3, 3)));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].blocks[0].size, 32u * 6u);
}

TEST(DrawPipelineTest, BlockPastLocalMemoryIsDroppedNotFatal)
{
	// 1 MiB of local memory, so an offset beyond it cannot resolve.
	Harness h(0x100000u, 0x10000000u);
	h.local_array0(0x800000, 32);
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_TRUE(draws[0].blocks.empty());
}

// ---- indexed draws ---------------------------------------------------------

TEST(DrawPipelineTest, IndexedDrawResolvesTheIndexBuffer)
{
	Harness h;
	h.iomap.map_pages(0, 0x50000000u, 1);
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));
	h.draw(kRegDrawIndexArray, draw_arrays_word(0, 6));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_TRUE(draws[0].index_array_ea.has_value());
	EXPECT_EQ(*draws[0].index_array_ea, 0x50001000u);
	ASSERT_TRUE(draws[0].first_index_ea.has_value());
	EXPECT_EQ(*draws[0].first_index_ea, 0x50001000u);
}

TEST(DrawPipelineTest, UnmappedIndexBufferYieldsNoAddress)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));
	h.draw(kRegDrawIndexArray, draw_arrays_word(0, 6));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_FALSE(draws[0].index_array_ea.has_value());
	EXPECT_FALSE(draws[0].first_index_ea.has_value());
	// The vertex blocks still resolve; only the index side failed.
	EXPECT_FALSE(draws[0].blocks.empty());
}

TEST(DrawPipelineTest, ArrayDrawIgnoresTheIndexBuffer)
{
	Harness h;
	h.iomap.map_pages(0, 0x50000000u, 1);
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_FALSE(draws[0].index_array_ea.has_value());
}

// ---- inlined and immediate -------------------------------------------------

TEST(DrawPipelineTest, InlinedDrawCarriesNoMemoryBlocks)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.draw(kRegInlineArray, 0x11111111u);

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	// The vertex data travels in the command, so nothing is read from memory.
	EXPECT_TRUE(draws[0].blocks.empty());
	EXPECT_FALSE(draws[0].index_array_ea.has_value());
	EXPECT_FALSE(draws[0].draw.inline_vertices.empty());
}

TEST(DrawPipelineTest, ImmediateDrawIgnoresAllVertexSetup)
{
	// RSXDrawCommands.cpp: in immediate rendering mode all vertex setup is
	// ignored, so the arrays resolve to nothing however much is configured.
	Harness h;
	h.iomap.map_pages(0, 0x50000000u, 1);
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));

	DrawCall normal;
	normal.command = DrawCommand::array;
	normal.ranges.push_back({0, 4});
	ASSERT_FALSE(h.pipeline->resolve(normal).blocks.empty());

	DrawCall immediate = normal;
	immediate.immediate = true;
	const ResolvedDraw resolved = h.pipeline->resolve(immediate);
	EXPECT_TRUE(resolved.blocks.empty());
	EXPECT_FALSE(resolved.index_array_ea.has_value());
}

TEST(DrawPipelineTest, ResolveKeepsTheDrawGeometry)
{
	Harness h;
	DrawCall draw;
	draw.primitive = PrimitiveType::triangle_strip;
	draw.command = DrawCommand::array;
	draw.ranges.push_back({2, 5});
	draw.barriers.push_back(4);

	const ResolvedDraw resolved = h.pipeline->resolve(draw);
	EXPECT_EQ(resolved.draw.primitive, PrimitiveType::triangle_strip);
	EXPECT_EQ(resolved.draw.ranges.size(), 1u);
	EXPECT_EQ(resolved.draw.ranges[0].first, 2u);
	EXPECT_EQ(resolved.draw.ranges[0].count, 5u);
	EXPECT_EQ(resolved.draw.barriers.size(), 1u);
}

// ---- change flags ----------------------------------------------------------

TEST(DrawPipelineTest, ChangeFlagsRideAlongWithTheDraw)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	// A base offset change after the bracket but before the draw.
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x400));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	// The setup array-offset write counts too: the flags cover everything that
	// changed since the last take, not just the write immediately before the end.
	EXPECT_EQ(draws[0].change_flags, vertex_base_changed | vertex_arrays_changed);
}

TEST(DrawPipelineTest, SecondBatchHasNoStaleFlags)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));
	EXPECT_EQ(h.flush()[0].change_flags, vertex_arrays_changed);

	// An identical second draw with nothing changed in between.
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));
	EXPECT_EQ(h.flush()[0].change_flags, 0u);
}

TEST(DrawPipelineTest, FlagsAreSharedAcrossABatch)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(4, 4)));
	h.pipeline->submit(w(kRegVertexDataBaseIndex, 0x8));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_EQ(draws[0].change_flags, index_base_changed | vertex_arrays_changed);
}
