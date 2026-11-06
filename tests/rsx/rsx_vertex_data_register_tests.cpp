#include <bit>
#include <gtest/gtest.h>

#include "vertex_data_registers.h"

using namespace cellforge::rsx;

namespace {

DecodedVertexData decode_or_fail(VertexDataMethod m, u32 reg, u32 arg)
{
	const auto got = decode_vertex_data_register(m, reg, arg);
	EXPECT_TRUE(got.has_value());
	return got.value_or(DecodedVertexData{});
}

} // namespace

// ---- method table ----------------------------------------------------------

TEST(VertexDataRegs, IncrementMatchesTheReferenceFormula)
{
	// increment_per_array_index = (register_count * sizeof(type)) / 4
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data4ub)->registers_per_index, 1u);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data1f)->registers_per_index, 1u);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data2f)->registers_per_index, 2u);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data3f)->registers_per_index, 4u);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data4f)->registers_per_index, 4u);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data2s)->registers_per_index, 1u);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data4s)->registers_per_index, 2u);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::scaled4s)->registers_per_index, 2u);
}

TEST(VertexDataRegs, FourUbIsNormalizedBytesNotUb256)
{
	// u8 maps to `ub` (unorm8, 0..1), which is a different type from the
	// ub256 integer quadruple.
	const auto info = vertex_data_method_info(VertexDataMethod::data4ub);
	EXPECT_EQ(info->type, VertexBaseType::unorm8);
	EXPECT_NE(info->type, VertexBaseType::uint8);
	EXPECT_EQ(info->component_count, 4u);
	EXPECT_EQ(info->element_bytes, 1u);
}

TEST(VertexDataRegs, ElementTypesMatchTheReference)
{
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data1f)->type, VertexBaseType::float32);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data2s)->type, VertexBaseType::sint16);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::data4s)->type, VertexBaseType::sint16);
	EXPECT_EQ(vertex_data_method_info(VertexDataMethod::scaled4s)->type, VertexBaseType::snorm16);
}

TEST(VertexDataRegs, OnlyThreeFloatIsAlignmentPadded)
{
	EXPECT_TRUE(vertex_data_method_info(VertexDataMethod::data3f)->alignment_padded());
	EXPECT_FALSE(vertex_data_method_info(VertexDataMethod::data4f)->alignment_padded());
	EXPECT_FALSE(vertex_data_method_info(VertexDataMethod::data2f)->alignment_padded());
	EXPECT_FALSE(vertex_data_method_info(VertexDataMethod::data4s)->alignment_padded());
}

TEST(VertexDataRegs, ThreeFloatUsesThreeComponentsInFourRegisters)
{
	const auto info = vertex_data_method_info(VertexDataMethod::data3f);
	EXPECT_EQ(info->component_count, 3u);
	EXPECT_EQ(info->register_count, 4u);
	// Alignment is only 1, 2 or 4, so the increment must be 4.
	EXPECT_EQ(info->registers_per_index, 4u);
}

TEST(VertexDataRegs, NoMethodProducesCmpOrUb256)
{
	// nv4097.h static_asserts both away for these methods.
	for (auto m : {VertexDataMethod::data4ub, VertexDataMethod::data1f, VertexDataMethod::data2f,
	               VertexDataMethod::data3f, VertexDataMethod::data4f, VertexDataMethod::data2s,
	               VertexDataMethod::data4s, VertexDataMethod::scaled4s})
	{
		const auto type = vertex_data_method_info(m)->type;
		EXPECT_NE(type, VertexBaseType::cmp32);
		EXPECT_NE(type, VertexBaseType::uint8);
	}
}

// ---- attribute / sub-register split ---------------------------------------

TEST(VertexDataRegs, SingleFloatAddressesOneAttribute)
{
	const auto d = decode_or_fail(VertexDataMethod::data1f, 0, 0x12345678);
	EXPECT_EQ(d.attribute_index, 0u);
	EXPECT_EQ(d.vertex_subreg, 0u);
	EXPECT_EQ(d.components_delivered, 1u);
}

TEST(VertexDataRegs, TwoFloatSplitsAcrossTwoRegisters)
{
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2f, 0, 0).attribute_index, 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2f, 1, 0).attribute_index, 0u);
	// The next register starts the second attribute.
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2f, 2, 0).attribute_index, 1u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2f, 2, 0).vertex_subreg, 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2f, 3, 0).attribute_index, 1u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2f, 3, 0).vertex_subreg, 1u);
}

TEST(VertexDataRegs, ThreeFloatSpansFourRegisters)
{
	// Register index 4 must begin the second attribute, not the fourth
	// component. This is the padding quirk.
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data3f, 0, 0).vertex_subreg, 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data3f, 3, 0).vertex_subreg, 3u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data3f, 4, 0).attribute_index, 1u);
}

TEST(VertexDataRegs, TwoShortsShareOneRegister)
{
	// Two 16-bit components fit in a single word, so the increment is 1.
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2s, 0, 0).attribute_index, 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2s, 1, 0).attribute_index, 1u);
}

TEST(VertexDataRegs, FourShortsUseTwoRegisters)
{
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data4s, 0, 0).attribute_index, 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data4s, 1, 0).attribute_index, 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data4s, 1, 0).vertex_subreg, 1u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data4s, 2, 0).attribute_index, 1u);
}

TEST(VertexDataRegs, FourUbUsesOneRegister)
{
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data4ub, 0, 0).attribute_index, 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data4ub, 1, 0).attribute_index, 1u);
}

// ---- padding slot ----------------------------------------------------------

TEST(VertexDataRegs, ThreeFloatPaddingSlotCarriesNothing)
{
	// Sub-register 3 exists only to satisfy 4-register alignment.
	const auto d = decode_or_fail(VertexDataMethod::data3f, 3, 0xdeadbeef);
	EXPECT_TRUE(d.is_padding);
	EXPECT_EQ(d.components_delivered, 0u);
	// It is still inside attribute 0.
	EXPECT_EQ(d.attribute_index, 0u);
}

TEST(VertexDataRegs, NonPaddedMethodsHaveNoPaddingSlot)
{
	for (u32 sub = 0; sub < 2; ++sub)
	{
		EXPECT_FALSE(decode_or_fail(VertexDataMethod::data2f, sub, 0).is_padding);
		EXPECT_FALSE(decode_or_fail(VertexDataMethod::data4f, sub, 0).is_padding);
		EXPECT_FALSE(decode_or_fail(VertexDataMethod::data4ub, sub, 0).is_padding);
	}
}

// ---- little-endian to big-endian conversion --------------------------------

TEST(VertexDataRegs, FloatWordIsFullyReversed)
{
	// arg 0xAABBCCDD stores as 0xDDCCBBAA.
	const auto d = decode_or_fail(VertexDataMethod::data1f, 0, 0xaabbccdd);
	EXPECT_EQ(d.components[0], 0xddccbbaau);
}

TEST(VertexDataRegs, TwoShortsAreReversedAndExchanged)
{
	// arg 0xAABBCCDD stores as 0xBBAADDCC: the original high half (0xAABB)
	// becomes component 0 in big-endian form (0xBBAA), and the original low
	// half (0xCCDD) becomes component 1 (0xDDCC).
	const auto d = decode_or_fail(VertexDataMethod::data2s, 0, 0xaabbccdd);
	EXPECT_EQ(d.components[0], 0xbbaau);
	EXPECT_EQ(d.components[1], 0xddccu);
	EXPECT_EQ(d.components_delivered, 2u);
}

TEST(VertexDataRegs, ByteComponentsKeepMemoryOrder)
{
	// Single-byte elements are not reversed.
	const auto d = decode_or_fail(VertexDataMethod::data4ub, 0, 0x04030201u);
	EXPECT_EQ(d.components[0], 0x01u);
	EXPECT_EQ(d.components[1], 0x02u);
	EXPECT_EQ(d.components[2], 0x03u);
	EXPECT_EQ(d.components[3], 0x04u);
}

TEST(VertexDataRegs, ZeroArgIsStoredUnchanged)
{
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data1f, 0, 0).components[0], 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data2s, 0, 0).components[0], 0u);
	EXPECT_EQ(decode_or_fail(VertexDataMethod::data4ub, 0, 0).components[3], 0u);
}

// ---- register ranges -------------------------------------------------------

TEST(VertexDataRegs, RegisterRangesCoverTheReferenceBases)
{
	const auto four_f = vertex_data_register_range(kRegVertexData4F + (4 * 3 + 2) * 4);
	ASSERT_TRUE(four_f.has_value());
	EXPECT_EQ(four_f->method, VertexDataMethod::data4f);
	EXPECT_EQ(four_f->base_register, kRegVertexData4F);

	const auto four_ub = vertex_data_register_range(kRegVertexData4Ub + 3 * 4);
	ASSERT_TRUE(four_ub.has_value());
	EXPECT_EQ(four_ub->method, VertexDataMethod::data4ub);

	const auto scaled = vertex_data_register_range(kRegVertexDataScaled4S + 4);
	ASSERT_TRUE(scaled.has_value());
	EXPECT_EQ(scaled->method, VertexDataMethod::scaled4s);
}

TEST(VertexDataRegs, RegisterRangeStopsAtTheNextMethod)
{
	EXPECT_FALSE(vertex_data_register_range(kRegVertexData4F + 64 * 4).has_value());
	EXPECT_FALSE(vertex_data_register_range(kRegVertexData4Ub - 0x100).has_value());
}

// ---- register attribute accumulation --------------------------------------

TEST(VertexDataRegs, FourFloatRegistersAccumulateIntoOneAttribute)
{
	RegisterVertexAttribute attribute;
	for (u32 sub = 0; sub < 4; ++sub)
	{
		const float value = 0.25f * static_cast<float>(sub + 1);
		attribute.apply(decode_or_fail(VertexDataMethod::data4f, 3 * 4 + sub, std::bit_cast<u32>(value)));
	}

	ASSERT_TRUE(attribute.present);
	EXPECT_EQ(attribute.info.component_count, 4u);
	const auto floats = attribute.as_floats();
	ASSERT_TRUE(floats.has_value());
	EXPECT_FLOAT_EQ((*floats)[0], 0.25f);
	EXPECT_FLOAT_EQ((*floats)[1], 0.50f);
	EXPECT_FLOAT_EQ((*floats)[2], 0.75f);
	EXPECT_FLOAT_EQ((*floats)[3], 1.00f);
}

TEST(VertexDataRegs, ThreeFloatAttributeDefaultsWToOne)
{
	RegisterVertexAttribute attribute;
	for (u32 sub = 0; sub < 3; ++sub)
	{
		attribute.apply(decode_or_fail(VertexDataMethod::data3f, sub, std::bit_cast<u32>(1.0f)));
	}

	const auto floats = attribute.as_floats();
	ASSERT_TRUE(floats.has_value());
	EXPECT_FLOAT_EQ((*floats)[0], 1.0f);
	EXPECT_FLOAT_EQ((*floats)[1], 1.0f);
	EXPECT_FLOAT_EQ((*floats)[2], 1.0f);
	EXPECT_FLOAT_EQ((*floats)[3], 1.0f);
}

TEST(VertexDataRegs, FourUbAttributeIsNormalized)
{
	RegisterVertexAttribute attribute;
	attribute.apply(decode_or_fail(VertexDataMethod::data4ub, 3, 0x04030201u));

	const auto floats = attribute.as_floats();
	ASSERT_TRUE(floats.has_value());
	EXPECT_FLOAT_EQ((*floats)[0], 1.0f / 255.0f);
	EXPECT_FLOAT_EQ((*floats)[1], 2.0f / 255.0f);
	EXPECT_FLOAT_EQ((*floats)[2], 3.0f / 255.0f);
	EXPECT_FLOAT_EQ((*floats)[3], 4.0f / 255.0f);
}

TEST(VertexDataRegs, PaddingSlotDoesNotCreateAnAttribute)
{
	RegisterVertexAttribute attribute;
	attribute.apply(decode_or_fail(VertexDataMethod::data3f, 3, 0xdeadbeef));
	EXPECT_FALSE(attribute.present);
	EXPECT_FALSE(attribute.as_floats().has_value());
}

// ---- unknown method --------------------------------------------------------

TEST(VertexDataRegs, UnknownMethodIsRejected)
{
	EXPECT_FALSE(decode_vertex_data_register(static_cast<VertexDataMethod>(99), 0, 0).has_value());
	EXPECT_FALSE(vertex_data_method_info(static_cast<VertexDataMethod>(99)).has_value());
}
