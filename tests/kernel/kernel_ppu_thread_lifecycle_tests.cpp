// PPU-thread lifecycle completion tests (slice: syscalls 50-53)
//
// Exercises the debug thread family:
//   50 sys_ppu_thread_stop      (root-stub: existence check -> OK)
//   51 sys_ppu_thread_restart   (root-stub: no-op -> OK)
//   52 _sys_ppu_thread_create   (raw create; thread starts *stopped*)
//   53 sys_ppu_thread_start     (launches a 52-created thread)
// against kernel.cpp's PpuKernel. Semantics mirror rpcs3
// (lv2/sys_ppu_thread.cpp): the debug create validates a ppu_thread_param_t
// struct, allocates the stack bump-down, writes the u64 tid out-param and
// leaves the thread non-runnable until sys_ppu_thread_start flips it on
// (EBUSY if it is already running).

#include <array>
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

void put64(std::uint8_t* p, std::uint64_t v)
{
	for (std::size_t i = 0; i < 8; i++)
	{
		p[i] = static_cast<std::uint8_t>(v >> (56 - 8 * i));
	}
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

std::uint32_t add(std::uint32_t rt, std::uint32_t ra, std::uint32_t rb)
{
	return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (266u << 1);
}

std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (58u << 26) | (rt << 21) | (ra << 16) | (d << 2);
}

std::uint32_t sc_inst()
{
	return 17u << 26; // lev = 0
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

// Issues _sys_ppu_thread_create via direct dispatch with the given guest
// register values, returning the resulting r3 (error code of OK). The caller
// decides where the tid out-param / param struct live in guest memory.
std::uint64_t dbg_create(PpuKernel& k, MemorySpace& mem, std::uint64_t tid_out,
    std::uint64_t param_ea, std::uint64_t arg, std::uint64_t unk,
    std::int64_t prio, std::uint64_t stacksize, std::uint64_t flags,
    std::uint64_t name_ea)
{
	PpuState c{mem};
	c.gpr[3] = tid_out;
	c.gpr[4] = param_ea;
	c.gpr[5] = arg;
	c.gpr[6] = unk;
	c.gpr[7] = static_cast<std::uint64_t>(static_cast<std::uint32_t>(prio));
	c.gpr[8] = stacksize;
	c.gpr[9] = flags;
	c.gpr[10] = name_ea;
	setup_syscall(c, kSysPpuThreadCreateDebug);
	EXPECT_TRUE(k.dispatch(c).handled);
	return c.gpr[3];
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, PpuiThreadLifecycleSyscallsRegisteredAndImplemented)
{
	MemorySpace mem;
	PpuKernel k;

	const std::uint32_t ids[] = {
	    kSysPpuThreadStop,
	    kSysPpuThreadRestart,
	    kSysPpuThreadCreateDebug,
	    kSysPpuThreadStart,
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
	// Signature shapes: stop(thread_id), restart(void), create(8 args),
	// start(thread_id).
	EXPECT_EQ(syscall_lookup(kSysPpuThreadStop)->nargs, 1u);
	EXPECT_EQ(syscall_lookup(kSysPpuThreadRestart)->nargs, 0u);
	EXPECT_EQ(syscall_lookup(kSysPpuThreadCreateDebug)->nargs, 8u);
	EXPECT_EQ(syscall_lookup(kSysPpuThreadStart)->nargs, 1u);
}

// ---------------------------------------------------------------------------
// sys_ppu_thread_stop / sys_ppu_thread_restart (50, 51)
// ---------------------------------------------------------------------------

TEST(PpuThreadLifecycle, StopUnknownThreadIsEsrch)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState c{mem};
	c.gpr[3] = 0x9999;
	setup_syscall(c, kSysPpuThreadStop);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEsrch);
}

TEST(PpuThreadLifecycle, StopKnownThreadReturnsOk)
{
	MemorySpace mem;
	PpuKernel k;

	// Create a runnable thread (friendly sys 41) so there is a known id.
	PpuState c{mem};
	c.gpr[3] = 0x4000;
	c.gpr[4] = 0x200;
	c.gpr[5] = 0;
	c.gpr[6] = 300;
	c.gpr[7] = 0x1000;
	c.gpr[8] = 0;
	c.gpr[9] = 0;
	setup_syscall(c, kSysPpuThreadCreate);
	ASSERT_TRUE(k.dispatch(c).handled);
	ASSERT_EQ(k.thread_count(), 1u);
	const std::uint64_t tid = rdu64(mem.raw() + 0x4000);

	// Root-stub: only an existence check; the target is not actually halted.
	PpuState s{mem};
	s.gpr[3] = tid;
	setup_syscall(s, kSysPpuThreadStop);
	ASSERT_TRUE(k.dispatch(s).handled);
	EXPECT_EQ(s.gpr[3], kCellOk);
	EXPECT_FALSE(k.thread_at(0).exited);
}

TEST(PpuThreadLifecycle, RestartIsANoopWithoutArgs)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState c{mem};
	setup_syscall(c, kSysPpuThreadRestart);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	// The restart stub touches no guest state and no thread.
	EXPECT_EQ(k.thread_count(), 0u);
}

// ---------------------------------------------------------------------------
// _sys_ppu_thread_create (52) validation
// ---------------------------------------------------------------------------

TEST(PpuThreadLifecycle, DebugCreateNullParamIsEfault)
{
	MemorySpace mem;
	PpuKernel k;

	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0, 0, 0, 300, 0x2000, 0, 0), kCellEfault);
	EXPECT_EQ(k.thread_count(), 0u);
}

TEST(PpuThreadLifecycle, DebugCreateNullEntryIsEfault)
{
	MemorySpace mem;
	PpuKernel k;

	// param present but its u64 entry field is zero (explicit for clarity;
	// fresh guest RAM is already zeroed).
	put64(mem.raw() + 0x3000, 0);
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, 300, 0x2000, 0, 0), kCellEfault);
	EXPECT_EQ(k.thread_count(), 0u);
}

TEST(PpuThreadLifecycle, DebugCreateOutOfRangePriorityIsEinval)
{
	MemorySpace mem;
	PpuKernel k;

	put64(mem.raw() + 0x3000, 0x200);
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, -1, 0x2000, 0, 0), kCellEinval);
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, 3072, 0x2000, 0, 0), kCellEinval);
	EXPECT_EQ(k.thread_count(), 0u);
}

TEST(PpuThreadLifecycle, DebugCreateJoinableAndInterruptTogetherIsEperm)
{
	MemorySpace mem;
	PpuKernel k;

	put64(mem.raw() + 0x3000, 0x200);
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, 300, 0x2000, 3, 0), kCellEperm);
	EXPECT_EQ(k.thread_count(), 0u);
}

TEST(PpuThreadLifecycle, DebugCreateOversizedStackIsEnomem)
{
	MemorySpace mem;
	PpuKernel k;

	put64(mem.raw() + 0x3000, 0x200);
	// Larger than the whole 16 MiB stack region -> ENOMEM before any tid.
	const std::uint64_t too_big = 0x1000000ull + 0x1000ull;
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, 300, too_big, 0, 0), kCellEnomem);
	EXPECT_EQ(k.thread_count(), 0u);
}

// ---------------------------------------------------------------------------
// _sys_ppu_thread_create (52) success: stopped, tid written, not runnable
// ---------------------------------------------------------------------------

TEST(PpuThreadLifecycle, DebugCreateWritesTidAndStartsStopped)
{
	MemorySpace mem;
	PpuKernel k;

	put64(mem.raw() + 0x3000, 0x200); // param: entry=0x200 (tls left zero)
	const std::uint64_t rc = dbg_create(k, mem, 0x4000, 0x3000, 41, 0, 300, 0x2000,
	    kThreadCreateJoinable, 0);
	EXPECT_EQ(rc, kCellOk);

	// The thread id is written big-endian as a u64 out-param.
	const std::uint64_t tid = rdu64(mem.raw() + 0x4000);
	EXPECT_EQ(tid, 0u); // first created thread (no run loop yet)

	ASSERT_EQ(k.thread_count(), 1u);
	const PpuVirtualThread& child = k.thread_at(0);
	EXPECT_FALSE(child.started);              // created stopped
	EXPECT_TRUE(child.joinable);
	EXPECT_STREQ(child.name.data(), "unknown");
	EXPECT_EQ(child.priority, 300u);
	EXPECT_EQ(child.stack_size, 0x2000u);
	EXPECT_EQ(child.ctx.gpr[3], 41u);         // entry ABI arg
	EXPECT_EQ(child.ctx.nia, 0x200u);
}

TEST(PpuThreadLifecycle, DebugCreateStackZeroAndMaxRasterizeToPage)
{
	MemorySpace mem;
	PpuKernel k;

	// stacksize == 0 -> minimum (4096). First create consumes the top slice.
	put64(mem.raw() + 0x3000, 0x200);
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, 300, 0, 0, 0), kCellOk);
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).stack_size, 0x1000u);

	// stacksize == UINT64_MAX -> also 4096 (rpcs3 `x ? x : 4096`).
	put64(mem.raw() + 0x3000, 0x220);
	EXPECT_EQ(dbg_create(k, mem, 0x4020, 0x3000, 0, 0, 300, 0xffffffffffffffffull, 0, 0), kCellOk);
	ASSERT_EQ(k.thread_count(), 2u);
	EXPECT_EQ(k.thread_at(1).stack_size, 0x1000u);
}

TEST(PpuThreadLifecycle, DebugCreateMisalignedStackIsRoundedUp)
{
	MemorySpace mem;
	PpuKernel k;

	put64(mem.raw() + 0x3000, 0x200);
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, 300, 0x2fff, 0, 0), kCellOk);
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).stack_size, 0x3000u); // rounded up to a page
}

// ---------------------------------------------------------------------------
// sys_ppu_thread_start (53)
// ---------------------------------------------------------------------------

TEST(PpuThreadLifecycle, StartUnknownThreadIsEsrch)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState c{mem};
	c.gpr[3] = 0x9999;
	setup_syscall(c, kSysPpuThreadStart);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEsrch);
}

TEST(PpuThreadLifecycle, StartAlreadyRunnableThreadIsEbusy)
{
	MemorySpace mem;
	PpuKernel k;

	// A friendly (41) create leaves the thread immediately runnable; start
	// must refuse to re-launch it.
	PpuState c{mem};
	c.gpr[3] = 0x4000;
	c.gpr[4] = 0x200;
	c.gpr[5] = 0;
	c.gpr[6] = 300;
	c.gpr[7] = 0x1000;
	c.gpr[8] = 0;
	c.gpr[9] = 0;
	setup_syscall(c, kSysPpuThreadCreate);
	ASSERT_TRUE(k.dispatch(c).handled);
	const std::uint64_t tid = rdu64(mem.raw() + 0x4000);
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_TRUE(k.thread_at(0).started);

	PpuState s{mem};
	s.gpr[3] = tid;
	setup_syscall(s, kSysPpuThreadStart);
	ASSERT_TRUE(k.dispatch(s).handled);
	EXPECT_EQ(s.gpr[3], kCellEbusy);
}

TEST(PpuThreadLifecycle, DebugCreateThenStartLaunchesThread)
{
	MemorySpace mem;
	PpuKernel k;

	put64(mem.raw() + 0x3000, 0x200);
	EXPECT_EQ(dbg_create(k, mem, 0x4000, 0x3000, 0, 0, 300, 0x2000, 0, 0), kCellOk);
	const std::uint64_t tid = rdu64(mem.raw() + 0x4000);
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_FALSE(k.thread_at(0).started);

	PpuState s{mem};
	s.gpr[3] = tid;
	setup_syscall(s, kSysPpuThreadStart);
	ASSERT_TRUE(k.dispatch(s).handled);
	EXPECT_EQ(s.gpr[3], kCellOk);
	EXPECT_TRUE(k.thread_at(0).started);

	// Starting a second time is a busy error.
	PpuState s2{mem};
	s2.gpr[3] = tid;
	setup_syscall(s2, kSysPpuThreadStart);
	ASSERT_TRUE(k.dispatch(s2).handled);
	EXPECT_EQ(s2.gpr[3], kCellEbusy);
}

// ---------------------------------------------------------------------------
// End-to-end: 52 create + 53 start + join + exit
// ---------------------------------------------------------------------------

TEST(PpuThreadLifecycle, DebugCreateStartJoinRun)
{
	// Guest: root at 0x100 issues _sys_ppu_thread_create (param struct at
	// 0x3000, tid out-param at 0x4000), sys_ppu_thread_start, joins the
	// child and exits with its value. Child (0x200) adds 1 to its arg (41 ->
	// 42) and exits -- it must not run until start is dispatched.
	MemorySpace mem;
	// Child: r3 = 41 -> 42, sys_ppu_thread_exit.
	program(mem, 0x200, {
		addi(3, 3, 1),
		li(11, kSysPpuThreadExit),
		sc_inst(),
	});
	program(mem, 0x100, {
	    li(3, 0x4000),           // u64* tid out-param
	    li(4, 0x3000),           // ppu_thread_param_t* param (entry + tls)
	    li(5, 41),               // arg
	    li(6, 0),                // unk
	    li(7, 300),              // prio
	    li(8, 0x2000),           // stacksize
	    li(9, kThreadCreateJoinable), // flags: joinable
	    li(10, 0),               // name (null)
	    li(11, kSysPpuThreadCreateDebug),
	    sc_inst(),
	    ld(3, 0, 0x4000),        // reload the child tid (r3 was clobbered)
	    li(11, kSysPpuThreadStart),
	    sc_inst(),
	    ld(3, 0, 0x4000),        // join needs the tid again
	    li(4, 0x4008),           // u64* value out-param
	    li(11, kSysPpuThreadJoin),
	    sc_inst(),
	    ld(3, 0, 0x4008),        // the child's exit value
	    li(11, kSysProcessExit),
	    sc_inst(),
	});
	// param struct: entry = 0x200 (tls unused, stays zero).
	put64(mem.raw() + 0x3000, 0x200);
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(r.exit_code, 42);
	EXPECT_EQ(r.syscall_id, kSysProcessExit);

	EXPECT_EQ(rdu64(mem.raw() + 0x4000), 1u); // child tid (primary is 0)
	EXPECT_EQ(rdu64(mem.raw() + 0x4008), 42u); // joined exit value

	ASSERT_EQ(k.thread_count(), 2u);
	EXPECT_TRUE(k.thread_at(1).exited);
	EXPECT_TRUE(k.thread_at(1).started);
	EXPECT_EQ(k.thread_at(1).exit_value, 42);
}