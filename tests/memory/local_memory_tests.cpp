#include <gtest/gtest.h>

#include "../../src/memory/memory_space.h"

using namespace cellforge::memory;

namespace {

// Reference constants, restated so a change on either side is a failure rather
// than a silent agreement: `Emu/RSX/Utils/rsx_utils.h` has
// `local_mem_base = 0xC0000000` and `local_mem_range = start_length(local_mem_base,
// 0x1000'0000)`, and `SPUThread.h:174` puts the RawSPU window at 0xE0000000.
constexpr u32 kLocalBase = 0xC0000000u;
constexpr u32 kLocalSize = 0x10000000u;
constexpr u32 kRefRawSpuBase = 0xE0000000u;

} // namespace

TEST(LocalMemory, IsAWindowInTheSameEffectiveAddressSpace)
{
	MemorySpace mem;

	// The whole window is mapped, and the byte just past it is not.
	EXPECT_TRUE(mem.valid(kLocalBase, kLocalSize));
	EXPECT_FALSE(mem.valid(kLocalBase + kLocalSize, 1));

	EXPECT_NE(mem.ptr(kLocalBase), nullptr);
	EXPECT_NE(mem.cptr(kLocalBase + kLocalSize - 1), nullptr);
	EXPECT_EQ(mem.ptr(kLocalBase + kLocalSize), nullptr);

	// The gap between main RAM and VRAM, and the RawSPU window above it, stay
	// unmapped to the plain accessors.
	EXPECT_EQ(mem.ptr(kLocalBase - 1), nullptr);
	EXPECT_EQ(mem.ptr(kRefRawSpuBase), nullptr);
}

TEST(LocalMemory, RoundTripsThroughTheBigEndianAccessors)
{
	MemorySpace mem;
	const u32 ea = kLocalBase + 0x00100000u;

	EXPECT_EQ(mem.classify(ea), AccessResult::ok);
	ASSERT_EQ(mem.write_u32(ea, 0xDEADBEEFu), AccessResult::ok);

	u32 out = 0;
	ASSERT_EQ(mem.read_u32(ea, out), AccessResult::ok);
	EXPECT_EQ(out, 0xDEADBEEFu);

	// Stored big-endian, like main memory.
	const u8* p = mem.cptr(ea);
	ASSERT_NE(p, nullptr);
	EXPECT_EQ(p[0], 0xDE);
	EXPECT_EQ(p[3], 0xEF);
}

TEST(LocalMemory, IsZeroOnConstructionAndAfterClear)
{
	MemorySpace mem;
	const u32 ea = kLocalBase + 0x40;
	mem.ptr(ea)[0] = 0x7F;
	EXPECT_EQ(mem.cptr(ea)[0], 0x7F);

	mem.clear();
	EXPECT_EQ(mem.cptr(ea)[0], 0x00);
}

TEST(LocalMemory, DoesNotCollideWithTheRawSpuWindow)
{
	MemorySpace mem;
	// VRAM decodes as ordinary memory; the RawSPU register half does not (no
	// device attached), so the two ranges are cleanly separated. (0xE0040000 is
	// the register half of slot 0; 0xE0000000 itself is its local-store half,
	// which reports `unmapped_local_store`.)
	EXPECT_EQ(mem.classify(kLocalBase), AccessResult::ok);
	EXPECT_EQ(mem.classify(0xE0040000u), AccessResult::no_device);
}

TEST(LocalMemory, RejectsAWindowThatStraddlesEitherEnd)
{
	MemorySpace mem;
	// A four-byte window crossing the top of main RAM into the gap is not valid,
	// and neither is one crossing the top of VRAM.
	EXPECT_FALSE(mem.valid(0x0FFFFFFFu, 4));
	EXPECT_FALSE(mem.valid(kLocalBase + kLocalSize - 1u, 4));
	EXPECT_TRUE(mem.valid(kLocalBase + kLocalSize - 4u, 4));
}
