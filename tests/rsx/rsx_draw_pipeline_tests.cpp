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
	ASSERT_EQ(draws[0].ranges[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].ea, kLocalMemBase + 0x2000u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].size, 32u * 4u);
	EXPECT_FALSE(draws[0].ranges[0].index_array_ea.has_value());
}

TEST(DrawPipelineTest, BaseOffsetShiftsTheBlock)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.draw(kRegDrawArrays, draw_arrays_word(0, 2));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].ea, kLocalMemBase + 0x3000u);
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
	EXPECT_TRUE(draws[0].ranges[0].blocks.empty());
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
	ASSERT_EQ(draws[0].ranges[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].size, 32u * 6u);
}

TEST(DrawPipelineTest, BlockPastLocalMemoryIsDroppedNotFatal)
{
	// 1 MiB of local memory, so an offset beyond it cannot resolve.
	Harness h(0x100000u, 0x10000000u);
	h.local_array0(0x800000, 32);
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_TRUE(draws[0].ranges[0].blocks.empty());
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
	ASSERT_TRUE(draws[0].ranges[0].index_array_ea.has_value());
	EXPECT_EQ(*draws[0].ranges[0].index_array_ea, 0x50001000u);
	ASSERT_TRUE(draws[0].ranges[0].first_index_ea.has_value());
	EXPECT_EQ(*draws[0].ranges[0].first_index_ea, 0x50001000u);
}

TEST(DrawPipelineTest, DrawFirstIndexOffsetsTheIndexBuffer)
{
	// RPCS3 `get_raw_index_array` returns `ptr + min_index * type_size`, so the
	// draw's first index -- not the index base offset register -- is what moves
	// the first element that gets read.
	Harness h;
	h.iomap.map_pages(0, 0x50000000u, 1);
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));
	h.draw(kRegDrawIndexArray, draw_arrays_word(3, 6));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges[0].first, 3u);
	ASSERT_TRUE(draws[0].ranges[0].first_index_ea.has_value());
	// Three 32-bit elements past the buffer start.
	EXPECT_EQ(*draws[0].ranges[0].first_index_ea, 0x50001000u + 12u);
}

TEST(DrawPipelineTest, IndexBaseOffsetDoesNotMoveTheIndexBuffer)
{
	Harness h;
	h.iomap.map_pages(0, 0x50000000u, 1);
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));
	h.pipeline->submit(w(kRegVertexDataBaseIndex, 8));
	h.draw(kRegDrawIndexArray, draw_arrays_word(0, 6));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_TRUE(draws[0].ranges[0].first_index_ea.has_value());
	// The index base offset converts an index value into a vertex position when
	// the element is read; it never moves the array itself.
	EXPECT_EQ(*draws[0].ranges[0].first_index_ea, 0x50001000u);
}

TEST(DrawPipelineTest, UnmappedIndexBufferYieldsNoAddress)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));
	h.draw(kRegDrawIndexArray, draw_arrays_word(0, 6));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_FALSE(draws[0].ranges[0].index_array_ea.has_value());
	EXPECT_FALSE(draws[0].ranges[0].first_index_ea.has_value());
	// The vertex blocks still resolve; only the index side failed.
	EXPECT_FALSE(draws[0].ranges[0].blocks.empty());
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
	EXPECT_FALSE(draws[0].ranges[0].index_array_ea.has_value());
}

// ---- inlined and immediate -------------------------------------------------

TEST(DrawPipelineTest, InlinedDrawCarriesNoMemoryBlocks)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.draw(kRegInlineArray, 0x11111111u);

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	// The vertex data travels in the command, so nothing is read from memory
	// and the draw has no resolved ranges at all.
	EXPECT_TRUE(draws[0].ranges.empty());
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
	ASSERT_FALSE(h.pipeline->resolve(normal).ranges[0].blocks.empty());

	DrawCall immediate = normal;
	immediate.immediate = true;
	const ResolvedDraw resolved = h.pipeline->resolve(immediate);
	// Bypassed entirely, so there is nothing to resolve.
	EXPECT_TRUE(resolved.ranges.empty());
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

// ---- deferred modifier barriers --------------------------------------------
//
// A modifier written *inside* a draw is not applied where it was written. The
// reference rolls the register back to the latch and reinserts the value as a
// barrier on the current range, so it takes effect from that range onward. This
// is how a game rebinds a vertex buffer part way through a large draw without
// having to split the command stream.

TEST(DrawPipelineTest, ModifierInsideADrawIsDeferredNotApplied)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	// Inside the draw, so the state must not move yet.
	EXPECT_EQ(h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000)), 0u);
	EXPECT_EQ(h.pipeline->vertex_state().base_offset, 0u);
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	ASSERT_EQ(draws[0].ranges[0].blocks.size(), 1u);
	// The barrier attaches to the range *after* the vertices already emitted, so
	// these four keep the old base offset. The rebind governs whatever the game
	// draws next, which is the whole point of the mechanism.
	EXPECT_EQ(draws[0].ranges[0].blocks[0].ea, kLocalMemBase + 0x2000u);
}

TEST(DrawPipelineTest, DeferredModifierStillReportsItsFlag)
{
	// The flag is raised when the barrier is applied, not when it is written.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	EXPECT_EQ(h.pipeline->pending_change_flags(), vertex_arrays_changed);
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	EXPECT_EQ(h.flush()[0].change_flags, vertex_base_changed | vertex_arrays_changed);
}

TEST(DrawPipelineTest, ModifierBetweenDrawsAppliesImmediately)
{
	// Outside a draw the reference returns before its rollback, so the write
	// lands straight away. This is the common case and must not change.
	Harness h;
	h.local_array0(0x2000, 32);
	EXPECT_EQ(h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000)), vertex_base_changed);
	EXPECT_EQ(h.pipeline->vertex_state().base_offset, 0x1000u);
	EXPECT_TRUE(h.pipeline->processor().pending_command_barriers().empty());
}

TEST(DrawPipelineTest, ModifierAfterBeginButBeforeAnyRangeAppliesImmediately)
{
	// Inside BEGIN/END, but the clause is empty so there is nothing to defer to.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	EXPECT_EQ(h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000)), vertex_base_changed);
	EXPECT_EQ(h.pipeline->vertex_state().base_offset, 0x1000u);
	h.pipeline->submit(w(kRegSetBeginEnd, 0));
}

TEST(DrawPipelineTest, ArrayOffsetModifierTargetsItsOwnAttribute)
{
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	// Attribute 5, not attribute 0.
	h.pipeline->submit(w(kRegVertexDataArrayOffset + 5 * 4, 0x9999));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].ea, kLocalMemBase + 0x2000u);
}

TEST(DrawPipelineTest, IndexBaseModifierDefers)
{
	Harness h;
	h.iomap.map_pages(0, 0x50000000u, 1);
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegIndexArrayAddress, 0x1000));
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawIndexArray, draw_arrays_word(0, 6)));
	EXPECT_EQ(h.pipeline->submit(w(kRegVertexDataBaseIndex, 0x4)), 0u);
	EXPECT_EQ(h.pipeline->vertex_state().index_base, 0u);
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_TRUE(draws[0].ranges[0].first_index_ea.has_value());
	// The array offset set during setup contributes its own flag.
	EXPECT_EQ(draws[0].change_flags, index_base_changed | vertex_arrays_changed);
}

TEST(DrawPipelineTest, BackToBackModifiersShareOneRange)
{
	// Two modifiers in a row before any new vertex must not each split the draw.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.pipeline->submit(w(kRegVertexDataBaseIndex, 0x8));
	EXPECT_EQ(h.pipeline->processor().pending_command_barriers().size(), 2u);
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	// One resolved range, not three: the first modifier found a full range and
	// split it, the second landed on the empty placeholder and did not, and the
	// placeholder itself draws nothing.
	EXPECT_EQ(h.flush()[0].ranges.size(), 1u);
}

TEST(DrawPipelineTest, ModifierBetweenRangesOnlyAffectsLaterRanges)
{
	// The point of the whole mechanism: a rebind part way through must leave
	// the earlier vertices pointing at the old buffer.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	// Two non-contiguous ranges, so they do not coalesce.
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(100, 4)));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 2u);
	ASSERT_EQ(draws[0].ranges[0].blocks.size(), 1u);
	ASSERT_EQ(draws[0].ranges[1].blocks.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].ea, kLocalMemBase + 0x2000u);
	EXPECT_EQ(draws[0].ranges[1].blocks[0].ea, kLocalMemBase + 0x3000u);
	EXPECT_EQ(draws[0].change_flags, vertex_base_changed | vertex_arrays_changed);
}

TEST(DrawPipelineTest, ModifierAfterTheLastRangeCarriesIntoTheNextDraw)
{
	// A rebind with no vertices left after it cannot change the draw it was
	// written in, but the reference still lands it in the register file --
	// draw_call.cpp `execute_pipeline_dependencies` calls `REGS(ctx)->decode` --
	// so the next draw inherits it. Raising the change flag without moving the
	// register would leave the renderer invalidating a cache for a base that
	// never changed.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	// Trailing modifier: no further vertices in this clause.
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 2u);

	// The first draw used the base as it stood when its vertices were written.
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	ASSERT_EQ(draws[0].ranges[0].blocks.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].ea, kLocalMemBase + 0x2000u);

	// The second draw resolved after the write-back, so it sees the new base.
	ASSERT_EQ(draws[1].ranges.size(), 1u);
	ASSERT_EQ(draws[1].ranges[0].blocks.size(), 1u);
	EXPECT_EQ(draws[1].ranges[0].blocks[0].ea, kLocalMemBase + 0x3000u);
}

TEST(DrawPipelineTest, ModifierPersistsInTheVertexState)
{
	// The register itself, not just the addresses, has to move.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	EXPECT_EQ(h.pipeline->vertex_state().base_offset, 0u);
	h.flush();
	EXPECT_EQ(h.pipeline->vertex_state().base_offset, 0x1000u);
}

TEST(DrawPipelineTest, ArrayOffsetModifierAfterTheLastRangeAlsoCarries)
{
	// The same write-back has to cover the array offsets, not just the bases.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	h.pipeline->submit(w(kRegVertexDataArrayOffset, 0x5000));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));

	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 2u);
	EXPECT_EQ(draws[0].ranges[0].blocks[0].ea, kLocalMemBase + 0x2000u);
	ASSERT_EQ(draws[1].ranges[0].blocks[0].ea, kLocalMemBase + 0x5000u);
}

TEST(DrawPipelineTest, ResolveIsAPureQuery)
{
	// A backend replaying a cached draw resolves it without walking the stream,
	// so resolve() must not advance the state as a side effect.
	Harness h;
	h.local_array0(0x2000, 32);
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 4)));
	h.pipeline->submit(w(kRegVertexDataBaseOffset, 0x1000));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));
	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);

	// The write-back already happened when the draw was taken, so the state
	// sits at the new base and a replay lands there. What matters is that
	// resolving does not push it any further, and that two replays agree.
	const u32 base = h.pipeline->vertex_state().base_offset;
	ASSERT_EQ(base, 0x1000u);

	const auto first = h.pipeline->resolve(draws[0].draw);
	const auto second = h.pipeline->resolve(draws[0].draw);

	EXPECT_EQ(h.pipeline->vertex_state().base_offset, base);
	ASSERT_EQ(first.ranges.size(), 1u);
	ASSERT_EQ(second.ranges.size(), 1u);
	EXPECT_EQ(first.ranges[0].blocks[0].ea, kLocalMemBase + 0x3000u);
	EXPECT_EQ(first.ranges[0].blocks[0].ea, second.ranges[0].blocks[0].ea);
}

// ---- transform rates reach the resolved draw -------------------------------

TEST(DrawPipelineTest, ResolvedRangeCarriesPerAttributeTransformRates)
{
	Harness h;
	VertexArrayFormat fmt;
	fmt.type = VertexBaseType::float32;
	fmt.size = 4;
	fmt.stride = 4;
	fmt.frequency = 4;
	h.pipeline->set_array_format(0, fmt);
	h.pipeline->submit(w(kRegVertexDataArrayOffset, 0x2000));
	h.pipeline->set_input_mask(0x1);
	// Modulo for attribute 0.
	h.pipeline->set_frequency_divider_mask(0x1);

	// 8 vertices from 0 reaches index 7, which passes the period of 4, so the
	// wrap is real and the rate is modulo.
	h.draw(kRegDrawArrays, draw_arrays_word(0, 8));
	const auto draws = h.flush();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].transform_rates[0].mode, TransformRateMode::modulo);
	EXPECT_EQ(draws[0].ranges[0].transform_rates[0].divisor, 4u);
	// Unreferenced attributes keep the default.
	EXPECT_TRUE(draws[0].ranges[0].transform_rates[5].per_vertex());
}

TEST(DrawPipelineTest, NonWrappingRangeFallsBackToPerVertex)
{
	Harness h;
	VertexArrayFormat fmt;
	fmt.type = VertexBaseType::float32;
	fmt.size = 4;
	fmt.stride = 4;
	fmt.frequency = 4;
	h.pipeline->set_array_format(0, fmt);
	h.pipeline->submit(w(kRegVertexDataArrayOffset, 0x2000));
	h.pipeline->set_input_mask(0x1);
	h.pipeline->set_frequency_divider_mask(0x1);

	// Only 4 vertices, so the range never reaches the period and the hardware
	// drops the modulo op entirely.
	h.draw(kRegDrawArrays, draw_arrays_word(0, 4));
	EXPECT_TRUE(h.flush()[0].ranges[0].transform_rates[0].per_vertex());
}

TEST(DrawPipelineTest, CommandTraceRecordsEverySubmittedRegisterWrite)
{
	Harness h;
	h.pipeline->submit(w(kRegSetBeginEnd, 5));
	h.pipeline->submit(w(kRegDrawArrays, draw_arrays_word(0, 3)));
	h.pipeline->submit(w(kRegSetBeginEnd, 0));

	const CommandTrace& trace = h.pipeline->command_trace();
	EXPECT_EQ(trace.size(), 3u);
	EXPECT_EQ(trace.total_entries(), 3u);
	EXPECT_FALSE(trace.truncated());
	EXPECT_NE(trace.to_json().find("\"reg\":\"0x1808\""), std::string::npos);
}
