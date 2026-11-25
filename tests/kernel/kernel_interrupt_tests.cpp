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

TEST(SyscallTable, InterruptSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {80u, 81u, 84u, 88u, 89u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(80)->name, "sys_interrupt_tag_create");
	EXPECT_EQ(syscall_lookup(84)->name, "_sys_interrupt_thread_establish");
	EXPECT_EQ(syscall_lookup(89)->name, "_sys_interrupt_thread_disestablish");
}

// ---------------------------------------------------------------------------
// Dispatch-level lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchInterrupt, TagCreateAndDestroy)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState c{mem};
	c.gpr[3] = 0x2000;
	setup_syscall(c, kSysInterruptTagCreate);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	ASSERT_EQ(k.int_tag_count(), 1u);
	const u32 tag = rd32(mem.raw() + 0x2000);
	EXPECT_EQ(tag, 1u);
	EXPECT_EQ(k.int_tag_at(0).handler, 0u);

	PpuState bad{mem};
	bad.gpr[3] = 0;
	setup_syscall(bad, kSysInterruptTagCreate);
	ASSERT_TRUE(k.dispatch(bad).handled);
	EXPECT_EQ(bad.gpr[3], kCellEfault);

	PpuState unknown{mem};
	unknown.gpr[3] = 999;
	setup_syscall(unknown, kSysInterruptTagDestroy);
	ASSERT_TRUE(k.dispatch(unknown).handled);
	EXPECT_EQ(unknown.gpr[3], kCellEsrch);

	PpuState del{mem};
	del.gpr[3] = tag;
	setup_syscall(del, kSysInterruptTagDestroy);
	ASSERT_TRUE(k.dispatch(del).handled);
	EXPECT_EQ(del.gpr[3], kCellOk);
	EXPECT_FALSE(k.int_tag_at(0).alive);
}

TEST(DispatchInterrupt, EstablishValidatesTagThenThread)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState c{mem};
	c.gpr[3] = 0x2000;
	setup_syscall(c, kSysInterruptTagCreate);
	ASSERT_TRUE(k.dispatch(c).handled);
	const u32 tag = rd32(mem.raw() + 0x2000);

	// Unknown tag.
	{
		PpuState e{mem};
		e.gpr[3] = 0x3000;
		e.gpr[4] = 999;
		e.gpr[5] = 0;
		setup_syscall(e, kSysInterruptThreadEstablish);
		ASSERT_TRUE(k.dispatch(e).handled);
		EXPECT_EQ(e.gpr[3], kCellEsrch);
	}
	// Tag resolves, but there is no such thread.
	{
		PpuState e{mem};
		e.gpr[3] = 0x3000;
		e.gpr[4] = tag;
		e.gpr[5] = 999;
		setup_syscall(e, kSysInterruptThreadEstablish);
		ASSERT_TRUE(k.dispatch(e).handled);
		EXPECT_EQ(e.gpr[3], kCellEsrch);
		EXPECT_EQ(k.int_serv_count(), 0u);
	}
	// Disestablish of an unknown service, and eoi, are handled.
	{
		PpuState d{mem};
		d.gpr[3] = 999;
		d.gpr[4] = 0x3008;
		setup_syscall(d, kSysInterruptThreadDisestablish);
		ASSERT_TRUE(k.dispatch(d).handled);
		EXPECT_EQ(d.gpr[3], kCellEsrch);
	}
	{
		PpuState e{mem};
		e.gpr[3] = 0x5a5au;
		setup_syscall(e, kSysInterruptThreadEoi);
		ASSERT_TRUE(k.dispatch(e).handled);
		EXPECT_EQ(e.gpr[3], 0x5a5au);
	}
}

// ---------------------------------------------------------------------------
// Run-level interrupt semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunInterrupt, EstablishAndDisestablishBindsThread)
{
	MemorySpace mem;
	program(mem, 0x400, {
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(11, kSysInterruptTagCreate), sc_inst(), // tag id -> 0x2000
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),                   // thread id -> 0x3000
		ld(5, 0, 0x3000), lwz(4, 0, 0x2000), li(3, 0x3008), li(6, 0xAA), li(7, 0xBB),
		li(11, kSysInterruptThreadEstablish), sc_inst(),
		std_inst(3, 0, 0x3010),                                   // establish status
		li(11, kSysPpuThreadYield), sc_inst(),                    // let the handler thread exit
		lwz(3, 0, 0x3008), li(4, 0x3018),
		li(11, kSysInterruptThreadDisestablish), sc_inst(),
		std_inst(3, 0, 0x3020),                                   // disestablish status
		ld(3, 0, 0x3000), li(4, 0x3028), li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0x2000), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x2000); EXPECT_EQ(r.steps, 37u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3010), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3020), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3018), 0u);       // r13 of the handler thread
	EXPECT_EQ(rdu64(mem.raw() + 0x3028), 7u);       // handler thread exit value
	ASSERT_EQ(k.int_tag_count(), 1u);
	EXPECT_EQ(k.int_tag_at(0).handler, 0u);         // tag freed on disestablish
	ASSERT_EQ(k.int_serv_count(), 1u);
	EXPECT_FALSE(k.int_serv_at(0).alive);
}

TEST(SyncRunInterrupt, EstablishRejectionsAndRebind)
{
	MemorySpace mem;
	program(mem, 0x500, {
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x600, {
		li(3, 6), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		// Two tags and two handler threads.
		li(3, 0x2000), li(11, kSysInterruptTagCreate), sc_inst(),
		li(3, 0x2004), li(11, kSysInterruptTagCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x500), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(3, 0x3008), li(4, 0x600), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		// establish(tag1, A) -> OK
		ld(5, 0, 0x3000), lwz(4, 0, 0x2000), li(3, 0x3010), li(6, 1), li(7, 2),
		li(11, kSysInterruptThreadEstablish), sc_inst(),
		std_inst(3, 0, 0x3030),
		// establish(tag2, A) -> EAGAIN (thread already bound)
		ld(5, 0, 0x3000), lwz(4, 0, 0x2004), li(3, 0x3014), li(6, 0), li(7, 0),
		li(11, kSysInterruptThreadEstablish), sc_inst(),
		std_inst(3, 0, 0x3038),
		// establish(tag1, B) -> ESTAT (tag already has a handler)
		ld(5, 0, 0x3008), lwz(4, 0, 0x2000), li(3, 0x3014), li(6, 0), li(7, 0),
		li(11, kSysInterruptThreadEstablish), sc_inst(),
		std_inst(3, 0, 0x3040),
		// disestablish A -> OK, then establish(tag1, B) now succeeds.
		lwz(3, 0, 0x3010), li(4, 0x3020),
		li(11, kSysInterruptThreadDisestablish), sc_inst(),
		std_inst(3, 0, 0x3048),
		ld(5, 0, 0x3008), lwz(4, 0, 0x2000), li(3, 0x3018), li(6, 0), li(7, 0),
		li(11, kSysInterruptThreadEstablish), sc_inst(),
		std_inst(3, 0, 0x3050),
		li(11, kSysPpuThreadYield), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3058), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), li(4, 0x3060), li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0x2000), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x2000); EXPECT_EQ(r.steps, 77u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3030), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3038), static_cast<std::uint64_t>(kCellEagain));
	EXPECT_EQ(rdu64(mem.raw() + 0x3040), static_cast<std::uint64_t>(kCellEstat));
	EXPECT_EQ(rdu64(mem.raw() + 0x3048), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x3058), 0u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3060), 6u);
	ASSERT_EQ(k.int_serv_count(), 2u);              // A (torn down) and B
	EXPECT_FALSE(k.int_serv_at(0).alive);
	EXPECT_TRUE(k.int_serv_at(1).alive);
	ASSERT_EQ(k.int_tag_count(), 2u);
	EXPECT_EQ(k.int_tag_at(0).handler, k.int_serv_at(1).id);
}

TEST(DispatchInterrupt, PostedInterruptEntersBoundHandler)
{
	MemorySpace mem;
	program(mem, 0x400, {li(11, kSysPpuThreadYield), sc_inst()});
	PpuKernel k;
	{
		PpuState s{mem};
		s.gpr[3] = 0x2000;
		setup_syscall(s, kSysInterruptTagCreate);
		ASSERT_TRUE(k.dispatch(s).handled);
	}
	const u32 tag = rd32(mem.raw() + 0x2000);
	put32(mem.raw() + 0x4000, 0);
	put32(mem.raw() + 0x4004, 0x400);
	put32(mem.raw() + 0x4008, 0);
	{
		PpuState s{mem};
		s.gpr[3] = 0x3000;
		s.gpr[4] = 0x4000;
		s.gpr[5] = 0;
		s.gpr[6] = 0;
		s.gpr[7] = 100;
		s.gpr[8] = 0x1000;
		s.gpr[9] = 0;
		s.gpr[10] = 0;
		setup_syscall(s, kSysPpuThreadCreateDebug);
		ASSERT_TRUE(k.dispatch(s).handled);
		EXPECT_EQ(s.gpr[3], kCellOk);
	}
	const u64 tid = rdu64(mem.raw() + 0x3000);
	{
		PpuState s{mem};
		s.gpr[3] = tid;
		setup_syscall(s, kSysPpuThreadStart);
		ASSERT_TRUE(k.dispatch(s).handled);
	}
	{
		PpuState s{mem};
		s.gpr[3] = 0x3010;
		s.gpr[4] = tag;
		s.gpr[5] = tid;
		s.gpr[6] = 0x1111;
		s.gpr[7] = 0x2222;
		setup_syscall(s, kSysInterruptThreadEstablish);
		ASSERT_TRUE(k.dispatch(s).handled);
		EXPECT_EQ(s.gpr[3], kCellOk);
	}

	ASSERT_TRUE(k.post_interrupt(tag));
	EXPECT_EQ(k.pending_interrupt_count(), 1u);
	k.pump_interrupts();

	ASSERT_EQ(k.int_serv_count(), 1u);
	EXPECT_TRUE(k.int_serv_at(0).executing);
	EXPECT_EQ(k.int_serv_at(0).pending, 0u);
	EXPECT_EQ(k.int_serv_at(0).entry, 0x400u);
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_TRUE(k.thread_at(0).interrupt_armed);
	EXPECT_EQ(k.thread_at(0).ctx.nia, 0x400u);
	EXPECT_EQ(k.thread_at(0).ctx.gpr[3], 0x1111u);
	EXPECT_EQ(k.thread_at(0).ctx.gpr[4], 0x2222u);
	EXPECT_EQ(k.thread_at(0).ctx.gpr[1], k.thread_at(0).interrupt_stack_top);

	{
		PpuState s{mem};
		s.gpr[3] = 0x5a5au;
		setup_syscall(s, kSysInterruptThreadEoi);
		const DispatchOutcome out = k.dispatch(s);
		EXPECT_TRUE(out.handled);
		EXPECT_EQ(out.result, DispatchResult::InterruptEoi);
		EXPECT_EQ(s.gpr[3], 0x5a5au);
	}
	EXPECT_FALSE(k.int_serv_at(0).executing);
	EXPECT_FALSE(k.thread_at(0).interrupt_armed);
	EXPECT_EQ(k.thread_at(0).ctx.gpr[3], 0u);
	EXPECT_EQ(k.thread_at(0).ctx.nia, 0x400u);
}

TEST(DispatchInterrupt, InterruptCreateFlagsParkAndRejectJoinable)
{
	MemorySpace mem;
	PpuKernel k;
	put32(mem.raw() + 0x4000, 0);
	put32(mem.raw() + 0x4004, 0x400);
	put32(mem.raw() + 0x4008, 0);

	auto create = [&](u32 tid_ea, u64 flags) {
		PpuState s{mem};
		s.gpr[3] = tid_ea;
		s.gpr[4] = 0x4000;
		s.gpr[5] = 0;
		s.gpr[6] = 0;
		s.gpr[7] = 100;
		s.gpr[8] = 0x1000;
		s.gpr[9] = flags;
		s.gpr[10] = 0;
		setup_syscall(s, kSysPpuThreadCreateDebug);
		EXPECT_TRUE(k.dispatch(s).handled);
		return s.gpr[3];
	};
	auto syscall = [&](u32 number, u64 a, u64 b, u64 c, u64 d) {
		PpuState s{mem};
		s.gpr[3] = a;
		s.gpr[4] = b;
		s.gpr[5] = c;
		s.gpr[6] = d;
		setup_syscall(s, number);
		EXPECT_TRUE(k.dispatch(s).handled);
		return s.gpr[3];
	};

	EXPECT_EQ(create(0x3000, kThreadCreateJoinable | kThreadCreateInterrupt), kCellEperm);
	EXPECT_EQ(k.thread_count(), 0u);
	ASSERT_EQ(create(0x3000, kThreadCreateInterrupt), kCellOk);
	ASSERT_EQ(k.thread_count(), 1u);
	const u64 tid = rdu64(mem.raw() + 0x3000);
	EXPECT_FALSE(k.thread_at(0).joinable);
	EXPECT_TRUE(k.thread_at(0).interrupt_created);
	EXPECT_FALSE(k.thread_at(0).interrupt_parked);
	EXPECT_FALSE(k.thread_at(0).started);

	ASSERT_EQ(syscall(kSysInterruptTagCreate, 0x2000, 0, 0, 0), kCellOk);
	const u32 tag = rd32(mem.raw() + 0x2000);
	ASSERT_EQ(syscall(kSysInterruptThreadEstablish, 0x3010, tag, tid, 0), kCellOk);
	EXPECT_TRUE(k.thread_at(0).started);
	EXPECT_TRUE(k.thread_at(0).interrupt_thread);
	EXPECT_TRUE(k.thread_at(0).interrupt_parked);
	EXPECT_EQ(k.thread_at(0).ctx.nia, k.thread_at(0).interrupt_entry);
	EXPECT_EQ(k.thread_at(0).ctx.gpr[1], k.thread_at(0).interrupt_stack_top);
}

TEST(DispatchInterrupt, DisestablishByThreadIdFinishesHandler)
{
	MemorySpace mem;
	PpuKernel k;
	put32(mem.raw() + 0x4000, 0);
	put32(mem.raw() + 0x4004, 0x400);
	put32(mem.raw() + 0x4008, 0x7000);
	{
		PpuState s{mem};
		s.gpr[3] = 0x3000;
		s.gpr[4] = 0x4000;
		s.gpr[5] = 0;
		s.gpr[6] = 0;
		s.gpr[7] = 100;
		s.gpr[8] = 0x1000;
		s.gpr[9] = kThreadCreateInterrupt;
		s.gpr[10] = 0;
		setup_syscall(s, kSysPpuThreadCreateDebug);
		ASSERT_TRUE(k.dispatch(s).handled);
		ASSERT_EQ(s.gpr[3], kCellOk);
	}
	const u64 tid = rdu64(mem.raw() + 0x3000);
	{
		PpuState s{mem};
		s.gpr[3] = tid;
		s.gpr[4] = 0x3010;
		setup_syscall(s, kSysInterruptThreadDisestablish);
		const DispatchOutcome out = k.dispatch(s);
		EXPECT_TRUE(out.handled);
		EXPECT_EQ(out.result, DispatchResult::Continue);
		EXPECT_EQ(s.gpr[3], kCellOk);
	}
	EXPECT_EQ(rdu64(mem.raw() + 0x3010), 0x7000u);
	EXPECT_TRUE(k.thread_at(0).exited);
	EXPECT_FALSE(k.thread_at(0).interrupt_thread);
	EXPECT_EQ(k.int_serv_count(), 0u);
	{
		PpuState s{mem};
		s.gpr[3] = tid;
		s.gpr[4] = 0x3018;
		setup_syscall(s, kSysInterruptThreadDisestablish);
		ASSERT_TRUE(k.dispatch(s).handled);
		EXPECT_EQ(s.gpr[3], kCellEsrch);
	}
}

TEST(SyncRunInterrupt, DisestablishWaitsForEoiAndFinishesHandler)
{
	MemorySpace mem;
	put32(mem.raw() + 0x4000, 0);
	put32(mem.raw() + 0x4004, 0x400);
	put32(mem.raw() + 0x4008, 0x7000);
	program(mem, 0x400, {
		li(11, kSysPpuThreadYield), sc_inst(),
		li(11, kSysInterruptThreadEoi), sc_inst(),
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 6), li(4, 5), li(11, kSysSpuInitialize), sc_inst(),
		li(3, 0x2000), li(11, kSysRawSpuCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(4, 2), li(5, 0), li(6, 0x2100),
		li(11, kSysRawSpuCreateInterruptTag), sc_inst(),
		lwz(3, 0, 0x2000), li(4, 2), li(5, 1), li(6, 0),
		li(11, kSysRawSpuSetIntMask), sc_inst(),
		li(3, 0x3000), li(4, 0x4000), li(5, 0), li(6, 0), li(7, 100), li(8, 0x1000),
		li(9, kThreadCreateInterrupt), li(10, 0), li(11, kSysPpuThreadCreateDebug), sc_inst(),
		ld(3, 0, 0x3000), li(11, kSysPpuThreadStart), sc_inst(),
		ld(5, 0, 0x3000), lwz(4, 0, 0x2100), li(3, 0x3010), li(6, 1), li(7, 2),
		li(11, kSysInterruptThreadEstablish), sc_inst(),
		lwz(3, 0, 0x2000), li(4, 2), li(5, 1), li(6, 0),
		li(11, kSysRawSpuSetIntStat), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		lwz(3, 0, 0x3010), li(4, 0x3020),
		li(11, kSysInterruptThreadDisestablish), sc_inst(),
		li(3, 0x2000), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x2000);
	EXPECT_EQ(rdu64(mem.raw() + 0x3020), 0x7000u);
	ASSERT_EQ(k.int_serv_count(), 1u);
	EXPECT_FALSE(k.int_serv_at(0).alive);
	EXPECT_FALSE(k.int_serv_at(0).joining);
	ASSERT_EQ(k.int_tag_count(), 1u);
	EXPECT_EQ(k.int_tag_at(0).handler, 0u);
	ASSERT_EQ(k.thread_count(), 2u);
	EXPECT_TRUE(k.thread_at(1).exited);
	EXPECT_FALSE(k.thread_at(1).interrupt_thread);
}
