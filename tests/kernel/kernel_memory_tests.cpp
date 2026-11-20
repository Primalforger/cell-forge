#include <cstdint>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::ppu::PpuState;
using cellforge::memory::MemorySpace;

namespace {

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

std::uint32_t ori(std::uint32_t ra, std::uint32_t rs, std::int16_t imm)
{
	return (24u << 26) | (ra << 21) | (rs << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (58u << 26) | (rt << 21) | (ra << 16) | (d << 2);
}

std::uint32_t std_inst(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2);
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

std::uint32_t rd32(const std::uint8_t* p)
{
	return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
	       (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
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

void program(MemorySpace& mem, std::uint32_t ea, std::initializer_list<std::uint32_t> words)
{
	std::uint32_t at = ea;
	for (std::uint32_t w : words)
	{
		put32(mem.raw() + at, w);
		at += 4;
	}
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, MemorySyscallsRegisteredAndImplemented)
{
	for (const u32 id : {324u, 348u, 349u, 352u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(324)->name, "sys_memory_container_create");
	EXPECT_EQ(syscall_lookup(324)->nargs, 2);
	EXPECT_EQ(syscall_lookup(348)->name, "sys_memory_allocate");
	EXPECT_EQ(syscall_lookup(348)->nargs, 3);
	EXPECT_EQ(syscall_lookup(349)->name, "sys_memory_free");
	EXPECT_EQ(syscall_lookup(349)->nargs, 1);
	EXPECT_EQ(syscall_lookup(352)->name, "sys_memory_get_user_memory_size");
	EXPECT_EQ(syscall_lookup(352)->nargs, 1);
}

// ---------------------------------------------------------------------------
// Dispatch-level (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchMemory, AllocateSemantics)
{
	MemorySpace mem;
	PpuKernel k;

	// size 0 -> EALIGN (checked before flags).
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		c.gpr[5] = 0x3000;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
		EXPECT_EQ(c.gpr[3], 0x80010010u); // CELL_EALIGN (0x80010006 is CELL_ENOENT)
	}
	// Unknown flags -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = 0x100;
		c.gpr[5] = 0x3000;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Size not a multiple of the requested page -> EALIGN.
	{
		PpuState c{mem};
		c.gpr[3] = 0x180000;
		c.gpr[4] = 0x400;
		c.gpr[5] = 0x3000;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
	// First-fit: 1M alloc lands at the heap start; then a 64K alloc sits after.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = 0x400; // SYS_MEMORY_PAGE_SIZE_1M
		c.gpr[5] = 0x3000;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3000), kUserAllocStart);
		EXPECT_EQ(k.mem_alloc_count(), 1u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000;
		c.gpr[4] = 0x200; // SYS_MEMORY_PAGE_SIZE_64K
		c.gpr[5] = 0x3004;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3004), kUserAllocStart + 0x100000u);
		EXPECT_EQ(k.mem_alloc_count(), 2u);
	}
	// Free both, then double-free and non-base free -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = kUserAllocStart;
		setup_syscall(c, kSysMemoryFree);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kUserAllocStart + 0x100000u;
		setup_syscall(c, kSysMemoryFree);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_alloc_count(), 0u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kUserAllocStart;
		setup_syscall(c, kSysMemoryFree);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000; // not an allocation base
		setup_syscall(c, kSysMemoryFree);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Freed range is reused first-fit at the same base address.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = 0x400;
		c.gpr[5] = 0x3008;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3008), kUserAllocStart);
	}
	// Bad out-ptr: momentarily allocated then fully freed (charge reverted).
	const u64 used_after_reuse = k.mem_default_used();
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = 0x400;
		c.gpr[5] = 0;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(k.mem_alloc_count(), 1u);
		EXPECT_EQ(k.mem_default_used(), used_after_reuse);
	}
	// Budget-visible, heap-fragmented request -> ENOMEM (charge reverted).
	{
		PpuState c{mem};
		c.gpr[3] = 0x0F100000; // > the largest contiguous free range below
		c.gpr[4] = 0x400;
		c.gpr[5] = 0x300c;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
		EXPECT_EQ(k.mem_alloc_count(), 1u);
		EXPECT_EQ(k.mem_default_used(), used_after_reuse);
	}
}

TEST(DispatchMemory, ContainerSemantics)
{
	MemorySpace mem;
	PpuKernel k;

	// First container: 16 MiB, id is the id base.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000;
		c.gpr[4] = 0x1000000;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3000), kMemContainerIdBase);
		EXPECT_EQ(k.mem_container_count(), 1u);
	}
	// Size rounds down to a 1 MiB multiple.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3004;
		c.gpr[4] = 0x1234567;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3004), kMemContainerIdBase + 1u);
		EXPECT_EQ(k.mem_container_count(), 2u);
	}
	// Sub-1 MiB size round-trips to zero -> ENOMEM.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3008;
		c.gpr[4] = 0xFFFFF;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
	}
	// Bad cid out-ptr -> EFAULT (checked first; no budget consumed).
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0x100000;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(k.mem_container_count(), 2u);
	}
	// Fill the table (14 more -> indices 2..15); a 17th -> EAGAIN, uncharged.
	for (std::uint32_t i = 0; i < 14; i++)
	{
		PpuState c{mem};
		c.gpr[3] = 0x3010;
		c.gpr[4] = 0x100000;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3010), kMemContainerIdBase + 2u + i);
	}
	EXPECT_EQ(k.mem_container_count(), 16u);
	const u64 used_full = k.mem_default_used();
	{
		PpuState c{mem};
		c.gpr[3] = 0x3014;
		c.gpr[4] = 0x100000;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEagain);
		EXPECT_EQ(k.mem_container_count(), 16u);
		EXPECT_EQ(k.mem_default_used(), used_full);
	}
}

TEST(DispatchMemory, GetUserMemorySize)
{
	MemorySpace mem;
	PpuKernel k;

	// Bad out-ptr -> EFAULT.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		setup_syscall(c, kSysMemoryGetUserMemorySize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	// Fresh kernel: total is all RAM, avail is all but the primary stack.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000;
		setup_syscall(c, kSysMemoryGetUserMemorySize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3000), 0x10000000u);
		EXPECT_EQ(rd32(mem.raw() + 0x3004), 0x10000000u - kPrimaryStackSize);
	}
	// An allocation drains both totals' avail [...] only avail.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = 0x400;
		c.gpr[5] = 0x3010;
		setup_syscall(c, kSysMemoryAllocate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x3014;
		setup_syscall(c, kSysMemoryGetUserMemorySize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3014), 0x10000000u);
		EXPECT_EQ(rd32(mem.raw() + 0x3018), 0x10000000u - kPrimaryStackSize - 0x100000u);
	}
	// A container shrinks total and avail by its rounded size.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3020;
		c.gpr[4] = 0x200000;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x3024;
		setup_syscall(c, kSysMemoryGetUserMemorySize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3024), 0x10000000u - 0x200000u);
		EXPECT_EQ(rd32(mem.raw() + 0x3028),
		          0x10000000u - kPrimaryStackSize - 0x100000u - 0x200000u);
	}
}

// ---------------------------------------------------------------------------
// Run-level semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunMemory, BasicHeap)
{
	MemorySpace mem;
	program(mem, 0x100, {
		// get_user_memory_size(&0x3000) -> total/avail, status 0x3008
		li(3, 0x3000), li(11, kSysMemoryGetUserMemorySize), sc_inst(),
		std_inst(3, 0, 0x3008),
		// allocate(0x100000, 1M, &0x3010) -> 0x00200000
		lis(3, 0x10), li(4, kSysMemPageSize1M), li(5, 0x3010),
		li(11, kSysMemoryAllocate), sc_inst(),
		std_inst(3, 0, 0x3018),
		// allocate(0x20000, 64K, &0x3020) -> 0x00300000
		lis(3, 0x2), li(4, kSysMemPageSize64K), li(5, 0x3020),
		li(11, kSysMemoryAllocate), sc_inst(),
		std_inst(3, 0, 0x3028),
		// get_user_memory_size(&0x3030) after both allocations
		li(3, 0x3030), li(11, kSysMemoryGetUserMemorySize), sc_inst(),
		std_inst(3, 0, 0x3038),
		// free(0x00200000) -> OK
		lis(3, 0x20), li(11, kSysMemoryFree), sc_inst(),
		std_inst(3, 0, 0x3040),
		// allocate(0x100000, 1M, &0x3048) reuses the same base
		lis(3, 0x10), li(4, kSysMemPageSize1M), li(5, 0x3048),
		li(11, kSysMemoryAllocate), sc_inst(),
		std_inst(3, 0, 0x3050),
		// get_user_memory_size(&0x3058): same totals as 0x3030
		li(3, 0x3058), li(11, kSysMemoryGetUserMemorySize), sc_inst(),
		std_inst(3, 0, 0x3060),
		// create container(&0x3068, 0x200000) -> id 0x3F000000
		li(3, 0x3068), lis(4, 0x20), li(11, kSysMemoryContainerCreate), sc_inst(),
		std_inst(3, 0, 0x3070),
		// get_user_memory_size(&0x3078): container shrinks total & avail
		li(3, 0x3078), li(11, kSysMemoryGetUserMemorySize), sc_inst(),
		std_inst(3, 0, 0x3080),
		// allocate(0x0F100000, 1M, &0x3088) -> ENOMEM (heap too fragmented)
		lis(3, 0x0F10), li(4, kSysMemPageSize1M), li(5, 0x3088),
		li(11, kSysMemoryAllocate), sc_inst(),
		std_inst(3, 0, 0x3090),
		// get_user_memory_size(&0x3098): failed alloc leaves totals unchanged
		li(3, 0x3098), li(11, kSysMemoryGetUserMemorySize), sc_inst(),
		std_inst(3, 0, 0x30a0),
		// exit 0x6161
		li(3, 0x6161), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x6161);
	EXPECT_EQ(r.steps, 56u);

	const std::uint64_t avail_two_allocs =
		0x10000000ull - kPrimaryStackSize - 0x100000ull - 0x20000ull;
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3000), 0x10000000u);            // total
	EXPECT_EQ(rd32(mem.raw() + 0x3004), 0x10000000u - kPrimaryStackSize);
	EXPECT_EQ(rdu64(mem.raw() + 0x3018), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3010), kUserAllocStart);
	EXPECT_EQ(rdu64(mem.raw() + 0x3028), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3020), kUserAllocStart + 0x100000u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3038), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3030), 0x10000000u);
	EXPECT_EQ(rd32(mem.raw() + 0x3034), avail_two_allocs);
	EXPECT_EQ(rdu64(mem.raw() + 0x3040), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3048), kUserAllocStart);         // first-fit reuse
	EXPECT_EQ(rdu64(mem.raw() + 0x3060), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3058), 0x10000000u);
	EXPECT_EQ(rd32(mem.raw() + 0x305c), avail_two_allocs);
	EXPECT_EQ(rdu64(mem.raw() + 0x3070), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3068), kMemContainerIdBase);
	EXPECT_EQ(rdu64(mem.raw() + 0x3080), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3078), 0x10000000u - 0x200000u);
	EXPECT_EQ(rd32(mem.raw() + 0x307c), avail_two_allocs - 0x200000u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3090), static_cast<std::uint64_t>(kCellEnomem));
	EXPECT_EQ(rdu64(mem.raw() + 0x30a0), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x3098), 0x10000000u - 0x200000u);
	EXPECT_EQ(rd32(mem.raw() + 0x309c), avail_two_allocs - 0x200000u);

	// Kernel-side bookkeeping: two live allocations, one container.
	EXPECT_EQ(k.mem_alloc_count(), 2u);
	EXPECT_EQ(k.mem_container_count(), 1u);
}

TEST(SyncRunMemory, ReservedImageSkippedByHeap)
{
	MemorySpace mem;
	program(mem, 0x100, {
		// allocate(0x100000, 1M, &0x3000)
		lis(3, 0x10), li(4, kSysMemPageSize1M), li(5, 0x3000),
		li(11, kSysMemoryAllocate), sc_inst(),
		std_inst(3, 0, 0x3008),
		li(3, 0x6161), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.reserve_user_memory_range(kUserAllocStart, 0x100000);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(rd32(mem.raw() + 0x3000), kUserAllocStart + 0x100000u);
}
