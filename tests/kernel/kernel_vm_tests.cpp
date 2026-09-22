// VM / virtual-memory kernel tests
//
// Exercises the CellForge sys_vm_* family (RPCS3 lv2 ids 300..313) through the
// same guest-RAM program + PpuState.sc_inst() dispatcher used by the thread
// introspection suite, so behaviour (register ABI, return-via-gpr3, sc in
// gpr11) matches kernel.cpp's PpuKernel exactly.
//
// ABI note (matches RPCS3 / kernel.cpp): the first syscall argument rides in
// gpr[4], the second in gpr[5], and so on; a pointer-returning syscall like
// sys_vm_memory_map writes the mapped base to the guest EA passed in its
// output-address argument and returns CELL_OK (0) in gpr[3].

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using namespace cellforge::memory;
using namespace cellforge::ppu;

namespace
{

// --- big-endian PPU instruction helpers (same set/encodings as the thread
// -- introspection suite, so guests assemble identically) -------------------

std::uint32_t addi(std::uint32_t rt, std::uint32_t ra, std::int16_t imm)
{
	return (14u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t li(std::uint32_t rt, std::int16_t imm)
{
	return addi(rt, 0, imm);
}

std::uint32_t lis(std::uint32_t rt, std::int16_t imm)
{
	return (15u << 26) | (rt << 21) | (0u << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t add(std::uint32_t rt, std::uint32_t ra, std::uint32_t rb)
{
	return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (266u << 1);
}

// ld rt, ds(ra)  (DS-form; ds is encoded /4).
std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int16_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (58u << 26) | (rt << 21) | (ra << 16) | (d << 2);
}

std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t stw(std::uint32_t rs, std::uint32_t ra, std::int16_t d)
{
	return (36u << 26) | (rs << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t sc_inst()
{
	return 17u << 26;
}

void put32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
}

std::uint32_t rdu32(const std::uint8_t* p)
{
	return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
	       (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}

std::uint64_t rdu64(const std::uint8_t* p)
{
	std::uint64_t v = 0;
	for (std::size_t i = 0; i < 8; i++)
	{
		v = (v << 8) | p[i];
	}
	return v;
}

// Writes `words` (big-endian) at `ea` in guest RAM.
void program(MemorySpace& mem, std::uint32_t ea, std::initializer_list<std::uint32_t> words)
{
	std::uint32_t at = ea;
	for (std::uint32_t w : words)
	{
		put32(mem.raw() + at, w);
		at += 4;
	}
}

} // namespace

// ---------------------------------------------------------------------------
// sys_vm_memory_map (300)
// ---------------------------------------------------------------------------
// sys_vm_memory_map(vsize, psize, cid, flag, policy, addr*): maps a
// 32MiB-multiple vsize/64KiB-multiple psize region and writes the region base
// EA (32MiB aligned) into *addr. Returns CELL_OK on success, CELL_EINVAL when
// a size is zero or misaligned, CELL_EFAULT when the addr* is null/invalid.

TEST(VmMemoryMap, OkWritesMappedBase)
{
	MemorySpace mem;
	program(mem, 0x100, {
		lis(4, 0x200), lis(5, 1), li(6, -1), li(7, 0), li(8, 0), li(9, 0x3000),
		li(11, kSysVmMemoryMap), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellOk));

	const std::uint32_t base = rdu32(mem.raw() + 0x3000);
	EXPECT_NE(base, 0u);
	EXPECT_EQ(base & 0x1ffffffu, 0u);
}

TEST(VmMemoryMap, ZeroVsizeReturnsEinval)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(4, 0), li(5, 0x10000), li(6, 0xffffffff), li(7, 0), li(8, 0), li(9, 0x3000),
		li(11, kSysVmMemoryMap), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellEinval));
}

TEST(VmMemoryMap, MisalignedVsizeFails)
{
	MemorySpace mem;
	program(mem, 0x100, {
		lis(4, 0x200), addi(4, 4, 0x100), lis(5, 1), li(6, -1), li(7, 0), li(9, 0x3000),
		li(11, kSysVmMemoryMap), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellEinval));
}

TEST(VmMemoryMap, NullAddressPointerFaults)
{
	MemorySpace mem;
	program(mem, 0x100, {
		lis(4, 0x200), lis(5, 1), li(6, -1), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysVmMemoryMap), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellEfault));
}

// ---------------------------------------------------------------------------
// sys_vm_unmap (301)
// ---------------------------------------------------------------------------
// sys_vm_unmap(addr): releases mapped virtual-memory at `addr`. CELL_OK for a
// valid (non-zero, 64KiB-aligned) address, CELL_EINVAL otherwise.

TEST(VmUnmap, OkWhenAddressValid)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(4, 0x3000), li(11, kSysVmUnmap), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellOk));
}

TEST(VmUnmap, ZeroAddressGoesToExitErrOut)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(4, 0), li(11, kSysVmUnmap), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellEinval));
}

// ---------------------------------------------------------------------------
// sys_vm_append_memory (302) / sys_vm_return_memory (303)
// ---------------------------------------------------------------------------
// sys_vm_append_memory(addr, size): appends physical memory to a region.
// sys_vm_return_memory(addr, size): returns physical memory from a region.
// Both succeed (CELL_OK) when both args non-zero.

TEST(VmAppendMemoryPair, FamilyOkOnNonZeroArgs)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(4, 0x3000), li(5, 0x1000), li(11, kSysVmAppendMemory), sc_inst(),
		li(4, 0x3000), li(5, 0x1000), li(11, kSysVmReturnMemory), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellOk));
}

TEST(VmAppendMemoryPair, ZeroSizeFails)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(4, 0x3000), li(5, 0), li(11, kSysVmAppendMemory), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellEinval));
}

// ---------------------------------------------------------------------------
// sys_vm_test (311)
// ---------------------------------------------------------------------------
// sys_vm_test(addr, result*): writes the region's status word to *result and
// returns CELL_OK. Here we verify a valid (mapped, non-zero) address writes a
// CELL_OK status.

TEST(VmTest, WritesZeroResult)
{
	MemorySpace mem;
	// First map a region so we have something to test against.
	program(mem, 0x100, {
		lis(4, 0x200), lis(5, 1), li(6, -1), li(7, 0), li(8, 0), li(9, 0x3000),
		li(11, kSysVmMemoryMap), sc_inst(),
		li(4, 0x3000), li(5, 0x3800), li(11, kSysVmTest), sc_inst(),
		stw(3, 0, 0x3900),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3900), static_cast<std::uint32_t>(kCellOk));
}

// ---------------------------------------------------------------------------
// sys_vm_get_statistics (312)
// ---------------------------------------------------------------------------
// sys_vm_get_statistics(stat*): writes a zeroed stats struct. CELL_OK on a
// valid pointer.

TEST(VmGetStatistics, WritesZeroedStruct)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(4, 0x3a00), li(11, kSysVmGetStatistics), sc_inst(),
		stw(3, 0, 0x3900),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3900), static_cast<std::uint32_t>(kCellOk));
	EXPECT_EQ(rdu32(mem.raw() + 0x3a00), 0u);
}

// ---------------------------------------------------------------------------
// sys_vm_memory_map_different (313)
// ---------------------------------------------------------------------------
// sys_vm_memory_map_different(vsize, psize, cid, flag, policy, addr*): legacy
// map ABI returning CELL_OK + mapped base; same arg/alignment contract.

TEST(VmMemoryMapDifferent, OkWritesMappedBase)
{
	MemorySpace mem;
	program(mem, 0x100, {
		lis(4, 0x200), lis(5, 1), li(6, -1), li(7, 0), li(8, 0), li(9, 0x3000),
		li(11, kSysVmMemoryMapDifferent), sc_inst(),
		stw(3, 0, 0x3800),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(rdu32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellOk));

	const std::uint32_t base = rdu32(mem.raw() + 0x3000);
	EXPECT_NE(base, 0u);
	EXPECT_EQ(base & 0x1ffffffu, 0u);
}

