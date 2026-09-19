#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <sstream>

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

TEST(SyscallTable, ConsoleWriteRegisteredAndImplemented)
{
	const SyscallEntry* e = syscall_lookup(398);
	ASSERT_TRUE(e != nullptr);
	EXPECT_EQ(e->name, "sys_console_write");
	EXPECT_EQ(e->nargs, 2);
	EXPECT_TRUE(e->implemented);
}

// ---------------------------------------------------------------------------
// Dispatch-level (no scheduler needed)
// ---------------------------------------------------------------------------

TEST(DispatchConsole, WriteDeliversBytes)
{
	MemorySpace mem;
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x2000 + i] = "hello"[i];
	}
	PpuState st{mem};
	std::ostringstream sink;
	PpuKernel k;
	k.set_console(&sink);
	st.gpr[3] = 0x2000; // buf
	st.gpr[4] = 5;      // len
	setup_syscall(st, kSysConsoleWrite);

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(sink.str(), "hello");
}

TEST(DispatchConsole, ZeroLengthIsNoOp)
{
	MemorySpace mem;
	PpuState st{mem};
	std::ostringstream sink;
	PpuKernel k;
	k.set_console(&sink);
	st.gpr[3] = 0; // null buffer is fine when len == 0
	st.gpr[4] = 0;
	setup_syscall(st, kSysConsoleWrite);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(sink.str(), "");
}

TEST(DispatchConsole, BadBufferFaults)
{
	MemorySpace mem;
	PpuState st{mem};
	std::ostringstream sink;
	PpuKernel k;
	k.set_console(&sink);
	st.gpr[3] = 0x20000000; // beyond main RAM
	st.gpr[4] = 5;
	setup_syscall(st, kSysConsoleWrite);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEfault);
	EXPECT_EQ(sink.str(), "");
}

TEST(DispatchConsole, NullSinkDiscardsBytes)
{
	MemorySpace mem;
	for (std::size_t i = 0; i < 3; i++)
	{
		mem.raw()[0x2000 + i] = "abc"[i];
	}
	PpuState st{mem};
	PpuKernel k;
	k.set_console(nullptr);
	st.gpr[3] = 0x2000;
	st.gpr[4] = 3;
	setup_syscall(st, kSysConsoleWrite);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellOk); // still OK, just no output
}

// ---------------------------------------------------------------------------
// Run-level semantics (full scheduler)
// ---------------------------------------------------------------------------

TEST(SyncRunConsole, WriteThenExit)
{
	MemorySpace mem;
	for (std::size_t i = 0; i < 5; i++)
	{
		mem.raw()[0x2000 + i] = "cell\n"[i];
	}
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 5), li(11, kSysConsoleWrite), sc_inst(),
		li(3, 0x7A7A), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	std::ostringstream sink;
	PpuKernel k;
	k.set_console(&sink);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x7A7A);
	EXPECT_EQ(r.steps, 7u);
	EXPECT_EQ(sink.str(), "cell\n");
}