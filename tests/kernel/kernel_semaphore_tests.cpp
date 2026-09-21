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

// Fills a big-endian sys_semaphore_attribute_t at `ea`:
// protocol (+0), pshared (+4), ipc_key (+8), flags (+12).
void sem_attr(MemorySpace& mem, std::uint32_t ea, std::uint32_t protocol)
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

TEST(SyscallTable, SemaphoreSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {90u, 91u, 92u, 93u, 94u, 114u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(90)->name, "sys_semaphore_create");
	EXPECT_EQ(syscall_lookup(91)->name, "sys_semaphore_destroy");
	EXPECT_EQ(syscall_lookup(92)->name, "sys_semaphore_wait");
	EXPECT_EQ(syscall_lookup(93)->name, "sys_semaphore_trywait");
	EXPECT_EQ(syscall_lookup(94)->name, "sys_semaphore_post");
	EXPECT_EQ(syscall_lookup(114)->name, "sys_semaphore_get_value");
}

// ---------------------------------------------------------------------------
// Dispatch-level object lifecycle (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchSemaphore, CreateWritesIdAndReturnsOk)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[5] = 2;
	st.gpr[6] = 4;
	setup_syscall(st, kSysSemaphoreCreate);
	PpuKernel k;

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 1u); // first object id
	ASSERT_EQ(k.sema_count(), 1u);
	EXPECT_TRUE(k.sema_at(0).alive);
	EXPECT_EQ(k.sema_at(0).id, 1u);
	EXPECT_EQ(k.sema_at(0).count, 2);
	EXPECT_EQ(k.sema_at(0).max, 4);
}

TEST(DispatchSemaphore, CreateRejectsBadCounts)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	// initial > max
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[5] = 5;
	st.gpr[6] = 4;
	setup_syscall(st, kSysSemaphoreCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEinval);
	EXPECT_EQ(k.sema_count(), 0u);

	// negative initial
	PpuState st2{mem};
	st2.gpr[3] = 0x2000;
	st2.gpr[4] = 0x1000;
	st2.gpr[5] = static_cast<std::int32_t>(-1);
	st2.gpr[6] = 4;
	setup_syscall(st2, kSysSemaphoreCreate);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellEinval);
	EXPECT_EQ(k.sema_count(), 0u);

	// max <= 0
	PpuState st3{mem};
	st3.gpr[3] = 0x2000;
	st3.gpr[4] = 0x1000;
	st3.gpr[5] = 0;
	st3.gpr[6] = 0;
	setup_syscall(st3, kSysSemaphoreCreate);
	ASSERT_TRUE(k.dispatch(st3).handled);
	EXPECT_EQ(st3.gpr[3], kCellEinval);
	EXPECT_EQ(k.sema_count(), 0u);
}

TEST(DispatchSemaphore, CreateRejectsBadProtocolOrPointer)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolPriorityInherit); // invalid for semaphores
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[5] = 0;
	st.gpr[6] = 1;
	setup_syscall(st, kSysSemaphoreCreate);
	PpuKernel k;

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEinval);
	EXPECT_EQ(k.sema_count(), 0u);

	MemorySpace mem2;
	sem_attr(mem2, 0x1000, kSyncProtocolFifo);
	PpuState st2{mem2};
	st2.gpr[3] = 0; // null id pointer
	st2.gpr[4] = 0x1000;
	st2.gpr[5] = 0;
	st2.gpr[6] = 1;
	setup_syscall(st2, kSysSemaphoreCreate);

	PpuKernel k2;
	ASSERT_TRUE(k2.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellEfault);
	EXPECT_EQ(k2.sema_count(), 0u);
}

TEST(DispatchSemaphore, GetValueWritesCount)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	PpuState create{mem};
	create.gpr[3] = 0x2000;
	create.gpr[4] = 0x1000;
	create.gpr[5] = 0; // initial count
	create.gpr[6] = 4; // max
	setup_syscall(create, kSysSemaphoreCreate);
	ASSERT_TRUE(k.dispatch(create).handled);
	ASSERT_EQ(k.sema_count(), 1u);

	PpuState get{mem};
	get.gpr[3] = 1;      // the created semaphore id
	get.gpr[4] = 0x1100;
	setup_syscall(get, kSysSemaphoreGetValue);
	ASSERT_TRUE(k.dispatch(get).handled);
	EXPECT_EQ(get.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x1100), 0u); // initial count was 0

	PpuState post{mem};
	post.gpr[3] = 1;
	post.gpr[4] = 2;
	setup_syscall(post, kSysSemaphorePost);
	ASSERT_TRUE(k.dispatch(post).handled);
	EXPECT_EQ(post.gpr[3], kCellOk);

	PpuState get2{mem};
	get2.gpr[3] = 1;
	get2.gpr[4] = 0x1100;
	setup_syscall(get2, kSysSemaphoreGetValue);
	ASSERT_TRUE(k.dispatch(get2).handled);
	EXPECT_EQ(get2.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x1100), 2u);

	// Unknown id is ESRCH; a null output pointer is EFAULT.
	PpuState unknown{mem};
	unknown.gpr[3] = 999;
	unknown.gpr[4] = 0x1100;
	setup_syscall(unknown, kSysSemaphoreGetValue);
	ASSERT_TRUE(k.dispatch(unknown).handled);
	EXPECT_EQ(unknown.gpr[3], kCellEsrch);

	PpuState bad{mem};
	bad.gpr[3] = 1;
	bad.gpr[4] = 0;
	setup_syscall(bad, kSysSemaphoreGetValue);
	ASSERT_TRUE(k.dispatch(bad).handled);
	EXPECT_EQ(bad.gpr[3], kCellEfault);
}

TEST(DispatchSemaphore, DestroyById)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[5] = 0;
	st.gpr[6] = 1;
	setup_syscall(st, kSysSemaphoreCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	ASSERT_EQ(k.sema_count(), 1u);

	PpuState st2{mem};
	st2.gpr[3] = 1;
	setup_syscall(st2, kSysSemaphoreDestroy);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellOk);
	EXPECT_FALSE(k.sema_at(0).alive);
}

TEST(DispatchSemaphore, DestroyUnknownFaults)
{
	MemorySpace mem;
	PpuState st{mem};
	st.gpr[3] = 999;
	setup_syscall(st, kSysSemaphoreDestroy);
	PpuKernel k;

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEsrch);
}

TEST(DispatchSemaphore, TrywaitSemantics)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	// Empty semaphore: trywait -> CELL_EBUSY.
	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[5] = 0;
	st.gpr[6] = 2;
	setup_syscall(st, kSysSemaphoreCreate);
	ASSERT_TRUE(k.dispatch(st).handled);
	ASSERT_EQ(k.sema_count(), 1u);

	PpuState st2{mem};
	st2.gpr[3] = 1;
	setup_syscall(st2, kSysSemaphoreTrywait);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellEbusy);
	EXPECT_EQ(k.sema_at(0).count, 0);

	// Two posts fill the semaphore, trywait consumes.
	PpuState st3{mem};
	st3.gpr[3] = 1;
	st3.gpr[4] = 2;
	setup_syscall(st3, kSysSemaphorePost);
	ASSERT_TRUE(k.dispatch(st3).handled);
	EXPECT_EQ(st3.gpr[3], kCellOk);
	EXPECT_EQ(k.sema_at(0).count, 2);

	PpuState st4{mem};
	st4.gpr[3] = 1;
	setup_syscall(st4, kSysSemaphoreTrywait);
	ASSERT_TRUE(k.dispatch(st4).handled);
	EXPECT_EQ(st4.gpr[3], kCellOk);
	EXPECT_EQ(k.sema_at(0).count, 1);
}

TEST(DispatchSemaphore, PostOverflowAndBadCountFault)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	PpuKernel k;

	PpuState st{mem};
	st.gpr[3] = 0x2000;
	st.gpr[4] = 0x1000;
	st.gpr[5] = 2;
	st.gpr[6] = 2;
	setup_syscall(st, kSysSemaphoreCreate);
	ASSERT_TRUE(k.dispatch(st).handled);

	// Posting beyond max: CELL_EBUSY, count unchanged.
	PpuState st2{mem};
	st2.gpr[3] = 1;
	st2.gpr[4] = 1;
	setup_syscall(st2, kSysSemaphorePost);
	ASSERT_TRUE(k.dispatch(st2).handled);
	EXPECT_EQ(st2.gpr[3], kCellEbusy);
	EXPECT_EQ(k.sema_at(0).count, 2);

	// Zero / negative count: CELL_EINVAL.
	PpuState st3{mem};
	st3.gpr[3] = 1;
	st3.gpr[4] = 0;
	setup_syscall(st3, kSysSemaphorePost);
	ASSERT_TRUE(k.dispatch(st3).handled);
	EXPECT_EQ(st3.gpr[3], kCellEinval);

	PpuState st4{mem};
	st4.gpr[3] = 1;
	st4.gpr[4] = static_cast<std::int32_t>(-1);
	setup_syscall(st4, kSysSemaphorePost);
	ASSERT_TRUE(k.dispatch(st4).handled);
	EXPECT_EQ(st4.gpr[3], kCellEinval);
}

TEST(SyncRunSemaphore, WaitOnEmptySemaphoreDeadlocks)
{
	// A blocking sys_semaphore_wait needs the scheduler (it registers the
	// caller as a waiter), so it is gated out of bare-state dispatch and only
	// observable through `run`. With no poster, the child blocks and the
	// scheduler detects the deadlock.
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(), // blocks forever
		li(3, 1), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(6, 1), li(11, kSysSemaphoreCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(), // waits on A forever
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	EXPECT_FALSE(r.exited);
	EXPECT_TRUE(r.deadlock);
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.steps, 22u);
}

// ---------------------------------------------------------------------------
// Run-level semaphore semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunSemaphore, WaitConsumesTokens)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 2), li(6, 2), li(11, kSysSemaphoreCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(), // 2 -> 1
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(), // 1 -> 0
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
	EXPECT_EQ(r.steps, 16u);
}

TEST(SyncRunSemaphore, PostHandsOffToWaiter)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(), // blocks on empty
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(6, 1), li(11, kSysSemaphoreCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A blocks on wait
		lwz(3, 0, 0x2000), li(4, 1), li(11, kSysSemaphorePost), sc_inst(), // wake A
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1200), ld(3, 0, 0x3008), add(5, 5, 3), add(3, 5, 0),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1200 + 7);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 7u);
	EXPECT_EQ(r.steps, 37u);
}

TEST(SyncRunSemaphore, TrywaitBusyUntilPosted)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(6, 2), li(11, kSysSemaphoreCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreTrywait), sc_inst(), // EBUSY (empty)
		li(5, 0x1300), add(5, 5, 3),                                 // acc = base + EBUSY
		lwz(3, 0, 0x2000), li(4, 2), li(11, kSysSemaphorePost), sc_inst(), // 2
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreTrywait), sc_inst(), // 2 -> 1
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreTrywait), sc_inst(), // 1 -> 0
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreTrywait), sc_inst(), // EBUSY (empty again)
		add(5, 5, 3), add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1300u + 2 * kCellEbusy));
	EXPECT_EQ(r.steps, 28u);
}

TEST(SyncRunSemaphore, PostOverflowFaultsBusy)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 1), li(6, 2), li(11, kSysSemaphoreCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(), // 1 -> 0
		lwz(3, 0, 0x2000), li(4, 1), li(11, kSysSemaphorePost), sc_inst(), // 0 -> 1
		lwz(3, 0, 0x2000), li(4, 1), li(11, kSysSemaphorePost), sc_inst(), // 1 -> 2
		lwz(3, 0, 0x2000), li(4, 1), li(11, kSysSemaphorePost), sc_inst(), // EBUSY
		li(5, 0x1400), add(5, 5, 3), add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1400u + kCellEbusy));
	EXPECT_EQ(r.steps, 26u);
}

TEST(SyncRunSemaphore, DestroyWithWaiterEbusyThenSucceeds)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, {
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(), // blocks on empty
		li(3, 3), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(6, 1), li(11, kSysSemaphoreCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A blocks on wait
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreDestroy), sc_inst(), // EBUSY (waiter)
		li(5, 0x1500), add(5, 5, 3),
		lwz(3, 0, 0x2000), li(4, 1), li(11, kSysSemaphorePost), sc_inst(), // wake A
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3008), add(5, 5, 3),                                    // + A's exit value
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreDestroy), sc_inst(), // OK now
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(0x1500u + kCellEbusy + 3));
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 3u);
	EXPECT_EQ(r.steps, 44u);
}

TEST(SyncRunSemaphore, PostWakesExactlyCountWaiters)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, { // A
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(),
		li(3, 4), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x600, { // B
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(),
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(6, 2), li(11, kSysSemaphoreCreate), sc_inst(),
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(3, 0x3010), li(4, 0x600), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A, B block on wait
		lwz(3, 0, 0x2000), li(4, 2), li(11, kSysSemaphorePost), sc_inst(), // wake both
		ld(3, 0, 0x3000), li(4, 0x3008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x3010), li(4, 0x3018), li(11, kSysPpuThreadJoin), sc_inst(),
		li(5, 0x1600), ld(3, 0, 0x3008), add(5, 5, 3), ld(3, 0, 0x3018), add(5, 5, 3),
		add(3, 5, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x1600 + 4 + 5);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 4u);
	EXPECT_EQ(rdu64(mem.raw() + 0x3018), 5u);
	EXPECT_EQ(r.steps, 58u);
}

TEST(SyncRunSemaphore, PostLeavesRemainderThenWaitConsumes)
{
	MemorySpace mem;
	sem_attr(mem, 0x1000, kSyncProtocolFifo);
	program(mem, 0x400, { // A
		lwz(3, 0, 0x2000), li(11, kSysSemaphoreWait), sc_inst(), // immediate (count 2)
		li(3, 6), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x1000), li(5, 0), li(6, 2), li(11, kSysSemaphoreCreate), sc_inst(),
		lwz(3, 0, 0x2000), li(4, 2), li(11, kSysSemaphorePost), sc_inst(), // no waiters: count 2
		li(3, 0x3000), li(4, 0x400), li(5, 0), li(6, 90), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // A consumes a token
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
	EXPECT_EQ(r.exit_code, 0x1700 + 6);
	EXPECT_EQ(rdu64(mem.raw() + 0x3008), 6u);
	EXPECT_EQ(r.steps, 37u);
}