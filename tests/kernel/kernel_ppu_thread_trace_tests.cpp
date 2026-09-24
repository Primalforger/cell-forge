// PPU trace syscall stubs (slice: syscalls 62-69)
//
// The LV2 kernel trace facility (`sys_trace_*`) is compiled into DECR/DEX
// debug consoles only and is absent from retail CEX. CellForge mirrors that:
// the family is registered and dispatchable but every member returns
// CELL_ENOSYS ("feature not implemented") without touching the scheduler. This
// keeps the ppu-thread gap 62-69 from being silent in syscall_lookup and
// matches the `uns_func` stub cellforge uses for syscall 168.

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

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

// --- big-endian PPU instruction helpers (same encodings as the other suites) -
std::uint32_t addi(std::uint32_t rt, std::uint32_t ra, std::int16_t imm)
{
	return (14u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t li(std::uint32_t rt, std::int16_t imm)
{
	return addi(rt, 0, imm);
}

std::uint32_t stdu(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2) | 1u; // DS form select 01
}

std::uint32_t sc_inst()
{
	return 17u << 26; // lev = 0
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

} // namespace

// ---------------------------------------------------------------------------
// Registry: every trace syscall is registered and returns ENOSYS on dispatch
// ---------------------------------------------------------------------------

TEST(SyscallTable, PpuThreadTraceSyscallsRegisteredAndImplemented)
{
	MemorySpace mem;
	PpuKernel k;

	// Traces deliberately need no scheduler table: a bare kernel must handle
	// them (unlike the current-thread TLS/atexit syscalls).
	const std::array<std::uint32_t, 8> ids = {
	    kSysTraceStop, kSysTraceUpdateTopIndex, kSysTraceDestroy, kSysTraceDrain,
	    kSysTraceAttachProcess, kSysTraceAllocateBuffer, kSysTraceFreeBuffer,
	    kSysTraceCreate2,
	};
	for (std::uint32_t id : ids)
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_NE(e, nullptr) << "syscall " << id << " missing from table";
		EXPECT_TRUE(e->implemented);
		PpuState d{mem};
		setup_syscall(d, id);
		ASSERT_TRUE(k.dispatch(d).handled);
		EXPECT_EQ(d.gpr[3], static_cast<std::uint64_t>(kCellEnosys));
	}

	// Arg counts mirror the debug API surface (arg layout is unused).
	EXPECT_EQ(syscall_lookup(kSysTraceStop)->nargs, 1u);
	EXPECT_EQ(syscall_lookup(kSysTraceUpdateTopIndex)->nargs, 2u);
	EXPECT_EQ(syscall_lookup(kSysTraceDestroy)->nargs, 1u);
	EXPECT_EQ(syscall_lookup(kSysTraceDrain)->nargs, 1u);
	EXPECT_EQ(syscall_lookup(kSysTraceAttachProcess)->nargs, 3u);
	EXPECT_EQ(syscall_lookup(kSysTraceAllocateBuffer)->nargs, 4u);
	EXPECT_EQ(syscall_lookup(kSysTraceFreeBuffer)->nargs, 1u);
	EXPECT_EQ(syscall_lookup(kSysTraceCreate2)->nargs, 5u);
}

// ---------------------------------------------------------------------------
// The stubs do not disturb a running scheduler
// ---------------------------------------------------------------------------

TEST(PpuThreadTrace, DispatchDoesNotTouchSeededThread)
{
	// A kernel with one live thread serves every trace syscall without
	// altering the (seeded) current thread's register context.
	MemorySpace mem;
	PpuKernel k;

	// Seed the scheduler table with a friendly (sys 41) create so current_ is
	// meaningful; the child is recorded with a distinguishing nia.
	PpuState c{mem};
	c.gpr[3] = 0x4000;
	c.gpr[4] = 0x200;
	c.gpr[5] = 0;
	c.gpr[6] = 300;
	c.gpr[7] = 0x1000;
	c.gpr[8] = 0x10000000;
	c.gpr[9] = 0;
	setup_syscall(c, kSysPpuThreadCreate);
	ASSERT_TRUE(k.dispatch(c).handled);
	ASSERT_EQ(k.thread_count(), 1u);

	const std::uint32_t ctx_nia_before = k.thread_at(0).ctx.nia;

	for (std::uint32_t id : {kSysTraceStop, kSysTraceDrain, kSysTraceCreate2})
	{
		PpuState d{mem};
		d.gpr[11] = 0;
		d.nia = 0x100;
		setup_syscall(d, id);
		ASSERT_TRUE(k.dispatch(d).handled);
		EXPECT_EQ(d.gpr[3], static_cast<std::uint64_t>(kCellEnosys));
	}
	EXPECT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).ctx.nia, ctx_nia_before);
	EXPECT_EQ(k.thread_at(0).ctx.gpr[3], 0u);
}

// ---------------------------------------------------------------------------
// Full run: every trace syscall routes through run() and the process completes
// ---------------------------------------------------------------------------

TEST(PpuThreadTrace, RunTraversesAllTraceSyscallsThenExits)
{
	// Root calls 62-69 in order (r3 = 0 each time), then exits the process.
	// The last r3, CELL_ENOSYS from sys_trace_create2, becomes the exit code,
	// proving each call was serviced and none blocked the scheduler.
	MemorySpace mem;
	std::uint32_t at = 0x100;
	std::uint8_t* ram = mem.raw();
	const std::uint32_t ids[] = {
	    kSysTraceStop, kSysTraceUpdateTopIndex, kSysTraceDestroy, kSysTraceDrain,
	    kSysTraceAttachProcess, kSysTraceAllocateBuffer, kSysTraceFreeBuffer,
	    kSysTraceCreate2,
	};
	put32(ram + at, stdu(1, 1, -0x4000)); at += 4;
	for (std::uint32_t id : ids)
	{
		put32(ram + at, li(3, 0)); at += 4;
		put32(ram + at, li(11, static_cast<std::int16_t>(id))); at += 4;
		put32(ram + at, sc_inst()); at += 4;
	}
	put32(ram + at, li(11, kSysProcessExit)); at += 4;
	put32(ram + at, sc_inst()); at += 4;

	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEnosys));
	EXPECT_EQ(k.thread_count(), 1u);
}