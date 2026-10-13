#include <gtest/gtest.h>

#include "vertex_fetch.h"
#include "vertex_unpack.h"

#include <vector>

using namespace cellforge::rsx;

namespace {

// Build a FetchedAttribute directly, so the decode is tested in isolation from
// the fetch. `count` is the stored component count; the values are the raw
// integer lanes the fetch would produce.
FetchedAttribute raw_of(VertexBaseType type, u32 size, std::initializer_list<u32> lanes)
{
	FetchedAttribute f;
	f.count = stored_component_count(type, size);
	f.raw = {0, 0, 0, 0};
	u32 i = 0;
	for (u32 v : lanes)
	{
		if (i < 4)
		{
			f.raw[i++] = v;
		}
	}
	return f;
}

float value(const std::optional<UnpackedAttribute>& u, u32 i)
{
	return u->value[i];
}

} // namespace

// ---- snorm16 ---------------------------------------------------------------

TEST(VertexUnpack, Snorm16UsesTheReferenceScaleAndOffset)
{
	// The 0.5 offset and 32767.5 divisor make the mapping symmetric: the two
	// endpoints land exactly on -1 and +1.
	auto lo = unpack_vertex_attribute(raw_of(VertexBaseType::snorm16, 1, {0x8000}), VertexBaseType::snorm16, 1);
	auto hi = unpack_vertex_attribute(raw_of(VertexBaseType::snorm16, 1, {0x7FFF}), VertexBaseType::snorm16, 1);
	auto mid = unpack_vertex_attribute(raw_of(VertexBaseType::snorm16, 1, {0x4000}), VertexBaseType::snorm16, 1);

	ASSERT_TRUE(lo && hi && mid);
	EXPECT_NEAR(value(lo, 0), -1.0f, 1e-6f);
	EXPECT_NEAR(value(hi, 0), 1.0f, 1e-6f);
	EXPECT_NEAR(value(mid, 0), 16384.5f / 32767.5f, 1e-6f);

	// A 1-component attribute still fills alpha with 1 and the middle lanes 0.
	EXPECT_FLOAT_EQ(value(lo, 1), 0.0f);
	EXPECT_FLOAT_EQ(value(lo, 2), 0.0f);
	EXPECT_FLOAT_EQ(value(lo, 3), 1.0f);
}

// ---- sint16 ----------------------------------------------------------------

TEST(VertexUnpack, Sint16IsUnscaledAndSigned)
{
	auto lo = unpack_vertex_attribute(raw_of(VertexBaseType::sint16, 2, {0x8000, 0x0001}), VertexBaseType::sint16, 2);
	auto hi = unpack_vertex_attribute(raw_of(VertexBaseType::sint16, 2, {0x7FFF, 0xFFFE}), VertexBaseType::sint16, 2);

	ASSERT_TRUE(lo && hi);
	EXPECT_FLOAT_EQ(value(lo, 0), -32768.0f);
	EXPECT_FLOAT_EQ(value(lo, 1), 1.0f);
	EXPECT_FLOAT_EQ(value(hi, 0), 32767.0f);
	EXPECT_FLOAT_EQ(value(hi, 1), -2.0f);
	EXPECT_FLOAT_EQ(value(hi, 3), 1.0f);
}

// ---- float32 ---------------------------------------------------------------

TEST(VertexUnpack, Float32Bitcasts)
{
	// 1.0f == 0x3F800000, -2.5f == 0xC0200000.
	auto u = unpack_vertex_attribute(raw_of(VertexBaseType::float32, 2, {0x3F800000, 0xC0200000}), VertexBaseType::float32, 2);

	ASSERT_TRUE(u);
	EXPECT_FLOAT_EQ(value(u, 0), 1.0f);
	EXPECT_FLOAT_EQ(value(u, 1), -2.5f);
	EXPECT_FLOAT_EQ(value(u, 3), 1.0f);
}

// ---- float16 ---------------------------------------------------------------

TEST(VertexUnpack, Float16DecodesHalves)
{
	// 0x3C00 == 1.0h, 0xC000 == -2.0h, 0x3800 == 0.5h, 0x3E00 == 1.5h.
	auto u = unpack_vertex_attribute(raw_of(VertexBaseType::float16, 4, {0x3C00, 0xC000, 0x3800, 0x3E00}), VertexBaseType::float16, 4);

	ASSERT_TRUE(u);
	EXPECT_FLOAT_EQ(value(u, 0), 1.0f);
	EXPECT_FLOAT_EQ(value(u, 1), -2.0f);
	EXPECT_FLOAT_EQ(value(u, 2), 0.5f);
	EXPECT_FLOAT_EQ(value(u, 3), 1.5f);
}

// ---- unorm8 / uint8 --------------------------------------------------------

TEST(VertexUnpack, Unorm8DividesBy255)
{
	auto u = unpack_vertex_attribute(raw_of(VertexBaseType::unorm8, 3, {0xFF, 0x80, 0x00}), VertexBaseType::unorm8, 3);

	ASSERT_TRUE(u);
	EXPECT_FLOAT_EQ(value(u, 0), 1.0f);
	EXPECT_NEAR(value(u, 1), 128.0f / 255.0f, 1e-6f);
	EXPECT_FLOAT_EQ(value(u, 2), 0.0f);
	EXPECT_FLOAT_EQ(value(u, 3), 1.0f);
}

TEST(VertexUnpack, Uint8IsTheRawByte)
{
	auto u = unpack_vertex_attribute(raw_of(VertexBaseType::uint8, 4, {17, 34, 51, 68}), VertexBaseType::uint8, 4);

	ASSERT_TRUE(u);
	EXPECT_FLOAT_EQ(value(u, 0), 17.0f);
	EXPECT_FLOAT_EQ(value(u, 3), 68.0f);
}

// A ub256 attribute stores four independent bytes; the fetch must read one byte
// per component, not a full word each. (The raw fetch used to size a uint8
// component at four bytes, which read past the attribute.)
TEST(VertexUnpack, Uint8FetchesOneBytePerComponentThenDecodesRaw)
{
	std::vector<u8> buf = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
	VertexAttribute a;
	a.type = VertexBaseType::uint8;
	a.size = 4;
	a.stride = 4;
	a.big_endian = true;
	a.data = buf.data();
	a.data_size = static_cast<u32>(buf.size());

	auto fetched = fetch_vertex_attribute(a, 1);
	ASSERT_TRUE(fetched);
	ASSERT_EQ(fetched->byte_size, 4u);
	EXPECT_EQ(fetched->raw[0], 0x55u);
	EXPECT_EQ(fetched->raw[1], 0x66u);
	EXPECT_EQ(fetched->raw[2], 0x77u);
	EXPECT_EQ(fetched->raw[3], 0x88u);

	auto u = unpack_vertex_attribute(*fetched, VertexBaseType::uint8, 4);
	ASSERT_TRUE(u);
	EXPECT_FLOAT_EQ(value(u, 0), 0x55);
	EXPECT_FLOAT_EQ(value(u, 3), 0x88);
}

// ---- cmp32 -----------------------------------------------------------------

TEST(VertexUnpack, Cmp32DecodesPackedSignedFields)
{
	// X = 1 (11-bit), Y = 0, Z = 0. X decodes as (1 << 5) / 32767, and W is 1.
	const u32 word = 1u; // x field in the low 11 bits
	auto u = unpack_vertex_attribute(raw_of(VertexBaseType::cmp32, 4, {word}), VertexBaseType::cmp32, 4);

	ASSERT_TRUE(u);
	EXPECT_NEAR(value(u, 0), 32.0f / 32767.0f, 1e-7f);
	EXPECT_FLOAT_EQ(value(u, 1), 0.0f);
	EXPECT_FLOAT_EQ(value(u, 2), 0.0f);
	EXPECT_FLOAT_EQ(value(u, 3), 1.0f);

	// A sign bit in the top of the 11-bit X field makes it negative: 0x400 is
	// -1024 as an 11-bit signed value, which is -32768 after the <<5/sext.
	const u32 neg = 0x400u;
	auto n = unpack_vertex_attribute(raw_of(VertexBaseType::cmp32, 4, {neg}), VertexBaseType::cmp32, 4);
	ASSERT_TRUE(n);
	EXPECT_NEAR(value(n, 0), -32768.0f / 32767.0f, 1e-7f);
}

// ---- guards ----------------------------------------------------------------

TEST(VertexUnpack, RejectsUndefinedTypeAndBadSize)
{
	auto raw = raw_of(VertexBaseType::snorm16, 2, {0, 0});
	EXPECT_FALSE(unpack_vertex_attribute(raw, VertexBaseType::undefined, 2).has_value());
	EXPECT_FALSE(unpack_vertex_attribute(raw, VertexBaseType::snorm16, 0).has_value());
	EXPECT_FALSE(unpack_vertex_attribute(raw, VertexBaseType::snorm16, 5).has_value());
}
