#include <cstdint>
#include <initializer_list>
#include <string>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::memory::MemorySpace;
using cellforge::ppu::PpuState;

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
	return (15u << 26) | (rt << 21) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t ori(std::uint32_t rt, std::uint32_t ra, std::uint16_t imm)
{
	return (24u << 26) | (rt << 21) | (ra << 16) | imm;
}

std::uint32_t stw(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (36u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int32_t ds)
{
	return (58u << 26) | (rt << 21) | (ra << 16) |
	       ((static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu) << 2;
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

void program(MemorySpace& mem, std::uint32_t ea, std::initializer_list<std::uint32_t> words)
{
	std::uint32_t at = ea;
	for (std::uint32_t word : words)
	{
		put32(mem.raw() + at, word);
		at += 4;
	}
}

bool contains(const std::string& text, const char* needle)
{
	return text.find(needle) != std::string::npos;
}

}

TEST(DebugKernel, PpuBreakpointStopsBeforeMatchingInstruction)
{
	MemorySpace mem;
	program(mem, 0x100, {li(3, 1), li(3, 2), li(4, 3)});
	PpuState state{mem};
	state.nia = 0x100;
	PpuKernel kernel;
	KernelDebugOptions debug;
	debug.ppu_breakpoints.push_back(0x104);
	kernel.set_debug_options(debug);

	const KernelRunResult run = kernel.run(state, 16);

	EXPECT_TRUE(run.debug_breakpoint_hit);
	EXPECT_FALSE(run.debug_breakpoint_is_spu);
	EXPECT_EQ(run.debug_breakpoint_pc, 0x104u);
	EXPECT_EQ(run.debug_breakpoint_word, li(3, 2));
	EXPECT_EQ(run.debug_breakpoint_thread, 0u);
	EXPECT_EQ(run.steps, 1u);
	EXPECT_EQ(state.gpr[3], 1u);
	EXPECT_FALSE(run.exited);
	EXPECT_FALSE(run.halted);
	EXPECT_FALSE(run.step_limit);
}

TEST(DebugKernel, WatchpointReportsGuestStore)
{
	MemorySpace mem;
	program(mem, 0x100, {
		lis(3, 0x1122),
		ori(3, 3, 0x3344),
		lis(4, 0x0000),
		ori(4, 4, 0x2000),
		stw(3, 4, 0),
		li(11, kSysProcessExit),
		sc_inst(),
	});
	PpuState state{mem};
	state.nia = 0x100;
	PpuKernel kernel;
	KernelDebugOptions debug;
	debug.watch_ea = 0x2000;
	debug.watch_bytes = 4;
	kernel.set_debug_options(debug);

	const KernelRunResult run = kernel.run(state, 32);

	EXPECT_TRUE(run.debug_watchpoint_hit);
	EXPECT_FALSE(run.debug_breakpoint_hit);
	EXPECT_EQ(run.debug_watchpoint_ea, 0x2000u);
	EXPECT_EQ(run.debug_watchpoint_before, 0u);
	EXPECT_EQ(run.debug_watchpoint_after, 0x11223344u);
	EXPECT_EQ(run.debug_watchpoint_pc, 0x110u);
	EXPECT_EQ(run.debug_watchpoint_thread, 0u);
	EXPECT_EQ(run.steps, 5u);
	EXPECT_FALSE(run.exited);
	EXPECT_FALSE(run.halted);
	EXPECT_FALSE(run.step_limit);
}

TEST(DebugKernel, ThreadDumpListsCreatedThreads)
{
	MemorySpace mem;
	program(mem, 0x200, {li(3, 41), addi(3, 3, 1), li(11, kSysPpuThreadExit), sc_inst()});
	program(mem, 0x100, {
		li(3, 0x2000),
		li(4, 0x200),
		li(5, 41),
		li(6, 300),
		li(7, 0x1000),
		lis(8, 0x1000),
		li(9, 0),
		li(11, kSysPpuThreadCreate),
		sc_inst(),
		ld(3, 0, 0x2000),
		li(4, 0x2008),
		li(11, kSysPpuThreadJoin),
		sc_inst(),
		ld(3, 0, 0x2008),
		li(11, kSysProcessExit),
		sc_inst(),
	});
	PpuState state{mem};
	state.nia = 0x100;
	PpuKernel kernel;

	const KernelRunResult run = kernel.run(state, 128);
	ASSERT_TRUE(run.exited);

	const std::string dump = kernel.thread_dump();
	EXPECT_TRUE(contains(dump, "threads: total=2"));
	EXPECT_TRUE(contains(dump, "ppu 0: id=0"));
	EXPECT_TRUE(contains(dump, "ppu 1: id=1"));
	EXPECT_TRUE(contains(dump, "spus: total=0"));
}
