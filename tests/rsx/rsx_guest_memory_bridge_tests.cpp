#include <gtest/gtest.h>

#include <cstddef>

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

} // namespace cellforge::rsx
