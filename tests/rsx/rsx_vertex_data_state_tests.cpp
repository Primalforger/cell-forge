#include <gtest/gtest.h>

#include "vertex_data_state.h"

using namespace cellforge::rsx;

namespace {

u32 pack_format(VertexBaseType type, u32 size, u32 stride, u32 frequency)
{
	return (static_cast<u32>(type) & 0x7u) | ((size & 0xfu) << 4) |
	       ((stride & 0xffu) << 8) | ((frequency & 0xffffu) << 16);
}

struct Fixture
{
	RsxIomapTable iomap;
	AddressContext ctx;

	Fixture()
	{
		// 256 MiB each way. Note the size bounds the RSX-side *offset*, not the
		// resolved address, so the iomap decides where main memory actually is.
		ctx.local_mem_size = 0x10000000;
		ctx.main_mem_size = 0x10000000;
		ctx.iomap = &iomap;
	}

	void map_main(u32 page, u32 ea, u32 count) { iomap.map_pages(page, ea, count); }

	VertexDataState state_with(u32 base_offset, VertexBaseType type, u32 size, u32 stride, u32 array_offset)
	{
		VertexDataState s;
		s.base_offset = base_offset;
		s.arrays[0].format = *decode_vertex_array_format(pack_format(type, size, stride, 1));
		s.arrays[0].offset = array_offset;
		return s;
	}

	InterleavedLayout layout_for(VertexDataState& s, u32 input_mask)
	{
		VertexArrayInputs inputs;
		inputs.arrays = s.arrays;
		inputs.input_mask = input_mask;
		return assemble_interleaved_blocks(inputs, false);
	}
};

} // namespace

// ---- register numbers ------------------------------------------------------

TEST(VertexState, RegisterNumbersMatchTheReference)
{
	// The reference enum divides these by 4, so these are pre-shift values.
	EXPECT_EQ(kRegVertexDataArrayOffset, 0x1680u);
	EXPECT_EQ(kRegVertexDataBaseOffset, 0x1738u);
	EXPECT_EQ(kRegVertexDataBaseIndex, 0x173cu);
	EXPECT_EQ(kRegIndexArrayAddress, 0x181cu);
}

TEST(VertexState, IndexArrayAddressSitsInsideTheDecodedRange)
{
	// 0x181c is between SET_TRANSFORM_PROGRAM (0x1818) and SET_DRAW_INDEX_ARRAY
	// (0x1824), so the command processor must recognise it.
	EXPECT_LT(0x1818u, kRegIndexArrayAddress);
	EXPECT_LT(kRegIndexArrayAddress, 0x1824u);
}

// ---- register writes and change flags -------------------------------------

TEST(VertexState, BaseOffsetWriteReportsVertexBaseChanged)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegVertexDataBaseOffset, 0x1234), vertex_base_changed);
	EXPECT_EQ(s.base_offset, 0x1234u);
}

TEST(VertexState, BaseIndexWriteReportsIndexBaseChanged)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegVertexDataBaseIndex, 0x5678), index_base_changed);
	EXPECT_EQ(s.index_base, 0x5678u);
}

TEST(VertexState, ArrayOffsetWriteReportsVertexArraysChanged)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegVertexDataArrayOffset + 3, 0x8000abcdu),
	          vertex_arrays_changed);
	EXPECT_EQ(s.arrays[3].offset, 0x8000abcdu);
	// The top bit is the memory location, not address data.
	EXPECT_EQ(s.arrays[3].base_address(), 0xabcdu);
	EXPECT_EQ(s.arrays[3].memory_location(), 1u);
}

TEST(VertexState, AllSixteenArrayOffsetsAreAddressable)
{
	VertexDataState s;
	const u32 last = kRegVertexDataArrayOffset + kVertexAttributeCount - 1;
	EXPECT_EQ(s.write_register(last, 0x100), vertex_arrays_changed);
	EXPECT_EQ(s.arrays[15].offset, 0x100u);
	// One past the last attribute is not ours.
	EXPECT_EQ(s.write_register(last + 1, 0x100), 0u);
}

TEST(VertexState, IndexArrayAddressMasksToTwentyNineBits)
{
	VertexDataState s;
	s.write_register(kRegIndexArrayAddress, 0xFFFFFFFFu);
	EXPECT_EQ(s.index_array_offset, kIndexArrayOffsetMask);
	s.write_register(kRegIndexArrayAddress, 0x12345678u);
	EXPECT_EQ(s.index_array_offset, 0x12345678u);
}

TEST(VertexState, IndexArrayAddressClaimsNoChangeFlag)
{
	// The reference modifier taxonomy does not cover this register, so no flag
	// is invented for it.
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegIndexArrayAddress, 0x1000), 0u);
}

TEST(VertexState, UnrelatedRegisterIsIgnored)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(0x0808, 0xdeadbeef), 0u);
	EXPECT_EQ(s.base_offset, 0u);
}

TEST(VertexState, ChangeFlagsAreDistinctBits)
{
	// Distinct single bits, so they can be combined.
	EXPECT_EQ(vertex_base_changed, 1u);
	EXPECT_EQ(vertex_arrays_changed, 2u);
	EXPECT_EQ(index_base_changed, 4u);
	EXPECT_EQ(vertex_base_changed | vertex_arrays_changed | index_base_changed, 0x7u);
	// Combining two invalidates both concerns.
	EXPECT_EQ(vertex_base_changed | index_base_changed, 0x5u);
}

// ---- index type sizes ------------------------------------------------------

TEST(VertexState, IndexTypeSizes)
{
	EXPECT_EQ(index_type_size(IndexArrayType::u16), 2u);
	EXPECT_EQ(index_type_size(IndexArrayType::u32), 4u);
}

// ---- alignment -------------------------------------------------------------

TEST(VertexState, AlignDownRoundsToTheBoundary)
{
	EXPECT_EQ(align_down(0x1003, 4), 0x1000u);
	EXPECT_EQ(align_down(0x1000, 4), 0x1000u);
	EXPECT_EQ(align_down(0x1002, 2), 0x1002u);
	EXPECT_EQ(align_down(0x1001, 2), 0x1000u);
}

TEST(VertexState, AlignDownHandlesPowerOfTwoBoundaries)
{
	// 0x1FFFFF is just under 0x200000, so a 4 KiB boundary lands at 0x1FF000.
	EXPECT_EQ(align_down(0x1FFFFF, 0x1000), 0x1FF000u);
	EXPECT_EQ(align_down(0, 4), 0u);
	EXPECT_EQ(align_down(0x200000, 0x1000), 0x200000u);
}

TEST(VertexState, AlignDownOfZeroAlignIsIdentity)
{
	EXPECT_EQ(align_down(0x1234, 0), 0x1234u);
}

// ---- end-to-end block resolution ------------------------------------------

TEST(VertexState, SingleBlockResolvesAgainstLocalMemory)
{
	Fixture f;
	auto s = f.state_with(0x1000, VertexBaseType::float32, 4, 32, 0x2000);
	const auto layout = f.layout_for(s, 0x1);

	const auto out = resolve_draw_addresses(s, layout, 1, false, f.ctx);
	ASSERT_EQ(out.blocks.size(), 1u);
	// base_offset 0x1000 + block offset 0x2000 = 0x3000.
	EXPECT_EQ(out.blocks[0].ea, kLocalMemBase + 0x3000u);
	EXPECT_EQ(out.blocks[0].size, 32u);
}

TEST(VertexState, BlockSizeScalesWithVertexCount)
{
	Fixture f;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 32, 0x1000);
	const auto layout = f.layout_for(s, 0x1);

	EXPECT_EQ(resolve_draw_addresses(s, layout, 4, false, f.ctx).blocks[0].size, 128u);
	EXPECT_EQ(resolve_draw_addresses(s, layout, 1, false, f.ctx).blocks[0].size, 32u);
}

TEST(VertexState, UnresolvableBlockIsOmitted)
{
	Fixture f;
	// Only 1 MiB of local memory, so an offset past it cannot resolve.
	f.ctx.local_mem_size = 0x100000;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 32, 0x800000);
	const auto layout = f.layout_for(s, 0x1);

	EXPECT_TRUE(resolve_draw_addresses(s, layout, 1, false, f.ctx).blocks.empty());
}

TEST(VertexState, MultipleBlocksEachResolveIndependently)
{
	Fixture f;
	VertexDataState s;
	s.arrays[0].format = *decode_vertex_array_format(pack_format(VertexBaseType::float32, 4, 16, 1));
	s.arrays[0].offset = 0x1000;
	s.arrays[1].format = *decode_vertex_array_format(pack_format(VertexBaseType::float32, 4, 16, 1));
	s.arrays[1].offset = 0x90000; // far away, so its own block

	VertexArrayInputs inputs;
	inputs.arrays = s.arrays;
	inputs.input_mask = 0x3;
	const auto layout = assemble_interleaved_blocks(inputs, false);
	ASSERT_EQ(layout.blocks.size(), 2u);

	const auto out = resolve_draw_addresses(s, layout, 1, false, f.ctx);
	ASSERT_EQ(out.blocks.size(), 2u);
	EXPECT_EQ(out.blocks[0].ea, kLocalMemBase + 0x1000u);
	EXPECT_EQ(out.blocks[1].ea, kLocalMemBase + 0x90000u);
	// Block indices refer back into the layout.
	EXPECT_EQ(out.blocks[0].block_index, 0u);
	EXPECT_EQ(out.blocks[1].block_index, 1u);
}

TEST(VertexState, MainMemoryBlockUsesThePageTable)
{
	Fixture f;
	f.map_main(2, 0x40000000u, 2);
	VertexDataState s;
	s.arrays[0].format = *decode_vertex_array_format(pack_format(VertexBaseType::float32, 4, 32, 1));
	// Top bit selects main memory; the low 31 bits are 0x201234, which is page 2
	// at intra-page offset 0x1234.
	s.arrays[0].offset = 0x80201234u;

	VertexArrayInputs inputs;
	inputs.arrays = s.arrays;
	inputs.input_mask = 0x1;
	const auto layout = assemble_interleaved_blocks(inputs, false);

	const auto out = resolve_draw_addresses(s, layout, 1, false, f.ctx);
	ASSERT_EQ(out.blocks.size(), 1u);
	EXPECT_EQ(out.blocks[0].ea, 0x40001234u);
}

TEST(VertexState, UnmappedMainBlockIsOmitted)
{
	Fixture f;
	// Page 2 is not mapped.
	VertexDataState s;
	s.arrays[0].format = *decode_vertex_array_format(pack_format(VertexBaseType::float32, 4, 32, 1));
	s.arrays[0].offset = 0x80201234u;

	VertexArrayInputs inputs;
	inputs.arrays = s.arrays;
	inputs.input_mask = 0x1;
	const auto layout = assemble_interleaved_blocks(inputs, false);

	EXPECT_TRUE(resolve_draw_addresses(s, layout, 1, false, f.ctx).blocks.empty());
}

TEST(VertexState, OverflowingVertexCountIsRejectedNotWrapped)
{
	Fixture f;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 64, 0x1000);
	const auto layout = f.layout_for(s, 0x1);

	// 64 bytes * 0x1000000 vertices is exactly 2^32, which would wrap to a
	// small size and be wrongly accepted. The size saturates instead, so the
	// bounds check rejects the block.
	EXPECT_TRUE(resolve_draw_addresses(s, layout, 0x1000000, false, f.ctx).blocks.empty());
	// A count that stays inside local memory still resolves, and is sized.
	EXPECT_EQ(resolve_draw_addresses(s, layout, 0x20000, false, f.ctx).blocks[0].size, 0x800000u);
}

TEST(VertexState, LargeVertexCountSizesTheBlock)
{
	Fixture f;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 64, 0x1000);
	const auto layout = f.layout_for(s, 0x1);

	EXPECT_EQ(resolve_draw_addresses(s, layout, 4, false, f.ctx).blocks[0].size, 256u);
	EXPECT_EQ(resolve_draw_addresses(s, layout, 1, false, f.ctx).blocks[0].size, 64u);
}

// ---- index buffer ----------------------------------------------------------

TEST(VertexState, NonIndexedDrawHasNoIndexAddress)
{
	Fixture f;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 32, 0x1000);
	s.index_array_offset = 0x2000;
	f.map_main(0, 0x50000000u, 4);

	EXPECT_FALSE(resolve_draw_addresses(s, f.layout_for(s, 0x1), 1, false, f.ctx).index_array_ea.has_value());
}

TEST(VertexState, IndexBufferResolvesThroughMainMemory)
{
	Fixture f;
	VertexDataState s;
	s.index_array_offset = 0x11234;
	f.map_main(0, 0x50000000u, 4);

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 0, true, f.ctx);
	ASSERT_TRUE(out.index_array_ea.has_value());
	// 0x11234 is already 4-byte aligned, so it is unchanged.
	EXPECT_EQ(*out.index_array_ea, 0x50011234u);
	EXPECT_EQ(*out.first_index_ea, 0x50011234u);
}

TEST(VertexState, UnalignedIndexBufferRoundsDown)
{
	Fixture f;
	VertexDataState s;
	s.index_type = IndexArrayType::u32;
	s.index_array_offset = 0x11235; // not 4-byte aligned
	f.map_main(0, 0x50000000u, 4);

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 0, true, f.ctx);
	ASSERT_TRUE(out.index_array_ea.has_value());
	// Forced down to the element boundary, as the hardware does.
	EXPECT_EQ(*out.index_array_ea, 0x50011234u);
}

TEST(VertexState, AlignmentDependsOnTheIndexType)
{
	// 0x11236 is 2-byte aligned but not 4-byte aligned, so the two index widths
	// round it differently. This is why the index element size has to be known
	// before the buffer address can be forced onto its boundary.
	Fixture f16;
	VertexDataState s16;
	s16.index_type = IndexArrayType::u16;
	s16.index_array_offset = 0x11236;
	f16.map_main(0, 0x50000000u, 4);
	EXPECT_EQ(*resolve_draw_addresses(s16, InterleavedLayout{}, 0, true, f16.ctx).index_array_ea, 0x50011236u);

	Fixture f32;
	VertexDataState s32;
	s32.index_type = IndexArrayType::u32;
	s32.index_array_offset = 0x11236;
	f32.map_main(0, 0x50000000u, 4);
	EXPECT_EQ(*resolve_draw_addresses(s32, InterleavedLayout{}, 0, true, f32.ctx).index_array_ea, 0x50011234u);
}

TEST(VertexState, IndexBaseOffsetsTheFirstElement)
{
	Fixture f;
	VertexDataState s;
	s.index_type = IndexArrayType::u32;
	s.index_base = 4;
	s.index_array_offset = 0x1000;
	f.map_main(0, 0x50000000u, 4);

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 0, true, f.ctx);
	ASSERT_TRUE(out.first_index_ea.has_value());
	// Four 32-bit elements past the buffer start.
	EXPECT_EQ(*out.first_index_ea, 0x50001000u + 16u);
}

TEST(VertexState, IndexBaseIsMaskedToTwentyBits)
{
	Fixture f;
	VertexDataState s;
	s.index_type = IndexArrayType::u32;
	s.index_base = 0x100000; // bit 20 does not survive
	s.index_array_offset = 0x1000;
	f.map_main(0, 0x50000000u, 4);

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 0, true, f.ctx);
	ASSERT_TRUE(out.first_index_ea.has_value());
	EXPECT_EQ(*out.first_index_ea, 0x50001000u);
}

TEST(VertexState, UnmappedIndexBufferYieldsNoAddress)
{
	Fixture f;
	VertexDataState s;
	s.index_array_offset = 0x1000;
	// No pages mapped.
	EXPECT_FALSE(resolve_draw_addresses(s, InterleavedLayout{}, 0, true, f.ctx).index_array_ea.has_value());
}

TEST(VertexState, BlocksAndIndexBufferResolveTogether)
{
	Fixture f;
	VertexDataState s;
	s.arrays[0].format = *decode_vertex_array_format(pack_format(VertexBaseType::float32, 4, 32, 1));
	s.arrays[0].offset = 0x1000;
	s.index_type = IndexArrayType::u16;
	// The index array address register carries no memory-location bit, so the
	// index buffer is resolved through main memory. Offset 0x2000 is page 0.
	s.index_array_offset = 0x2000;
	s.index_base = 2;
	f.map_main(0, 0x60000000u, 4);

	VertexArrayInputs inputs;
	inputs.arrays = s.arrays;
	inputs.input_mask = 0x1;
	const auto layout = assemble_interleaved_blocks(inputs, false);

	const auto out = resolve_draw_addresses(s, layout, 2, true, f.ctx);
	ASSERT_EQ(out.blocks.size(), 1u);
	// Two vertices of 32 bytes each.
	EXPECT_EQ(out.blocks[0].size, 64u);
	ASSERT_TRUE(out.index_array_ea.has_value());
	EXPECT_EQ(*out.index_array_ea, 0x60002000u);
	EXPECT_EQ(*out.first_index_ea, 0x60002000u + 4u);
}

