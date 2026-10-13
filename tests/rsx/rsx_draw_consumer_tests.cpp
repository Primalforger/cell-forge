#include <gtest/gtest.h>

#include <cstring>

#include "draw_consumer.h"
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

u32 draw_index_word(u32 first, u32 count)
{
	return ((count - 1u) << 24) | (first & 0x00ffffffu);
}

ResolvedRange indexed_range(u32 first_index_ea, u32 count)
{
	ResolvedRange r;
	r.count = count;
	r.first_index_ea = first_index_ea;
	return r;
}

} // namespace

TEST(DrawConsumer, ReadsIndexedRangeValuesInOrder)
{
	MemorySpace mem;
	put_be(mem, 0x1000, 3, 4);
	put_be(mem, 0x1004, 11, 4);
	put_be(mem, 0x1008, 5, 4);

	const AddressContext ctx = make_memory_address_context(mem);
	const auto values = read_range_indices(ctx, indexed_range(0x1000, 3), IndexArrayType::u32);
	EXPECT_EQ(values, (std::vector<u32>{3, 11, 5}));
}

TEST(DrawConsumer, ReadsU16ElementsBigEndian)
{
	MemorySpace mem;
	// 0x0003, 0x000B written big-endian as 16-bit elements.
	put_be(mem, 0x2000, 3, 2);
	put_be(mem, 0x2002, 11, 2);

	const AddressContext ctx = make_memory_address_context(mem);
	const auto values = read_range_indices(ctx, indexed_range(0x2000, 2), IndexArrayType::u16);
	EXPECT_EQ(values, (std::vector<u32>{3, 11}));
}

TEST(DrawConsumer, NonIndexedRangeIsSequential)
{
	MemorySpace mem;
	const AddressContext ctx = make_memory_address_context(mem);
	ResolvedRange r;
	r.count = 4;
	const auto values = read_range_indices(ctx, r, IndexArrayType::u32);
	EXPECT_EQ(values, (std::vector<u32>{0, 1, 2, 3}));
}

TEST(DrawConsumer, StopsAtTheFirstUnmappedElement)
{
	MemorySpace mem;
	// Only the last four bytes of main RAM are mapped, so a three-element read
	// stops after the first.
	put_be(mem, 0x0FFFFFFCu, 7, 4);

	const AddressContext ctx = make_memory_address_context(mem);
	const auto values = read_range_indices(ctx, indexed_range(0x0FFFFFFCu, 3), IndexArrayType::u32);
	EXPECT_EQ(values, (std::vector<u32>{7}));
}

// End to end: a resolved indexed triangle-fan draw is read out of guest memory,
// assembled into native triangles, and its vertices decoded -- the whole
// `DrawCall` consumer in one path.
TEST(DrawConsumer, ConsumesAResolvedIndexedDraw)
{
	MemorySpace mem;
	RsxIomapTable iomap;
	// Map iomap page 0 to 0x00100000, so index offset 0x1000 resolves to
	// 0x00101000 (the same wiring the bridge test uses).
	iomap.map_pages(0, 0x00100000u, 1);
	AddressContext ctx = make_memory_address_context(mem, 0x10000000u, 0x10000000u, &iomap);
	DrawPipeline pipeline(ctx);

	// Four u32 indices forming a fan.
	put_be(mem, 0x00101000, 0, 4);
	put_be(mem, 0x00101004, 1, 4);
	put_be(mem, 0x00101008, 2, 4);
	put_be(mem, 0x0010100C, 3, 4);

	// Four xyz float vertices in VRAM, 12-byte stride.
	const u32 vram = MemorySpace::kLocalMemoryBase + 0x2000u;
	put_float_be(mem, vram + 0, 1.0f);
	put_float_be(mem, vram + 4, 1.0f);
	put_float_be(mem, vram + 8, 1.0f);
	put_float_be(mem, vram + 12, 2.0f);
	put_float_be(mem, vram + 16, 2.0f);
	put_float_be(mem, vram + 20, 2.0f);
	put_float_be(mem, vram + 24, 3.0f);
	put_float_be(mem, vram + 28, 3.0f);
	put_float_be(mem, vram + 32, 3.0f);
	put_float_be(mem, vram + 36, 4.0f);
	put_float_be(mem, vram + 40, 4.0f);
	put_float_be(mem, vram + 44, 4.0f);

	VertexArrayFormat fmt;
	fmt.type = VertexBaseType::float32;
	fmt.size = 3;
	fmt.stride = 12;
	fmt.frequency = 0;
	pipeline.set_array_format(0, fmt);
	pipeline.submit(w(kRegVertexDataArrayOffset, 0x2000));
	pipeline.set_input_mask(0x1u);
	pipeline.submit(w(kRegIndexArrayAddress, 0x1000));

	pipeline.submit(w(kRegSetBeginEnd, 7)); // triangle_fan
	pipeline.submit(w(kRegDrawIndexArray, draw_index_word(0, 4)));
	pipeline.submit(w(kRegSetBeginEnd, 0));

	const std::vector<ResolvedDraw> draws = pipeline.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	const ResolvedRange& r = draws[0].ranges[0];
	ASSERT_TRUE(r.first_index_ea.has_value());

	// The range consumes into native triangles: a fan of {0,1,2,3} is
	// {0,1,2, 0,2,3}.
	const AssembledPrimitives a =
	    consume_draw_range(ctx, r, pipeline.vertex_state().index_type, PrimitiveType::triangle_fan, false, 0);
	EXPECT_EQ(a.indices, (std::vector<u32>{0, 1, 2, 0, 2, 3}));
	EXPECT_EQ(a.min_index, 0u);
	EXPECT_EQ(a.max_index, 3u);

	// And the vertices behind them decode from VRAM.
	ASSERT_FALSE(r.blocks.empty());
	VertexAttribute layout;
	layout.type = VertexBaseType::float32;
	layout.size = 3;
	layout.stride = 12;
	layout.big_endian = true;
	const auto stream = read_vertex_attribute_stream(ctx, r.blocks[0].ea, r.count, layout);
	ASSERT_TRUE(stream);
	ASSERT_EQ(stream->values.size(), 4u);
	EXPECT_FLOAT_EQ(stream->values[0].value[0], 1.0f);
	EXPECT_FLOAT_EQ(stream->values[3].value[0], 4.0f);
}

} // namespace cellforge::rsx
