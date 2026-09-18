#include <cstdint>
#include <cstring>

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

std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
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

TEST(SyscallTable, SpuSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {150u, 151u, 160u, 161u, 166u, 167u, 168u, 169u, 233u, 234u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(150)->name, "sys_raw_spu_create_interrupt_tag");
	EXPECT_EQ(syscall_lookup(151)->name, "sys_raw_spu_set_int_mask");
	EXPECT_EQ(syscall_lookup(160)->name, "sys_raw_spu_create");
	EXPECT_EQ(syscall_lookup(161)->name, "sys_raw_spu_destroy");
	EXPECT_EQ(syscall_lookup(166)->name, "sys_spu_thread_set_argument");
	EXPECT_EQ(syscall_lookup(167)->name, "sys_spu_thread_group_start_on_exit");
	EXPECT_EQ(syscall_lookup(168)->name, "sys_spu_168");
	EXPECT_EQ(syscall_lookup(169)->name, "sys_spu_initialize");
	EXPECT_EQ(syscall_lookup(233)->name, "sys_isolated_spu_create_interrupt_tag");
	EXPECT_EQ(syscall_lookup(234)->name, "sys_isolated_spu_set_int_mask");
}

// ---------------------------------------------------------------------------
// Dispatch-level lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchSpu, InitializeValidatesAndCreates) {
	MemorySpace mem;
	PpuKernel k;

	// max_raw > 5 -> EINVAL.
	{
		PpuState c{mem};
		c.gpr[3] = 6;
		c.gpr[4] = 6;
		setup_syscall(c, kSysSpuInitialize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
		EXPECT_FALSE(k.spu_limits_set());
	}
	// Raw spu create before initialize -> EAGAIN (rpcs3 check_busy raw_limit 0).
	{
		PpuState c{mem};
		c.gpr[3] = 0x2000;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEagain);
		EXPECT_EQ(k.spu_count(), 0u);
	}
	// initialize(_, 3) -> OK; limits stored.
	{
		PpuState c{mem};
		c.gpr[3] = 6;
		c.gpr[4] = 3;
		setup_syscall(c, kSysSpuInitialize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_TRUE(k.spu_limits_set());
		EXPECT_EQ(k.spu_max_raw(), 3u);
	}
	// create -> OK, slot 0 id written.
	{
		PpuState c{mem};
		c.gpr[3] = 0x2000;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2000), 0u);
		ASSERT_EQ(k.spu_count(), 1u);
		EXPECT_TRUE(k.spu_at(0).alive);
		EXPECT_EQ(k.spu_at(0).id, 0u);
	}
	// create -> OK, slot 1 id written; bad id pointer -> EFAULT.
	{
		PpuState c{mem};
		c.gpr[3] = 0x2004;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2004), 1u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(DispatchSpu, RawSpuSlotCapAndDestroy) {
	MemorySpace mem;
	PpuKernel k;

	// initialize(_, 5) then fill all five raw spu slots 0..4.
	{
		PpuState c{mem};
		c.gpr[3] = 6;
		c.gpr[4] = 5;
		setup_syscall(c, kSysSpuInitialize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	for (const u32 out : {0x2000u, 0x2004u, 0x2008u, 0x200cu, 0x2010u})
	{
		PpuState c{mem};
		c.gpr[3] = out;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + out), out == 0x2010u ? 4u : (out - 0x2000u) / 4u);
	}
	ASSERT_EQ(k.spu_count(), 5u);
	// Sixth raw spu -> EAGAIN (rpcs3 g_raw_spu_ctr cap of 5).
	{
		PpuState c{mem};
		c.gpr[3] = 0x2014;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEagain);
	}
	// Destroy unknown id -> ESRCH; destroy slot 4 -> OK and slot reusable.
	{
		PpuState c{mem};
		c.gpr[3] = 999;
		setup_syscall(c, kSysRawSpuDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 4;
		setup_syscall(c, kSysRawSpuDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_FALSE(k.spu_at(4).alive);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x2014;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2014), 4u); // slot 4 reused
	}
	// Re-initialize is never EBUSY without spu groups, and max_raw = 0 disables
	// further raw spu creation (rpcs3 check_busy raw_limit 0).
	{
		PpuState c{mem};
		c.gpr[3] = 6;
		c.gpr[4] = 0;
		setup_syscall(c, kSysSpuInitialize);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.spu_max_raw(), 0u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x2018;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEagain);
	}
}

TEST(DispatchSpu, CreateInterruptTagAndSetMask) {
	MemorySpace mem;
	PpuKernel k;

	// initialize(_, 5) + one raw spu at slot 0.
	{
		PpuState c{mem};
		c.gpr[3] = 6;
		c.gpr[4] = 5;
		setup_syscall(c, kSysSpuInitialize);
		ASSERT_TRUE(k.dispatch(c).handled);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x2000;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
		ASSERT_EQ(k.spu_count(), 1u);
	}
	// Invalid class -> EINVAL; unknown spu -> ESRCH.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 1;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysRawSpuCreateInterruptTag);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 999;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysRawSpuCreateInterruptTag);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// Valid tag creation on class 0 -> OK, tag id 1 written (shared int pool).
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysRawSpuCreateInterruptTag);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2010), 1u);
		ASSERT_EQ(k.int_tag_count(), 1u);
		EXPECT_TRUE(k.int_tag_at(0).alive);
		EXPECT_EQ(k.int_tag_at(0).id, 1u);
		EXPECT_EQ(k.spu_at(0).tag[0], 1u);
	}
	// Second tag on class 0 -> EAGAIN; class 2 still free -> OK, tag id 2.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2014;
		setup_syscall(c, kSysRawSpuCreateInterruptTag);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEagain);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 2;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2014;
		setup_syscall(c, kSysRawSpuCreateInterruptTag);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(rd32(mem.raw() + 0x2014), 2u);
		EXPECT_EQ(k.spu_at(0).tag[1], 2u);
		ASSERT_EQ(k.int_tag_count(), 2u);
	}
	// Destroy of a raw spu also frees its class tags from the shared pool.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		setup_syscall(c, kSysRawSpuDestroy);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_FALSE(k.spu_at(0).alive);
		EXPECT_FALSE(k.int_tag_at(0).alive);
		EXPECT_FALSE(k.int_tag_at(1).alive);
	}
	// Set interrupt mask: invalid class -> EINVAL, unknown spu -> ESRCH,
	// valid -> OK and stored in the spu's kernel-side mask.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 3;
		c.gpr[5] = 0xabc;
		setup_syscall(c, kSysRawSpuSetIntMask);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 999;
		c.gpr[4] = 0;
		c.gpr[5] = 0xabc;
		setup_syscall(c, kSysRawSpuSetIntMask);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// Recreate the spu (id 0 again) to exercise a live mask.
	{
		PpuState c{mem};
		c.gpr[3] = 0x2020;
		setup_syscall(c, kSysRawSpuCreate);
		ASSERT_TRUE(k.dispatch(c).handled);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		c.gpr[5] = 0xabc;
		setup_syscall(c, kSysRawSpuSetIntMask);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.spu_at(0).mask[0], 0xabc);
		// Class 2 untouched.
		PpuState c2{mem};
		c2.gpr[3] = 0;
		c2.gpr[4] = 2;
		c2.gpr[5] = 0x1;
		setup_syscall(c2, kSysRawSpuSetIntMask);
		ASSERT_TRUE(k.dispatch(c2).handled);
		EXPECT_EQ(c2.gpr[3], kCellOk);
		EXPECT_EQ(k.spu_at(0).mask[1], 0x1);
		EXPECT_EQ(k.spu_at(0).mask[0], 0xabc);
	}
}

TEST(DispatchSpu, StubAndIsolatedSyscalls) {
	MemorySpace mem;
	PpuKernel k;

	// sys_spu_thread_set_argument: no spu threads exist -> ESRCH always.
	{
		PpuState c{mem};
		c.gpr[3] = 999;
		c.gpr[4] = 0x1000;
		setup_syscall(c, kSysSpuThreadSetArgument);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	// sys_spu_thread_group_start_on_exit: rpcs3 null_func -> CELL_OK no-op.
	{
		PpuState c{mem};
		c.gpr[3] = 999;
		setup_syscall(c, kSysSpuThreadGroupStartOnExit);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	// Unused id 168: rpcs3 uns_func -> CELL_ENOSYS.
	{
		PpuState c{mem};
		setup_syscall(c, kSysSpu168);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnosys);
	}
	// Isolated variants: class check (EINVAL) or no isolated spus (ESRCH).
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 1;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2000;
		setup_syscall(c, kSysIsolatedSpuCreateInterruptTag);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		c.gpr[5] = 0;
		c.gpr[6] = 0x2000;
		setup_syscall(c, kSysIsolatedSpuCreateInterruptTag);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 3;
		c.gpr[5] = 0xabc;
		setup_syscall(c, kSysIsolatedSpuSetIntMask);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 0;
		c.gpr[5] = 0xabc;
		setup_syscall(c, kSysIsolatedSpuSetIntMask);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEsrch);
	}
}

// ---------------------------------------------------------------------------
// Run-level spu semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunSpu, RawSpuLifecycle)
{
	MemorySpace mem;
	// Spu ids are u32 (4-byte) out-params; statuses are stored as u64 via std.
	program(mem, 0x100, {
		li(3, 6), li(4, 5), li(11, kSysSpuInitialize), sc_inst(), // init(_, 5)
		std_inst(3, 0, 0x3000),
		li(3, 0x2000), li(11, kSysRawSpuCreate), sc_inst(),       // id -> 0x2000
		std_inst(3, 0, 0x3008),
		li(3, 0x2004), li(11, kSysRawSpuCreate), sc_inst(),       // id -> 0x2004
		std_inst(3, 0, 0x3010),
		li(3, 0x2008), li(11, kSysRawSpuCreate), sc_inst(),       // id -> 0x2008
		std_inst(3, 0, 0x3018),
		li(3, 0x200c), li(11, kSysRawSpuCreate), sc_inst(),       // id -> 0x200c
		std_inst(3, 0, 0x3020),
		li(3, 0x2010), li(11, kSysRawSpuCreate), sc_inst(),       // id -> 0x2010
		std_inst(3, 0, 0x3028),
		li(3, 0x2014), li(11, kSysRawSpuCreate), sc_inst(),       // 6th -> EAGAIN
		std_inst(3, 0, 0x3030),
		li(3, 0), li(4, 0), li(5, 0), li(6, 0x2020),
		li(11, kSysRawSpuCreateInterruptTag), sc_inst(),          // tag(c0) -> 0x2020
		std_inst(3, 0, 0x3038),
		li(3, 0), li(4, 2), li(5, 0), li(6, 0x2024),
		li(11, kSysRawSpuCreateInterruptTag), sc_inst(),          // tag(c2) -> 0x2024
		std_inst(3, 0, 0x3040),
		li(3, 0), li(4, 0), li(5, 0xabc),
		li(11, kSysRawSpuSetIntMask), sc_inst(),                  // set mask c0
		std_inst(3, 0, 0x3048),
		li(3, 4), li(11, kSysRawSpuDestroy), sc_inst(),           // destroy slot 4
		std_inst(3, 0, 0x3050),
		li(3, 4), li(11, kSysRawSpuDestroy), sc_inst(),           // again -> ESRCH
		std_inst(3, 0, 0x3058),
		li(3, 0x2000), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x2000); EXPECT_EQ(r.steps, 60u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3000), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 0u);   // slot ids handed out 0..4
	EXPECT_EQ(rd32(mem.raw() + 0x2004), 1u);
	EXPECT_EQ(rd32(mem.raw() + 0x2008), 2u);
	EXPECT_EQ(rd32(mem.raw() + 0x200c), 3u);
	EXPECT_EQ(rd32(mem.raw() + 0x2010), 4u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3030), static_cast<std::uint64_t>(kCellEagain));
	EXPECT_EQ(rdu64(mem.raw() + 0x3038), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3040), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3048), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3058), static_cast<std::uint64_t>(kCellEsrch));
	EXPECT_EQ(rd32(mem.raw() + 0x2020), 1u);   // class-0 tag id 1
	EXPECT_EQ(rd32(mem.raw() + 0x2024), 2u);   // class-2 tag id 2
	ASSERT_EQ(k.spu_count(), 5u);
	EXPECT_FALSE(k.spu_at(4).alive);           // slot 4 destroyed
	EXPECT_EQ(k.spu_at(0).id, 0u);
	EXPECT_EQ(k.spu_at(0).mask[0], 0xabcu);
	ASSERT_EQ(k.int_tag_count(), 2u);          // shared pool: tag ids 1 and 2
	EXPECT_TRUE(k.int_tag_at(0).alive);
	EXPECT_TRUE(k.int_tag_at(1).alive);
}