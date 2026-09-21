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

// std rs, ds(ra) (DS-form store of the lower 64 bits of `rs`).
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
	return 17u << 26; // lev = 0
}

void put32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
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

std::uint32_t rd32(const std::uint8_t* p)
{
	return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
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

TEST(SyscallTable, LwcondSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {111u, 112u, 113u, 115u, 116u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(111)->name, "_sys_lwcond_create");
	EXPECT_EQ(syscall_lookup(112)->name, "_sys_lwcond_destroy");
	EXPECT_EQ(syscall_lookup(113)->name, "_sys_lwcond_queue_wait");
	EXPECT_EQ(syscall_lookup(115)->name, "_sys_lwcond_signal");
	EXPECT_EQ(syscall_lookup(116)->name, "_sys_lwcond_signal_all");
}

// ---------------------------------------------------------------------------
// Dispatch-level object lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchLwcond, CreateBindsLwmutexIdAndRejectsBadArgs)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState lwmutex{mem};
	lwmutex.gpr[3] = 0x2000;
	lwmutex.gpr[4] = kSyncProtocolFifo;
	lwmutex.gpr[5] = 0x1000;
	setup_syscall(lwmutex, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(lwmutex).handled);
	ASSERT_EQ(k.lwmutex_count(), 1u);

	PpuState st{mem};
	st.gpr[3] = 0x2010; // lwcond id out
	st.gpr[4] = 1;      // the lwmutex id value
	st.gpr[5] = 0x1000; // control block (not dereferenced)
	st.gpr[6] = 0;      // name
	setup_syscall(st, kSysLwcondCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellOk);
	ASSERT_EQ(k.lwcond_count(), 1u);
	EXPECT_TRUE(k.lwcond_at(0).alive);
	EXPECT_EQ(k.lwcond_at(0).id, 2u);
	EXPECT_EQ(k.lwcond_at(0).lwmutex_id, 1u);
	EXPECT_TRUE(k.lwcond_at(0).waiters.empty());
	EXPECT_EQ(rd32(mem.raw() + 0x2010), 2u);

	// Unknown lwmutex is ESRCH.
	PpuState bad{mem};
	bad.gpr[3] = 0x2020;
	bad.gpr[4] = 999;
	bad.gpr[5] = 0x1000;
	setup_syscall(bad, kSysLwcondCreate);
	ASSERT_TRUE(k.dispatch(bad).handled);
	EXPECT_EQ(bad.gpr[3], kCellEsrch);
	EXPECT_EQ(k.lwcond_count(), 1u);

	// Null id pointer is EFAULT.
	PpuState null_ptr{mem};
	null_ptr.gpr[3] = 0;
	null_ptr.gpr[4] = 1;
	setup_syscall(null_ptr, kSysLwcondCreate);
	ASSERT_TRUE(k.dispatch(null_ptr).handled);
	EXPECT_EQ(null_ptr.gpr[3], kCellEfault);
	EXPECT_EQ(k.lwcond_count(), 1u);
}

TEST(DispatchLwcond, DestroyById)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState lwmutex{mem};
	lwmutex.gpr[3] = 0x2000;
	lwmutex.gpr[4] = kSyncProtocolFifo;
	lwmutex.gpr[5] = 0x1000;
	setup_syscall(lwmutex, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(lwmutex).handled);

	PpuState create{mem};
	create.gpr[3] = 0x2010;
	create.gpr[4] = 1;
	setup_syscall(create, kSysLwcondCreate);
	ASSERT_TRUE(k.dispatch(create).handled);
	ASSERT_EQ(k.lwcond_count(), 1u);

	PpuState unknown{mem};
	unknown.gpr[3] = 999;
	setup_syscall(unknown, kSysLwcondDestroy);
	ASSERT_TRUE(k.dispatch(unknown).handled);
	EXPECT_EQ(unknown.gpr[3], kCellEsrch);

	PpuState del{mem};
	del.gpr[3] = 2;
	setup_syscall(del, kSysLwcondDestroy);
	ASSERT_TRUE(k.dispatch(del).handled);
	EXPECT_EQ(del.gpr[3], kCellOk);
	EXPECT_FALSE(k.lwcond_at(0).alive);
}

TEST(DispatchLwcond, QueueWaitParksThenDestroyEbusy)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState lwmutex{mem};
	lwmutex.gpr[3] = 0x2000;
	lwmutex.gpr[4] = kSyncProtocolFifo;
	lwmutex.gpr[5] = 0x1000;
	setup_syscall(lwmutex, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(lwmutex).handled);

	PpuState create{mem};
	create.gpr[3] = 0x2010;
	create.gpr[4] = 1;
	setup_syscall(create, kSysLwcondCreate);
	ASSERT_TRUE(k.dispatch(create).handled);

	// Lock so queue_wait has an owner to release.
	PpuState lock{mem};
	lock.gpr[3] = 1;
	setup_syscall(lock, kSysLwmutexTrylock);
	ASSERT_TRUE(k.dispatch(lock).handled);
	ASSERT_EQ(k.lwmutex_at(0).owner, 0);

	// queue_wait parks the caller and releases the lwmutex.
	PpuState wait{mem};
	wait.gpr[3] = 2; // lwcond id
	wait.gpr[4] = 1; // lwmutex id
	wait.gpr[5] = 0; // timeout
	setup_syscall(wait, kSysLwcondQueueWait);
	const DispatchOutcome outcome = k.dispatch(wait);
	ASSERT_TRUE(outcome.handled);
	ASSERT_EQ(outcome.result, DispatchResult::Blocked);
	ASSERT_EQ(k.lwcond_at(0).waiters.size(), 1u);
	EXPECT_EQ(k.lwcond_at(0).waiters[0], 0u);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);

	// A parked waiter makes destroy busy.
	PpuState del{mem};
	del.gpr[3] = 2;
	setup_syscall(del, kSysLwcondDestroy);
	ASSERT_TRUE(k.dispatch(del).handled);
	EXPECT_EQ(del.gpr[3], kCellEbusy);
	EXPECT_TRUE(k.lwcond_at(0).alive);

	// queue_wait with a missing lwcond/lwmutex is ESRCH.
	PpuState bad_cond{mem};
	bad_cond.gpr[3] = 999;
	bad_cond.gpr[4] = 1;
	setup_syscall(bad_cond, kSysLwcondQueueWait);
	ASSERT_TRUE(k.dispatch(bad_cond).handled);
	EXPECT_EQ(bad_cond.gpr[3], kCellEsrch);

	PpuState bad_mutex{mem};
	bad_mutex.gpr[3] = 2;
	bad_mutex.gpr[4] = 999;
	setup_syscall(bad_mutex, kSysLwcondQueueWait);
	ASSERT_TRUE(k.dispatch(bad_mutex).handled);
	EXPECT_EQ(bad_mutex.gpr[3], kCellEsrch);
}

TEST(DispatchLwcond, SignalNoWaiterModeReturns)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState lwmutex{mem};
	lwmutex.gpr[3] = 0x2000;
	lwmutex.gpr[4] = kSyncProtocolFifo;
	lwmutex.gpr[5] = 0x1000;
	setup_syscall(lwmutex, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(lwmutex).handled);

	PpuState create{mem};
	create.gpr[3] = 0x2010;
	create.gpr[4] = 1;
	setup_syscall(create, kSysLwcondCreate);
	ASSERT_TRUE(k.dispatch(create).handled);

	// Head selection with nobody waiting: mode 1 EPERM, mode 2 OK, mode 3 ENOENT.
	{
		PpuState s1{mem};
		s1.gpr[3] = 2;
		s1.gpr[4] = 1;
		s1.gpr[5] = static_cast<u32>(kSyncNoThread);
		s1.gpr[6] = 1;
		setup_syscall(s1, kSysLwcondSignal);
		ASSERT_TRUE(k.dispatch(s1).handled);
		EXPECT_EQ(s1.gpr[3], kCellEperm);
	}
	{
		PpuState s2{mem};
		s2.gpr[3] = 2;
		s2.gpr[4] = 1;
		s2.gpr[5] = static_cast<u32>(kSyncNoThread);
		s2.gpr[6] = 2;
		setup_syscall(s2, kSysLwcondSignal);
		ASSERT_TRUE(k.dispatch(s2).handled);
		EXPECT_EQ(s2.gpr[3], kCellOk);
	}
	{
		PpuState s3{mem};
		s3.gpr[3] = 2;
		s3.gpr[4] = 1;
		s3.gpr[5] = static_cast<u32>(kSyncNoThread);
		s3.gpr[6] = 3;
		setup_syscall(s3, kSysLwcondSignal);
		ASSERT_TRUE(k.dispatch(s3).handled);
		EXPECT_EQ(s3.gpr[3], kCellEnoent);
	}

	// A targeted id whose thread does not exist is ESRCH.
	{
		PpuState s{mem};
		s.gpr[3] = 2;
		s.gpr[4] = 1;
		s.gpr[5] = 999;
		s.gpr[6] = 1;
		setup_syscall(s, kSysLwcondSignal);
		ASSERT_TRUE(k.dispatch(s).handled);
		EXPECT_EQ(s.gpr[3], kCellEsrch);
	}

	// Invalid modes and a missing lwmutex (mode != 2) are rejected; mode 2 does
	// not trust the lwmutex id at all (RPCS3).
	{
		PpuState s0{mem};
		s0.gpr[3] = 2;
		s0.gpr[4] = 1;
		s0.gpr[5] = static_cast<u32>(kSyncNoThread);
		s0.gpr[6] = 0;
		setup_syscall(s0, kSysLwcondSignal);
		ASSERT_TRUE(k.dispatch(s0).handled);
		EXPECT_EQ(s0.gpr[3], kCellEinval);
	}
	{
		PpuState s{mem};
		s.gpr[3] = 2;
		s.gpr[4] = 999;
		s.gpr[5] = static_cast<u32>(kSyncNoThread);
		s.gpr[6] = 1;
		setup_syscall(s, kSysLwcondSignal);
		ASSERT_TRUE(k.dispatch(s).handled);
		EXPECT_EQ(s.gpr[3], kCellEsrch);
	}
	{
		PpuState s2{mem};
		s2.gpr[3] = 2;
		s2.gpr[4] = 999;
		s2.gpr[5] = static_cast<u32>(kSyncNoThread);
		s2.gpr[6] = 2;
		setup_syscall(s2, kSysLwcondSignal);
		ASSERT_TRUE(k.dispatch(s2).handled);
		EXPECT_EQ(s2.gpr[3], kCellOk);
	}

	// signal_all only accepts modes 1..2, and requires a live lwcond.
	{
		PpuState sa{mem};
		sa.gpr[3] = 2;
		sa.gpr[4] = 1;
		sa.gpr[5] = 3;
		setup_syscall(sa, kSysLwcondSignalAll);
		ASSERT_TRUE(k.dispatch(sa).handled);
		EXPECT_EQ(sa.gpr[3], kCellEinval);
	}
	{
		PpuState sa{mem};
		sa.gpr[3] = 999;
		sa.gpr[4] = 1;
		sa.gpr[5] = 1;
		setup_syscall(sa, kSysLwcondSignalAll);
		ASSERT_TRUE(k.dispatch(sa).handled);
		EXPECT_EQ(sa.gpr[3], kCellEsrch);
	}
	{
		PpuState sa{mem};
		sa.gpr[3] = 2;
		sa.gpr[4] = 999;
		sa.gpr[5] = 1;
		setup_syscall(sa, kSysLwcondSignalAll);
		ASSERT_TRUE(k.dispatch(sa).handled);
		EXPECT_EQ(sa.gpr[3], kCellEsrch);
	}
	// mode 2 does not validate the lwmutex.
	{
		PpuState sa{mem};
		sa.gpr[3] = 2;
		sa.gpr[4] = 999;
		sa.gpr[5] = 2;
		setup_syscall(sa, kSysLwcondSignalAll);
		ASSERT_TRUE(k.dispatch(sa).handled);
		EXPECT_EQ(sa.gpr[3], kCellOk);
	}
}

// ---------------------------------------------------------------------------
// Run-level lwcond semantics (full scheduler)
// ---------------------------------------------------------------------------

// Signal mode 1 hands ownership of the released lwmutex to the FIFO waiter.
TEST(SyncRunLwcond, SignalMode1HandsOffMutex)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, 0), // queue_wait parks A
		li(11, kSysLwcondQueueWait), sc_inst(),
		std_inst(3, 0, 0x3030), // queue_wait must resume with CELL_OK as owner
		li(3, 8), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(4, 0, 0x2000), li(3, 0x2010), li(5, 0x1000), li(6, 0),
		li(11, kSysLwcondCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(), // root owns
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A parks on the cond
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, -1), li(6, 1), // mode 1: hand off
		li(11, kSysLwcondSignal), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1500), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1500 + 8);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 8u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3030), 0u); // queue_wait returned CELL_OK
	EXPECT_EQ(k.lwmutex_at(0).owner, 1);      // A still holds the handed-off lock
	EXPECT_EQ(r.steps, 52u);
}

// Signal mode 2 wakes the waiter with CELL_EBUSY and never touches the mutex.
TEST(SyncRunLwcond, SignalMode2WakesWithEbusy)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, 0),
		li(11, kSysLwcondQueueWait), sc_inst(),
		std_inst(3, 0, 0x3030), // mode-2 wake reports CELL_EBUSY
		li(3, 9), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(4, 0, 0x2000), li(3, 0x2010), li(5, 0x1000), li(6, 0),
		li(11, kSysLwcondCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A parks on the cond
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, -1), li(6, 2), // mode 2: EBUSY
		li(11, kSysLwcondSignal), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1600), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1600 + 9);
	EXPECT_EQ(rdu64(mem.raw() + 0x3030), static_cast<std::uint64_t>(kCellEbusy));
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner); // mode 2 leaves the mutex free
	EXPECT_EQ(r.steps, 49u);
}

// Signal mode 3 wakes the waiter without handing it the mutex.
TEST(SyncRunLwcond, SignalMode3WakesWithoutMutex)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, 0),
		li(11, kSysLwcondQueueWait), sc_inst(),
		std_inst(3, 0, 0x3030),
		li(3, 10), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(4, 0, 0x2000), li(3, 0x2010), li(5, 0x1000), li(6, 0),
		li(11, kSysLwcondCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A parks on the cond
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, -1), li(6, 3), // mode 3: wake only
		li(11, kSysLwcondSignal), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1700), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1700 + 10);
	EXPECT_EQ(rdu64(mem.raw() + 0x3030), 0u); // queue_wait resumed with CELL_OK
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner); // no ownership transferred
	EXPECT_EQ(r.steps, 49u);
}

// Destroy is EBUSY while waiters are parked and succeeds once they are gone.
TEST(SyncRunLwcond, DestroyEbusyUntilWaitersCleared)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, 0),
		li(11, kSysLwcondQueueWait), sc_inst(),
		std_inst(3, 0, 0x3040), // woken by mode-2 signal_all with CELL_EBUSY
		li(3, 11), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(4, 0, 0x2000), li(3, 0x2010), li(5, 0x1000), li(6, 0),
		li(11, kSysLwcondCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A parks on the cond
		lwz(3, 0, 0x2010), li(11, kSysLwcondDestroy), sc_inst(), // EBUSY: waiter parked
		std_inst(3, 0, 0x3050),
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, 2), // signal_all mode 2
		li(11, kSysLwcondSignalAll), sc_inst(),
		lwz(3, 0, 0x2010), li(11, kSysLwcondDestroy), sc_inst(), // waiters gone: OK
		std_inst(3, 0, 0x3058),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1800), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1800 + 11);
	EXPECT_EQ(rdu64(mem.raw() + 0x3050), static_cast<std::uint64_t>(kCellEbusy));
	EXPECT_EQ(rdu64(mem.raw() + 0x3058), 0u); // second destroy returns CELL_OK
	EXPECT_EQ(rdu64(mem.raw() + 0x3040), static_cast<std::uint64_t>(kCellEbusy));
	EXPECT_FALSE(k.lwcond_at(0).alive);
	EXPECT_EQ(r.steps, 56u);
}

// signal_all mode 1 returns the number of waiters and hands the mutex to one.
TEST(SyncRunLwcond, SignalAllMode1ReturnsWaiterCount)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, 0),
		li(11, kSysLwcondQueueWait), sc_inst(),
		std_inst(3, 0, 0x3060), // resumed as owner with CELL_OK
		li(3, 12), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(4, 0, 0x2000), li(3, 0x2010), li(5, 0x1000), li(6, 0),
		li(11, kSysLwcondCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A parks on the cond
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), li(5, 1), // signal_all mode 1
		li(11, kSysLwcondSignalAll), sc_inst(),
		std_inst(3, 0, 0x3068), // woken count == 1
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1900), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1900 + 12);
	EXPECT_EQ(rdu64(mem.raw() + 0x3068), 1u); // mode-1 signal_all returns the count
	EXPECT_EQ(rdu64(mem.raw() + 0x3060), 0u);
	EXPECT_EQ(k.lwmutex_at(0).owner, 1);
	EXPECT_EQ(r.steps, 49u);
}

// A targeted signal aimed at a live (but non-waiting) thread returns EPERM.
TEST(SyncRunLwcond, TargetedSignalEpermsOnNonWaiter)
{
	MemorySpace mem;
	program(mem, 0x400, {
		li(3, 13), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(4, 0, 0x2000), li(3, 0x2010), li(5, 0x1000), li(6, 0),
		li(11, kSysLwcondCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // let A run (it stays alive, not waiting)
		lwz(3, 0, 0x2010), lwz(4, 0, 0x2000), lwz(5, 0, 0x3000), li(6, 1),
		li(11, kSysLwcondSignal), sc_inst(), // targeted at A, which is not waiting
		std_inst(3, 0, 0x3070),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1a00), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1a00 + 13);
	EXPECT_EQ(rdu64(mem.raw() + 0x3070), static_cast<std::uint64_t>(kCellEperm));
	EXPECT_EQ(r.steps, 44u);
}