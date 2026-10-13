#include <gtest/gtest.h>

#include <cstring>

#include "draw_pipeline.h"
#include "guest_memory_bridge.h"
#include "vertex_stream.h"

namespace cellforge::rsx {
namespace {

using cellforge::memory::MemorySpace;

void put_be(MemorySpace& mem, u32 ea, u32 value, u32 size)
{
	u8* p = mem.ptr(ea);
	for (u32 i = 0; i < size; ++i)
	{
		p[i] = static_cast<u8>((value >> ((size - 1 - i) * 8)) & 0xff);
	}
}

void put_float_be(MemorySpace& mem, u32 ea, float v)
{
	u32 bits = 0;
	std::memcpy(&bits, &v, sizeof(bits));
	put_be(mem, ea, bits, 4);
}

RegisterPair w(u32 reg, u32 value)
{
	return RegisterPair{reg, value};
}

u32 draw_arrays_word(u32 first, u32 count)
{
	return ((count - 1u) << 24) | (first & 0x00ffffffu);
}

VertexAttribute layout(VertexBaseType type, u8 size, u32 stride, u32 base_offset = 0)
{
	VertexAttribute a;
	a.type = type;
	a.size = size;
	a.stride = stride;
	a.base_offset = base_offset;
	a.big_endian = true;
	return a;
}

} // namespace

// A block of float32 xyz vertices in main memory decodes one vec4 per vertex,
// with alpha filled to 1.
TEST(VertexStream, DecodesEachVertexFromAGuestBlock)
{
	MemorySpace mem;
	put_float_be(mem, 0x1000, 1.0f);
	put_float_be(mem, 0x1004, 2.0f);
	put_float_be(mem, 0x1008, 3.0f);
	put_float_be(mem, 0x100C, 4.0f);
	put_float_be(mem, 0x1010, 5.0f);
	put_float_be(mem, 0x1014, 6.0f);

	const AddressContext ctx = make_memory_address_context(mem);
	const auto stream = read_vertex_attribute_stream(ctx, 0x1000, 2, layout(VertexBaseType::float32, 3, 12));

	ASSERT_TRUE(stream);
	ASSERT_EQ(stream->vertex_count, 2u);
	ASSERT_EQ(stream->values.size(), 2u);
	EXPECT_FLOAT_EQ(stream->values[0].value[0], 1.0f);
	EXPECT_FLOAT_EQ(stream->values[0].value[1], 2.0f);
	EXPECT_FLOAT_EQ(stream->values[0].value[2], 3.0f);
	EXPECT_FLOAT_EQ(stream->values[0].value[3], 1.0f);
	EXPECT_FLOAT_EQ(stream->values[1].value[2], 6.0f);
}

// The same read works when the block lives in RSX local memory, which is where
// vertex data actually sits.
TEST(VertexStream, ReadsFromLocalMemory)
{
	MemorySpace mem;
	const u32 ea = MemorySpace::kLocalMemoryBase + 0x1000u;
	put_float_be(mem, ea, 9.0f);
	put_float_be(mem, ea + 4, 8.0f);
	put_float_be(mem, ea + 8, 7.0f);

	const AddressContext ctx = make_memory_address_context(mem);
	const auto stream = read_vertex_attribute_stream(ctx, ea, 1, layout(VertexBaseType::float32, 3, 12));

	ASSERT_TRUE(stream);
	ASSERT_EQ(stream->values.size(), 1u);
	EXPECT_FLOAT_EQ(stream->values[0].value[0], 9.0f);
	EXPECT_FLOAT_EQ(stream->values[0].value[2], 7.0f);
}

// A single lane of an interleaved vertex is picked out by base_offset within the
// stride: bytes 4..8 of each 16-byte vertex here.
TEST(VertexStream, PicksOneLaneOutOfAnInterleavedVertex)
{
	MemorySpace mem;
	// 16-byte vertices: bytes 0-3 are a float, bytes 4-5 are the snorm16 lane we
	// want, the rest is another lane.
	// Vertex 0: snorm16 x = 0x7FFF (+1.0).
	put_be(mem, 0x2000 + 0, 0xDEADBEEF, 4);
	put_be(mem, 0x2000 + 4, 0x7FFF, 2);
	// Vertex 1: snorm16 x = 0x8000 (-1.0).
	put_be(mem, 0x2010 + 0, 0xCAFEF00D, 4);
	put_be(mem, 0x2010 + 4, 0x8000, 2);

	const AddressContext ctx = make_memory_address_context(mem);
	const auto stream = read_vertex_attribute_stream(ctx, 0x2000, 2, layout(VertexBaseType::snorm16, 1, 16, 4));

	ASSERT_TRUE(stream);
	ASSERT_EQ(stream->values.size(), 2u);
	EXPECT_NEAR(stream->values[0].value[0], 1.0f, 1e-6f);
	EXPECT_NEAR(stream->values[1].value[0], -1.0f, 1e-6f);
	EXPECT_FLOAT_EQ(stream->values[0].value[3], 1.0f);
}

// End to end: a resolved array draw whose vertices are in VRAM is decoded
// straight from the block the pipeline reports.
TEST(VertexStream, EndToEndFromAResolvedDraw)
{
	MemorySpace mem;
	RsxIomapTable iomap;
	AddressContext ctx = make_memory_address_context(mem, 0x10000000u, 0x10000000u, &iomap);
	DrawPipeline pipeline(ctx);

	// Array offset 0x2000 resolves into local memory; 16-byte stride, xyz float.
	const u32 vram = MemorySpace::kLocalMemoryBase + 0x2000u;
	put_float_be(mem, vram + 0, 1.5f);
	put_float_be(mem, vram + 4, 2.5f);
	put_float_be(mem, vram + 8, 3.5f);
	put_float_be(mem, vram + 16, 4.5f);
	put_float_be(mem, vram + 20, 5.5f);
	put_float_be(mem, vram + 24, 6.5f);

	VertexArrayFormat fmt;
	fmt.type = VertexBaseType::float32;
	fmt.size = 3;
	fmt.stride = 16;
	fmt.frequency = 0;
	pipeline.set_array_format(0, fmt);
	pipeline.submit(w(kRegVertexDataArrayOffset, 0x2000));
	pipeline.set_input_mask(0x1u);

	pipeline.submit(w(kRegSetBeginEnd, 5));
	pipeline.submit(w(kRegDrawArrays, draw_arrays_word(0, 2)));
	pipeline.submit(w(kRegSetBeginEnd, 0));

	const std::vector<ResolvedDraw> draws = pipeline.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	const ResolvedRange& r = draws[0].ranges[0];
	ASSERT_FALSE(r.blocks.empty());
	const ResolvedBlock& b = r.blocks[0];
	EXPECT_EQ(b.ea, vram);
	EXPECT_EQ(b.size, 32u);

	const auto stream = read_vertex_attribute_stream(ctx, b.ea, r.count, layout(VertexBaseType::float32, 3, 16));
	ASSERT_TRUE(stream);
	ASSERT_EQ(stream->values.size(), 2u);
	EXPECT_FLOAT_EQ(stream->values[0].value[0], 1.5f);
	EXPECT_FLOAT_EQ(stream->values[0].value[2], 3.5f);
	EXPECT_FLOAT_EQ(stream->values[1].value[0], 4.5f);
	EXPECT_FLOAT_EQ(stream->values[1].value[2], 6.5f);
}

TEST(VertexStream, FailsWhenTheBlockIsNotFullyMapped)
{
	MemorySpace mem;
	const AddressContext ctx = make_memory_address_context(mem);
	// The gap between main RAM and VRAM is unmapped.
	EXPECT_FALSE(read_vertex_attribute_stream(ctx, MemorySpace::kLocalMemoryBase - 8u, 2, layout(VertexBaseType::float32, 3, 12)));
}

TEST(VertexStream, RejectsAnEmptyOrUnaddressableSpan)
{
	MemorySpace mem;
	const AddressContext ctx = make_memory_address_context(mem);
	EXPECT_FALSE(read_vertex_attribute_stream(ctx, 0x1000, 0, layout(VertexBaseType::float32, 3, 12)));
	EXPECT_FALSE(read_vertex_attribute_stream(ctx, 0x1000, 2, layout(VertexBaseType::float32, 3, 0)));
}

} // namespace cellforge::rsx
