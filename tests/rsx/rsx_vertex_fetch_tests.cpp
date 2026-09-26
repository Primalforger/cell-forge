#include <gtest/gtest.h>

#include "vertex_fetch.h"

#include <array>
#include <vector>

using namespace cellforge::rsx;

namespace {

// A big-endian packed buffer, the way guest vertex data arrives.
std::vector<u8> be_bytes(std::initializer_list<u32> words)
{
	std::vector<u8> out;
	for (u32 w : words)
	{
		out.push_back(static_cast<u8>(w >> 24));
		out.push_back(static_cast<u8>(w >> 16));
		out.push_back(static_cast<u8>(w >> 8));
		out.push_back(static_cast<u8>(w));
	}
	return out;
}

VertexAttribute buffer_attr(std::vector<u8>& buf, VertexBaseType type, u8 size, u32 stride)
{
	VertexAttribute a;
	a.type = type;
	a.size = size;
	a.stride = stride;
	a.big_endian = true;
	a.data = buf.data();
	a.data_size = static_cast<u32>(buf.size());
	return a;
}

} // namespace

// ---- type mapping ----------------------------------------------------------

TEST(VertexFetch, TypeValuesMatchGcm)
{
	EXPECT_EQ(static_cast<u32>(VertexBaseType::undefined), 0u);
	EXPECT_EQ(static_cast<u32>(VertexBaseType::snorm16), 1u);
	EXPECT_EQ(static_cast<u32>(VertexBaseType::float32), 2u);
	EXPECT_EQ(static_cast<u32>(VertexBaseType::float16), 3u);
	EXPECT_EQ(static_cast<u32>(VertexBaseType::unorm8), 4u);
	EXPECT_EQ(static_cast<u32>(VertexBaseType::sint16), 5u);
	EXPECT_EQ(static_cast<u32>(VertexBaseType::cmp32), 6u);
	EXPECT_EQ(static_cast<u32>(VertexBaseType::uint8), 7u);
}

TEST(VertexFetch, RawZeroSelectsTheDefaultType)
{
	// 0 is not "undefined": gcm_enums.h maps it to the default, uint8.
	EXPECT_EQ(to_vertex_base_type(0).value(), VertexBaseType::uint8);
	EXPECT_EQ(to_vertex_base_type(1).value(), VertexBaseType::snorm16);
	EXPECT_EQ(to_vertex_base_type(7).value(), VertexBaseType::uint8);
}

TEST(VertexFetch, RawTypeAboveSevenIsRejected)
{
	EXPECT_FALSE(to_vertex_base_type(8).has_value());
	EXPECT_FALSE(to_vertex_base_type(0xffffffffu).has_value());
}

// ---- size table ------------------------------------------------------------

TEST(VertexFetch, SixteenBitTypeSizes)
{
	EXPECT_EQ(vertex_type_size(VertexBaseType::snorm16, 1).value(), 2u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::snorm16, 2).value(), 4u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::snorm16, 4).value(), 8u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::sint16, 2).value(), 4u);
}

TEST(VertexFetch, ThreeComponentsArePaddedToFour)
{
	// RGB occupies an RGBA slot for every 16-bit and byte type.
	EXPECT_EQ(vertex_type_size(VertexBaseType::snorm16, 3).value(), 8u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::sint16, 3).value(), 8u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::float16, 3).value(), 8u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::unorm8, 3).value(), 4u);
}

TEST(VertexFetch, ThreeFloatComponentsAreNotPadded)
{
	// The one asymmetry: a float3 really is 12 bytes.
	EXPECT_EQ(vertex_type_size(VertexBaseType::float32, 3).value(), 12u);
	EXPECT_EQ(stored_component_count(VertexBaseType::float32, 3), 3u);
	EXPECT_EQ(stored_component_count(VertexBaseType::snorm16, 3), 4u);
}

TEST(VertexFetch, FloatSizes)
{
	EXPECT_EQ(vertex_type_size(VertexBaseType::float32, 1).value(), 4u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::float32, 2).value(), 8u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::float32, 4).value(), 16u);
}

TEST(VertexFetch, CmpIsAlwaysOneWord)
{
	// X11G11Z10 ignores the component count.
	EXPECT_EQ(vertex_type_size(VertexBaseType::cmp32, 1).value(), 4u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::cmp32, 3).value(), 4u);
	EXPECT_EQ(vertex_type_size(VertexBaseType::cmp32, 4).value(), 4u);
}

TEST(VertexFetch, Ub256RequiresFourComponents)
{
	EXPECT_EQ(vertex_type_size(VertexBaseType::uint8, 4).value(), 4u);
	EXPECT_FALSE(vertex_type_size(VertexBaseType::uint8, 1).has_value());
	EXPECT_FALSE(vertex_type_size(VertexBaseType::uint8, 3).has_value());
}

TEST(VertexFetch, InvalidComponentCountsAreRejected)
{
	EXPECT_FALSE(vertex_type_size(VertexBaseType::snorm16, 0).has_value());
	EXPECT_FALSE(vertex_type_size(VertexBaseType::snorm16, 5).has_value());
}

TEST(VertexFetch, UndefinedTypeHasNoSize)
{
	EXPECT_FALSE(vertex_type_size(VertexBaseType::undefined, 4).has_value());
}

// ---- strided fetch ---------------------------------------------------------

TEST(VertexFetch, ReadsFirstVertex)
{
	// float32 components are word-sized, so each component is one BE word.
	auto buf = be_bytes({0x11112222, 0x33334444});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::float32, 2, 8);

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	EXPECT_EQ(got->count, 2u);
	EXPECT_EQ(got->raw[0], 0x11112222u);
	EXPECT_EQ(got->raw[1], 0x33334444u);
	EXPECT_EQ(got->byte_size, 8u);
	EXPECT_EQ(got->offset, 0u);
}

TEST(VertexFetch, SixteenBitComponentsAreHalfWords)
{
	// Two snorm16 components are two u16 values, not two 32-bit words.
	auto buf = be_bytes({0x11112222, 0x33334444});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::snorm16, 2, 4);

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	EXPECT_EQ(got->count, 2u);
	EXPECT_EQ(got->byte_size, 4u);
	EXPECT_EQ(got->raw[0], 0x1111u);
	EXPECT_EQ(got->raw[1], 0x2222u);
}

TEST(VertexFetch, StrideAdvancesTheOffset)
{
	auto buf = be_bytes({0xaaaa0000, 0xbbbb0000, 0xcccc0000, 0xdddd0000});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::float32, 1, 4);

	EXPECT_EQ(fetch_vertex_attribute(a, 1)->raw[0], 0xbbbb0000u);
	EXPECT_EQ(fetch_vertex_attribute(a, 1)->offset, 4u);
	EXPECT_EQ(fetch_vertex_attribute(a, 2)->raw[0], 0xcccc0000u);
	EXPECT_EQ(fetch_vertex_attribute(a, 2)->offset, 8u);
}

TEST(VertexFetch, BaseOffsetIsApplied)
{
	auto buf = be_bytes({0, 0, 0x99998888, 0});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::float32, 1, 4);
	a.base_offset = 8;

	EXPECT_EQ(fetch_vertex_attribute(a, 0)->raw[0], 0x99998888u);
	EXPECT_EQ(fetch_vertex_attribute(a, 0)->offset, 8u);
}

TEST(VertexFetch, ThreeComponentAttributeOccupiesFourComponents)
{
	// snorm16 x3 is stored as four components, so the fetch is 8 bytes and
	// reports a fourth component that the guest never asked for. That padding
	// slot is the whole reason the size is 8 and not 6.
	auto buf = be_bytes({0x11112222, 0x33334444, 0x55556666, 0x77778888});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::snorm16, 3, 8);

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	EXPECT_EQ(got->count, 4u);
	EXPECT_EQ(got->byte_size, 8u);
	EXPECT_EQ(got->raw[0], 0x1111u);
	EXPECT_EQ(got->raw[1], 0x2222u);
	EXPECT_EQ(got->raw[2], 0x3333u);
	// The unrequested fourth component.
	EXPECT_EQ(got->raw[3], 0x4444u);
}

TEST(VertexFetch, Float3DoesNotReadAPaddingComponent)
{
	auto buf = be_bytes({0x3f800000, 0x40000000, 0x40400000, 0xdeadbeef});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::float32, 3, 12);

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	EXPECT_EQ(got->count, 3u);
	EXPECT_EQ(got->byte_size, 12u);
	EXPECT_EQ(got->raw[2], 0x40400000u);
}

TEST(VertexFetch, ByteAttributesReadIndividualBytes)
{
	std::vector<u8> buf = {1, 2, 3, 4};
	VertexAttribute a = buffer_attr(buf, VertexBaseType::unorm8, 4, 4);

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	EXPECT_EQ(got->count, 4u);
	EXPECT_EQ(got->raw[0], 1u);
	EXPECT_EQ(got->raw[3], 4u);
}

TEST(VertexFetch, BigEndianIsByteSwapped)
{
	// Guest data arrives big-endian, so the leading byte is the high byte.
	std::vector<u8> buf = {0x12, 0x34, 0x56, 0x78};
	VertexAttribute a = buffer_attr(buf, VertexBaseType::float32, 1, 4);
	a.big_endian = true;

	EXPECT_EQ(fetch_vertex_attribute(a, 0)->raw[0], 0x12345678u);
}

TEST(VertexFetch, HostOrderIsNotSwapped)
{
	// A host-native buffer is read little-endian, so the bytes come out in
	// memory order rather than reversed.
	std::vector<u8> buf = {0x78, 0x56, 0x34, 0x12};
	VertexAttribute a = buffer_attr(buf, VertexBaseType::float32, 1, 4);
	a.big_endian = false;

	EXPECT_EQ(fetch_vertex_attribute(a, 0)->raw[0], 0x12345678u);
}

TEST(VertexFetch, SingleByteAttributesNeverSwap)
{
	// unorm8 is one byte wide, so the endianness flag is irrelevant.
	std::vector<u8> buf = {0xab};
	VertexAttribute a = buffer_attr(buf, VertexBaseType::unorm8, 1, 1);
	a.big_endian = false;

	EXPECT_EQ(fetch_vertex_attribute(a, 0)->raw[0], 0xabu);
}

TEST(VertexFetch, CmpFetchesAsOneWord)
{
	auto buf = be_bytes({0x3ff00000});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::cmp32, 1, 4);

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	EXPECT_EQ(got->count, 1u);
	EXPECT_EQ(got->raw[0], 0x3ff00000u);
}

// ---- bounds ----------------------------------------------------------------

TEST(VertexFetch, ReadPastTheEndIsRejected)
{
	auto buf = be_bytes({0x11112222});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::snorm16, 2, 4);

	EXPECT_TRUE(fetch_vertex_attribute(a, 0).has_value());
	// Vertex 1 needs bytes 4..8 but the buffer is only 4 bytes.
	EXPECT_FALSE(fetch_vertex_attribute(a, 1).has_value());
}

TEST(VertexFetch, LastValidVertexFitsExactly)
{
	auto buf = be_bytes({0x11112222, 0x33334444});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::snorm16, 2, 4);
	EXPECT_TRUE(fetch_vertex_attribute(a, 1).has_value());
	EXPECT_FALSE(fetch_vertex_attribute(a, 2).has_value());
}

TEST(VertexFetch, LargeIndexDoesNotOverflowTheOffset)
{
	// A huge index against a large stride must fail the bounds check, not wrap
	// around into a valid-looking offset.
	auto buf = be_bytes({0x11112222});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::snorm16, 2, 0x1000);
	a.base_offset = 0xfffffff0u;

	EXPECT_FALSE(fetch_vertex_attribute(a, 2).has_value());
}

TEST(VertexFetch, NullBufferIsRejected)
{
	VertexAttribute a;
	a.type = VertexBaseType::snorm16;
	a.size = 2;
	a.data = nullptr;
	EXPECT_FALSE(fetch_vertex_attribute(a, 0).has_value());
}

TEST(VertexFetch, InvalidLayoutIsRejected)
{
	auto buf = be_bytes({0x11112222});
	VertexAttribute a = buffer_attr(buf, VertexBaseType::uint8, 2, 4);
	// ub256 with 2 components is not a valid combination.
	EXPECT_FALSE(fetch_vertex_attribute(a, 0).has_value());
}

// ---- constant attributes ---------------------------------------------------

TEST(VertexFetch, ConstantAttributeComesFromTheRegister)
{
	VertexAttribute a;
	a.type = VertexBaseType::float32;
	a.size = 2;
	a.source = AttributeSource::constant_register;
	a.constant = {0x3f800000u, 0x40000000u, 0u, 0u};

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	EXPECT_EQ(got->count, 2u);
	EXPECT_EQ(got->raw[0], 0x3f800000u);
	EXPECT_EQ(got->raw[1], 0x40000000u);
	// Padding words past the component count read as zero.
	EXPECT_EQ(got->raw[2], 0u);
}

TEST(VertexFetch, ConstantAttributeIgnoresVertexIndexAndStride)
{
	VertexAttribute a;
	a.type = VertexBaseType::float32;
	a.size = 1;
	a.source = AttributeSource::constant_register;
	a.stride = 999;
	a.constant = {0x12345678u, 0u, 0u, 0u};

	// Every vertex sees the same value.
	EXPECT_EQ(fetch_vertex_attribute(a, 0)->raw[0], 0x12345678u);
	EXPECT_EQ(fetch_vertex_attribute(a, 7)->raw[0], 0x12345678u);
}

TEST(VertexFetch, PaddedConstantKeepsFourWords)
{
	VertexAttribute a;
	a.type = VertexBaseType::snorm16;
	a.size = 3;
	a.source = AttributeSource::constant_register;
	a.constant = {1u, 2u, 3u, 4u};

	const auto got = fetch_vertex_attribute(a, 0);
	ASSERT_TRUE(got.has_value());
	// Stored as four components even though three were requested.
	EXPECT_EQ(got->count, 4u);
	EXPECT_EQ(got->raw[3], 4u);
}
