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

// Fills a big-endian sys_rwlock_attribute_t at `ea`:
// protocol (+0), pshared (+4), ipc_key (+8), flags (+12).
void rw_attr(MemorySpace& mem, std::uint32_t ea, std::uint32_t protocol)
{
	put32(mem.raw() + ea, protocol);
	put32(mem.raw() + ea + 4, 0); // pshared
	put32(mem.raw() + ea + 8, 0); // ipc_key
	put32(mem.raw() + ea + 12, 0); // flags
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

TEST(SyscallTable, RwlockSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {120u, 121u, 122u, 123u, 124u, 125u, 126u, 127u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(120)->name, "sys_rwlock_create");
	EXPECT_EQ(syscall_lookup(122)->name, "sys_rwlock_rlock");
	EXPECT_EQ(syscall_lookup(125)->name, "sys_rwlock_wlock");
	EXPECT_EQ(syscall_lookup(127)->name, "sys_rwlock_wunlock");
}

// ---------------------------------------------------------------------------
// Dispatch-level object lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchRwlock, CreateWritesIdAndReturnsOk)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysRwlockCreate);
	PpuKernel k;

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u); // first object id
	ASSERT_EQ(k.rwlock_count(), 1u);
	EXPECT_TRUE(k.rwlock_at(0).alive);
	EXPECT_EQ(k.rwlock_at(0).id, 1u);
}

TEST(DispatchRwlock, CreateRejectsBadProtocolOrPointer)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolPriorityInherit); // invalid for rwlocks
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysRwlockCreate);
	PpuKernel k;

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEinval);
	EXPECT_EQ(k.rwlock_count(), 0u);

	MemorySpace mem2;
	rw_attr(mem2, 0x1000, kSyncProtocolFifo);
	PpuState st2{mem2};
	st2.gpr[3] = 0; // null id pointer
	st2.gpr[4] = 0x1000;
	setup_syscall(st2, kSysRwlockCreate);

	PpuKernel k2;
	ASSERT_TRUE(k2.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellEfault);
	EXPECT_EQ(k2.rwlock_count(), 0u);
}

TEST(DispatchRwlock, DestroyById)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysRwlockCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	ASSERT_EQ(k.rwlock_count(), 1u);

	PpuState st2{mem};
	st2.gpr[3] = 1;
	setup_syscall(st2, kSysRwlockDestroy);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellOk);
	EXPECT_FALSE(k.rwlock_at(0).alive);
}

TEST(DispatchRwlock, DestroyUnknownFaults)
{
	MemorySpace mem;
	PpuState st{mem};
	st.gpr[3] = 999;
	setup_syscall(st, kSysRwlockDestroy);
	PpuKernel k;

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEsrch);
}

TEST(DispatchRwlock, TryrlockAndRunlockSemantics)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysRwlockCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	ASSERT_EQ(k.rwlock_count(), 1u);

	// Two readers share the lock.
	PpuState st2{mem};
	st2.gpr[3] = 1;
	setup_syscall(st2, kSysRwlockTryrlock);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellOk);
	EXPECT_EQ(k.rwlock_at(0).readers, 1);

	PpuState st3{mem};
	st3.gpr[3] = 1;
	setup_syscall(st3, kSysRwlockTryrlock);
	ASSERT_TRUE(k.dispatch(st3).handled);
	EXPECT_EQ(st3.gpr[3], kCellOk);
	EXPECT_EQ(k.rwlock_at(0).readers, 2);

	// Both unlock.
	PpuState st4{mem};
	st4.gpr[3] = 1;
	setup_syscall(st4, kSysRwlockRunlock);
	ASSERT_TRUE(k.dispatch(st4).handled);
	EXPECT_EQ(st4.gpr[3], kCellOk);
	EXPECT_EQ(k.rwlock_at(0).readers, 1);

	PpuState st5{mem};
	st5.gpr[3] = 1;
	setup_syscall(st5, kSysRwlockRunlock);
	ASSERT_TRUE(k.dispatch(st5).handled);
	EXPECT_EQ(st5.gpr[3], kCellOk);
	EXPECT_EQ(k.rwlock_at(0).readers, 0);
}

TEST(DispatchRwlock, RunlockWithoutReadFaultsEperm)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysRwlockCreate);
	ASSERT_TRUE(k.dispatch(st).handled);

	PpuState st2{mem};
	st2.gpr[3] = 1;
	setup_syscall(st2, kSysRwlockRunlock);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellEperm);
	EXPECT_EQ(k.rwlock_at(0).readers, 0);
}

// ---------------------------------------------------------------------------
// Run-level rwlock semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunRwlock, ReadLocksShareAndUnlock)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysRwlockCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysRwlockTryrlock), sc_inst(), // OK (1)
		lwz(3, 0, 0x2000), li(11, kSysRwlockTryrlock), sc_inst(), // OK (2)
		lwz(3, 0, 0x2000), li(11, kSysRwlockRunlock), sc_inst(), // OK (1)
		lwz(3, 0, 0x2000), li(11, kSysRwlockRunlock), sc_inst(), // OK (0)
		li(5, 0x1100), add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1100);
	EXPECT_EQ(r.steps, 20u);
}

TEST(SyncRunRwlock, WriterRelockFaultsEdeadlkThenReacquire)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysRwlockCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // OK
		lwz(3, 0, 0x2000), li(11, kSysRwlockTrywlock), sc_inst(), // EDEADLK
		li(5, 0x1200), add(5, 5, 3),                              // acc = base + EDEADLK
		lwz(3, 0, 0x2000), li(11, kSysRwlockWunlock), sc_inst(), // OK
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // OK (reacquire)
		lwz(3, 0, 0x2000), li(11, kSysRwlockWunlock), sc_inst(), // OK
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1200u + kCellEdeadlk));
	EXPECT_EQ(r.steps, 24u);
}

TEST(SyncRunRwlock, DestroyWithHeldLockFaultsBusy)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysRwlockCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // OK (held)
		lwz(3, 0, 0x2000), li(11, kSysRwlockDestroy), sc_inst(), // EBUSY
		li(5, 0x1300), add(5, 5, 3),                              // acc = base + EBUSY
		lwz(3, 0, 0x2000), li(11, kSysRwlockWunlock), sc_inst(), // OK
		lwz(3, 0, 0x2000), li(11, kSysRwlockDestroy), sc_inst(), // OK
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1300u + kCellEbusy));
	EXPECT_EQ(r.steps, 21u);
}

TEST(SyncRunRwlock, ReaderHeldBlocksTrywlockThenWriterTakes)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysRwlockRlock), sc_inst(), // OK (reader 1)
		li(11, kSysPpuThreadYield), sc_inst(),                 // let root trywlock
		lwz(3, 0, 0x2000), li(11, kSysRwlockRunlock), sc_inst(), // OK (0)
		li(3, 3), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysRwlockCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A takes the read lock
		lwz(3, 0, 0x2000), li(11, kSysRwlockTrywlock), sc_inst(), // EBUSY (reader held)
		li(5, 0x1400), add(5, 5, 3),                              // acc = base + EBUSY
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), add(5, 5, 3),                            // + A's exit value
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // OK (now free)
		lwz(3, 0, 0x2000), li(11, kSysRwlockWunlock), sc_inst(), // OK
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1400u + kCellEbusy + 3));
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 3u);
	EXPECT_EQ(r.steps, 46u);
}

TEST(SyncRunRwlock, WunlockHandsOffToQueuedWriter)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // A owns the write lock
		li(11, kSysPpuThreadYield), sc_inst(),                 // let root wlock/block
		lwz(3, 0, 0x2000), li(11, kSysRwlockWunlock), sc_inst(), // hands to root
		li(3, 6), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysRwlockCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A takes the write lock
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // blocked until A unlocks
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
	EXPECT_EQ(r.steps, 39u);
}

TEST(SyncRunRwlock, WunlockWakesAllQueuedReaders)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // A owns the write lock
		li(11, kSysPpuThreadYield), sc_inst(),                 // let root rlock/block
		lwz(3, 0, 0x2000), li(11, kSysRwlockWunlock), sc_inst(), // wakes queued readers
		li(3, 8), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysRwlockCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A takes the write lock
		lwz(3, 0, 0x2000), li(11, kSysRwlockRlock), sc_inst(), // blocked until A unlocks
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
	EXPECT_EQ(r.exit_code, 0x1600 + 8);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 8u);
	EXPECT_EQ(r.steps, 39u);
}

TEST(SyncRunRwlock, ReaderReleaseHandsOffToQueuedWriter)
{
	MemorySpace mem;
	rw_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysRwlockRlock), sc_inst(), // A holds a read lock
		li(11, kSysPpuThreadYield), sc_inst(),                 // let root wlock/block
		lwz(3, 0, 0x2000), li(11, kSysRwlockRunlock), sc_inst(), // hands lock to queued writer
		li(3, 9), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysRwlockCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 100), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A takes the read lock
		lwz(3, 0, 0x2000), li(11, kSysRwlockWlock), sc_inst(), // blocked until A releases
		lwz(3, 0, 0x2000), li(11, kSysRwlockWunlock), sc_inst(), // root owns it now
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
	EXPECT_EQ(r.exit_code, 0x1700 + 9);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 9u);
	EXPECT_EQ(r.steps, 42u);
}