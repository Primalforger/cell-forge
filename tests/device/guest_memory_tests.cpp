#include "guest_memory.h"

#include "kernel.h"

#include <gtest/gtest.h>

namespace cellforge::device {
namespace {

TEST(GuestMemory, ErrorCodesMatchTheKernel) {
    // Duplicated in guest_memory.h so the device layer stays independent of the
    // kernel. This is what keeps the copy honest.
    static_assert(kCellOk == cellforge::kernel::kCellOk, "CELL_OK drifted");
    static_assert(kCellEfault == cellforge::kernel::kCellEfault, "CELL_EFAULT drifted");
    EXPECT_EQ(kCellOk, 0x00000000u);
    EXPECT_EQ(kCellEfault, 0x8001000du);
}

TEST(GuestMemory, StoresThirtyTwoBitFieldsBigEndian) {
    // RPCS3 models every guest field as `be_t<T>`, so 0x01020304 lands as
    // 01 02 03 04 in that order. A native store would write 04 03 02 01 and
    // every value would be byte-swapped on a little-endian host.
    memory::MemorySpace mem;
    ASSERT_TRUE(guest_write_be32(mem, 0x1000u, 0x01020304u));
    const u8* p = mem.cptr(0x1000u);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p[0], 0x01);
    EXPECT_EQ(p[1], 0x02);
    EXPECT_EQ(p[2], 0x03);
    EXPECT_EQ(p[3], 0x04);
}

TEST(GuestMemory, StoresSixteenBitFieldsBigEndian) {
    memory::MemorySpace mem;
    ASSERT_TRUE(guest_write_be16(mem, 0x2000u, 0xabcd));
    const u8* p = mem.cptr(0x2000u);
    ASSERT_NE(p, nullptr);
    EXPECT_EQ(p[0], 0xab);
    EXPECT_EQ(p[1], 0xcd);
}

TEST(GuestMemory, RoundTrips) {
    memory::MemorySpace mem;
    ASSERT_TRUE(guest_write_be32(mem, 64u, 0xdeadbeefu));
    ASSERT_TRUE(guest_write_be16(mem, 68u, 0x1234u));
    ASSERT_TRUE(guest_write_u8(mem, 70u, 0x5au));

    u32 w = 0;
    u16 h = 0;
    u8 b = 0;
    ASSERT_TRUE(guest_read_be32(mem, 64u, w));
    ASSERT_TRUE(guest_read_be16(mem, 68u, h));
    ASSERT_TRUE(guest_read_u8(mem, 70u, b));
    EXPECT_EQ(w, 0xdeadbeefu);
    EXPECT_EQ(h, 0x1234u);
    EXPECT_EQ(b, 0x5au);
}

TEST(GuestMemory, RefusesAWindowThatCrossesTheTopOfRam) {
    // `MemorySpace::valid` uses 64-bit arithmetic on purpose: a u32 `ea + size`
    // wraps at the top of the space and would let 0xfffffff0..0xffffffff through
    // as valid.
    memory::MemorySpace mem;
    u32 scratch = 0;
    EXPECT_FALSE(guest_write_be32(mem, 0xfffffff0u, 1u));
    EXPECT_FALSE(guest_read_be32(mem, 0xfffffff0u, scratch));
    EXPECT_TRUE(guest_write_be32(mem, memory::MemorySpace::kRamSize - 4u, 1u));
}

TEST(GuestMemory, RefusesAWindowThatOverrunsTheEnd) {
    memory::MemorySpace mem;
    EXPECT_FALSE(guest_write_be32(mem, memory::MemorySpace::kRamSize - 2u, 1u));
    EXPECT_FALSE(guest_write_be16(mem, memory::MemorySpace::kRamSize - 1u, 1u));
    EXPECT_TRUE(guest_write_be16(mem, memory::MemorySpace::kRamSize - 2u, 1u));
}

TEST(GuestMemory, BitMutationsRoundTripBigEndianAndBoundaries) {
    memory::MemorySpace mem;
    constexpr u64 base = 0x0123456789abcdefull;
    for (u32 bit = 0; bit < 64; ++bit) {
        const u64 value = base ^ (1ull << bit);
        ASSERT_TRUE(guest_write_be64(mem, 0x3000u, value));
        u64 out = 0;
        ASSERT_TRUE(guest_read_be64(mem, 0x3000u, out));
        EXPECT_EQ(out, value);
        const u8* p = mem.cptr(0x3000u);
        ASSERT_NE(p, nullptr);
        for (u32 i = 0; i < 8; ++i) {
            EXPECT_EQ(p[i], static_cast<u8>(value >> (56u - 8u * i)));
        }
    }

    u64 scratch = 0;
    EXPECT_FALSE(guest_write_be64(mem, memory::MemorySpace::kRamSize - 7u, 1u));
    EXPECT_FALSE(guest_read_be64(mem, memory::MemorySpace::kRamSize - 7u, scratch));
    EXPECT_TRUE(guest_write_be64(mem, memory::MemorySpace::kRamSize - 8u, 1u));
}

} // namespace
} // namespace cellforge::device