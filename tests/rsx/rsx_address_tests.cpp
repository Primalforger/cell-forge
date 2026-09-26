#include <gtest/gtest.h>

#include "rsx_address.h"

using namespace cellforge::rsx;

namespace {

AddressContext local_ctx(u32 local_size)
{
	AddressContext ctx;
	ctx.local_mem_size = local_size;
	return ctx;
}

AddressContext main_ctx(RsxIomapTable& iomap, u32 main_size)
{
	AddressContext ctx;
	ctx.iomap = &iomap;
	ctx.main_mem_size = main_size;
	return ctx;
}

} // namespace

// ---- constants -------------------------------------------------------------

TEST(RsxAddress, LocalMemBaseIsConfirmed)
{
	// rsx_utils.h: "Local RSX memory base (known as constant)".
	EXPECT_EQ(kLocalMemBase, 0xC0000000u);
}

TEST(RsxAddress, OffsetMasksAreTheDocumentedWidths)
{
	// Vertex offsets mask to 28 bits, indices to 20. They are not the same.
	EXPECT_EQ(kVertexOffsetMask, 0x0FFFFFFFu);
	EXPECT_EQ(kIndexOffsetMask, 0x000FFFFFu);
}

// ---- base offset addition and masking --------------------------------------

TEST(RsxAddress, BaseOffsetIsAdded)
{
	EXPECT_EQ(get_vertex_offset_from_base(0x1000, 0x2000), 0x3000u);
	EXPECT_EQ(get_vertex_offset_from_base(0, 0x2000), 0x2000u);
}

TEST(RsxAddress, VertexOffsetWrapsAtTwentyEightBits)
{
	// The wrap is deliberate: the reference cites R&C games relying on it.
	EXPECT_EQ(get_vertex_offset_from_base(0x0FFFFFFFu, 1), 0u);
	EXPECT_EQ(get_vertex_offset_from_base(0x0FFFFFF0u, 0x20), 0x10u);
}

TEST(RsxAddress, VertexOffsetDropsBitTwentyEight)
{
	// 32-bit arithmetic, then masked: bit 28 does not survive.
	EXPECT_EQ(get_vertex_offset_from_base(0x10000000u, 0), 0u);
	EXPECT_EQ(get_vertex_offset_from_base(0x08000000u, 0), 0x08000000u);
}

TEST(RsxAddress, IndexOffsetMasksToTwentyBits)
{
	EXPECT_EQ(get_index_from_base(0x100, 0x200), 0x300u);
	EXPECT_EQ(get_index_from_base(0xFFFFF, 1), 0u);
	EXPECT_EQ(get_index_from_base(0x100000, 0), 0u);
}

TEST(RsxAddress, IndexAndVertexMasksDiffer)
{
	// A value that survives as a vertex offset is truncated as an index.
	EXPECT_EQ(get_vertex_offset_from_base(0, 0x100000), 0x100000u);
	EXPECT_EQ(get_index_from_base(0x100000, 0), 0u);
}

// ---- iomap table -----------------------------------------------------------

TEST(RsxAddress, UnmappedTableReturnsUnmapped)
{
	RsxIomapTable table;
	EXPECT_EQ(table.get_addr(0), kIomapUnmapped);
	EXPECT_EQ(table.get_addr(0x12345678u), kIomapUnmapped);
}

TEST(RsxAddress, MappedPageReconstructsTheAddress)
{
	RsxIomapTable table;
	table.map_pages(4, 0x50000000u, 1);

	// Page 4 covers 0x400000..0x4FFFFF.
	EXPECT_EQ(table.get_addr(0x400000u), 0x50000000u);
	EXPECT_EQ(table.get_addr(0x400123u), 0x50000123u);
	EXPECT_EQ(table.get_addr(0x4FFFFFu), 0x500FFFFFu);
}

TEST(RsxAddress, ConsecutivePagesMapConsecutively)
{
	RsxIomapTable table;
	table.map_pages(2, 0x60000000u, 3);

	EXPECT_EQ(table.get_addr(0x200000u), 0x60000000u);
	EXPECT_EQ(table.get_addr(0x300000u), 0x60100000u);
	EXPECT_EQ(table.get_addr(0x2FFFFFu), 0x600FFFFFu);
	EXPECT_EQ(table.get_addr(0x3FFFFFu), 0x601FFFFFu);
	// The run covers pages 2, 3 and 4; page 5 is untouched.
	EXPECT_EQ(table.get_addr(0x400000u), 0x60200000u);
	EXPECT_EQ(table.get_addr(0x500000u), kIomapUnmapped);
}

TEST(RsxAddress, TableCoversTheWholeAddressSpace)
{
	RsxIomapTable table;
	EXPECT_EQ(table.page_count(), kIomapPageCount);
	// 4096 pages of 1 MiB is 4 GiB. The product needs widening: it is exactly
	// 2^32 and would wrap to zero in 32-bit arithmetic.
	EXPECT_EQ(static_cast<u64>(kIomapPageCount) * kIomapPageSize, 0x100000000ull);
	table.map_pages(kIomapPageCount - 1, 0x70000000u, 1);
	EXPECT_EQ(table.get_addr(0xFFF00000u), 0x70000000u);
}

TEST(RsxAddress, UnmapRestoresUnmapped)
{
	RsxIomapTable table;
	table.map_pages(0, 0x10000000u, 8);
	EXPECT_NE(table.get_addr(0), kIomapUnmapped);
	table.unmap_all();
	EXPECT_EQ(table.get_addr(0), kIomapUnmapped);
}

// ---- local memory resolution -----------------------------------------------

TEST(RsxAddress, LocalAddressIsBasePlusOffset)
{
	const auto ctx = local_ctx(0x4000000); // 64 MiB
	EXPECT_EQ(resolve_address(0x1000, MemoryLocation::local, 4, ctx).value(), 0xC0001000u);
	EXPECT_EQ(resolve_address(0, MemoryLocation::local, 4, ctx).value(), kLocalMemBase);
}

TEST(RsxAddress, LocalOffsetAtTheLimitIsRejected)
{
	const auto ctx = local_ctx(0x1000);
	EXPECT_TRUE(resolve_address(0, MemoryLocation::local, 4, ctx).has_value());
	// offset == local_mem_size is out of range.
	EXPECT_FALSE(resolve_address(0x1000, MemoryLocation::local, 4, ctx).has_value());
}

TEST(RsxAddress, LocalAccessRunningPastTheEndIsRejected)
{
	const auto ctx = local_ctx(0x1000);
	// The last four bytes are fine.
	EXPECT_TRUE(resolve_address(0x0FFC, MemoryLocation::local, 4, ctx).has_value());
	// One byte further is not.
	EXPECT_FALSE(resolve_address(0x0FFD, MemoryLocation::local, 4, ctx).has_value());
}

TEST(RsxAddress, ZeroLengthLocalProbeOnlyNeedsInRange)
{
	const auto ctx = local_ctx(0x1000);
	EXPECT_TRUE(resolve_address(0x1000 - 1, MemoryLocation::local, 0, ctx).has_value());
	EXPECT_FALSE(resolve_address(0x1000, MemoryLocation::local, 0, ctx).has_value());
}

// ---- main memory resolution ------------------------------------------------

TEST(RsxAddress, MainAddressComesFromThePageTable)
{
	RsxIomapTable table;
	table.map_pages(0, 0x20000000u, 4);
	const auto ctx = main_ctx(table, 0x10000000);

	EXPECT_EQ(resolve_address(0x2000, MemoryLocation::main, 4, ctx).value(), 0x20002000u);
}

TEST(RsxAddress, UnmappedMainPageIsRejected)
{
	RsxIomapTable table;
	const auto ctx = main_ctx(table, 0x10000000);
	EXPECT_FALSE(resolve_address(0x2000, MemoryLocation::main, 4, ctx).has_value());
}

TEST(RsxAddress, MainAccessPastMainMemorySizeIsRejected)
{
	RsxIomapTable table;
	table.map_pages(0, 0x20000000u, 4);
	const auto ctx = main_ctx(table, 0x1000);

	EXPECT_TRUE(resolve_address(0, MemoryLocation::main, 4, ctx).has_value());
	EXPECT_FALSE(resolve_address(0x2000, MemoryLocation::main, 4, ctx).has_value());
}

TEST(RsxAddress, SingleByteMainAccessSkipsTheSizeCheck)
{
	// The reference short-circuits the main-memory bound when size <= 1, so a
	// one-byte probe beyond main_mem_size is still accepted.
	RsxIomapTable table;
	table.map_pages(0, 0x20000000u, 4);
	const auto ctx = main_ctx(table, 0x1000);

	EXPECT_TRUE(resolve_address(0x2000, MemoryLocation::main, 1, ctx).has_value());
	EXPECT_FALSE(resolve_address(0x2000, MemoryLocation::main, 2, ctx).has_value());
}

TEST(RsxAddress, MainAccessSpanningAnUnmappedPageIsRejected)
{
	RsxIomapTable table;
	table.map_pages(0, 0x20000000u, 1);
	// Page 1 is left unmapped.
	const auto ctx = main_ctx(table, 0x10000000);

	// 1 MiB + 16 bytes needs pages 0 and 1.
	EXPECT_TRUE(resolve_address(0, MemoryLocation::main, 0x100000, ctx).has_value());
	EXPECT_FALSE(resolve_address(0, MemoryLocation::main, 0x100010, ctx).has_value());
}

TEST(RsxAddress, MainAccessWithinOnePageNeedsNoNeighbour)
{
	RsxIomapTable table;
	table.map_pages(0, 0x20000000u, 1);
	const auto ctx = main_ctx(table, 0x10000000);

	// Slightly over half a page stays inside page 0.
	EXPECT_TRUE(resolve_address(0, MemoryLocation::main, 0x80000, ctx).has_value());
	// A little more crosses into page 1.
	EXPECT_FALSE(resolve_address(0, MemoryLocation::main, 0x180000, ctx).has_value());
}

TEST(RsxAddress, MainResolutionNeedsATable)
{
	AddressContext ctx;
	ctx.main_mem_size = 0x10000000;
	EXPECT_FALSE(resolve_address(0, MemoryLocation::main, 4, ctx).has_value());
}

// ---- host range validation -------------------------------------------------

TEST(RsxAddress, HostRangeCheckCanReject)
{
	RsxIomapTable table;
	table.map_pages(0, 0x20000000u, 4);
	auto ctx = main_ctx(table, 0x10000000);
	ctx.host_range_valid = [](u32, u32) { return false; };

	EXPECT_FALSE(resolve_address(0, MemoryLocation::main, 4, ctx).has_value());
}

TEST(RsxAddress, ZeroLengthMainAccessSkipsTheHostCheck)
{
	RsxIomapTable table;
	table.map_pages(0, 0x20000000u, 4);
	auto ctx = main_ctx(table, 0x10000000);
	ctx.host_range_valid = [](u32, u32) { return false; };

	// size_to_check == 0 returns the address without consulting the checker.
	EXPECT_TRUE(resolve_address(0, MemoryLocation::main, 0, ctx).has_value());
}

// ---- end-to-end vertex resolution -----------------------------------------

TEST(RsxAddress, VertexAddressAppliesBaseThenResolves)
{
	const auto ctx = local_ctx(0x4000000);
	// Base 0x1000 plus block offset 0x2000 lands at local 0x3000.
	EXPECT_EQ(resolve_vertex_address(0x1000, 0x2000, MemoryLocation::local, 4, ctx).value(),
	          kLocalMemBase + 0x3000u);
}

TEST(RsxAddress, VertexAddressWrapsBeforeResolving)
{
	// 0x0FFFFFF0 + 0x20 overflows 28 bits and wraps to 0x10. The wrap is what
	// makes such an access work at all: without masking it the offset would sit
	// past the end of local memory and be rejected.
	const auto ctx = local_ctx(0x1000);
	EXPECT_EQ(get_vertex_offset_from_base(0x0FFFFFF0u, 0x20), 0x10u);
	EXPECT_EQ(resolve_vertex_address(0x0FFFFFF0u, 0x20, MemoryLocation::local, 4, ctx).value(),
	          kLocalMemBase + 0x10u);
}

TEST(RsxAddress, VertexAddressHonoursMemoryLocation)
{
	RsxIomapTable table;
	table.map_pages(3, 0x80000000u, 2);
	auto ctx = main_ctx(table, 0x10000000);
	ctx.local_mem_size = 0x100000; // 1 MiB

	// Offset 0x300123 is in page 3 at intra-page offset 0x123, and the page is
	// mapped for main memory. The mapping is page-granular, so only the
	// intra-page part is added to the page base.
	EXPECT_EQ(resolve_vertex_address(0, 0x300123, MemoryLocation::main, 4, ctx).value(), 0x80000123u);
	// The same offset is past the 1 MiB of local memory.
	EXPECT_FALSE(resolve_vertex_address(0, 0x300123, MemoryLocation::local, 4, ctx).has_value());
}
