#include <gtest/gtest.h>

#include "command_processor.h"
#include "draw_call.h"

using namespace cellforge::rsx;

namespace {

RegisterPair reg(u32 offset, u32 value)
{
	RegisterPair pair;
	pair.set(offset, value);
	return pair;
}

// Packs a draw range the way the hardware encodes it: count is stored biased.
u32 pack_range(u32 first, u32 count)
{
	return (first & 0x00ffffffu) | (((count - 1u) & 0xffu) << 24);
}

void begin(CommandProcessor& p, PrimitiveType prim)
{
	p.submit(reg(kRegSetBeginEnd, static_cast<u32>(prim)));
}

void end(CommandProcessor& p)
{
	p.submit(reg(kRegSetBeginEnd, 0));
}

void write_word(FifoControl& f, u32 offset, u32 value)
{
	u8* p = f.window_ptr(offset);
	p[0] = static_cast<u8>(value >> 24);
	p[1] = static_cast<u8>(value >> 16);
	p[2] = static_cast<u8>(value >> 8);
	p[3] = static_cast<u8>(value);
}

} // namespace

// ---- primitive type mapping ------------------------------------------------

TEST(DrawCall, PrimitiveTypeRangeIsOneToTen)
{
	EXPECT_FALSE(to_primitive_type(0).has_value());
	EXPECT_TRUE(to_primitive_type(1).has_value());
	EXPECT_TRUE(to_primitive_type(10).has_value());
	EXPECT_FALSE(to_primitive_type(11).has_value());
	EXPECT_FALSE(to_primitive_type(0xffffffffu).has_value());
}

TEST(DrawCall, PrimitiveTypeValuesMatchGcm)
{
	EXPECT_EQ(static_cast<u32>(*to_primitive_type(1)), 1u);  // points
	EXPECT_EQ(static_cast<u32>(*to_primitive_type(5)), 5u);  // triangles
	EXPECT_EQ(static_cast<u32>(*to_primitive_type(10)), 10u); // polygon
}

TEST(DrawCall, AdjacencyDependentPrimitives)
{
	// Strips, fans, loops and polygon share vertices between primitives.
	EXPECT_FALSE(is_primitive_disjointed(PrimitiveType::triangle_strip));
	EXPECT_FALSE(is_primitive_disjointed(PrimitiveType::triangle_fan));
	EXPECT_FALSE(is_primitive_disjointed(PrimitiveType::line_strip));
	EXPECT_FALSE(is_primitive_disjointed(PrimitiveType::line_loop));
	EXPECT_FALSE(is_primitive_disjointed(PrimitiveType::quad_strip));
	EXPECT_FALSE(is_primitive_disjointed(PrimitiveType::polygon));

	EXPECT_TRUE(is_primitive_disjointed(PrimitiveType::points));
	EXPECT_TRUE(is_primitive_disjointed(PrimitiveType::lines));
	EXPECT_TRUE(is_primitive_disjointed(PrimitiveType::triangles));
	EXPECT_TRUE(is_primitive_disjointed(PrimitiveType::quads));
}

// ---- range decoding --------------------------------------------------------

TEST(DrawCall, DrawRangeDecodesStartAndCount)
{
	// count is stored biased by one, so 3 is encoded as 2.
	const DrawRangeArgs args = decode_draw_range(pack_range(0x1234, 3));
	EXPECT_EQ(args.first, 0x1234u);
	EXPECT_EQ(args.count, 3u);
}

TEST(DrawCall, DrawRangeCountOfOneEncodesAsZero)
{
	const DrawRangeArgs args = decode_draw_range(0x00000000u);
	EXPECT_EQ(args.first, 0u);
	EXPECT_EQ(args.count, 1u);
}

TEST(DrawCall, DrawRangeStartIsLimitedToTwentyFourBits)
{
	// The top 8 bits are the count, so a first value above 0xffffff truncates.
	const DrawRangeArgs args = decode_draw_range(0xffffffffu);
	EXPECT_EQ(args.first, 0x00ffffffu);
	EXPECT_EQ(args.count, 256u);
}

// ---- clause range coalescing -----------------------------------------------

TEST(DrawClause, AppendsNonContiguousRangesSeparately)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(0, 3);
	c.append(100, 3);
	EXPECT_EQ(c.to_draw_call().ranges.size(), 2u);
}

TEST(DrawClause, ContiguousRangesCoalesce)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(0, 3);
	c.append(3, 3);
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
	const DrawRange merged = c.to_draw_call().ranges[0];
	EXPECT_EQ(merged.first, 0u);
	EXPECT_EQ(merged.count, 6u);
}

TEST(DrawClause, ThreeContiguousRangesCoalesceIntoOne)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(0, 3);
	c.append(3, 3);
	c.append(6, 3);
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
	EXPECT_EQ(c.to_draw_call().ranges[0].count, 9u);
}

TEST(DrawClause, NonContiguousAfterContiguousIsNotMerged)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(0, 3);
	c.append(3, 3); // merges
	c.append(10, 3); // gap, so separate
	EXPECT_EQ(c.to_draw_call().ranges.size(), 2u);
}

TEST(DrawClause, DuplicateRangeIsRejected)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	EXPECT_TRUE(c.append(0, 3));
	// An exact repeat usually means a botched instancing setup.
	EXPECT_FALSE(c.append(0, 3));
	EXPECT_TRUE(c.duplicate_request());
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
}

TEST(DrawClause, RangesStayOrderedByFirst)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(100, 3);
	c.append(0, 3);
	c.append(50, 3);
	std::vector<u32> starts;
	for (const DrawRange& r : c.to_draw_call().ranges)
	{
		starts.push_back(r.first);
	}
	EXPECT_EQ(starts, (std::vector<u32>{0, 50, 100}));
}

TEST(DrawClause, ZeroCountPlaceholderIsFilledIn)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(0, 0); // execution barrier placeholder
	c.append(64, 3);
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
	const DrawRange filled = c.to_draw_call().ranges[0];
	EXPECT_EQ(filled.first, 64u);
	EXPECT_EQ(filled.count, 3u);
}

TEST(DrawClause, ResetDiscardsPreviousState)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(0, 3);
	c.append_inline_vertex(0x12345678u);
	c.set_primitive_barrier_enable(true);

	c.reset(PrimitiveType::lines);
	EXPECT_TRUE(c.empty());
	EXPECT_EQ(c.command(), DrawCommand::none);
	EXPECT_FALSE(c.duplicate_request());
}

// ---- primitive restart barriers -------------------------------------------

TEST(DrawClause, NoBarrierWithoutArming)
{
	DrawClause c;
	c.reset(PrimitiveType::triangle_strip);
	c.append(0, 3);
	c.append(3, 3); // contiguous on an adjacency-dependent primitive
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
	EXPECT_TRUE(c.to_draw_call().barriers.empty());
}

TEST(DrawClause, ArmedBarrierRecordsTheSeam)
{
	DrawClause c;
	c.reset(PrimitiveType::triangle_strip);
	c.append(0, 3);
	// The arm is consumed by the very next append, so it has to be set once a
	// range already exists for it to land on a merging append.
	c.set_primitive_barrier_enable(true);
	c.append(3, 3);
	// Merged into one range, but the seam is remembered.
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
	ASSERT_EQ(c.to_draw_call().barriers.size(), 1u);
	EXPECT_EQ(c.to_draw_call().barriers[0], 3u);
}

TEST(DrawClause, DisjointPrimitiveIgnoresTheBarrier)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append(0, 3);
	c.set_primitive_barrier_enable(true);
	c.append(3, 3);
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
	EXPECT_TRUE(c.to_draw_call().barriers.empty());
}

TEST(DrawClause, BarrierArmIsConsumedOnce)
{
	DrawClause c;
	c.reset(PrimitiveType::triangle_strip);
	c.append(0, 3);
	c.set_primitive_barrier_enable(true);
	c.append(3, 3); // consumes the arm, records a barrier
	ASSERT_EQ(c.to_draw_call().barriers.size(), 1u);
	c.append(6, 3); // no arm now
	EXPECT_EQ(c.to_draw_call().barriers.size(), 1u);
}

TEST(DrawClause, ArmBeforeFirstRangeIsConsumedWithNoBarrier)
{
	// Faithful to draw_clause::append: the flag is read and cleared on every
	// call, so arming before any range exists leaves nothing for the merging
	// append that follows.
	DrawClause c;
	c.reset(PrimitiveType::triangle_strip);
	c.set_primitive_barrier_enable(true);
	c.append(0, 3);
	c.append(3, 3);
	EXPECT_EQ(c.to_draw_call().ranges.size(), 1u);
	EXPECT_TRUE(c.to_draw_call().barriers.empty());
}

TEST(DrawClause, NonContiguousAppendConsumesTheArmWithoutBarrier)
{
	DrawClause c;
	c.reset(PrimitiveType::triangle_strip);
	c.append(0, 3);
	c.set_primitive_barrier_enable(true);
	c.append(100, 3); // not contiguous: nothing to merge, so no barrier
	EXPECT_EQ(c.to_draw_call().ranges.size(), 2u);
	EXPECT_TRUE(c.to_draw_call().barriers.empty());
}

// ---- inlined vertices ------------------------------------------------------

TEST(DrawCall, InlineVerticesAreByteswapped)
{
	DrawClause c;
	c.reset(PrimitiveType::triangles);
	c.append_inline_vertex(0x12345678u);
	const u32 stored = c.to_draw_call().inline_vertices[0];
	EXPECT_EQ(stored, 0x78563412u);
}

TEST(DrawCall, SwapBe32IsSelfInverse)
{
	EXPECT_EQ(swap_be32(swap_be32(0xdeadbeefu)), 0xdeadbeefu);
}

TEST(DrawClause, EmptyClauseIsEmptyAfterReset)
{
	DrawClause c;
	c.reset(PrimitiveType::points);
	EXPECT_TRUE(c.empty());
}

// ---- begin/end state machine ----------------------------------------------

TEST(CommandProcessor, BeginEndEmitsOneDraw)
{
	CommandProcessor p;
	begin(p, PrimitiveType::triangles);
	p.submit(reg(kRegDrawArrays, pack_range(0, 3)));
	end(p);

	const std::vector<DrawCall> draws = p.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_EQ(draws[0].primitive, PrimitiveType::triangles);
	EXPECT_EQ(draws[0].command, DrawCommand::array);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].first, 0u);
	EXPECT_EQ(draws[0].ranges[0].count, 3u);
}

TEST(CommandProcessor, InsideBeginEndFlag)
{
	CommandProcessor p;
	EXPECT_FALSE(p.in_begin_end());
	begin(p, PrimitiveType::points);
	EXPECT_TRUE(p.in_begin_end());
	end(p);
	EXPECT_FALSE(p.in_begin_end());
}

TEST(CommandProcessor, EmptyClauseEmitsNothing)
{
	CommandProcessor p;
	begin(p, PrimitiveType::triangles);
	end(p);
	EXPECT_TRUE(p.take_draws().empty());
}

TEST(CommandProcessor, DrawsOutsideBeginEndAreDropped)
{
	CommandProcessor p;
	// No BEGIN, so this must not produce a draw.
	p.submit(reg(kRegDrawArrays, pack_range(0, 3)));
	end(p);
	EXPECT_TRUE(p.take_draws().empty());
}

TEST(CommandProcessor, IndexArrayDrawIsIndexed)
{
	CommandProcessor p;
	begin(p, PrimitiveType::triangles);
	p.submit(reg(kRegDrawIndexArray, pack_range(7, 6)));
	end(p);

	const std::vector<DrawCall> draws = p.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_EQ(draws[0].command, DrawCommand::indexed);
	EXPECT_EQ(draws[0].ranges[0].first, 7u);
	EXPECT_EQ(draws[0].ranges[0].count, 6u);
}

TEST(CommandProcessor, InlineArrayDrawCarriesVertices)
{
	CommandProcessor p;
	begin(p, PrimitiveType::triangles);
	p.submit(reg(kRegInlineArray, 0x01020304u));
	p.submit(reg(kRegInlineArray, 0x05060708u));
	end(p);

	const std::vector<DrawCall> draws = p.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_EQ(draws[0].command, DrawCommand::inlined_array);
	EXPECT_EQ(draws[0].inline_vertices.size(), 2u);
	EXPECT_EQ(draws[0].inline_vertices[0], 0x04030201u);
}

TEST(CommandProcessor, ArrayElement16SplitsIntoTwoHalves)
{
	CommandProcessor p;
	begin(p, PrimitiveType::triangles);
	p.submit(reg(kRegArrayElement16, 0xaaaabbbb));
	end(p);

	const std::vector<DrawCall> draws = p.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].inline_vertices.size(), 2u);
	// The halves are pushed as u32 and byteswapped whole, so each 16-bit value
	// ends up in the opposite half of the slot (append_array_element takes a
	// u32 and bit_casts it through be_t<u32>).
	EXPECT_EQ(draws[0].inline_vertices[0], 0xbbbb0000u);
	EXPECT_EQ(draws[0].inline_vertices[1], 0xaaaa0000u);
}

TEST(CommandProcessor, ArrayElementsOutsideBeginEndAreDropped)
{
	CommandProcessor p;
	p.submit(reg(kRegArrayElement32, 0x11223344u));
	end(p);
	EXPECT_TRUE(p.take_draws().empty());
}

TEST(CommandProcessor, ArrayElement32OutsideBeginEndIsDropped)
{
	CommandProcessor p;
	p.submit(reg(kRegArrayElement32, 0x11223344u));
	EXPECT_TRUE(p.take_draws().empty());
}

TEST(CommandProcessor, InvalidPrimitiveIsCountedAndKeepsClauseOpen)
{
	CommandProcessor p;
	p.submit(reg(kRegSetBeginEnd, 99));
	// RPCS3 warns and leaves the clause open rather than resetting it.
	EXPECT_TRUE(p.in_begin_end());
	EXPECT_EQ(p.invalid_primitive_count(), 1u);
}

TEST(CommandProcessor, InvalidPrimitiveIncrementsCounter)
{
	CommandProcessor p;
	p.submit(reg(kRegSetBeginEnd, 11));
	EXPECT_EQ(p.invalid_primitive_count(), 1u);
}

TEST(CommandProcessor, UpperBitsOfBeginEndAreIgnored)
{
	CommandProcessor p;
	// Primitive in the low byte, noise above it.
	p.submit(reg(kRegSetBeginEnd, 0xdead0005u));
	EXPECT_TRUE(p.in_begin_end());
	EXPECT_EQ(p.invalid_primitive_count(), 0u);
	EXPECT_EQ(p.clause().primitive(), PrimitiveType::triangles);
}

TEST(CommandProcessor, TwoDrawsAreEmittedSeparately)
{
	CommandProcessor p;
	begin(p, PrimitiveType::triangles);
	p.submit(reg(kRegDrawArrays, pack_range(0, 3)));
	end(p);

	begin(p, PrimitiveType::lines);
	p.submit(reg(kRegDrawArrays, pack_range(10, 2)));
	end(p);

	const std::vector<DrawCall> draws = p.take_draws();
	ASSERT_EQ(draws.size(), 2u);
	EXPECT_EQ(draws[0].primitive, PrimitiveType::triangles);
	EXPECT_EQ(draws[1].primitive, PrimitiveType::lines);
}

TEST(CommandProcessor, TakeDrawsEmptiesTheQueue)
{
	CommandProcessor p;
	begin(p, PrimitiveType::points);
	p.submit(reg(kRegDrawArrays, pack_range(0, 1)));
	end(p);
	EXPECT_EQ(p.take_draws().size(), 1u);
	EXPECT_TRUE(p.take_draws().empty());
}

// ---- end-to-end through the FIFO ------------------------------------------

TEST(CommandProcessor, RunsAFullDrawFromTheFifo)
{
	FifoControl fifo;
	CommandProcessor p;

	// BEGIN triangles
	fifo.push((kRegSetBeginEnd & 0xfffc) | (1u << 18));
	fifo.push(static_cast<u32>(PrimitiveType::triangles));
	// DRAW_ARRAYS start=0 count=3
	fifo.push((kRegDrawArrays & 0xfffc) | (1u << 18));
	fifo.push(pack_range(0, 3));
	// DRAW_ARRAYS start=3 count=3 (contiguous, should merge)
	fifo.push((kRegDrawArrays & 0xfffc) | (1u << 18));
	fifo.push(pack_range(3, 3));
	// END
	fifo.push((kRegSetBeginEnd & 0xfffc) | (1u << 18));
	fifo.push(0);

	EXPECT_EQ(p.run(fifo), 1u);

	const std::vector<DrawCall> draws = p.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_EQ(draws[0].primitive, PrimitiveType::triangles);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].count, 6u);
}

TEST(CommandProcessor, FollowsOldJumpToTarget)
{
	FifoControl fifo;
	CommandProcessor p;
	fifo.push(kMethodOldJumpCmd | 8u);
	fifo.push(0u);
	fifo.push((kRegDrawArrays & 0xfffc) | (1u << 18));
	fifo.push(0x12345678u);

	RegisterPair pair;
	ASSERT_TRUE(p.next(fifo, pair));
	EXPECT_EQ(pair.reg, kRegDrawArrays);
	EXPECT_EQ(pair.value, 0x12345678u);
}

TEST(CommandProcessor, FollowsNewJumpToTarget)
{
	FifoControl fifo;
	CommandProcessor p;
	fifo.push(kMethodNewJumpCmd | 12u);
	fifo.push(0u);
	fifo.push(0u);
	fifo.push((kRegDrawArrays & 0xfffc) | (1u << 18));
	fifo.push(0xabcdef01u);

	RegisterPair pair;
	ASSERT_TRUE(p.next(fifo, pair));
	EXPECT_EQ(pair.reg, kRegDrawArrays);
	EXPECT_EQ(pair.value, 0xabcdef01u);
}

TEST(CommandProcessor, JumpToNextWordParsesNewlyWrittenCommand)
{
	FifoControl fifo;
	CommandProcessor p;
	const u32 jump = kMethodOldJumpCmd | 8u;
	write_word(fifo, 4, jump);
	write_word(fifo, 8, (kRegDrawArrays & 0xfffc) | (1u << 18));
	write_word(fifo, 12, 0xfeedfaceu);
	fifo.set_get(4);
	fifo.set_put(16);

	RegisterPair pair;
	ASSERT_TRUE(p.next(fifo, pair));
	EXPECT_EQ(pair.reg, kRegDrawArrays);
	EXPECT_EQ(pair.value, 0xfeedfaceu);
}

TEST(CommandProcessor, FollowsCallAndReturnToResumeStream)
{
	FifoControl fifo;
	CommandProcessor p;
	write_word(fifo, 0x00, (kRegSetReference & 0xfffc) | (1u << 18));
	write_word(fifo, 0x04, 0x12345678u);
	write_word(fifo, 0x08, kMethodReturnCmd);
	write_word(fifo, 0x0c, kMethodCallCmd | 0x00u);
	write_word(fifo, 0x10, (kRegSetBeginEnd & 0xfffc) | (1u << 18));
	write_word(fifo, 0x14, static_cast<u32>(PrimitiveType::triangles));
	write_word(fifo, 0x18, (kRegDrawArrays & 0xfffc) | (1u << 18));
	write_word(fifo, 0x1c, pack_range(0, 3));
	write_word(fifo, 0x20, (kRegSetBeginEnd & 0xfffc) | (1u << 18));
	write_word(fifo, 0x24, 0u);
	fifo.set_get(0x0c);
	fifo.set_put(0x28);

	EXPECT_EQ(p.run(fifo), 1u);
	u32 reference = 0;
	ASSERT_TRUE(p.take_reference(reference));
	EXPECT_EQ(reference, 0x12345678u);
}

TEST(CommandProcessor, JumpSpinParksUntilTargetChanges)
{
	FifoControl fifo;
	CommandProcessor p;
	const u32 jump = kMethodOldJumpCmd | 8u;
	write_word(fifo, 4, jump);
	write_word(fifo, 8, jump);
	fifo.set_get(4);
	fifo.set_put(12);

	RegisterPair pair;
	EXPECT_FALSE(p.next(fifo, pair));
	EXPECT_TRUE(fifo.spinning());

	write_word(fifo, 8, (kRegDrawArrays & 0xfffc) | (1u << 18));
	write_word(fifo, 12, 0x0badf00du);
	fifo.set_put(16);
	ASSERT_TRUE(p.next(fifo, pair));
	EXPECT_EQ(pair.reg, kRegDrawArrays);
	EXPECT_EQ(pair.value, 0x0badf00du);
	EXPECT_FALSE(fifo.spinning());
}
