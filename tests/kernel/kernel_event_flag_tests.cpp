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

// --- big-endian PPU instruction helpers ------------------------------------

std::uint32_t addi(std::uint32_t rt, std::uint32_t ra, std::int16_t imm)
{
	return (14u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t li(std::uint32_t rt, std::int16_t imm)
{
	return addi(rt, 0, imm);
}

// addis rt, 0, imm (load-shifted-immediate alias `lis`).
std::uint32_t lis(std::uint32_t rt, std::int16_t imm)
{
	return (15u << 26) | (rt << 21) | (0u << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

// add rt, ra, rb (X-form; XO field lives in bits 1-10, so shift by 1).
std::uint32_t add(std::uint32_t rt, std::uint32_t ra, std::uint32_t rb)
{
	return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (266u << 1);
}

// ld rt, ds(ra) (DS-form; `ds` is the byte displacement, must be % 4 == 0).
std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (58u << 26) | (rt << 21) | (ra << 16) | (d << 2);
}

// std rs, ds(ra) (DS-form 64-bit store, same layout as `ld`, opcode 62).
std::uint32_t std_inst(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2);
}

// lwz rt, d(ra) (D-form, 32-bit load).
std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t sc_inst()
{
	return 17u << 26; // lev = 0
}

void put32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
}

void put64(std::uint8_t* p, std::uint64_t v)
{
	for (std::size_t i = 0; i < 8; i++)
	{
		p[i] = static_cast<std::uint8_t>(v >> (8 * (7 - i)));
	}
}

std::uint32_t rd32(const std::uint8_t* p)
{
	return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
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

// Installs `words` big-endian at `ea` in guest RAM.
void program(MemorySpace& mem, std::uint32_t ea, std::initializer_list<std::uint32_t> words)
{
	std::uint32_t at = ea;
	for (std::uint32_t w : words)
	{
		put32(mem.raw() + at, w);
		at += 4;
	}
}

// Fills a big-endian sys_event_flag_attribute_t at `ea`:
// protocol (+0), pshared (+4), ipc_key (+8), flags (+16), type (+20), name (+24).
void ef_attr(MemorySpace& mem, std::uint32_t ea, std::uint32_t protocol, std::uint32_t type, std::uint64_t name = 0)
{
	put32(mem.raw() + ea, protocol);
	put32(mem.raw() + ea + 4, 0);  // pshared
	put64(mem.raw() + ea + 8, 0);  // ipc_key
	put32(mem.raw() + ea + 16, 0); // flags
	put32(mem.raw() + ea + 20, type);
	put64(mem.raw() + ea + 24, name);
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

TEST(SyscallTable, EventFlagSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {82u, 83u, 85u, 86u, 87u, 118u, 132u, 139u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(82)->name, "sys_event_flag_create");
	EXPECT_EQ(syscall_lookup(85)->name, "sys_event_flag_wait");
	EXPECT_EQ(syscall_lookup(87)->name, "sys_event_flag_set");
	EXPECT_EQ(syscall_lookup(132)->name, "sys_event_flag_cancel");
	EXPECT_EQ(syscall_lookup(139)->name, "sys_event_flag_get");
}

// ---------------------------------------------------------------------------
// Dispatch-level object lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchEventFlag, CreateWritesIdAndPattern)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple, 0x0102030405060708ull);
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[5] = 0xABCD;
	setup_syscall(st, kSysEventFlagCreate);
	PpuKernel k;

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u);
	ASSERT_EQ(k.event_flag_count(), 1u);
	EXPECT_TRUE(k.event_flag_at(0).alive);
	EXPECT_EQ(k.event_flag_at(0).id, 1u);
	EXPECT_EQ(k.event_flag_at(0).protocol, kSyncProtocolFifo);
	EXPECT_EQ(k.event_flag_at(0).type, static_cast<s32>(kSyncWaiterMultiple));
	EXPECT_EQ(k.event_flag_at(0).pattern, 0xABCDu);
	EXPECT_EQ(k.event_flag_at(0).name, 0x0102030405060708ull);
}

TEST(DispatchEventFlag, CreateRejectsBadArgs)
{
	// bad protocol
	{
		MemorySpace mem;
		ef_attr(mem, 0x1000, kSyncProtocolPriorityInherit, kSyncWaiterMultiple);
		PpuState st{mem};
		st.gpr[3] = 0x2000;
		st.gpr[4] = 0x1000;
		setup_syscall(st, kSysEventFlagCreate);
		PpuKernel k;
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEinval);
		EXPECT_EQ(k.event_flag_count(), 0u);
	}
	// bad waiter type
	{
		MemorySpace mem;
		ef_attr(mem, 0x1000, kSyncProtocolFifo, 0x40);
		PpuState st{mem};
		st.gpr[3] = 0x2000;
		st.gpr[4] = 0x1000;
		setup_syscall(st, kSysEventFlagCreate);
		PpuKernel k;
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEinval);
	}
	// null id pointer
	{
		MemorySpace mem;
		ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
		PpuState st{mem};
		st.gpr[3] = 0;
		st.gpr[4] = 0x1000;
		setup_syscall(st, kSysEventFlagCreate);
		PpuKernel k;
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEfault);
	}
}

TEST(DispatchEventFlag, DestroyById)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
	PpuKernel k;

	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = 0x1000;
	setup_syscall(create, kSysEventFlagCreate);
	ASSERT_TRUE(k.dispatch(create).handled);
	ASSERT_EQ(k.event_flag_count(), 1u);

	PpuState unknown{mem};
	unknown.gpr[3] = 999;
	setup_syscall(unknown, kSysEventFlagDestroy);
	ASSERT_TRUE(k.dispatch(unknown).handled);
	EXPECT_EQ(unknown.gpr[3], kCellEsrch);

	PpuState del{mem};
	del.gpr[3] = 1;
	setup_syscall(del, kSysEventFlagDestroy);
	ASSERT_TRUE(k.dispatch(del).handled);
	EXPECT_EQ(del.gpr[3], kCellOk);
	EXPECT_FALSE(k.event_flag_at(0).alive);
}

TEST(DispatchEventFlag, TrywaitAndClearSemantics)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
	PpuKernel k;

	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = 0x1000;
	create.gpr[5] = 0b1011; // init
	setup_syscall(create, kSysEventFlagCreate);
	ASSERT_TRUE(k.dispatch(create).handled);

	// AND 0b0011 matches without clearing; result = pre-clear pattern.
	PpuState t1{mem};
	t1.gpr[3] = 1;
	t1.gpr[4] = 0b0011;
	t1.gpr[5] = kEventFlagWaitAnd;
	t1.gpr[6] = 0x4000;
	setup_syscall(t1, kSysEventFlagTrywait);
	ASSERT_TRUE(k.dispatch(t1).handled);
	EXPECT_EQ(t1.gpr[3], kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x4000), 0b1011u);
	EXPECT_EQ(k.event_flag_at(0).pattern, 0b1011u);

	// OR 0b0100 does not match; result = 0.
	PpuState t2{mem};
	t2.gpr[3] = 1;
	t2.gpr[4] = 0b0100;
	t2.gpr[5] = kEventFlagWaitOr;
	t2.gpr[6] = 0x4008;
	setup_syscall(t2, kSysEventFlagTrywait);
	ASSERT_TRUE(k.dispatch(t2).handled);
	EXPECT_EQ(t2.gpr[3], kCellEbusy);
	EXPECT_EQ(rdu64(mem.raw() + 0x4008), 0u);

	// CLEAR|AND 0b0010 matches, clears bit 1, result = pre-clear pattern.
	PpuState t3{mem};
	t3.gpr[3] = 1;
	t3.gpr[4] = 0b0010;
	t3.gpr[5] = kEventFlagWaitClear | kEventFlagWaitAnd;
	t3.gpr[6] = 0x4010;
	setup_syscall(t3, kSysEventFlagTrywait);
	ASSERT_TRUE(k.dispatch(t3).handled);
	EXPECT_EQ(t3.gpr[3], kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x4010), 0b1011u);
	EXPECT_EQ(k.event_flag_at(0).pattern, 0b1001u);

	// CLEAR_ALL|OR 0b1000 matches, wipes the pattern.
	PpuState t4{mem};
	t4.gpr[3] = 1;
	t4.gpr[4] = 0b1000;
	t4.gpr[5] = kEventFlagWaitClearAll | kEventFlagWaitOr;
	t4.gpr[6] = 0;
	setup_syscall(t4, kSysEventFlagTrywait);
	ASSERT_TRUE(k.dispatch(t4).handled);
	EXPECT_EQ(t4.gpr[3], kCellOk);
	EXPECT_EQ(k.event_flag_at(0).pattern, 0u);

	// Invalid mode (bad AND/OR nibble).
	PpuState bad{mem};
	bad.gpr[3] = 1;
	bad.gpr[4] = 0b1;
	bad.gpr[5] = 0x4;
	setup_syscall(bad, kSysEventFlagTrywait);
	ASSERT_TRUE(k.dispatch(bad).handled);
	EXPECT_EQ(bad.gpr[3], kCellEinval);
}

TEST(DispatchEventFlag, ClearMirrorsRpcs3Mask)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
	PpuKernel k;

	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = 0x1000;
	create.gpr[5] = 0xF0F0;
	setup_syscall(create, kSysEventFlagCreate);
	ASSERT_TRUE(k.dispatch(create).handled);

	// RPCS3 masks (`pattern &= bitptn`) instead of clearing bits.
	PpuState clr{mem};
	clr.gpr[3] = 1;
	clr.gpr[4] = 0x00FF;
	setup_syscall(clr, kSysEventFlagClear);
	ASSERT_TRUE(k.dispatch(clr).handled);
	EXPECT_EQ(clr.gpr[3], kCellOk);
	EXPECT_EQ(k.event_flag_at(0).pattern, 0x00F0u);

	PpuState unknown{mem};
	unknown.gpr[3] = 999;
	unknown.gpr[4] = 0xFF;
	setup_syscall(unknown, kSysEventFlagClear);
	ASSERT_TRUE(k.dispatch(unknown).handled);
	EXPECT_EQ(unknown.gpr[3], kCellEsrch);
}

TEST(DispatchEventFlag, GetAndCancelValidatePointers)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
	PpuKernel k;

	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = 0x1000;
	create.gpr[5] = 0x1234;
	setup_syscall(create, kSysEventFlagCreate);
	ASSERT_TRUE(k.dispatch(create).handled);

	PpuState g1{mem};
	g1.gpr[3] = 1;
	g1.gpr[4] = 0x4000;
	setup_syscall(g1, kSysEventFlagGet);
	ASSERT_TRUE(k.dispatch(g1).handled);
	EXPECT_EQ(g1.gpr[3], kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x4000), 0x1234u);

	PpuState g2{mem};
	g2.gpr[3] = 1;
	g2.gpr[4] = 0;
	setup_syscall(g2, kSysEventFlagGet);
	ASSERT_TRUE(k.dispatch(g2).handled);
	EXPECT_EQ(g2.gpr[3], kCellEfault);

	PpuState g3{mem};
	g3.gpr[3] = 999;
	g3.gpr[4] = 0x4008;
	setup_syscall(g3, kSysEventFlagGet);
	ASSERT_TRUE(k.dispatch(g3).handled);
	EXPECT_EQ(g3.gpr[3], kCellEsrch);
	EXPECT_EQ(rdu64(mem.raw() + 0x4008), 0u); // zeroed on unknown id

	PpuState c1{mem};
	c1.gpr[3] = 1;
	c1.gpr[4] = 0x5000;
	setup_syscall(c1, kSysEventFlagCancel);
	ASSERT_TRUE(k.dispatch(c1).handled);
	EXPECT_EQ(c1.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x5000), 0u);

	PpuState c2{mem};
	c2.gpr[3] = 999;
	c2.gpr[4] = 0;
	setup_syscall(c2, kSysEventFlagCancel);
	ASSERT_TRUE(k.dispatch(c2).handled);
	EXPECT_EQ(c2.gpr[3], kCellEsrch);
}

// ---------------------------------------------------------------------------
// Run-level event flag semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunEventFlag, WaitBlocksThenSetWakesAndDelivers)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(4, 0b0110), li(5, kEventFlagWaitAnd), li(6, 0x4010), li(7, 0),
		li(11, kSysEventFlagWait), sc_inst(), // blocks until set
		li(3, 4), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(11, kSysEventFlagCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child blocks on wait
		lwz(3, 0, 0x2000), li(4, 0b0110), li(11, kSysEventFlagSet), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1B00), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1B04);
	EXPECT_EQ(rdu64(mem.raw() + 0x4010), 0b0110u); // result delivered to waiter
	EXPECT_EQ(r.steps, 40u);
}

TEST(SyncRunEventFlag, DestroyBusyThenCancelWakesWithEcanceled)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(4, 0b1), li(5, kEventFlagWaitAnd), li(6, 0x4010), li(7, 0),
		li(11, kSysEventFlagWait), sc_inst(), // blocks (pattern 0)
		std_inst(3, 0, 0x4018),               // save the cancel status
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(11, kSysEventFlagCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child blocks on wait
		lwz(3, 0, 0x2000), li(11, kSysEventFlagDestroy), sc_inst(), // EBUSY (waiter)
		li(5, 0x1C00), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(4, 0x2010), li(11, kSysEventFlagCancel), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1C00u + kCellEbusy + 5));
	EXPECT_EQ(rd32(mem.raw() + 0x2010), 1u); // one waiter canceled
	EXPECT_EQ(rdu64(mem.raw() + 0x4018), static_cast<std::uint64_t>(kCellEcanceled));
	EXPECT_EQ(r.steps, 45u);
}

TEST(SyncRunEventFlag, SingleWaiterSecondAttemptFaultsEperm)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterSingle);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(4, 0b1), li(5, kEventFlagWaitAnd), li(6, 0), li(7, 0),
		li(11, kSysEventFlagWait), sc_inst(), // blocks
		li(3, 4), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(11, kSysEventFlagCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child blocks on wait
		lwz(3, 0, 0x2000), li(4, 0b1), li(5, kEventFlagWaitAnd), li(6, 0), li(7, 0),
		li(11, kSysEventFlagWait), sc_inst(), // EPERM: single waiter already taken
		li(5, 0x1D00), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(4, 0), li(11, kSysEventFlagCancel), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1D00u + kCellEperm + 4));
	EXPECT_EQ(r.steps, 48u);
}

TEST(SyncRunEventFlag, SignalEventFlagWakesBlockedWaiter)
{
	MemorySpace mem;
	ef_attr(mem, 0x1000, kSyncProtocolFifo, kSyncWaiterMultiple);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(4, 0b0011), li(5, kEventFlagWaitOr | kEventFlagWaitClear),
		li(6, 0x4010), li(7, 0), li(11, kSysEventFlagWait), sc_inst(),
		li(3, 4), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(11, kSysEventFlagCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult blocked = k.run(st, 256);
	EXPECT_TRUE(blocked.deadlock);
	EXPECT_FALSE(blocked.illegal);
	ASSERT_TRUE(k.signal_event_flag(1, 0x1));
	EXPECT_EQ(rdu64(mem.raw() + 0x4010), 0x1u);
	EXPECT_EQ(k.event_flag_at(0).pattern, 0u);
}
