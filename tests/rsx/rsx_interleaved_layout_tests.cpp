#include <gtest/gtest.h>

#include "interleaved_layout.h"

using namespace cellforge::rsx;

namespace {

// Packs a SET_VERTEX_DATA_ARRAY_FORMAT value:
// bits [0,3) type, [4,8) size, [8,16) stride, [16,32) frequency.
u32 pack_format(VertexBaseType type, u32 size, u32 stride, u32 frequency)
{
	return (static_cast<u32>(type) & 0x7u) |
	       ((size & 0xfu) << 4) |
	       ((stride & 0xffu) << 8) |
	       ((frequency & 0xffffu) << 16);
}

struct Builder
{
	VertexArrayInputs inputs;

	Builder& array(u32 index, VertexBaseType type, u32 size, u32 stride, u32 frequency, u32 offset)
	{
		inputs.arrays[index].format = *decode_vertex_array_format(pack_format(type, size, stride, frequency));
		inputs.arrays[index].offset = offset;
		return *this;
	}

	Builder& reference(u32 index)
	{
		inputs.input_mask |= 1u << index;
		return *this;
	}

	Builder& divisor(u32 index)
	{
		inputs.frequency_divider_mask |= 1u << index;
		return *this;
	}

	Builder& from_register(u32 index)
	{
		inputs.has_register_value[index] = true;
		return *this;
	}
};

} // namespace

// ---- ARRAY_FORMAT decode ---------------------------------------------------

TEST(Interleaved, FormatFieldsArePacked)
{
	const auto f = decode_vertex_array_format(pack_format(VertexBaseType::float32, 4, 32, 3));
	ASSERT_TRUE(f.has_value());
	EXPECT_EQ(f->type, VertexBaseType::float32);
	EXPECT_EQ(f->size, 4u);
	EXPECT_EQ(f->stride, 32u);
	EXPECT_EQ(f->frequency, 3u);
	EXPECT_TRUE(f->enabled());
}

TEST(Interleaved, ZeroSizeDisablesTheStream)
{
	const auto f = decode_vertex_array_format(pack_format(VertexBaseType::float32, 0, 32, 1));
	ASSERT_TRUE(f.has_value());
	EXPECT_EQ(f->size, 0u);
	EXPECT_FALSE(f->enabled());
}

TEST(Interleaved, RawTypeZeroSelectsUint8)
{
	const auto f = decode_vertex_array_format(pack_format(VertexBaseType::uint8, 4, 4, 1));
	ASSERT_TRUE(f.has_value());
	// A raw type of 0 is the default uint8, not "undefined".
	EXPECT_EQ(f->type, VertexBaseType::uint8);
}

TEST(Interleaved, SizeAboveFourIsRejected)
{
	// The field is 4 bits wide, so 5..15 encode but cannot be a component count.
	EXPECT_FALSE(decode_vertex_array_format(pack_format(VertexBaseType::float32, 5, 0, 1)).has_value());
	EXPECT_FALSE(decode_vertex_array_format(pack_format(VertexBaseType::float32, 15, 0, 1)).has_value());
}

// ---- offset register: top bit is the memory location -----------------------

TEST(Interleaved, OffsetTopBitIsNotPartOfTheAddress)
{
	VertexArrayInput arr;
	arr.offset = 0x80001234u;
	EXPECT_EQ(arr.base_address(), 0x1234u);
	EXPECT_EQ(arr.memory_location(), 1u);
}

TEST(Interleaved, OffsetWithoutTopBitIsLocationZero)
{
	VertexArrayInput arr;
	arr.offset = 0x00001234u;
	EXPECT_EQ(arr.base_address(), 0x1234u);
	EXPECT_EQ(arr.memory_location(), 0u);
}

TEST(Interleaved, OffsetAddressUsesOnlyTheLowThirtyOneBits)
{
	VertexArrayInput arr;
	// Everything except the top bit must survive intact.
	arr.offset = 0x7fffffffu;
	EXPECT_EQ(arr.base_address(), 0x7fffffffu);
}

// ---- single attribute ------------------------------------------------------

TEST(Interleaved, ReferencedAttributeGetsItsOwnBlock)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 32, 1, 0x1000).reference(0);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_EQ(layout.blocks[0].base_offset, 0x1000u);
	EXPECT_EQ(layout.blocks[0].attribute_stride, 32u);
	EXPECT_FALSE(layout.blocks[0].interleaved);
	EXPECT_FALSE(layout.blocks[0].single_vertex);
	ASSERT_EQ(layout.blocks[0].locations.size(), 1u);
	EXPECT_EQ(layout.blocks[0].locations[0].index, 0u);
	EXPECT_EQ(layout.placement[0], AttributePlacement::persistent);
}

TEST(Interleaved, UnreferencedAttributeIsIgnored)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 32, 1, 0x1000);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	EXPECT_TRUE(layout.blocks.empty());
	EXPECT_EQ(layout.placement[0], AttributePlacement::none);
}

// ---- merging ---------------------------------------------------------------

TEST(Interleaved, MatchingStrideAndCloseAddressInterleaves)
{
	Builder b;
	// 0x1000 and 0x1010, stride 16: ten bytes apart, within one stride.
	b.array(0, VertexBaseType::float32, 4, 16, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 16, 1, 0x1010).reference(1);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_TRUE(layout.blocks[0].interleaved);
	EXPECT_EQ(layout.blocks[0].locations.size(), 2u);
}

TEST(Interleaved, DifferentStrideDoesNotInterleave)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 16, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 32, 1, 0x1010).reference(1);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	EXPECT_EQ(layout.blocks.size(), 2u);
}

TEST(Interleaved, AddressFurtherThanOneStrideApartDoesNotInterleave)
{
	Builder b;
	// 0x2000 is far beyond one stride from 0x1000.
	b.array(0, VertexBaseType::float32, 4, 16, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 16, 1, 0x2000).reference(1);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	EXPECT_EQ(layout.blocks.size(), 2u);
}

TEST(Interleaved, AddressExactlyOneStrideApartStillInterleaves)
{
	Builder b;
	// The comparison is `> stride`, so exactly one stride apart still merges.
	b.array(0, VertexBaseType::float32, 4, 16, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 16, 1, 0x1010).reference(1);

	EXPECT_EQ(assemble_interleaved_blocks(b.inputs, false).blocks.size(), 1u);
}

TEST(Interleaved, BlockBaseLowersToTheLowestAddress)
{
	Builder b;
	// The second attribute sits at a *lower* address, so the block base moves
	// down to it: the vertex really starts there.
	b.array(0, VertexBaseType::float32, 4, 16, 1, 0x1010).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 16, 1, 0x1000).reference(1);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_EQ(layout.blocks[0].base_offset, 0x1000u);
}

TEST(Interleaved, BlockBaseStaysWhenTheNewAddressIsHigher)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 16, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 16, 1, 0x1008).reference(1);

	EXPECT_EQ(assemble_interleaved_blocks(b.inputs, false).blocks[0].base_offset, 0x1000u);
}

TEST(Interleaved, ThreeStreamsMergeIntoOneBlock)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 3, 32, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::float32, 3, 32, 1, 0x100c).reference(1);
	b.array(2, VertexBaseType::float32, 2, 32, 1, 0x1018).reference(2);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_EQ(layout.blocks[0].locations.size(), 3u);
	EXPECT_EQ(layout.blocks[0].base_offset, 0x1000u);
}

// ---- single-vertex blocks --------------------------------------------------

TEST(Interleaved, ZeroStrideMakesASingleVertexBlock)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 3, 0, 1, 0x1000).reference(0);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_TRUE(layout.blocks[0].single_vertex);
	// A declared stride of zero is replaced by the attribute's real size. A
	// float3 is 12 bytes, not 16.
	EXPECT_EQ(layout.blocks[0].attribute_stride, 12u);
}

TEST(Interleaved, SingleVertexBlockNeverAbsorbsAnotherAttribute)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 3, 0, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 12, 1, 0x100c).reference(1);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	EXPECT_EQ(layout.blocks.size(), 2u);
	EXPECT_TRUE(layout.blocks[0].single_vertex);
	EXPECT_FALSE(layout.blocks[1].single_vertex);
}

TEST(Interleaved, SingleVertexBlockDoesNotShadowLaterMatches)
{
	// A single-vertex block must be skipped when looking for a merge, so the
	// second and third attributes still find each other.
	Builder b;
	b.array(0, VertexBaseType::float32, 3, 0, 1, 0x1000).reference(0);
	b.array(1, VertexBaseType::float32, 4, 16, 1, 0x2000).reference(1);
	b.array(2, VertexBaseType::unorm8, 4, 16, 1, 0x2004).reference(2);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 2u);
	EXPECT_TRUE(layout.blocks[0].single_vertex);
	EXPECT_EQ(layout.blocks[1].locations.size(), 2u);
	EXPECT_TRUE(layout.blocks[1].interleaved);
}

// ---- register-sourced attributes -------------------------------------------

TEST(Interleaved, DisabledStreamFallsBackToTheRegister)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 0, 32, 1, 0x1000).reference(0).from_register(0);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	EXPECT_TRUE(layout.blocks.empty());
	ASSERT_EQ(layout.referenced_registers.size(), 1u);
	EXPECT_EQ(layout.referenced_registers[0], 0u);
	EXPECT_EQ(layout.placement[0], AttributePlacement::transient);
}

TEST(Interleaved, DisabledStreamWithNoRegisterIsNothing)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 0, 32, 1, 0x1000).reference(0);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	EXPECT_TRUE(layout.blocks.empty());
	EXPECT_TRUE(layout.referenced_registers.empty());
	EXPECT_EQ(layout.placement[0], AttributePlacement::none);
}

// ---- frequency divider -----------------------------------------------------

TEST(Interleaved, ModuloComesFromTheFrequencyDividerMask)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 16, 1, 0x1000).reference(0).divisor(0);
	b.array(1, VertexBaseType::unorm8, 4, 16, 1, 0x1008).reference(1);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	ASSERT_EQ(layout.blocks[0].locations.size(), 2u);
	EXPECT_TRUE(layout.blocks[0].locations[0].modulo);
	EXPECT_FALSE(layout.blocks[0].locations[1].modulo);
}

TEST(Interleaved, FrequencyIsRecordedPerLocation)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 16, 4, 0x1000).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 16, 2, 0x1008).reference(1);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks[0].locations.size(), 2u);
	EXPECT_EQ(layout.blocks[0].locations[0].frequency, 4u);
	EXPECT_EQ(layout.blocks[0].locations[1].frequency, 2u);
}

// ---- memory location -------------------------------------------------------

TEST(Interleaved, MemoryLocationComesFromTheOffsetTopBit)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 32, 1, 0x80002000).reference(0);

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_EQ(layout.blocks[0].memory_location, 1u);
	EXPECT_EQ(layout.blocks[0].base_offset, 0x2000u);
}

// ---- inline-array path -----------------------------------------------------

TEST(Interleaved, InlinedArrayConcatenatesEveryEnabledArray)
{
	Builder b;
	// Only attribute 0 is referenced, but both are laid out in the block.
	b.array(0, VertexBaseType::float32, 4, 0, 1, 0).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 0, 1, 0);

	const auto layout = assemble_interleaved_blocks(b.inputs, true);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_TRUE(layout.blocks[0].interleaved);
	// 4 floats + 4 bytes = 20 bytes per vertex.
	EXPECT_EQ(layout.blocks[0].attribute_stride, 20u);
	EXPECT_EQ(layout.blocks[0].locations.size(), 2u);
}

TEST(Interleaved, InlinedArrayStrideUsesTheAsymmetricSizeTable)
{
	Builder b;
	// A float3 is 12 bytes, a ub3 is padded to 4 bytes.
	b.array(0, VertexBaseType::float32, 3, 0, 1, 0);
	b.array(1, VertexBaseType::unorm8, 3, 0, 1, 0);

	const auto layout = assemble_interleaved_blocks(b.inputs, true);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_EQ(layout.blocks[0].attribute_stride, 16u);
}

TEST(Interleaved, InlinedArrayIgnoresDeclaredStrides)
{
	Builder b;
	// The declared strides are irrelevant: inline arrays are tightly packed.
	b.array(0, VertexBaseType::float32, 4, 200, 1, 0);
	b.array(1, VertexBaseType::unorm8, 4, 100, 1, 0);

	EXPECT_EQ(assemble_interleaved_blocks(b.inputs, true).blocks[0].attribute_stride, 20u);
}

TEST(Interleaved, InlinedArrayLocationFrequencyIsOne)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 0, 7, 0).reference(0).divisor(0);

	const auto layout = assemble_interleaved_blocks(b.inputs, true);
	ASSERT_EQ(layout.blocks.size(), 1u);
	ASSERT_EQ(layout.blocks[0].locations.size(), 1u);
	EXPECT_EQ(layout.blocks[0].locations[0].frequency, 1u);
	EXPECT_FALSE(layout.blocks[0].locations[0].modulo);
}

TEST(Interleaved, InlinedArrayWithNoEnabledStreamsMakesNoBlock)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 0, 0, 1, 0);

	EXPECT_TRUE(assemble_interleaved_blocks(b.inputs, true).blocks.empty());
}

TEST(Interleaved, InlinedArrayMarksReferencedAttributesTransient)
{
	Builder b;
	b.array(0, VertexBaseType::float32, 4, 0, 1, 0).reference(0);
	b.array(1, VertexBaseType::unorm8, 4, 0, 1, 0);

	const auto layout = assemble_interleaved_blocks(b.inputs, true);
	EXPECT_EQ(layout.placement[0], AttributePlacement::transient);
	EXPECT_EQ(layout.placement[1], AttributePlacement::none);
}

// ---- limits ----------------------------------------------------------------

TEST(Interleaved, ABlockOnlySpansOneStride)
{
	// The merge window is one stride from the block base, so attributes that
	// are individually close but collectively further than a stride start a new
	// block. Sixteen float4s packed at 4-byte offsets cover 60 bytes, which is
	// nearly four strides.
	Builder b;
	for (u32 i = 0; i < kVertexAttributeCount; ++i)
	{
		b.array(i, VertexBaseType::float32, 4, 16, 1, 0x1000 + i * 4).reference(i);
	}

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_GT(layout.blocks.size(), 1u);

	// Every attribute still lands in exactly one block.
	u32 total = 0;
	for (const auto& block : layout.blocks)
	{
		EXPECT_EQ(block.attribute_stride, 16u);
		// A block counts as interleaved only once it holds a second attribute,
		// so the trailing singleton is not.
		EXPECT_EQ(block.interleaved, block.locations.size() > 1);
		total += static_cast<u32>(block.locations.size());
	}
	EXPECT_EQ(total, kVertexAttributeCount);
}

TEST(Interleaved, AllSixteenAttributesAreAddressable)
{
	// Tightly packed within a single stride, all sixteen share one block.
	Builder b;
	b.array(0, VertexBaseType::float32, 3, 64, 1, 0x1000).reference(0);
	for (u32 i = 1; i < kVertexAttributeCount; ++i)
	{
		b.array(i, VertexBaseType::unorm8, 1, 64, 1, 0x1000 + i * 4).reference(i);
	}

	const auto layout = assemble_interleaved_blocks(b.inputs, false);
	ASSERT_EQ(layout.blocks.size(), 1u);
	EXPECT_EQ(layout.blocks[0].locations.size(), kVertexAttributeCount);
	EXPECT_EQ(layout.blocks[0].locations.front().index, 0u);
	EXPECT_EQ(layout.blocks[0].locations.back().index, 15u);
}
