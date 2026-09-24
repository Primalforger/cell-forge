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

std::uint32_t ori(std::uint32_t ra, std::uint32_t rs, std::int16_t imm)
{
	return (24u << 26) | (ra << 21) | (rs << 16) | (static_cast<std::uint32_t>(imm) & 0xffffu);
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
// Process table lifecycle (spawn model, slice S1)
// ---------------------------------------------------------------------------

TEST(ProcessTable, EmptyBeforeRun)
{
	MemorySpace mem;
	PpuKernel k;
	EXPECT_EQ(k.process_count(), 0u);
	EXPECT_EQ(k.pid(), 1u);
}

TEST(ProcessTable, RunRegistersRootProcess)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 0x41);

	// The root process mirrors the kernel pid, has no parent, and stays alive
	// while the run (its threads) finishes.
	ASSERT_EQ(k.process_count(), 1u);
	EXPECT_EQ(k.process_at(0).pid, 1u);
	EXPECT_EQ(k.process_at(0).parent_pid, 0u);
	EXPECT_TRUE(k.process_at(0).alive);
	EXPECT_EQ(k.process_at(0).exit_status, 0);
	EXPECT_TRUE(k.process_at(0).image.empty());

	// The primary thread shares the root process pid.
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).pid, 1u);
}

TEST(ProcessTable, RunUsesConfiguredPid)
{
	MemorySpace mem;
	program(mem, 0x100, {
		// getpid -> r3, store at 0x2000; exit.
		li(11, kSysProcessGetpid), sc_inst(),
		std_inst(3, 0, 0x2000),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_pid(0x1234);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);

	ASSERT_EQ(k.process_count(), 1u);
	EXPECT_EQ(k.process_at(0).pid, 0x1234u);
	EXPECT_EQ(k.thread_at(0).pid, 0x1234u);
	EXPECT_EQ(rdu64(mem.raw() + 0x2000), 0x1234ull);
}

TEST(ProcessTable, CreatedThreadsInheritProcessPid)
{
	MemorySpace mem;
	// Child (0x300): getpid -> store at 0x2040; exit 0x22.
	program(mem, 0x300, {
		li(11, kSysProcessGetpid), sc_inst(),
		std_inst(3, 0, 0x2040),
		li(3, 0x22), li(11, kSysPpuThreadExit), sc_inst(),
	});
	// Root (0x100): getpid -> store 0x2020; create joinable child (tid ->
	// 0x2030); yield; join (value -> 0x2050); exit.
	program(mem, 0x100, {
		li(11, kSysProcessGetpid), sc_inst(),
		std_inst(3, 0, 0x2020),
		li(3, 0x2030), li(4, 0x300), li(5, 0), li(6, 600), li(7, 0x1000),
		lis(8, 0x1000), li(9, 0), li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		ld(3, 0, 0x2030), li(4, 0x2050), li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_pid(0x777);

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);

	// Both threads belong to the same (root) process.
	ASSERT_EQ(k.process_count(), 1u);
	EXPECT_EQ(k.thread_at(0).pid, 0x777u);
	EXPECT_EQ(k.thread_at(1).pid, 0x777u);
	// getpid from the primary and the child both report the process pid.
	EXPECT_EQ(rdu64(mem.raw() + 0x2020), 0x777ull);
	EXPECT_EQ(rdu64(mem.raw() + 0x2040), 0x777ull);
	// The join delivered the child's exit value.
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), 0x22ull);
}

TEST(ProcessTable, CurrentPidIsolationWithConfiguredPid)
{
	MemorySpace mem;
	// A bare dispatch (no scheduler table) reports the kernel pid directly.
	PpuKernel k;
	k.set_pid(0x95);
	{
		PpuState c{mem};
		setup_syscall(c, kSysProcessGetpid);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], 0x95u);
	}
	EXPECT_EQ(k.current_pid(), 0x95u);
}

// ---------------------------------------------------------------------------
// getppid under the process table
// ---------------------------------------------------------------------------

TEST(ProcessTable, GetppidRootIsZero)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(11, kSysProcessGetppid), sc_inst(),
		std_inst(3, 0, 0x2000),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(rdu64(mem.raw() + 0x2000), 0ull); // root has no parent
}

TEST(ProcessTable, GetppidBareKernelIsZero)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	setup_syscall(c, kSysProcessGetppid);
	const DispatchOutcome out = k.dispatch(c);
	ASSERT_TRUE(out.handled);
	EXPECT_EQ(c.gpr[3], 0u);
}