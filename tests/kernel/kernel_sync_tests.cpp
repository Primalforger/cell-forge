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

// Writes a guest big-endian u32 at `ea`.
std::uint8_t* put32u(MemorySpace& mem, std::uint32_t ea, std::uint32_t v)
{
	put32(mem.raw() + ea, v);
	return mem.raw() + ea;
}

// Fills a big-endian sys_mutex_attribute_t at `ea`:
// protocol (+0), recursive (+4), pshared (+8), adaptive (+12).
void mutex_attr(MemorySpace& mem, std::uint32_t ea, std::uint32_t protocol, std::uint32_t recursive)
{
	put32(mem.raw() + ea, protocol);
	put32(mem.raw() + ea + 4, recursive);
	put32(mem.raw() + ea + 8, 0); // pshared
	put32(mem.raw() + ea + 12, 0); // adaptive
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

TEST(SyscallTable, SyncSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {100u, 101u, 102u, 103u, 104u, 105u, 106u, 107u, 108u, 109u, 110u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(100)->name, "sys_mutex_create");
	EXPECT_EQ(syscall_lookup(102)->name, "sys_mutex_lock");
	EXPECT_EQ(syscall_lookup(105)->name, "sys_cond_create");
	EXPECT_EQ(syscall_lookup(107)->name, "sys_cond_wait");
	EXPECT_EQ(syscall_lookup(110)->name, "sys_cond_signal_to");
}

// ---------------------------------------------------------------------------
// Dispatch-level object lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(Dispatch, MutexCreateWritesIdAndReturnsOk)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysMutexCreate);
	PpuKernel k;

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u); // first object id
	ASSERT_EQ(k.mutex_count(), 1u);
	EXPECT_TRUE(k.mutex_at(0).alive);
	EXPECT_EQ(k.mutex_at(0).id, 1u);
}

TEST(Dispatch, MutexCreateRejectsBadAttribute)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, 0x9, kSyncNotRecursive); // protocol 9 invalid
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysMutexCreate);
	PpuKernel k;

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEinval);
	EXPECT_EQ(k.mutex_count(), 0u);

	MemorySpace mem2;
	mutex_attr(mem2, 0x1000, kSyncProtocolFifo, 0x7); // recursive 7 invalid
	PpuState st2{mem2};
	st2.gpr[3] = 0x2000;
	st2.gpr[4] = 0x1000;
	setup_syscall(st2, kSysMutexCreate);

	PpuKernel k2;
	ASSERT_TRUE(k2.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellEinval);
	EXPECT_EQ(k2.mutex_count(), 0u);
}

TEST(Dispatch, MutexCreateBadPointerFaults)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0; // null attribute
	setup_syscall(st, kSysMutexCreate);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEfault);
	EXPECT_EQ(k.mutex_count(), 0u);
}

TEST(Dispatch, MutexDestroyById)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	PpuState st{mem};
	PpuKernel k;
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysMutexCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	ASSERT_EQ(k.mutex_count(), 1u);

	PpuState st2{mem};
	st2.gpr[3] = 1;
	setup_syscall(st2, kSysMutexDestroy);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellOk);
	EXPECT_FALSE(k.mutex_at(0).alive);
}

TEST(Dispatch, MutexDestroyUnknownFaults)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	st.gpr[3] = 999;
	setup_syscall(st, kSysMutexDestroy);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEsrch);
}

TEST(Dispatch, CondCreateRequiresLiveMutex)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	st.gpr[3] = 0x2008;
	st.gpr[4] = 999; // no such mutex
	st.gpr[5] = 0x1010;
	setup_syscall(st, kSysCondCreate);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEsrch);
	EXPECT_EQ(k.cond_count(), 0u);
}

TEST(Dispatch, CondCreateBindsToMutex)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	PpuState st{mem};
	PpuKernel k;
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysMutexCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	ASSERT_EQ(k.mutex_count(), 1u);

	PpuState st2{mem};
	st2.gpr[3] = 0x2008;
	st2.gpr[4] = 1; // mutex id from above
	st2.gpr[5] = 0x1010;
	setup_syscall(st2, kSysCondCreate);

	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2008), 2u);
	ASSERT_EQ(k.cond_count(), 1u);
	EXPECT_TRUE(k.cond_at(0).alive);
	EXPECT_EQ(k.cond_at(0).id, 2u);
	EXPECT_EQ(k.cond_at(0).mutex_id, 1u);
	EXPECT_EQ(k.mutex_at(0).cond_count, 1u); // mutex bound by the cond
}

// ---------------------------------------------------------------------------
// Mutex behavior (kernel-driven scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRun, MutexLockUnlockDestroyRoundtrip)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	program(mem, 0x100, {
		li(5, 0x1000),                        // accumulator = 0x1000
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		add(5, 5, 3),                          // + create rc (0)
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		add(5, 5, 3),                          // + lock rc (0)
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(),
		add(5, 5, 3),                          // + unlock rc (0)
		lwz(3, 0, 0x2000), li(11, kSysMutexDestroy), sc_inst(),
		add(5, 5, 3),                          // + destroy rc (0)
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited) << "halted=" << r.halted << " deadlock=" << r.deadlock
	                      << " unhandled=" << r.unhandled_syscall << " illegal=" << r.illegal
	                      << " steps=" << r.steps << " syscall_id=" << r.syscall_id << " exit=" << r.exit_code;
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 0x1000);
	EXPECT_EQ(r.steps, 21u);
}

TEST(SyncRun, NonRecursiveSelfLockFaultsEdeadlk)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	program(mem, 0x100, {
		li(5, 0x2000),
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		add(5, 5, 3),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		add(5, 5, 3),                          // first lock ok (0)
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		add(5, 5, 3),                          // + EDEADLK
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x2000u + kCellEdeadlk));
	EXPECT_EQ(r.steps, 17u);
}

TEST(SyncRun, RecursiveMutexCountsHolds)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncRecursive);
	program(mem, 0x100, {
		li(5, 0x3000),
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		add(5, 5, 3),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(11, kSysMutexDestroy), sc_inst(), add(5, 5, 3),
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0x3000);
	EXPECT_EQ(r.steps, 29u);
}

TEST(SyncRun, MutexDestroyWhileStillHeldFaultsEbusy)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncRecursive);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(), // depth 2
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(), // depth 1: still held
		lwz(3, 0, 0x2000), li(11, kSysMutexDestroy), sc_inst(), // EBUSY
		li(5, 0x4000), add(3, 3, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x4000u + kCellEbusy));
	EXPECT_EQ(r.steps, 20u);
}

TEST(SyncRun, MutexDestroyWithCondFaultsEperm)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexDestroy), sc_inst(), // EPERM: cond bound
		li(5, 0x4500), add(3, 3, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x4500u + kCellEperm));
	EXPECT_EQ(r.steps, 16u);
}

TEST(SyncRun, TrylockOwnedByAnotherReturnsEbusy)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	// Child (prio 90): trylock the mutex the root already holds -> CELL_EBUSY.
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexTrylock), sc_inst(),
		li(5, 0x5000), add(3, 3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(), // root holds it
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x5000u + kCellEbusy));
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 0x5000u + kCellEbusy); // joined child value
	EXPECT_EQ(r.steps, 30u);
}

TEST(SyncRun, MutexBlocksUntilUnlockHandsOff)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	// Child blocks in sys_mutex_lock while root holds the mutex; the root's
	// unlock transfers ownership to (and wakes) the child.
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		li(3, 0x21), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child locks and blocks
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(), // hands off
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x21);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 0x21u);
	EXPECT_TRUE(k.thread_at(1).exited);
	EXPECT_EQ(r.steps, 34u);
}

// ---------------------------------------------------------------------------
// Condition variable behavior
// ---------------------------------------------------------------------------

TEST(SyncRun, CondWaitSignalHandsMutexBackAndForth)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	// Child: lock, wait on cond (releasing the mutex), then exit 7 once it
	// has re-acquired. Root: unlock so the child can wait, then signal.
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(),
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child locks; blocks on it
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(), // child owns now
		li(11, kSysPpuThreadYield), sc_inst(), // child waits (releases)
		lwz(3, 0, 0x2008), li(11, kSysCondSignal), sc_inst(), // wake child
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 7);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 7u);
	EXPECT_EQ(r.steps, 47u);
}

TEST(SyncRun, CondDestroyWithWaiterFaultsEbusy)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	// Child waits on the cond (root owns the released mutex thread-wise).
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(),
		li(3, 1), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child locks? no: blocks on root's hold
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(), // child owns
		li(11, kSysPpuThreadYield), sc_inst(), // child waits → cond waiter
		lwz(3, 0, 0x2008), li(11, kSysCondDestroy), sc_inst(), // EBUSY
		li(5, 0x6000), add(3, 3, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x6000u + kCellEbusy));
	EXPECT_EQ(r.steps, 41u);
}

TEST(SyncRun, CondDestroyAfterHandoffSucceeds)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(),
		li(3, 3), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondSignal), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondDestroy), sc_inst(), // OK: no waiters
		li(5, 0x6500), add(3, 3, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x6500);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 3u);
	EXPECT_EQ(r.steps, 54u);
}

TEST(SyncRun, CondSignalAllWakesAllWaitersSerially)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	// Two equal-priority children both lock/wait; signal_all wakes both, but
	// the mutex hands off serially (B queues while A owns). Both exit.
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(),
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x600, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(),
		li(3, 6), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(3, 0x3010), li(4, 0x600), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A locks+waits, B locks+waits
		lwz(3, 0, 0x2008), li(11, kSysCondSignalAll), sc_inst(), // wake both
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3010), li(4, 0x3018), li(11, kSysPpuThreadJoin), sc_inst(),
		li(6, 0x7000), ld(5, 0, 0x3008), add(6, 6, 5), ld(5, 0, 0x3018), add(6, 6, 5),
		add(3, 6, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x7000 + 5 + 6);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 5u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3018), 6u);
	EXPECT_EQ(r.steps, 72u);
}

TEST(SyncRun, CondSignalToWakesOnlyTargetedThread)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	// Both children wait; signal_to must wake exactly thread B. If A were
	// woken instead, B would stay blocked forever and root's join B would
	// deadlock.
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(),
		li(3, 4), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x600, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(),
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(3, 0x3010), li(4, 0x600), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A locks+waits, B locks+waits
		lwz(3, 0, 0x2008), ld(4, 0, 0x3010), li(11, kSysCondSignalTo), sc_inst(), // B only
		ld(3, 0, 0x3010), li(4, 0x3018), li(11, kSysPpuThreadJoin), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondSignal), sc_inst(), // now A
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(6, 0x7100), ld(5, 0, 0x3018), add(6, 6, 5), ld(5, 0, 0x3008), add(6, 6, 5),
		add(3, 6, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x7100 + 5 + 4);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 4u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3018), 5u);
	EXPECT_EQ(r.steps, 76u);
}

TEST(SyncRun, CondSignalToUnknownThreadFaultsEsrch)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		lwz(3, 0, 0x2008), li(4, 999), li(11, kSysCondSignalTo), sc_inst(), // no such thread
		li(5, 0x6800), add(3, 3, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x6800u + kCellEsrch));
	EXPECT_EQ(r.steps, 17u);
}

TEST(SyncRun, CondWaitWithoutOwningMutexFaultsEperm)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x2008), lwz(4, 0, 0x2000), li(5, 0x1010), li(11, kSysCondCreate), sc_inst(),
		lwz(3, 0, 0x2008), li(11, kSysCondWait), sc_inst(), // root does not own the mutex
		li(5, 0x6900), add(3, 3, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x6900u + kCellEperm));
	EXPECT_EQ(r.steps, 16u);
}

TEST(SyncRun, UnlockByNonOwnerFaultsEperm)
{
	MemorySpace mem;
	mutex_attr(mem, 0x1000, kSyncProtocolFifo, kSyncNotRecursive);
	// Child locks and exits (leaving the mutex held); root's unlock is not
	// the owner's, so CELL_EPERM.
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysMutexLock), sc_inst(),
		li(3, 1), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(11, kSysMutexCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child locks, then exits holding it
		lwz(3, 0, 0x2000), li(11, kSysMutexUnlock), sc_inst(), // EPERM
		li(5, 0x6A00), add(3, 3, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x6A00u + kCellEperm));
	EXPECT_EQ(r.steps, 28u);
}