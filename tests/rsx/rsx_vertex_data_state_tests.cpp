#include <bit>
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
	EXPECT_EQ(kRegVertexDataArrayFormat, 0x1740u);
	EXPECT_EQ(kRegIndexArrayAddress, 0x181cu);
	EXPECT_EQ(kRegIndexArrayDma, 0x1820u);
	EXPECT_EQ(kRegFrequencyDividerOperation, 0x1fc0u);
	EXPECT_EQ(kRegVertexAttribInputMask, 0x1ff0u);
}

TEST(VertexState, ArrayFormatRegistersAreSixteen)
{
	// ARRAY_FORMAT occupies the 16 registers right after BASE_INDEX, matching
	// the NV4097 method table's bind_range<..., 1, 16>.
	EXPECT_EQ(kRegVertexDataArrayFormat - kRegVertexDataBaseIndex, 4u);
	EXPECT_EQ(kVertexAttributeCount, 16);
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
	EXPECT_EQ(s.write_register(kRegVertexDataArrayOffset + 3 * 4, 0x8000abcdu),
	          vertex_arrays_changed);
	EXPECT_EQ(s.arrays[3].offset, 0x8000abcdu);
	// The top bit is the memory location, not address data.
	EXPECT_EQ(s.arrays[3].base_address(), 0xabcdu);
	EXPECT_EQ(s.arrays[3].memory_location(), 1u);
}

TEST(VertexState, AllSixteenArrayOffsetsAreAddressable)
{
	VertexDataState s;
	const u32 last = kRegVertexDataArrayOffset + (kVertexAttributeCount - 1) * 4;
	EXPECT_EQ(s.write_register(last, 0x100), vertex_arrays_changed);
	EXPECT_EQ(s.arrays[15].offset, 0x100u);
	// One past the last attribute is not ours.
	EXPECT_EQ(s.write_register(last + 4, 0x100), 0u);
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

	const auto out = resolve_draw_addresses(s, layout, 1, 0, false, f.ctx);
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

	EXPECT_EQ(resolve_draw_addresses(s, layout, 4, 0, false, f.ctx).blocks[0].size, 128u);
	EXPECT_EQ(resolve_draw_addresses(s, layout, 1, 0, false, f.ctx).blocks[0].size, 32u);
}

TEST(VertexState, UnresolvableBlockIsOmitted)
{
	Fixture f;
	// Only 1 MiB of local memory, so an offset past it cannot resolve.
	f.ctx.local_mem_size = 0x100000;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 32, 0x800000);
	const auto layout = f.layout_for(s, 0x1);

	EXPECT_TRUE(resolve_draw_addresses(s, layout, 1, 0, false, f.ctx).blocks.empty());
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

	const auto out = resolve_draw_addresses(s, layout, 1, 0, false, f.ctx);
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

	const auto out = resolve_draw_addresses(s, layout, 1, 0, false, f.ctx);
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

	EXPECT_TRUE(resolve_draw_addresses(s, layout, 1, 0, false, f.ctx).blocks.empty());
}

TEST(VertexState, OverflowingVertexCountIsRejectedNotWrapped)
{
	Fixture f;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 64, 0x1000);
	const auto layout = f.layout_for(s, 0x1);

	// 64 bytes * 0x1000000 vertices is exactly 2^32, which would wrap to a
	// small size and be wrongly accepted. The size saturates instead, so the
	// bounds check rejects the block.
	EXPECT_TRUE(resolve_draw_addresses(s, layout, 0x1000000, 0, false, f.ctx).blocks.empty());
	// A count that stays inside local memory still resolves, and is sized.
	EXPECT_EQ(resolve_draw_addresses(s, layout, 0x20000, 0, false, f.ctx).blocks[0].size, 0x800000u);
}

TEST(VertexState, LargeVertexCountSizesTheBlock)
{
	Fixture f;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 64, 0x1000);
	const auto layout = f.layout_for(s, 0x1);

	EXPECT_EQ(resolve_draw_addresses(s, layout, 4, 0, false, f.ctx).blocks[0].size, 256u);
	EXPECT_EQ(resolve_draw_addresses(s, layout, 1, 0, false, f.ctx).blocks[0].size, 64u);
}

// ---- index buffer ----------------------------------------------------------

TEST(VertexState, NonIndexedDrawHasNoIndexAddress)
{
	Fixture f;
	auto s = f.state_with(0, VertexBaseType::float32, 4, 32, 0x1000);
	s.index_array_offset = 0x2000;
	f.map_main(0, 0x50000000u, 4);

	EXPECT_FALSE(resolve_draw_addresses(s, f.layout_for(s, 0x1), 1, 0, false, f.ctx).index_array_ea.has_value());
}

TEST(VertexState, IndexBufferResolvesThroughMainMemory)
{
	Fixture f;
	VertexDataState s;
	s.index_array_offset = 0x11234;
	f.map_main(0, 0x50000000u, 4);

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 0, 0, true, f.ctx);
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

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 0, 0, true, f.ctx);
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
	EXPECT_EQ(*resolve_draw_addresses(s16, InterleavedLayout{}, 0, 0, true, f16.ctx).index_array_ea, 0x50011236u);

	Fixture f32;
	VertexDataState s32;
	s32.index_type = IndexArrayType::u32;
	s32.index_array_offset = 0x11236;
	f32.map_main(0, 0x50000000u, 4);
	EXPECT_EQ(*resolve_draw_addresses(s32, InterleavedLayout{}, 0, 0, true, f32.ctx).index_array_ea, 0x50011234u);
}

TEST(VertexState, DrawFirstIndexOffsetsTheIndexBuffer)
{
	// RPCS3 `get_raw_index_array` returns `ptr + min_index * type_size`, so a
	// draw whose first element is not 0 starts that far into the buffer.
	Fixture f;
	VertexDataState s;
	s.index_type = IndexArrayType::u32;
	s.index_array_offset = 0x1000;
	f.map_main(0, 0x50000000u, 4);

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 4, 3, true, f.ctx);
	ASSERT_TRUE(out.first_index_ea.has_value());
	// Three 32-bit elements past the buffer start.
	EXPECT_EQ(*out.first_index_ea, 0x50001000u + 12u);
}

TEST(VertexState, IndexBaseDoesNotMoveTheIndexBuffer)
{
	// The index base offset converts an index *value* into a vertex position
	// when the element is read (RPCS3 VKVertexBuffers.cpp applies
	// get_index_from_base to the value). It never offsets where the array is,
	// so it must not move the address of the first element.
	Fixture f;
	VertexDataState s;
	s.index_type = IndexArrayType::u32;
	s.index_base = 4;
	s.index_array_offset = 0x1000;
	f.map_main(0, 0x50000000u, 4);

	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 4, 0, true, f.ctx);
	ASSERT_TRUE(out.first_index_ea.has_value());
	EXPECT_EQ(*out.first_index_ea, 0x50001000u);
}

TEST(VertexState, IndexBaseAndDrawFirstIndexAreIndependent)
{
	Fixture f;
	VertexDataState s;
	s.index_type = IndexArrayType::u16;
	s.index_base = 0x100000; // masked to 20 bits by the consumer, irrelevant here
	s.index_array_offset = 0x1000;
	f.map_main(0, 0x50000000u, 4);

	// Only the draw's first index moves the address, and it scales with the
	// element width.
	const auto out = resolve_draw_addresses(s, InterleavedLayout{}, 4, 5, true, f.ctx);
	ASSERT_TRUE(out.first_index_ea.has_value());
	EXPECT_EQ(*out.first_index_ea, 0x50001000u + 10u);
}

TEST(VertexState, UnmappedIndexBufferYieldsNoAddress)
{
	Fixture f;
	VertexDataState s;
	s.index_array_offset = 0x1000;
	// No pages mapped.
	EXPECT_FALSE(resolve_draw_addresses(s, InterleavedLayout{}, 0, 0, true, f.ctx).index_array_ea.has_value());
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
	// The index base offset is set to prove it plays no part in the address.
	s.index_base = 2;
	f.map_main(0, 0x60000000u, 4);

	VertexArrayInputs inputs;
	inputs.arrays = s.arrays;
	inputs.input_mask = 0x1;
	const auto layout = assemble_interleaved_blocks(inputs, false);

	const auto out = resolve_draw_addresses(s, layout, 2, 0, true, f.ctx);
	ASSERT_EQ(out.blocks.size(), 1u);
	// Two vertices of 32 bytes each.
	EXPECT_EQ(out.blocks[0].size, 64u);
	ASSERT_TRUE(out.index_array_ea.has_value());
	EXPECT_EQ(*out.index_array_ea, 0x60002000u);
	// First index 0 leaves the index base offset with nothing to do.
	EXPECT_EQ(*out.first_index_ea, 0x60002000u);
}


// ---- SET_VERTEX_DATA_ARRAY_FORMAT ------------------------------------------

TEST(VertexState, ArrayFormatWriteDecodesTheAttribute)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegVertexDataArrayFormat + 3 * 4, pack_format(VertexBaseType::float32, 4, 32, 0)), 0u);
	ASSERT_EQ(s.arrays[3].format.type, VertexBaseType::float32);
	EXPECT_EQ(s.arrays[3].format.size, 4);
	EXPECT_EQ(s.arrays[3].format.stride, 32);
	EXPECT_TRUE(s.arrays[3].format.enabled());
}

TEST(VertexState, ArrayFormatWriteIsNotFlagged)
{
	// ARRAY_FORMAT changes the resulting layout but is a plain register write
	// in the reference, with no modifier barrier and so no change flag.
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegVertexDataArrayFormat, pack_format(VertexBaseType::float32, 4, 16, 0)), 0u);
}

TEST(VertexState, ArrayFormatOutOfRangeAttributeIsIgnored)
{
	VertexDataState s;
	s.write_register(kRegVertexDataArrayFormat + kVertexAttributeCount * 4, pack_format(VertexBaseType::float32, 4, 16, 0));
	// Nothing outside the 16 attributes was touched.
	EXPECT_FALSE(s.arrays[0].format.enabled());
}

// ---- SET_VERTEX_DATA* ------------------------------------------------------

TEST(VertexState, FourFloatRegistersPopulateTheConstantAttribute)
{
	VertexDataState s;
	const u32 base = kRegVertexData4F + 3 * 4 * 4;
	EXPECT_EQ(s.write_register(base + 0, std::bit_cast<u32>(0.2f)), 0u);
	EXPECT_EQ(s.write_register(base + 4, std::bit_cast<u32>(0.4f)), 0u);
	EXPECT_EQ(s.write_register(base + 8, std::bit_cast<u32>(0.6f)), 0u);
	EXPECT_EQ(s.write_register(base + 12, std::bit_cast<u32>(0.8f)), 0u);

	ASSERT_TRUE(s.register_attributes[3].present);
	const auto floats = s.register_attributes[3].as_floats();
	ASSERT_TRUE(floats.has_value());
	EXPECT_FLOAT_EQ((*floats)[0], 0.2f);
	EXPECT_FLOAT_EQ((*floats)[1], 0.4f);
	EXPECT_FLOAT_EQ((*floats)[2], 0.6f);
	EXPECT_FLOAT_EQ((*floats)[3], 0.8f);
	// A constant attribute is not a modifier barrier.
	EXPECT_FALSE(s.arrays[3].format.enabled());
}

TEST(VertexState, FourUbRegisterPopulatesTheConstantAttribute)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegVertexData4Ub + 3 * 4, 0x04030201u), 0u);
	ASSERT_TRUE(s.register_attributes[3].present);
	const auto floats = s.register_attributes[3].as_floats();
	ASSERT_TRUE(floats.has_value());
	EXPECT_FLOAT_EQ((*floats)[0], 1.0f / 255.0f);
	EXPECT_FLOAT_EQ((*floats)[3], 4.0f / 255.0f);
}

TEST(VertexState, ThreeFloatPaddingWriteDoesNotCreateAnAttribute)
{
	VertexDataState s;
	s.write_register(kRegVertexData3F + 3 * 4, 0xdeadbeefu);
	EXPECT_FALSE(s.register_attributes[0].present);
}

TEST(VertexState, PackedFormatRoundTrips)
{
	VertexArrayFormat fmt;
	fmt.type = VertexBaseType::snorm16;
	fmt.size = 2;
	fmt.stride = 8;
	fmt.frequency = 3;
	const auto back = decode_vertex_array_format(pack_vertex_array_format(fmt));
	ASSERT_TRUE(back.has_value());
	EXPECT_EQ(back->type, fmt.type);
	EXPECT_EQ(back->size, fmt.size);
	EXPECT_EQ(back->stride, fmt.stride);
	EXPECT_EQ(back->frequency, fmt.frequency);
}

// ---- SET_INDEX_ARRAY_DMA ---------------------------------------------------

TEST(VertexState, IndexDmaDecodesLocationAndType)
{
	// bits [0,4) location, bits [4,8) element type.
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegIndexArrayDma, 0x0), 0u);
	EXPECT_EQ(s.index_location, MemoryLocation::local);
	EXPECT_EQ(s.index_type, IndexArrayType::u32);

	EXPECT_EQ(s.write_register(kRegIndexArrayDma, 0x1), 0u);
	EXPECT_EQ(s.index_location, MemoryLocation::main);
	EXPECT_EQ(s.index_type, IndexArrayType::u32);

	EXPECT_EQ(s.write_register(kRegIndexArrayDma, 0x10), 0u);
	EXPECT_EQ(s.index_location, MemoryLocation::local);
	EXPECT_EQ(s.index_type, IndexArrayType::u16);

	EXPECT_EQ(s.write_register(kRegIndexArrayDma, 0x11), 0u);
	EXPECT_EQ(s.index_location, MemoryLocation::main);
	EXPECT_EQ(s.index_type, IndexArrayType::u16);
}

TEST(VertexState, IndexDmaIsNotFlagged)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegIndexArrayDma, 0x11), 0u);
}

TEST(VertexState, IndexDmaValidMaskIsZeroEleven)
{
	// check_index_array_dma masks with ~(LOCATION_MAIN | (TYPE_16 << 4)).
	EXPECT_EQ(kIndexArrayDmaValidMask, 0x11u);
	EXPECT_TRUE(index_dma_is_valid(0x00));
	EXPECT_TRUE(index_dma_is_valid(0x01));
	EXPECT_TRUE(index_dma_is_valid(0x10));
	EXPECT_TRUE(index_dma_is_valid(0x11));
	// The 4-bit location field's upper bits are outside the mask, so illegal.
	EXPECT_FALSE(index_dma_is_valid(0x02));
	EXPECT_FALSE(index_dma_is_valid(0x04));
	EXPECT_FALSE(index_dma_is_valid(0x08));
	// The type field is bits [4,8), so anything above bit 4 is out.
	EXPECT_FALSE(index_dma_is_valid(0x20));
	EXPECT_FALSE(index_dma_is_valid(0x100));
}

TEST(VertexState, InvalidIndexDmaIsDiscardedAndCounted)
{
	VertexDataState s;
	s.write_register(kRegIndexArrayDma, 0x11);
	EXPECT_EQ(s.invalid_index_dma_count(), 0u);

	// A bad write must leave the previous value intact, which is what rolling
	// the register back to the latch achieves.
	EXPECT_EQ(s.write_register(kRegIndexArrayDma, 0x20), 0u);
	EXPECT_EQ(s.index_type, IndexArrayType::u16);
	EXPECT_EQ(s.index_location, MemoryLocation::main);
	EXPECT_EQ(s.invalid_index_dma_count(), 1u);

	s.write_register(kRegIndexArrayDma, 0x02);
	EXPECT_EQ(s.invalid_index_dma_count(), 2u);
	EXPECT_EQ(s.index_type, IndexArrayType::u16);
}

// ---- pass-through mask registers -------------------------------------------

TEST(VertexState, FrequencyDividerMaskIsStoredWhole)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegFrequencyDividerOperation, 0xdeadbeefu), 0u);
	EXPECT_EQ(s.frequency_divider_mask, 0xdeadbeefu);
}

TEST(VertexState, InputMaskIsStoredWhole)
{
	VertexDataState s;
	EXPECT_EQ(s.write_register(kRegVertexAttribInputMask, 0x0000ffffu), 0u);
	EXPECT_EQ(s.input_mask, 0x0000ffffu);
}

// ---- the index location is finally honoured ---------------------------------

TEST(VertexState, IndexBufferResolvesThroughTheDecodedLocation)
{
	Fixture f;
	VertexDataState s = f.state_with(0, VertexBaseType::float32, 4, 32, 0x2000);
	s.write_register(kRegIndexArrayAddress, 0x1000);

	// Default is main memory.
	f.map_main(0, 0x50000000u, 4);
	auto addrs = resolve_draw_addresses(s, f.layout_for(s, 0x1), 4, 0, true, f.ctx);
	ASSERT_TRUE(addrs.index_array_ea.has_value());
	EXPECT_EQ(*addrs.index_array_ea, 0x50001000u);

	// Switch to local memory and the same offset lands somewhere else entirely.
	s.write_register(kRegIndexArrayDma, 0x00);
	addrs = resolve_draw_addresses(s, f.layout_for(s, 0x1), 4, 0, true, f.ctx);
	ASSERT_TRUE(addrs.index_array_ea.has_value());
	EXPECT_EQ(*addrs.index_array_ea, kLocalMemBase + 0x1000u);
}

TEST(VertexState, IndexTypeChangesElementSizeAndAlignment)
{
	Fixture f;
	VertexDataState s = f.state_with(0, VertexBaseType::float32, 4, 32, 0x2000);
	f.map_main(0, 0x50000000u, 4);
	// Deliberately misaligned by two bytes.
	s.write_register(kRegIndexArrayAddress, 0x1002);

	// 32-bit indices round down to a multiple of four.
	s.write_register(kRegIndexArrayDma, 0x01);
	auto addrs = resolve_draw_addresses(s, f.layout_for(s, 0x1), 4, 0, true, f.ctx);
	ASSERT_TRUE(addrs.index_array_ea.has_value());
	EXPECT_EQ(*addrs.index_array_ea, 0x50001000u);

	// 16-bit indices only need a two-byte boundary, so 0x1002 is already valid.
	s.write_register(kRegIndexArrayDma, 0x11);
	addrs = resolve_draw_addresses(s, f.layout_for(s, 0x1), 4, 0, true, f.ctx);
	ASSERT_TRUE(addrs.index_array_ea.has_value());
	EXPECT_EQ(*addrs.index_array_ea, 0x50001002u);
}
