#include <gtest/gtest.h>

#include <array>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "draw_consumer.h"
#include "draw_pipeline.h"
#include "fifo.h"
#include "guest_memory_bridge.h"
#include "memory_space.h"
#include "vertex_stream.h"

using namespace cellforge::rsx;

namespace {

using cellforge::memory::MemorySpace;

// A command word for `count` consecutive register writes starting at `reg`.
u32 make_cmd(u32 reg, u32 count, bool increment = true)
{
	u32 command = (reg & 0xfffcu) | ((count & 0x7ffu) << 18);
	if (!increment)
	{
		command |= kMethodNonIncrementCmd;
	}
	return command;
}

void push_packet(FifoControl& fifo, u32 reg, const u32* args, u32 count)
{
	fifo.push(make_cmd(reg, count));
	fifo.push_array(args, count);
}

void push_packet(FifoControl& fifo, u32 reg, std::initializer_list<u32> args)
{
	push_packet(fifo, reg, args.begin(), static_cast<u32>(args.size()));
}

// The stored count is count-1 (rsx_decode.h).
u32 draw_range_word(u32 first, u32 count)
{
	return ((count - 1u) << 24) | (first & 0x00ffffffu);
}

void put_be(MemorySpace& mem, u32 ea, u32 value, u32 size)
{
	u8* p = mem.ptr(ea);
	for (u32 i = 0; i < size; ++i)
	{
		p[i] = static_cast<u8>((value >> ((size - 1 - i) * 8)) & 0xff);
	}
}

void put_float_be(MemorySpace& mem, u32 ea, float value)
{
	u32 bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	put_be(mem, ea, bits, 4);
}

// A packet with one format and one offset, plus every other attribute disabled.
std::array<u32, kVertexAttributeCount> formats_with(u32 index, const VertexArrayFormat& format)
{
	std::array<u32, kVertexAttributeCount> formats{};
	formats[index] = pack_vertex_array_format(format);
	return formats;
}

std::array<u32, kVertexAttributeCount> offsets_with(u32 index, u32 offset)
{
	std::array<u32, kVertexAttributeCount> offsets{};
	offsets[index] = offset;
	return offsets;
}

} // namespace

// End to end over the FIFO: the guest's command packets go through the command
// processor and register file, become a DrawCall, and resolve against the
// vertex data registers into a real address. Nothing here reaches into the
// pipeline's state to set it up, which is the seam the unit tests leave open.
TEST(RsxPipelineIntegration, FifoStreamResolvesAnArrayDraw)
{
	RsxIomapTable iomap;
	AddressContext ctx;
	ctx.local_mem_size = MemorySpace::kLocalMemorySize;
	ctx.main_mem_size = 0x10000000u;
	ctx.iomap = &iomap;

	DrawPipeline pipeline(ctx);
	FifoControl fifo;

	VertexArrayFormat format;
	format.type = VertexBaseType::float32;
	format.size = 4;
	format.stride = 16;
	format.frequency = 0;

	const auto formats = formats_with(0, format);
	const auto offsets = offsets_with(0, 0x2000);

	push_packet(fifo, kRegVertexDataArrayFormat, formats.data(), kVertexAttributeCount);
	push_packet(fifo, kRegVertexDataArrayOffset, offsets.data(), kVertexAttributeCount);
	push_packet(fifo, kRegVertexDataBaseOffset, {0x1000});
	push_packet(fifo, kRegVertexAttribInputMask, {0x1});
	push_packet(fifo, kRegSetBeginEnd, {5}); // triangles
	push_packet(fifo, kRegDrawArrays, {draw_range_word(2, 4)});
	push_packet(fifo, kRegSetBeginEnd, {0});

	const std::vector<ResolvedDraw> draws = pipeline.run(fifo);
	ASSERT_EQ(draws.size(), 1u);
	EXPECT_EQ(draws[0].draw.primitive, PrimitiveType::triangles);
	EXPECT_EQ(draws[0].draw.command, DrawCommand::array);
	ASSERT_EQ(draws[0].ranges.size(), 1u);

	const ResolvedRange& range = draws[0].ranges[0];
	EXPECT_EQ(range.first, 2u);
	EXPECT_EQ(range.count, 4u);
	ASSERT_EQ(range.blocks.size(), 1u);
	EXPECT_EQ(range.blocks[0].ea, kLocalMemBase + 0x3000u);
	EXPECT_EQ(range.blocks[0].size, 16u * 4u);
	EXPECT_FALSE(range.index_array_ea.has_value());

	// The offset and base writes are flagged; the format and input mask are not.
	EXPECT_EQ(draws[0].change_flags, vertex_arrays_changed | vertex_base_changed);

	// The batch consumed the whole stream and stopped on an empty FIFO, not on
	// a control word with packets still behind it.
	EXPECT_FALSE(fifo.has_data());
	EXPECT_EQ(fifo.state(), FifoState::empty);
}

// The same chain for an indexed draw, then onward through the consumer: the
// index elements are read out of guest memory, assembled into native triangles,
// and the vertices behind them are decoded from VRAM.
TEST(RsxPipelineIntegration, FifoStreamConsumesAnIndexedDraw)
{
	MemorySpace mem;
	RsxIomapTable iomap;
	// Map index offset 0x1000 to main-memory address 0x00101000.
	iomap.map_pages(0, 0x00100000u, 1);

	const AddressContext ctx =
	    make_memory_address_context(mem, MemorySpace::kLocalMemorySize, 0x10000000u, &iomap);
	DrawPipeline pipeline(ctx);
	FifoControl fifo;

	// Four vertices with a 12-byte xyz stride in local memory.
	const u32 vram = MemorySpace::kLocalMemoryBase + 0x2000u;
	for (u32 i = 0; i < 4; ++i)
	{
		put_float_be(mem, vram + i * 12u + 0u, static_cast<float>(i + 1u));
		put_float_be(mem, vram + i * 12u + 4u, static_cast<float>(i + 1u));
		put_float_be(mem, vram + i * 12u + 8u, static_cast<float>(i + 1u));
	}

	// A fan over all four vertices.
	put_be(mem, 0x00101000, 0, 4);
	put_be(mem, 0x00101004, 1, 4);
	put_be(mem, 0x00101008, 2, 4);
	put_be(mem, 0x0010100C, 3, 4);

	VertexArrayFormat format;
	format.type = VertexBaseType::float32;
	format.size = 3;
	format.stride = 12;
	format.frequency = 0;

	const auto formats = formats_with(0, format);
	const auto offsets = offsets_with(0, 0x2000);

	push_packet(fifo, kRegVertexDataArrayFormat, formats.data(), kVertexAttributeCount);
	push_packet(fifo, kRegVertexDataArrayOffset, offsets.data(), kVertexAttributeCount);
	push_packet(fifo, kRegIndexArrayAddress, {0x1000});
	push_packet(fifo, kRegIndexArrayDma, {0x1}); // main memory, 32-bit elements
	push_packet(fifo, kRegVertexAttribInputMask, {0x1});
	push_packet(fifo, kRegSetBeginEnd, {7}); // triangle_fan
	push_packet(fifo, kRegDrawIndexArray, {draw_range_word(0, 4)});
	push_packet(fifo, kRegSetBeginEnd, {0});

	const std::vector<ResolvedDraw> draws = pipeline.run(fifo);
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);

	const ResolvedRange& range = draws[0].ranges[0];
	ASSERT_TRUE(range.index_array_ea.has_value());
	ASSERT_TRUE(range.first_index_ea.has_value());
	EXPECT_EQ(*range.index_array_ea, 0x00101000u);
	EXPECT_EQ(*range.first_index_ea, 0x00101000u);
	ASSERT_EQ(range.blocks.size(), 1u);
	EXPECT_EQ(range.blocks[0].ea, kLocalMemBase + 0x2000u);

	const IndexArrayType type = pipeline.vertex_state().index_type;
	const auto indices = read_range_indices(ctx, range, type);
	EXPECT_EQ(indices, (std::vector<u32>{0, 1, 2, 3}));

	const AssembledPrimitives assembled =
	    consume_draw_range(ctx, range, type, PrimitiveType::triangle_fan, false, 0);
	EXPECT_EQ(assembled.indices, (std::vector<u32>{0, 1, 2, 0, 2, 3}));
	EXPECT_EQ(assembled.min_index, 0u);
	EXPECT_EQ(assembled.max_index, 3u);

	VertexAttribute layout;
	layout.type = VertexBaseType::float32;
	layout.size = 3;
	layout.stride = 12;
	layout.big_endian = true;
	const auto stream = read_vertex_attribute_stream(ctx, range.blocks[0].ea, range.count, layout);
	ASSERT_TRUE(stream);
	ASSERT_EQ(stream->values.size(), 4u);
	EXPECT_FLOAT_EQ(stream->values[0].value[0], 1.0f);
	EXPECT_FLOAT_EQ(stream->values[3].value[0], 4.0f);

	EXPECT_FALSE(fifo.has_data());
}

// A zero-length command is a NOP, not the end of the batch. The reference pulls
// one FIFO entry per loop iteration and simply returns on NOP, so the commands
// behind it are processed on the next iteration. A batch processor that stops
// on any control word silently drops everything after a NOP -- and a NOP is
// exactly what a guest is most likely to leave between packets.
TEST(RsxPipelineIntegration, NopDoesNotEndTheBatch)
{
	RsxIomapTable iomap;
	AddressContext ctx;
	ctx.local_mem_size = MemorySpace::kLocalMemorySize;
	ctx.main_mem_size = 0x10000000u;
	ctx.iomap = &iomap;

	DrawPipeline pipeline(ctx);
	FifoControl fifo;

	VertexArrayFormat format;
	format.type = VertexBaseType::float32;
	format.size = 4;
	format.stride = 16;

	const auto formats = formats_with(0, format);
	const auto offsets = offsets_with(0, 0x2000);

	push_packet(fifo, kRegVertexDataArrayFormat, formats.data(), kVertexAttributeCount);
	push_packet(fifo, kRegVertexDataArrayOffset, offsets.data(), kVertexAttributeCount);
	push_packet(fifo, kRegVertexAttribInputMask, {0x1});
	fifo.push(make_cmd(0, 0)); // NOP between setup and draw
	push_packet(fifo, kRegSetBeginEnd, {5});
	push_packet(fifo, kRegDrawArrays, {draw_range_word(0, 3)});
	push_packet(fifo, kRegSetBeginEnd, {0});

	const std::vector<ResolvedDraw> draws = pipeline.run(fifo);
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	EXPECT_EQ(draws[0].ranges[0].count, 3u);
	EXPECT_FALSE(fifo.has_data());
}
