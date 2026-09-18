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

std::uint32_t add(std::uint32_t rt, std::uint32_t ra, std::uint32_t rb)
{
	return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (266u << 1);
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

TEST(SyscallTable, LwmutexSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {95u, 96u, 97u, 98u, 99u, 117u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(95)->name, "_sys_lwmutex_create");
	EXPECT_EQ(syscall_lookup(97)->name, "_sys_lwmutex_lock");
	EXPECT_EQ(syscall_lookup(117)->name, "_sys_lwmutex_unlock2");
}

// ---------------------------------------------------------------------------
// Dispatch-level object lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchLwmutex, CreateWritesIdAndName)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2000;              // id out
	st.gpr[4] = kSyncProtocolFifo;   // protocol
	st.gpr[5] = 0x1000;              // control block (not dereferenced)
	st.gpr[6] = static_cast<u32>(-1); // has_name < 0: name used
	st.gpr[7] = 0x0102030405060708ull;
	setup_syscall(st, kSysLwmutexCreate);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellOk);
	ASSERT_EQ(k.lwmutex_count(), 1u);
	EXPECT_TRUE(k.lwmutex_at(0).alive);
	EXPECT_EQ(k.lwmutex_at(0).id, 1u);
	EXPECT_EQ(k.lwmutex_at(0).protocol, kSyncProtocolFifo);
	EXPECT_EQ(k.lwmutex_at(0).name, 0x0102030405060708ull);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);
	EXPECT_FALSE(k.lwmutex_at(0).ebusy_pending);

	// has_name >= 0 zeroes the name, and RETRY is an accepted protocol.
	PpuState st2{mem};
	st2.gpr[3] = 0x2010;
	st2.gpr[4] = kSyncProtocolRetry;
	st2.gpr[5] = 0x1000;
	st2.gpr[6] = 0;
	st2.gpr[7] = 0xAA;
	setup_syscall(st2, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellOk);
	ASSERT_EQ(k.lwmutex_count(), 2u);
	EXPECT_EQ(k.lwmutex_at(1).name, 0u);
	EXPECT_EQ(k.lwmutex_at(1).protocol, kSyncProtocolRetry);
}

TEST(DispatchLwmutex, CreateRejectsBadProtocolOrPointer)
{
	// priority-inherit is not valid for lwmutex
	{
		MemorySpace mem;
		PpuKernel k;
		PpuState st{mem};
		st.gpr[3] = 0x2000;
		st.gpr[4] = kSyncProtocolPriorityInherit;
		st.gpr[5] = 0x1000;
		setup_syscall(st, kSysLwmutexCreate);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEinval);
		EXPECT_EQ(k.lwmutex_count(), 0u);
	}
	// null id pointer
	{
		MemorySpace mem;
		PpuKernel k;
		PpuState st{mem};
		st.gpr[3] = 0;
		st.gpr[4] = kSyncProtocolFifo;
		st.gpr[5] = 0x1000;
		setup_syscall(st, kSysLwmutexCreate);
		ASSERT_TRUE(k.dispatch(st).handled);
		EXPECT_EQ(st.gpr[3], kCellEfault);
		EXPECT_EQ(k.lwmutex_count(), 0u);
	}
}

TEST(DispatchLwmutex, DestroyById)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = kSyncProtocolFifo;
	create.gpr[5] = 0x1000;
	setup_syscall(create, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(create).handled);
	ASSERT_EQ(k.lwmutex_count(), 1u);

	PpuState unknown{mem};
	unknown.gpr[3] = 999;
	setup_syscall(unknown, kSysLwmutexDestroy);
	ASSERT_TRUE(k.dispatch(unknown).handled);
	EXPECT_EQ(unknown.gpr[3], kCellEsrch);

	PpuState del{mem};
	del.gpr[3] = 1;
	setup_syscall(del, kSysLwmutexDestroy);
	ASSERT_TRUE(k.dispatch(del).handled);
	EXPECT_EQ(del.gpr[3], kCellOk);
	EXPECT_FALSE(k.lwmutex_at(0).alive);
}

TEST(DispatchLwmutex, TrylockAndUnlockOwnerState)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = kSyncProtocolFifo;
	create.gpr[5] = 0x1000;
	setup_syscall(create, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(create).handled);

	// Free lock: trylock succeeds and records the caller (thread 0).
	PpuState t1{mem};
	t1.gpr[3] = 1;
	setup_syscall(t1, kSysLwmutexTrylock);
	ASSERT_TRUE(k.dispatch(t1).handled);
	EXPECT_EQ(t1.gpr[3], kCellOk);
	EXPECT_EQ(k.lwmutex_at(0).owner, 0);

	// Held: trylock now reports EBUSY.
	PpuState t2{mem};
	t2.gpr[3] = 1;
	setup_syscall(t2, kSysLwmutexTrylock);
	ASSERT_TRUE(k.dispatch(t2).handled);
	EXPECT_EQ(t2.gpr[3], kCellEbusy);

	// Unlock clears the owner (RPCS3 performs no ownership check).
	PpuState u1{mem};
	u1.gpr[3] = 1;
	setup_syscall(u1, kSysLwmutexUnlock);
	ASSERT_TRUE(k.dispatch(u1).handled);
	EXPECT_EQ(u1.gpr[3], kCellOk);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);

	// Locking again succeeds.
	PpuState t3{mem};
	t3.gpr[3] = 1;
	setup_syscall(t3, kSysLwmutexTrylock);
	ASSERT_TRUE(k.dispatch(t3).handled);
	EXPECT_EQ(t3.gpr[3], kCellOk);
	EXPECT_EQ(k.lwmutex_at(0).owner, 0);

	// Unlocking an already-free lock is a no-op success.
	PpuState u2{mem};
	u2.gpr[3] = 1;
	setup_syscall(u2, kSysLwmutexUnlock);
	ASSERT_TRUE(k.dispatch(u2).handled);
	EXPECT_EQ(u2.gpr[3], kCellOk);
	PpuState u3{mem};
	u3.gpr[3] = 1;
	setup_syscall(u3, kSysLwmutexUnlock);
	ASSERT_TRUE(k.dispatch(u3).handled);
	EXPECT_EQ(u3.gpr[3], kCellOk);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);
}

TEST(DispatchLwmutex, Unlock2SetsPendingEbusy)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = kSyncProtocolFifo;
	create.gpr[5] = 0x1000;
	setup_syscall(create, kSysLwmutexCreate);
	ASSERT_TRUE(k.dispatch(create).handled);

	// unlock2 with no waiters leaves the shutdown bit pending.
	PpuState u{mem};
	u.gpr[3] = 1;
	setup_syscall(u, kSysLwmutexUnlock2);
	ASSERT_TRUE(k.dispatch(u).handled);
	EXPECT_EQ(u.gpr[3], kCellOk);
	EXPECT_TRUE(k.lwmutex_at(0).ebusy_pending);

	// trylock honors the pending EBUSY (RPCS3 checks only the free bit).
	PpuState t{mem};
	t.gpr[3] = 1;
	setup_syscall(t, kSysLwmutexTrylock);
	ASSERT_TRUE(k.dispatch(t).handled);
	EXPECT_EQ(t.gpr[3], kCellEbusy);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);

	// A plain unlock clears the shutdown bit again.
	PpuState u2{mem};
	u2.gpr[3] = 1;
	setup_syscall(u2, kSysLwmutexUnlock);
	ASSERT_TRUE(k.dispatch(u2).handled);
	EXPECT_FALSE(k.lwmutex_at(0).ebusy_pending);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);
}

// ---------------------------------------------------------------------------
// Run-level lwmutex semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunLwmutex, UnlockHandsOffToQueuedWaiter)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(), // A owns the lock
		li(11, kSysPpuThreadYield), sc_inst(),                 // let root block on lock
		lwz(3, 0, 0x2000), li(11, kSysLwmutexUnlock), sc_inst(), // hand off to root
		li(3, 6), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),                  // A takes the lock
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(),  // blocked until A unlocks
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
	EXPECT_EQ(r.exit_code, 0x1500 + 6);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 6u);
	EXPECT_EQ(r.steps, 42u);
}

TEST(SyncRunLwmutex, Unlock2HandoffReturnsEbusy)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(), // A owns the lock
		li(11, kSysPpuThreadYield), sc_inst(),                 // let root block on lock
		lwz(3, 0, 0x2000), li(11, kSysLwmutexUnlock2), sc_inst(), // hand off with EBUSY
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),                  // A takes the lock
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(),  // wakes with CELL_EBUSY
		std_inst(3, 0, 0x3010),                                 // record the acquisition status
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
	EXPECT_EQ(r.exit_code, 0x1600 + 7);
	EXPECT_EQ(rdu64(mem.raw() + 0x3010), static_cast<std::uint64_t>(kCellEbusy));
	EXPECT_EQ(r.steps, 43u);
}

TEST(SyncRunLwmutex, DestroyBusyWithQueuedWaiter)
{
	MemorySpace mem;
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(), // blocks until root releases
		li(3, 4), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(), // root owns
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),                  // A queues on the lock
		lwz(3, 0, 0x2000), li(11, kSysLwmutexDestroy), sc_inst(), // EBUSY: waiter present
		li(5, 0x1700), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(11, kSysLwmutexUnlock), sc_inst(), // hand off to A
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
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1700u + kCellEbusy + 4));
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 4u);
	EXPECT_EQ(r.steps, 44u);
}

TEST(SyncRunLwmutex, PendingEbusyAcquireReportsBusy)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kSyncProtocolFifo), li(5, 0x1000), li(6, -1), li(7, 0x100),
		li(11, kSysLwmutexCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysLwmutexUnlock2), sc_inst(), // leaves EBUSY pending
		lwz(3, 0, 0x2000), li(11, kSysLwmutexLock), sc_inst(),   // acquires but reports EBUSY
		std_inst(3, 0, 0x3010),
		ld(3, 0, 0x3010), li(11, kSysPpuThreadExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited || r.halted);
	EXPECT_FALSE(r.illegal);
	ASSERT_EQ(k.lwmutex_count(), 1u);
	EXPECT_EQ(k.lwmutex_at(0).owner, 0);          // lock was acquired anyway
	EXPECT_FALSE(k.lwmutex_at(0).ebusy_pending);  // pending flag consumed
	EXPECT_EQ(rdu64(mem.raw() + 0x3010), static_cast<std::uint64_t>(kCellEbusy));
}
