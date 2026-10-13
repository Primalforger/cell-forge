#include <gtest/gtest.h>

#include <cstddef>

#include "draw_pipeline.h"
#include "guest_memory_bridge.h"
#include "index_span.h"

namespace cellforge::rsx {
namespace {

using cellforge::memory::MemorySpace;

// Writes a big-endian, `size`-byte value at `ea` the way the guest wrote it.
void put_be(MemorySpace& mem, u32 ea, u32 value, u32 size)
{
	u8* p = mem.ptr(ea);
	for (u32 i = 0; i < size; ++i)
	{
		p[i] = static_cast<u8>((value >> ((size - 1 - i) * 8)) & 0xff);
	}
}

RegisterPair w(u32 reg, u32 value)
{
	return RegisterPair{reg, value};
}

// The stored count is count-1 (rsx_decode.h).
u32 draw_arrays_word(u32 first, u32 count)
{
	return ((count - 1u) << 24) | (first & 0x00ffffffu);
}

} // namespace

// The bridge is the missing supplier for `AddressContext::read_bytes`: it hands
// the RSX library guest bytes out of a `MemorySpace` without the library having
// to know about one.

TEST(RsxMemoryBridge, ServesIndexElementsFromMemorySpace)
{
	MemorySpace mem;
	put_be(mem, 0x1000, 3, 4);
	put_be(mem, 0x1004, 11, 4);

	const AddressContext ctx = make_memory_address_context(mem);
	const IndexScan s = scan_index_elements(ctx, 0x1000, IndexArrayType::u32, 2, false, 0);

	EXPECT_EQ(s.element_count, 2u);
	EXPECT_EQ(s.min_index, 3u);
	EXPECT_EQ(s.max_index, 11u);
	EXPECT_TRUE(s.has_vertex);
}

TEST(RsxMemoryBridge, CopiesGuestBytesInGuestOrder)
{
	MemorySpace mem;
	// 0x0A0B0C0D stored big-endian: the callback must not byte-swap, or the caller
	// (which byteswaps) would read 0x0D0C0B0A.
	put_be(mem, 0x2000, 0x0A0B0C0Du, 4);

	const AddressContext ctx = make_memory_address_context(mem);
	u8 got[4]{};
	ASSERT_TRUE(ctx.read_bytes(0x2000, 4, got));
	EXPECT_EQ(got[0], 0x0A);
	EXPECT_EQ(got[1], 0x0B);
	EXPECT_EQ(got[2], 0x0C);
	EXPECT_EQ(got[3], 0x0D);
}

TEST(RsxMemoryBridge, AnUnmappedRangeReadsNothing)
{
	MemorySpace mem;
	// A window that runs off the end of main RAM is reported as not there, the way
	// an unmapped page is, so the scan stops rather than reading garbage.
	const AddressContext ctx = make_memory_address_context(mem);
	u8 got[4]{};
	EXPECT_FALSE(ctx.read_bytes(0x10000000u, 4, got));

	const IndexScan s = scan_index_elements(ctx, 0x10000000u, IndexArrayType::u32, 4, false, 0);
	EXPECT_EQ(s.element_count, 0u);
	EXPECT_FALSE(s.has_vertex);
}

TEST(RsxMemoryBridge, AScanStopsAtTheEndOfMainMemory)
{
	MemorySpace mem;
	// The last four bytes of main RAM are a readable element; the next one is not,
	// so a longer draw reads exactly one element and stops.
	put_be(mem, 0x0FFFFFFCu, 7, 4);

	const AddressContext ctx = make_memory_address_context(mem);
	const IndexScan s = scan_index_elements(ctx, 0x0FFFFFFCu, IndexArrayType::u32, 4, false, 0);
	EXPECT_EQ(s.element_count, 1u);
	EXPECT_EQ(s.min_index, 7u);
	EXPECT_EQ(s.max_index, 7u);
}

TEST(RsxMemoryBridge, ZeroLengthReadSucceedsEvenWhenUnmapped)
{
	MemorySpace mem;
	const AddressContext ctx = make_memory_address_context(mem);
	EXPECT_TRUE(ctx.read_bytes(0xFFFFFFFFu, 0, nullptr));
}

TEST(RsxMemoryBridge, WiresOnlyTheReadCallback)
{
	MemorySpace mem;
	const AddressContext ctx = make_memory_address_context(mem, 0x00100000u, 0x0F900000u);
	EXPECT_TRUE(static_cast<bool>(ctx.read_bytes));
	EXPECT_EQ(ctx.local_mem_size, 0x00100000u);
	EXPECT_EQ(ctx.main_mem_size, 0x0F900000u);
	EXPECT_EQ(ctx.iomap, nullptr);
}

// The supplier's point: a real draw resolved by the pipeline can then be scanned
// against real guest memory, so the index path works end to end without a
// renderer. (Vertex data lives in RSX local memory, which the memory subsystem
// does not model yet, so only the main-memory index side is exercised here.)
TEST(RsxMemoryBridge, AnIndexedDrawScansItsResolvedBufferFromMemory)
{
	MemorySpace mem;
	put_be(mem, 0x00101000, 3, 4);
	put_be(mem, 0x00101004, 11, 4);
	put_be(mem, 0x00101008, 5, 4);

	RsxIomapTable iomap;
	iomap.map_pages(0, 0x00100000u, 1);

	AddressContext ctx = make_memory_address_context(mem, 0x10000000u, 0x10000000u, &iomap);
	DrawPipeline pipeline(ctx);

	VertexArrayFormat fmt;
	fmt.type = VertexBaseType::float32;
	fmt.size = 4;
	fmt.stride = 32;
	fmt.frequency = 0;
	pipeline.set_array_format(0, fmt);
	pipeline.submit(w(kRegVertexDataArrayOffset, 0x2000));
	pipeline.set_input_mask(0x1u);
	pipeline.submit(w(kRegIndexArrayAddress, 0x1000));

	pipeline.submit(w(kRegSetBeginEnd, 5));
	pipeline.submit(w(kRegDrawIndexArray, draw_arrays_word(0, 3)));
	pipeline.submit(w(kRegSetBeginEnd, 0));

	const std::vector<ResolvedDraw> draws = pipeline.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	const ResolvedRange& r = draws[0].ranges[0];
	ASSERT_TRUE(r.first_index_ea.has_value());
	EXPECT_EQ(*r.first_index_ea, 0x00101000u);

	// The resolved address is enough for the scan to read the real elements back
	// out of guest memory through the bridge.
	const IndexScan s =
	    scan_index_elements(ctx, *r.first_index_ea, pipeline.vertex_state().index_type, r.count, false, 0);
	EXPECT_EQ(s.element_count, 3u);
	EXPECT_EQ(s.min_index, 3u);
	EXPECT_EQ(s.max_index, 11u);
	EXPECT_TRUE(s.has_vertex);
}

// With RSX local memory now part of the address space, the vertex side of a draw
// resolves to a real, readable address too -- the block a `ResolvedRange` reports
// is a VRAM EA the bridge can fetch from.
TEST(RsxMemoryBridge, AResolvedVertexBlockReadsFromLocalMemory)
{
	MemorySpace mem;
	const u32 block_ea = MemorySpace::kLocalMemoryBase + 0x2000u;
	for (u32 i = 0; i < 16; ++i)
	{
		mem.ptr(block_ea)[i] = static_cast<u8>(0xB0 + i);
	}

	RsxIomapTable iomap;
	AddressContext ctx = make_memory_address_context(mem, 0x10000000u, 0x10000000u, &iomap);
	DrawPipeline pipeline(ctx);

	VertexArrayFormat fmt;
	fmt.type = VertexBaseType::float32;
	fmt.size = 4;
	fmt.stride = 32;
	fmt.frequency = 0;
	pipeline.set_array_format(0, fmt);
	pipeline.submit(w(kRegVertexDataArrayOffset, 0x2000));
	pipeline.set_input_mask(0x1u);

	pipeline.submit(w(kRegSetBeginEnd, 5));
	pipeline.submit(w(kRegDrawArrays, draw_arrays_word(0, 1)));
	pipeline.submit(w(kRegSetBeginEnd, 0));

	const std::vector<ResolvedDraw> draws = pipeline.take_draws();
	ASSERT_EQ(draws.size(), 1u);
	ASSERT_EQ(draws[0].ranges.size(), 1u);
	ASSERT_FALSE(draws[0].ranges[0].blocks.empty());

	const ResolvedBlock& b = draws[0].ranges[0].blocks[0];
	EXPECT_EQ(b.ea, block_ea);

	u8 got[4]{};
	ASSERT_TRUE(ctx.read_bytes(b.ea, 4, got));
	EXPECT_EQ(got[0], 0xB0);
	EXPECT_EQ(got[3], 0xB3);
}

} // namespace cellforge::rsx
