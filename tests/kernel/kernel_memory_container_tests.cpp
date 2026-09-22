// User-memory container & stat completion tests
//
// Exercises the sys_memory_* slice-W family (container destroy / get_size /
// destroy_parent_with_childs, allocate_from_container, get_page_attribute and
// the budget/stat/colored no-ops) against kernel.cpp's PpuKernel. Container ids
// are 0x3F000000 + n (kMemContainerIdBase); a new kernel starts with the
// default container holding exactly kPrimaryStackSize (0x10000) bytes used.

#include <cstdint>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::ppu::PpuState;
using cellforge::memory::MemorySpace;

namespace {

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

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

// --- big-endian PPU instruction helpers (same encodings as the thread / vm
// -- suites) -----------------------------------------------------------------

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

std::uint32_t stw(std::uint32_t rs, std::uint32_t ra, std::int16_t d)
{
	return (36u << 26) | (rs << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t sc_inst()
{
	return 17u << 26;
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

// Creates a container of `size` bytes (rounded down to 1 MiB) writing the id
// to guest EA `out_ea`, then dispatches it. Returns the id.
std::uint32_t make_container(PpuKernel& k, MemorySpace& mem, std::uint64_t size, std::uint32_t out_ea)
{
	PpuState c{mem};
	c.gpr[3] = out_ea;
	c.gpr[4] = size;
	setup_syscall(c, kSysMemoryContainerCreate);
	k.dispatch(c);
	return rd32(mem.raw() + out_ea);
}

// Allocates `size` bytes of user memory through sys_memory_allocate; returns
// the resulting base (or 0 on failure).
std::uint32_t alloc_user_mem(PpuKernel& k, MemorySpace& mem, std::uint64_t size, std::uint64_t flags)
{
	PpuState c{mem};
	c.gpr[3] = size;
	c.gpr[4] = flags;
	c.gpr[5] = 0x3000;
	setup_syscall(c, kSysMemoryAllocate);
	k.dispatch(c);
	return rd32(mem.raw() + 0x3000);
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, MemoryCompletionSyscallsRegisteredAndImplemented)
{
	MemorySpace mem;
	PpuKernel k;

	// Every new memory-family id is registered, marked implemented, and
	// reaches a handler.
	const std::uint32_t ids[] = {
		kSysMemoryContainerDestroy,
		kSysMemoryContainerCreate2,
		kSysMemoryContainerDestroy2,
		kSysMemoryContainerGetSize,
		kSysMemoryBudgetSet,
		kSysMemoryContainerDestroyParentWithChilds,
		kSysMemoryAllocateFromContainer,
		kSysMemoryGetPageAttribute,
		kSysMemoryGetUserMemoryStat,
		kSysMemoryAllocateColored,
		kSysMemoryAllocateFromContainerColored,
	};
	for (std::uint32_t id : ids)
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_NE(e, nullptr);
		EXPECT_TRUE(e->implemented);
		PpuState c{mem};
		setup_syscall(c, id);
		ASSERT_TRUE(k.dispatch(c).handled);
	}
	// Result contracts: destroy/get_size on unknown ids fault with SERCH;
	// the neutral create of a zero-size container is ENOMEM; from_container
	// with size 0 is EALIGN; get_page_attribute with a null attr is EFAULT;
	// the remaining shims return OK.
	{
		PpuState c{mem};
		c.gpr[3] = 0x9999;
		setup_syscall(c, kSysMemoryContainerDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000;
		c.gpr[4] = 0;
		setup_syscall(c, kSysMemoryContainerCreate2);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x9999;
		setup_syscall(c, kSysMemoryContainerDestroy2);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x4000;
		c.gpr[4] = 0x9999;
		setup_syscall(c, kSysMemoryContainerGetSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x9999;
		c.gpr[4] = 1;
		setup_syscall(c, kSysMemoryContainerDestroyParentWithChilds);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = kMemContainerIdBase;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x200000;
		c.gpr[4] = 0;
		setup_syscall(c, kSysMemoryGetPageAttribute);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	{
		PpuState c{mem};
		setup_syscall(c, kSysMemoryBudgetSet);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		setup_syscall(c, kSysMemoryGetUserMemoryStat);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		setup_syscall(c, kSysMemoryAllocateColored);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		setup_syscall(c, kSysMemoryAllocateFromContainerColored);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
}

// ---------------------------------------------------------------------------
// Container lifecycle
// ---------------------------------------------------------------------------

TEST(DispatchMemory, ContainerDestroy)
{
	MemorySpace mem;
	PpuKernel k;

	// Unknown container -> SERCH, table unchanged.
	{
		PpuState c{mem};
		c.gpr[3] = 0x9999;
		setup_syscall(c, kSysMemoryContainerDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
		EXPECT_EQ(k.mem_container_count(), 0u);
	}

	// Create an 8 MiB container: budget charged, id handed out.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000;
		c.gpr[4] = 0x800000ull;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 1u);
		EXPECT_EQ(k.mem_default_used(), 0x10000u + 0x800000u);
	}
	const u32 cid = rd32(mem.raw() + 0x3000);
	EXPECT_EQ(cid, kMemContainerIdBase);

	// Destroy it: budget restored, table empty.
	{
		PpuState c{mem};
		c.gpr[3] = cid;
		setup_syscall(c, kSysMemoryContainerDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 0u);
		EXPECT_EQ(k.mem_default_used(), 0x10000u);
	}
}

TEST(DispatchMemory, ContainerDestroyBusyWhileCharged)
{
	MemorySpace mem;
	PpuKernel k;
	const u32 cid = make_container(k, mem, 0x800000, 0x3000);
	EXPECT_EQ(cid, kMemContainerIdBase);

	// Charge 1 MiB to the container (from-container user memory).
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = cid;
		c.gpr[5] = kSysMemPageSize1M;
		c.gpr[6] = 0x3010;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	const u32 addr = rd32(mem.raw() + 0x3010);
	EXPECT_EQ(addr, 0x00200000u);

	// Destroy while memory is still charged -> EBUSY and the container survives.
	{
		PpuState c{mem};
		c.gpr[3] = cid;
		setup_syscall(c, kSysMemoryContainerDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbusy);
		EXPECT_EQ(k.mem_container_count(), 1u);
	}

	// Free the block, then the destroy succeeds.
	{
		PpuState c{mem};
		c.gpr[3] = addr;
		setup_syscall(c, kSysMemoryFree);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_at(0).used, 0u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = cid;
		setup_syscall(c, kSysMemoryContainerDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 0u);
	}
}

TEST(DispatchMemory, ContainerDestroyParentWithChilds)
{
	MemorySpace mem;
	PpuKernel k;

	// Non-zero must_0 -> EINVAL regardless of the cid.
	{
		PpuState c{mem};
		c.gpr[3] = 0x9999;
		c.gpr[4] = 1;
		setup_syscall(c, kSysMemoryContainerDestroyParentWithChilds);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
		EXPECT_EQ(k.mem_container_count(), 0u);
	}

	// Zero must_0 with an unknown cid -> ESRCH (falls through to destroy).
	{
		PpuState c{mem};
		c.gpr[3] = 0x9999;
		c.gpr[4] = 0;
		setup_syscall(c, kSysMemoryContainerDestroyParentWithChilds);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}

	// create + zero must_0 destroys the parent.
	const u32 cid = make_container(k, mem, 0x800000, 0x3000);
	EXPECT_EQ(cid, kMemContainerIdBase);
	{
		PpuState c{mem};
		c.gpr[3] = cid;
		c.gpr[4] = 0;
		c.gpr[5] = 0x3010; // mc_child* ignored
		setup_syscall(c, kSysMemoryContainerDestroyParentWithChilds);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 0u);
	}
}

TEST(DispatchMemory, ContainerGetSize)
{
	MemorySpace mem;
	PpuKernel k;

	// Unknown cid -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = 0x4000;
		c.gpr[4] = 0x9999;
		setup_syscall(c, kSysMemoryContainerGetSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}

	// Empty 8 MiB container: total == available.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000;
		c.gpr[4] = 0x800000ull;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	const u32 cid = rd32(mem.raw() + 0x3000);
	{
		PpuState c{mem};
		c.gpr[3] = 0x4000;
		c.gpr[4] = cid;
		setup_syscall(c, kSysMemoryContainerGetSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x4000), 0x800000u);
		EXPECT_EQ(rd32(mem.raw() + 0x4004), 0x800000u);
	}

	// Allocate 1 MiB from the container -> available drops.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = cid;
		c.gpr[5] = kSysMemPageSize1M;
		c.gpr[6] = 0x3010;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x4008;
		c.gpr[4] = cid;
		setup_syscall(c, kSysMemoryContainerGetSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x4008), 0x800000u);
		EXPECT_EQ(rd32(mem.raw() + 0x400c), 0x700000u);
	}

	// Bad info pointer (past main RAM) -> EFAULT.
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000000u;
		c.gpr[4] = cid;
		setup_syscall(c, kSysMemoryContainerGetSize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

// ---------------------------------------------------------------------------
// sys_memory_allocate_from_container
// ---------------------------------------------------------------------------

TEST(DispatchMemory, FromContainerAllocateValidation)
{
	MemorySpace mem;
	PpuKernel k;

	// size 0 -> EALIGN.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = kMemContainerIdBase;
		c.gpr[5] = kSysMemPageSize1M;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}

	// Invalid flags -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = kMemContainerIdBase;
		c.gpr[5] = 0x1;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}

	// Size not multiple of the implied alignment (64K flags, 0x18000 size) -> EALIGN.
	{
		PpuState c{mem};
		c.gpr[3] = 0x18000;
		c.gpr[4] = kMemContainerIdBase;
		c.gpr[5] = kSysMemPageSize64K;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}

	// Unknown container -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = 0xdeadbeefu;
		c.gpr[5] = kSysMemPageSize1M;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
		EXPECT_EQ(k.mem_container_count(), 0u);
	}

	// 1 MiB container cannot serve a 2 MiB request -> ENOMEM, nothing charged.
	make_container(k, mem, 0x100000, 0x3000);
	{
		PpuState c{mem};
		c.gpr[3] = 0x200000;
		c.gpr[4] = kMemContainerIdBase;
		c.gpr[5] = kSysMemPageSize1M;
		c.gpr[6] = 0x3010;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
		EXPECT_EQ(k.mem_container_at(0).used, 0u);
	}

	// Bad out-param (past main RAM) -> EFAULT and the charge is released.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000;
		c.gpr[4] = kMemContainerIdBase;
		c.gpr[5] = kSysMemPageSize1M;
		c.gpr[6] = 0x10000000u;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(k.mem_container_at(0).used, 0u);
		EXPECT_EQ(k.mem_alloc_count(), 0u);
	}
}

TEST(DispatchMemory, FromContainerAllocateAndFree)
{
	MemorySpace mem;
	PpuKernel k;
	const u32 cid = make_container(k, mem, 0x800000, 0x3000);
	EXPECT_EQ(cid, kMemContainerIdBase);
	const u64 default_before = k.mem_default_used();

	// A 4 MiB allocation lands in the heap and is charged to the container,
	// leaving the default container untouched.
	{
		PpuState c{mem};
		c.gpr[3] = 0x400000;
		c.gpr[4] = cid;
		c.gpr[5] = kSysMemPageSize1M;
		c.gpr[6] = 0x3010;
		setup_syscall(c, kSysMemoryAllocateFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	const u32 addr = rd32(mem.raw() + 0x3010);
	EXPECT_EQ(addr, 0x00200000u);
	EXPECT_EQ(k.mem_default_used(), default_before);
	EXPECT_EQ(k.mem_container_at(0).used, 0x400000u);

	// sys_memory_free refunds the container, not the default budget.
	{
		PpuState c{mem};
		c.gpr[3] = addr;
		setup_syscall(c, kSysMemoryFree);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_at(0).used, 0u);
		EXPECT_EQ(k.mem_default_used(), default_before);
		EXPECT_EQ(k.mem_alloc_count(), 0u);
	}

	// Freeing the same base again -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = addr;
		setup_syscall(c, kSysMemoryFree);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
}

TEST(DispatchMemory, ContainerAccountingSharedWithShm)
{
	MemorySpace mem;
	PpuKernel k;
	const u32 cid = make_container(k, mem, 0x800000, 0x3000);
	EXPECT_EQ(cid, kMemContainerIdBase);

	// A shared-memory slice charged to the same container (syscall 362) draws
	// from the container `used` shared with sys_memory_allocate_from_container.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = cid;
		c.gpr[6] = 0;
		c.gpr[7] = 0x3010;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_at(0).used, 0x100000u);
	}
	const u32 shm_id = rd32(mem.raw() + 0x3010);

	// Destroying the container while the slice is alive -> EBUSY.
	{
		PpuState c{mem};
		c.gpr[3] = cid;
		setup_syscall(c, kSysMemoryContainerDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbusy);
		EXPECT_EQ(k.mem_container_count(), 1u);
	}

	// Freeing the shared slice releases the charge, then destroy succeeds.
	{
		PpuState c{mem};
		c.gpr[3] = shm_id;
		setup_syscall(c, kSysMmapperFreeSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_at(0).used, 0u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = cid;
		setup_syscall(c, kSysMemoryContainerDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 0u);
	}
}

// ---------------------------------------------------------------------------
// DBG duplicates (341/342)
// ---------------------------------------------------------------------------

TEST(DispatchMemory, DbgDuplicateCreateDestroy)
{
	MemorySpace mem;
	PpuKernel k;

	// 341 sys_memory_container_create2 behaves exactly like 324.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000;
		c.gpr[4] = 0x800000ull;
		setup_syscall(c, kSysMemoryContainerCreate2);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 1u);
	}
	const u32 cid = rd32(mem.raw() + 0x3000);
	EXPECT_EQ(cid, kMemContainerIdBase);

	// 342 sys_memory_container_destroy2 behaves exactly like 325.
	{
		PpuState c{mem};
		c.gpr[3] = cid;
		setup_syscall(c, kSysMemoryContainerDestroy2);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 0u);
	}
	EXPECT_EQ(k.mem_default_used(), 0x10000u);
}

// ---------------------------------------------------------------------------
// sys_memory_get_page_attribute
// ---------------------------------------------------------------------------

TEST(DispatchMemory, GetPageAttribute)
{
	MemorySpace mem;
	PpuKernel k;

	// Null / out-of-RAM attr pointer -> EFAULT.
	{
		PpuState c{mem};
		c.gpr[3] = 0x00200000u;
		c.gpr[4] = 0x10000000u;
		setup_syscall(c, kSysMemoryGetPageAttribute);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}

	// Address that is neither a heap block nor a stack -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x00200000u;
		c.gpr[4] = 0x4000;
		setup_syscall(c, kSysMemoryGetPageAttribute);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}

	// A 1 MiB heap block reports READ_WRITE / ANY / 1M page.
	const u32 addr = alloc_user_mem(k, mem, 0x100000, kSysMemPageSize1M);
	EXPECT_EQ(addr, 0x00200000u);
	{
		PpuState c{mem};
		c.gpr[3] = addr;
		c.gpr[4] = 0x4000;
		setup_syscall(c, kSysMemoryGetPageAttribute);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x4000), kSysMemProtReadWrite);
		EXPECT_EQ(rdu64(mem.raw() + 0x4008), kSysMemAccessRightAny);
		EXPECT_EQ(rd32(mem.raw() + 0x4010), 0x100000u);
		EXPECT_EQ(rd32(mem.raw() + 0x4014), 0u);
	}

	// A 64K-carved block reports its granularity.
	const u32 addr64 = alloc_user_mem(k, mem, 0x20000, kSysMemPageSize64K);
	EXPECT_EQ(addr64, 0x00300000u);
	{
		PpuState c{mem};
		c.gpr[3] = addr64;
		c.gpr[4] = 0x4000;
		setup_syscall(c, kSysMemoryGetPageAttribute);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rdu64(mem.raw() + 0x4008), kSysMemAccessRightAny);
		EXPECT_EQ(rd32(mem.raw() + 0x4010), 0x10000u);
	}

	// A mid-block address is also accepted.
	{
		PpuState c{mem};
		c.gpr[3] = addr + 0x50000u;
		c.gpr[4] = 0x4008;
		setup_syscall(c, kSysMemoryGetPageAttribute);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x4018), 0x100000u); // page_size of the second write
		EXPECT_EQ(rd32(mem.raw() + 0x401c), 0u);         // ...and its pad
	}
}

TEST(DispatchMemory, GetPageAttributeOnPrimaryStack)
{
	// Runs the syscall from a running kernel so the primary thread's stack
	// exists: RPCS3's stack fast path reports a 4K page and PPU_THR access.
	MemorySpace mem;
	program(mem, 0x100, {
		lis(3, 0x0FFF), // primary stack base 0x0FFF0000 (top of RAM - 64K)
		li(4, 0x4000),  // attr*
		li(11, kSysMemoryGetPageAttribute),
		sc_inst(),
		stw(3, 0, 0x3800), // stash result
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
	EXPECT_EQ(rd32(mem.raw() + 0x3800), static_cast<std::uint32_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x4000), kSysMemProtReadWrite);
	EXPECT_EQ(rdu64(mem.raw() + 0x4008), kSysMemAccessRightPpuThr);
	EXPECT_EQ(rd32(mem.raw() + 0x4010), 0x1000u);
	EXPECT_EQ(rd32(mem.raw() + 0x4014), 0u);
}

// ---------------------------------------------------------------------------
// No op / todo shims
// ---------------------------------------------------------------------------

TEST(DispatchMemory, NoopAndTodoShims)
{
	MemorySpace mem;
	PpuKernel k;

	const u32 ids[] = {
		kSysMemoryBudgetSet,
		kSysMemoryGetUserMemoryStat,
		kSysMemoryAllocateColored,
		kSysMemoryAllocateFromContainerColored,
	};
	for (const u32 id : ids)
	{
		PpuState c{mem};
		c.gpr[3] = 0x11111111u;
		c.gpr[4] = 0x22222222u;
		c.gpr[5] = 0x33333333u;
		c.gpr[6] = 0x44444444u;
		setup_syscall(c, id);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_count(), 0u);
		EXPECT_EQ(k.mem_alloc_count(), 0u);
	}
}