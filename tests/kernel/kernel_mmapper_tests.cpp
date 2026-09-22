#include <cstdint>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::ppu::PpuState;
using cellforge::memory::MemorySpace;

// Syscall ABI note: like sys_memory_allocate, the first mmapper argument rides
// in gpr[3] (RPCS3 BIND_FUNC copies ppu.gpr + 3 into the arg block), and the
// syscall id sits in gpr[11]. The mapper window has no CellForge backing, so
// only out-params (which live in main RAM) are observed.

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

void put64(std::uint8_t* p, std::uint64_t v)
{
	for (std::size_t i = 0; i < 8; i++)
	{
		p[i] = static_cast<std::uint8_t>(v >> (8 * (7 - i)));
	}
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

// Reservers a 0x10000000 area at the first fit (0x20000000) and returns final
// result code via `out`; helper for shared memory tests.
void make_area(PpuKernel& k, MemorySpace& mem, std::uint32_t flags)
{
	PpuState c{mem};
	c.gpr[3] = 0x10000000u; // size (32 MiB multiple)
	c.gpr[4] = flags;
	c.gpr[5] = 0x10000000u; // alignment
	c.gpr[6] = 0x3000;      // alloc_addr*
	setup_syscall(c, kSysMmapperAllocateAddress);
	k.dispatch(c);
	(void)mem;
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, MmapperSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {326u, 327u, 328u, 329u, 330u, 331u, 332u, 333u,
	                     334u, 335u, 336u, 337u, 338u, 339u, 362u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(330)->name, "sys_mmapper_allocate_address");
	EXPECT_EQ(syscall_lookup(330)->nargs, 4);
	EXPECT_EQ(syscall_lookup(332)->name, "sys_mmapper_allocate_shared_memory");
	EXPECT_EQ(syscall_lookup(332)->nargs, 4);
	EXPECT_EQ(syscall_lookup(337)->name, "sys_mmapper_search_and_map");
	EXPECT_EQ(syscall_lookup(337)->nargs, 4);
	EXPECT_EQ(syscall_lookup(362)->name, "sys_mmapper_allocate_shared_memory_from_container");
	EXPECT_EQ(syscall_lookup(362)->nargs, 5);
}

// ---------------------------------------------------------------------------
// Address areas
// ---------------------------------------------------------------------------

TEST(DispatchMmapper, AllocateAddressValidation)
{
	MemorySpace mem;
	PpuKernel k;

	// Size not a 32 MiB multiple -> EALIGN.
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
	// Size beyond the 32-bit range -> ENOMEM.
	{
		PpuState c{mem};
		c.gpr[3] = 0x100000000ull;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
	}
	// Invalid alignment -> EALIGN.
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000000u;
		c.gpr[4] = 0;
		c.gpr[5] = 0x30000000u;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
	// Bad out-param -> EFault, nothing reserved.
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000000u;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x10000000u; // first address past main RAM
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(k.mmap_area_count(), 0u);
	}
}

TEST(DispatchMmapper, AllocateAddressFirstFit)
{
	MemorySpace mem;
	PpuKernel k;

	// First fit lands at the window start; the next one sits right after.
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000000u;
		c.gpr[4] = 0;
		c.gpr[5] = 0; // 0 -> psl1ght default 0x10000000
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3000), kMmapperAnyStart);
		EXPECT_EQ(k.mmap_area_count(), 1u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000000u;
		c.gpr[4] = 0;
		c.gpr[5] = 0x10000000u;
		c.gpr[6] = 0x3004;
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3004), kMmapperAnyStart + 0x10000000u);
		EXPECT_EQ(k.mmap_area_count(), 2u);
	}
	// Large alignment jumps to its first aligned slot (0x80000000).
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000000u;
		c.gpr[4] = 0;
		c.gpr[5] = 0x80000000u;
		c.gpr[6] = 0x3008;
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3008), 0x80000000u);
	}
	// Window exhausted (size exceeds the window) -> ENOMEM, nothing reserved.
	{
		PpuState c{mem};
		c.gpr[3] = 0xC0000000ull; // multiple of 32 MiB, larger than the window
		c.gpr[4] = 0;
		c.gpr[5] = 0x10000000u;
		c.gpr[6] = 0x300C;
		setup_syscall(c, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
		EXPECT_EQ(k.mmap_area_count(), 3u);
	}
}

TEST(DispatchMmapper, AllocateFixedAddressOnce)
{
	MemorySpace mem;
	PpuKernel k;

	{
		PpuState c{mem};
		setup_syscall(c, kSysMmapperAllocateFixedAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mmap_area_count(), 1u);
	}
	// Second call overlaps the fixed window -> EEXIST.
	{
		PpuState c{mem};
		setup_syscall(c, kSysMmapperAllocateFixedAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEexist);
		EXPECT_EQ(k.mmap_area_count(), 1u);
	}
}

TEST(DispatchMmapper, FreeAddressValidation)
{
	MemorySpace mem;
	PpuKernel k;

	// Outside the window -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x10000000u;
		setup_syscall(c, kSysMmapperFreeAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Non-base address -> EINVAL.
	{
		PpuState a{mem};
		a.gpr[3] = 0x10000000u;
		a.gpr[4] = 0;
		a.gpr[5] = 0;
		a.gpr[6] = 0x3000;
		setup_syscall(a, kSysMmapperAllocateAddress);
		ASSERT_TRUE(k.dispatch(a).handled);
		EXPECT_EQ(a.gpr[3], kCellOk);
		PpuState c{mem};
		c.gpr[3] = 0x20003000u; // mid-area
		setup_syscall(c, kSysMmapperFreeAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
		EXPECT_EQ(k.mmap_area_count(), 1u);
	}
	// Free the real base -> OK.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		setup_syscall(c, kSysMmapperFreeAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mmap_area_count(), 0u);
	}
}

// ---------------------------------------------------------------------------
// Shared memory objects
// ---------------------------------------------------------------------------

TEST(DispatchMmapper, AllocateSharedMemoryValidation)
{
	MemorySpace mem;
	PpuKernel k;

	// size 0 -> EALIGN.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
	// Invalid granularity (4K flag) -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0x100;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Size not a multiple of the granularity -> EALIGN.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x110000;
		c.gpr[5] = 0; // 1M granularity
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
	// Bad out-param -> EFault, nothing charged.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = 0x10000000u; // past main RAM
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(k.mmap_shm_count(), 0u);
	}
	// Default-budget exhaustion -> ENOMEM.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000000ull; // 4 GiB, 1M-multiple
		c.gpr[5] = 0;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
		EXPECT_EQ(k.mmap_shm_count(), 0u);
	}
}

TEST(DispatchMmapper, AllocateFreeSharedMemory)
{
	MemorySpace mem;
	PpuKernel k;
	const u64 used_before = k.mem_default_used();

	// Two 1M objects: ids 0x08000000, 0x08000001; pshared = false.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3000), kMmapShmIdBase);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = kSysMemPageSize64K; // 64K granularity
		c.gpr[6] = 0x3004;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3004), kMmapShmIdBase + 1);
		EXPECT_EQ(k.mmap_shm_at(1).align, 0x10000u);
	}
	EXPECT_EQ(k.mem_default_used(), used_before + 0x200000u);

	// Unknown id -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = 0x7FFFFFFFu;
		setup_syscall(c, kSysMmapperFreeSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// Free both, budget refunded.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapShmIdBase;
		setup_syscall(c, kSysMmapperFreeSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kMmapShmIdBase + 1;
		setup_syscall(c, kSysMmapperFreeSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mmap_shm_count(), 0u);
	}
	EXPECT_EQ(k.mem_default_used(), used_before);
}

TEST(DispatchMmapper, SharedMemoryFromContainer)
{
	MemorySpace mem;
	PpuKernel k;

	// Create a 1 MiB container.
	{
		PpuState c{mem};
		c.gpr[3] = 0x3000;
		c.gpr[4] = 0x100000;
		setup_syscall(c, kSysMemoryContainerCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	const u32 cid = rd32(mem.raw() + 0x3000);
	EXPECT_EQ(cid, kMemContainerIdBase);

	// Unknown container -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0xBADF00Du;
		c.gpr[6] = 0;
		c.gpr[7] = 0x3004;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// Valid container fills it exactly; a second object is ENOMEM.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = cid;
		c.gpr[6] = 0;
		c.gpr[7] = 0x3004;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3004), kMmapShmIdBase);
		EXPECT_EQ(k.mem_container_at(0).used, 0x100000u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = cid;
		c.gpr[6] = 0;
		c.gpr[7] = 0x3008;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryFromContainer);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnomem);
	}
	// Free refunds the container.
	{
		PpuState c{mem};
		c.gpr[3] = kMmapShmIdBase;
		setup_syscall(c, kSysMmapperFreeSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mem_container_at(0).used, 0u);
	}
}

TEST(DispatchMmapper, SharedMemoryExtVariants)
{
	MemorySpace mem;
	PpuKernel k;

	// _ext with flag bits outside the granularity mask -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x123;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0x1000; // bad flag bit
		c.gpr[6] = 0x4000; // entries (empty range is fine: checked last)
		c.gpr[7] = 1;
		c.gpr[8] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryExt);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Bad entry-count -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x123;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = 0x4000;
		c.gpr[7] = 0;
		c.gpr[8] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryExt);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Unknown entry type -> EPERM.
	{
		put64(mem.raw() + 0x4000 + 0x10, 2); // type at offset 0x10
		PpuState c{mem};
		c.gpr[3] = 0x123;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = 0x4000;
		c.gpr[7] = 1;
		c.gpr[8] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryExt);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEperm);
	}
	// Type 5 (requires debug-or-root) -> EPERM in the reference model.
	{
		put64(mem.raw() + 0x4000 + 0x10, 5);
		PpuState c{mem};
		c.gpr[3] = 0x123;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = 0x4000;
		c.gpr[7] = 1;
		c.gpr[8] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryExt);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEperm);
	}
	// Valid entries (type 0/1 at entries[0]/entries[1]) -> created, always pshared.
	{
		put64(mem.raw() + 0x4000 + 0x10, 0);        // entries[0].type
		put64(mem.raw() + 0x4000 + 0x18 + 0x10, 1); // entries[1].type
		PpuState c{mem};
		c.gpr[3] = 0x123;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = 0x4000;
		c.gpr[7] = 2; // type 0 and type 1 both acceptable
		c.gpr[8] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryExt);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3000), kMmapShmIdBase);
		EXPECT_TRUE(k.mmap_shm_at(0).pshared);
		EXPECT_EQ(k.mmap_shm_at(0).key, 0x123ull);
	}
	// from_container_ext: unknown container -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = 0x123;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = 0xBADF00Du;
		c.gpr[7] = 0x4000;
		c.gpr[8] = 1;
		c.gpr[9] = 0x3000;
		setup_syscall(c, kSysMmapperAllocateSharedMemoryFromContainerExt);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
}

// ---------------------------------------------------------------------------
// Mapping
// ---------------------------------------------------------------------------

TEST(DispatchMmapper, MapUnmapAndFreeAddress)
{
	MemorySpace mem;
	PpuKernel k;

	// Area of 256 MiB at 0x20000000 (1M pages, flags 0).
	make_area(k, mem, 0);
	// Two 1M shared-memory objects.
	for (const u32 ptr : {0x3004u, 0x3008u})
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x100000;
		c.gpr[5] = 0;
		c.gpr[6] = ptr;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		k.dispatch(c);
	}
	{
		// Unknown object -> ESRCH.
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = 0x7FFFFFFFu;
		c.gpr[5] = 0;
		setup_syscall(c, kSysMmapperMapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	{
		// Misaligned map address -> EALIGN.
		PpuState c{mem};
		c.gpr[3] = 0x20001000u;
		c.gpr[4] = kMmapShmIdBase;
		c.gpr[5] = 0;
		setup_syscall(c, kSysMmapperMapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
	{
		// Map at the area base -> OK.
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = kMmapShmIdBase;
		c.gpr[5] = 0;
		setup_syscall(c, kSysMmapperMapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mmap_shm_at(0).counter, 1u);
	}
	{
		// Overlapping map of a second object -> EBUSY.
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = kMmapShmIdBase + 1;
		c.gpr[5] = 0;
		setup_syscall(c, kSysMmapperMapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbusy);
	}
	{
		// free_address while mapped -> EBUSY.
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		setup_syscall(c, kSysMmapperFreeAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbusy);
		EXPECT_EQ(k.mmap_area_count(), 1u);
	}
	{
		// Unmap a non-mapped address -> EINVAL.
		PpuState c{mem};
		c.gpr[3] = 0x20001000u;
		c.gpr[4] = 0x300C;
		setup_syscall(c, kSysMmapperUnmapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		// Unmap with a bad out-param -> EFault, mapping kept.
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = 0x10000000u; // past main RAM
		setup_syscall(c, kSysMmapperUnmapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
		EXPECT_EQ(k.mmap_shm_at(0).counter, 1u);
	}
	{
		// Unmap returns the object id and decrements its counter.
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = 0x3010;
		setup_syscall(c, kSysMmapperUnmapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3010), kMmapShmIdBase);
		EXPECT_EQ(k.mmap_shm_at(0).counter, 0u);
	}
	{
		// Now free_address succeeds.
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		setup_syscall(c, kSysMmapperFreeAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mmap_area_count(), 0u);
	}
}

TEST(DispatchMmapper, SearchAndMap)
{
	MemorySpace mem;
	PpuKernel k;

	make_area(k, mem, 0);
	PpuState alloc{mem};
	alloc.gpr[3] = kMmapperNoShmKey;
	alloc.gpr[4] = 0x100000;
	alloc.gpr[5] = 0;
	alloc.gpr[6] = 0x3004;
	setup_syscall(alloc, kSysMmapperAllocateSharedMemory);
	k.dispatch(alloc);
	const u32 id = rd32(mem.raw() + 0x3004);

	// start_addr must be an area base -> EINVAL otherwise.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20001000u;
		c.gpr[4] = id;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3008;
		setup_syscall(c, kSysMmapperSearchAndMap);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = 0x7FFFFFFFu;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3008;
		setup_syscall(c, kSysMmapperSearchAndMap);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// First free slot is the area base.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = id;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3008;
		setup_syscall(c, kSysMmapperSearchAndMap);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x3008), 0x20000000u);
		EXPECT_EQ(k.mmap_shm_at(0).counter, 1u);
	}
	// A second search skips the occupied 1M slot.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = id;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3010;
		setup_syscall(c, kSysMmapperSearchAndMap);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(rd32(mem.raw() + 0x3010), 0x20100000u);
		EXPECT_EQ(k.mmap_shm_at(0).counter, 2u);
	}
	// Container-size exhaustion on search: shrink window by unmapping.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20100000u;
		c.gpr[4] = 0x3014;
		setup_syscall(c, kSysMmapperUnmapSharedMemory);
		k.dispatch(c);
	}
}

TEST(DispatchMmapper, MapAlignAgainstAreaPageSize)
{
	MemorySpace mem;
	PpuKernel k;

	// 1M-page area (flags 0) + a 64K-granularity object: object alignment is
	// too small for the area's page size -> EINVAL (map) / EALIGN (search).
	make_area(k, mem, 0);
	{
		PpuState c{mem};
		c.gpr[3] = kMmapperNoShmKey;
		c.gpr[4] = 0x10000;
		c.gpr[5] = kSysMemPageSize64K; // align = 0x10000
		c.gpr[6] = 0x3004;
		setup_syscall(c, kSysMmapperAllocateSharedMemory);
		k.dispatch(c);
	}
	const u32 id = rd32(mem.raw() + 0x3004);
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = id;
		c.gpr[5] = 0;
		setup_syscall(c, kSysMmapperMapSharedMemory);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = id;
		c.gpr[5] = 0;
		c.gpr[6] = 0x3008;
		setup_syscall(c, kSysMmapperSearchAndMap);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEalign);
	}
}

TEST(DispatchMmapper, MapIntoFixedWindow)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState c{mem};
	setup_syscall(c, kSysMmapperAllocateFixedAddress);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	ASSERT_EQ(k.mmap_area_count(), 1u);
	EXPECT_EQ(k.mmap_area_at(0).addr, kMmapperFixedAddr);
	EXPECT_EQ(k.mmap_area_at(0).size, kMmapperFixedSize);
	EXPECT_EQ(k.mmap_area_at(0).page_flags, static_cast<u32>(kSysMemPageSize1M));
}

// ---------------------------------------------------------------------------
// Page-fault notification
// ---------------------------------------------------------------------------

TEST(DispatchMmapper, PageFaultNotification)
{
	MemorySpace mem;
	PpuKernel k;

	// An event queue for the notification to connect to. The attr struct lives
	// at 0x4000: protocol +0, type +4, name_u64 +8 (16 bytes).
	put32(mem.raw() + 0x4000, kSyncProtocolFifo);
	put32(mem.raw() + 0x4004, kEventQueuePpu);
	put64(mem.raw() + 0x4008, 0);
	{
		PpuState c{mem};
		c.gpr[3] = 0x3010; // equeue_id*
		c.gpr[4] = 0x4000; // attr*
		c.gpr[5] = 0;      // ipc_key
		c.gpr[6] = 1;      // size
		setup_syscall(c, kSysEventQueueCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	const u32 queue_id = rd32(mem.raw() + 0x3010);
	ASSERT_EQ(queue_id, 1u);

	make_area(k, mem, 0);

	// Non-base address -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20001000u;
		c.gpr[4] = queue_id;
		setup_syscall(c, kSysMmapperEnablePageFaultNotification);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	// Unknown queue -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = 0xBADF00Du;
		setup_syscall(c, kSysMmapperEnablePageFaultNotification);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// Enable -> a dedicated PF port exists.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = queue_id;
		setup_syscall(c, kSysMmapperEnablePageFaultNotification);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		ASSERT_EQ(k.mmap_pf_count(), 1u);
		EXPECT_EQ(k.mmap_pf_at(0).start_addr, 0x20000000u);
		EXPECT_EQ(k.mmap_pf_at(0).queue_id, queue_id);
	}
	bool has_pf_port = false;
	for (std::size_t i = 0; i < k.event_port_count(); i++)
	{
		const KernelEventPort& p = k.event_port_at(i);
		if (p.alive && p.name == kPageFaultEventKey)
		{
			has_pf_port = true;
			EXPECT_EQ(p.type, kEventPortLocal);
			EXPECT_EQ(p.queue_id, queue_id);
		}
	}
	EXPECT_TRUE(has_pf_port);

	// Duplicate registration on the same area -> EBUSY.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = queue_id;
		setup_syscall(c, kSysMmapperEnablePageFaultNotification);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbusy);
		EXPECT_EQ(k.mmap_pf_count(), 1u);
	}
	// free_address tears the notification down with the area.
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		setup_syscall(c, kSysMmapperFreeAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mmap_pf_count(), 0u);
	}
	has_pf_port = false;
	for (std::size_t i = 0; i < k.event_port_count(); i++)
	{
		if (k.event_port_at(i).alive && k.event_port_at(i).name == kPageFaultEventKey)
		{
			has_pf_port = true;
		}
	}
	EXPECT_FALSE(has_pf_port);

	// After the area is freed, notification can be armed again.
	make_area(k, mem, 0);
	{
		PpuState c{mem};
		c.gpr[3] = 0x20000000u;
		c.gpr[4] = queue_id;
		setup_syscall(c, kSysMmapperEnablePageFaultNotification);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.mmap_pf_count(), 1u);
	}
}

// ---------------------------------------------------------------------------
// No-op syscalls
// ---------------------------------------------------------------------------

TEST(DispatchMmapper, NoOpSyscalls)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState a{mem};
	setup_syscall(a, kSysMmapperSetSharedMemoryFlag);
	ASSERT_TRUE(k.dispatch(a).handled);
	EXPECT_EQ(a.gpr[3], kCellOk);

	PpuState b{mem};
	setup_syscall(b, kSysMmapperGetSharedMemoryAttribute);
	ASSERT_TRUE(k.dispatch(b).handled);
	EXPECT_EQ(b.gpr[3], kCellOk);

	PpuState c{mem};
	c.gpr[3] = 0x20000000u;
	c.gpr[4] = 0;
	setup_syscall(c, kSysMmapperChangeAddressAccessRight);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
}