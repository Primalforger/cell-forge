#include <cstdint>
#include <cstring>
#include <string>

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

// Absolute branch (AA=1) to a 32-bit aligned target.
std::uint32_t ba(std::uint32_t target)
{
	return (18u << 26) | (target & 0xfffffffcu) | 2u;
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

std::uint32_t std_inst(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2);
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

} // namespace

// ---------------------------------------------------------------------------
// Create / join / exit
// ---------------------------------------------------------------------------

TEST(ThreadRun, CreateThenJoinReturnsChildExitValue)
{
	// Child (0x200): receives arg 41 in r3 (entry ABI), computes 41+1 = 42,
	// then sys_ppu_thread_exit(42). Root creates it with kThreadJoinable,
	// joins it and exits with the joined value (42).
	MemorySpace mem;
	program(mem, 0x200, {
		addi(3, 3, 1), // r3 = arg + 1
		li(11, kSysPpuThreadExit),
		sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000),           // u64* tid out-param
		li(4, 0x200),            // entry
		li(5, 41),               // arg
		li(6, 300),              // prio
		li(7, 0x1000),           // stacksize
		lis(8, 0x1000),          // kThreadJoinable = 0x10000000
		li(9, 0),                // name (null)
		li(11, kSysPpuThreadCreate),
		sc_inst(),
		ld(3, 0, 0x2000),        // reload the child tid (r3 was clobbered)
		li(4, 0x2008),           // u64* value out-param
		li(11, kSysPpuThreadJoin),
		sc_inst(),
		ld(3, 0, 0x2008),        // the child's exit value
		li(11, kSysProcessExit),
		sc_inst(),
	});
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
	EXPECT_EQ(r.steps, 19u);

	// create wrote the child tid into the guest u64 out-param.
	EXPECT_EQ(rdu64(mem.raw() + 0x2000), 1u);
	// join wrote the child's exit value big-endian into *value.
	EXPECT_EQ(rdu64(mem.raw() + 0x2008), 42u);

	ASSERT_EQ(k.thread_count(), 2u);
	const PpuVirtualThread& child = k.thread_at(1);
	EXPECT_TRUE(child.exited);
	EXPECT_EQ(child.exit_value, 42);
}

TEST(ThreadRun, TwoChildrenBothRun)
{
	// Two equal-priority children (0x400, 0x600). A exits 11, B exits 12; the
	// root joins both and exits with their sum. Proves both children ran and
	// blocking joins deliver each exit value.
	MemorySpace mem;
	program(mem, 0x400, {li(3, 11), li(11, kSysPpuThreadExit), sc_inst()});
	program(mem, 0x600, {li(3, 12), li(11, kSysPpuThreadExit), sc_inst()});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x400), li(5, 0), li(6, 500), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(3, 0x2020), li(4, 0x600), li(5, 0), li(6, 500), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x2000), li(4, 0x2008), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x2020), li(4, 0x2010), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(5, 0, 0x2008), ld(6, 0, 0x2010), add(3, 6, 5), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 23);
	EXPECT_EQ(r.steps, 37u);

	EXPECT_EQ(rdu64(mem.raw() + 0x2008), 11u); // child A's exit value
	EXPECT_EQ(rdu64(mem.raw() + 0x2010), 12u); // child B's exit value
	ASSERT_EQ(k.thread_count(), 3u);
	EXPECT_TRUE(k.thread_at(1).exited);
	EXPECT_TRUE(k.thread_at(2).exited);
}

TEST(ThreadRun, YieldLetsPeersRun)
{
	// Root creates a high-priority child (prio 0 < root's 100) and then
	// yields. The yield must pause the root and let the child run to
	// completion before the root resumes and exits with 7.
	MemorySpace mem;
	program(mem, 0x200, {li(3, 0x11), li(11, kSysPpuThreadExit), sc_inst()});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x200), li(5, 0), li(6, 0), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 7),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 7);
	// Without a real yield the child would never run and the process would
	// exit after 14 steps; yielding adds the child's 3 steps (17 total).
	EXPECT_EQ(r.steps, 17u);

	ASSERT_EQ(k.thread_count(), 2u);
	EXPECT_TRUE(k.thread_at(1).exited);
	EXPECT_EQ(k.thread_at(1).exit_value, 0x11);
}

TEST(ThreadRun, LowerPriorityChildRunsWithoutYield)
{
	// The root never yields; aging must still hand a quantum to the strictly
	// lower-priority child so it can publish its result.
	MemorySpace mem;
	program(mem, 0x200, {
	                        li(3, 0x2a), std_inst(3, 0, 0x2110), li(3, 0),
	                        li(11, kSysPpuThreadExit), sc_inst(),
	                    });
	program(mem, 0x100, {
	                        li(3, 0x2000), li(4, 0x200), li(5, 0), li(6, 102),
	                        li(7, 0x1000), lis(8, 0x1000), li(9, 0),
	                        li(11, kSysPpuThreadCreate), sc_inst(),
	                        ba(0x124),
	                    });
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 20000);
	EXPECT_FALSE(r.exited);
	EXPECT_EQ(rdu64(mem.raw() + 0x2110), 0x2au);
	ASSERT_EQ(k.thread_count(), 2u);
	EXPECT_TRUE(k.thread_at(1).exited);
}

TEST(ThreadRun, RootThreadExitTerminatesProcess)
{
	// The primary thread calling sys_ppu_thread_exit terminates the process
	// with the exit value.
	MemorySpace mem;
	program(mem, 0x100, {li(3, 5), li(11, kSysPpuThreadExit), sc_inst()});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 5);
	EXPECT_EQ(r.syscall_id, kSysPpuThreadExit);
	EXPECT_EQ(r.steps, 3u);
}

// ---------------------------------------------------------------------------
// Error paths (invalid args -> errno in r3 -> process exit code)
// ---------------------------------------------------------------------------

TEST(ThreadRun, CreateInvalidArgsFault)
{
	// Invalid priority (4000 > 3071) and undersized stack (0x100 < 0x1000)
	// must each return CELL_EINVAL without creating a thread.
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x200), li(5, 0), li(6, 4000), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(3, 0x2004), li(4, 0x200), li(5, 0), li(6, 300), li(7, 0x100), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEinval));
	EXPECT_EQ(r.steps, 20u);
	EXPECT_EQ(k.thread_count(), 1u); // no thread was created
}

TEST(ThreadRun, JoinNonexistentFaults)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, -1), li(4, 0x2008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEsrch));
	EXPECT_EQ(r.steps, 6u);
}

TEST(ThreadRun, SelfJoinFaults)
{
	// Root joining itself must fail with CELL_EDEADLK instead of blocking.
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0), li(4, 0x2008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEdeadlk));
	EXPECT_EQ(r.steps, 6u);
}

TEST(ThreadRun, DetachedCannotBeJoined)
{
	// create with flags 0 (detached, not joinable): a later join returns
	// CELL_EINVAL immediately.
	MemorySpace mem;
	program(mem, 0x200, {li(3, 9), li(11, kSysPpuThreadExit), sc_inst()});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x200), li(5, 0), li(6, 300), li(7, 0x1000), li(8, 0), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x2000), li(4, 0x2008), li(11, kSysPpuThreadJoin), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEinval));
	EXPECT_EQ(r.steps, 15u);
	// The join rejected the detached child immediately, so the root exited
	// while the child was still pending (it got no chance to run).
	ASSERT_EQ(k.thread_count(), 2u);
	EXPECT_FALSE(k.thread_at(1).exited);
}

TEST(ThreadRun, DeadlockDetected)
{
	// Root creates A and B (both joinable) and joins A; A joins B and B joins
	// A, so eventually no thread is runnable: the scheduler flags a deadlock
	// rather than spinning forever.
	MemorySpace mem;
	program(mem, 0x400, {ld(3, 0, 0x2020), li(4, 0x2010), li(11, kSysPpuThreadJoin), sc_inst()});
	program(mem, 0x600, {ld(3, 0, 0x2000), li(4, 0x2018), li(11, kSysPpuThreadJoin), sc_inst()});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x400), li(5, 0), li(6, 300), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(3, 0x2020), li(4, 0x600), li(5, 0), li(6, 300), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x2000), li(4, 0x2008), li(11, kSysPpuThreadJoin), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	EXPECT_FALSE(r.exited);
	EXPECT_TRUE(r.deadlock);
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.steps, 30u);
	ASSERT_EQ(k.thread_count(), 3u);
}

// ---------------------------------------------------------------------------
// Created-thread metadata
// ---------------------------------------------------------------------------

TEST(ThreadRun, CreateStoresThreadMetadata)
{
	MemorySpace mem;
	for (std::size_t i = 0; i < 7; i++)
	{
		mem.raw()[0x3000 + i] = static_cast<std::uint8_t>("worker"[i]);
	}
	program(mem, 0x600, {li(3, 1), li(11, kSysPpuThreadExit), sc_inst()});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x600), li(5, 0x2a), li(6, 500), li(7, 0x1000), lis(8, 0x1000), li(9, 0x3000),
		li(11, kSysPpuThreadCreate), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 0);
	EXPECT_EQ(r.steps, 11u);

	ASSERT_EQ(k.thread_count(), 2u);
	const PpuVirtualThread& t = k.thread_at(1);
	EXPECT_EQ(t.id, 1u);
	EXPECT_EQ(rdu64(mem.raw() + 0x2000), 1u); // tid out-param
	EXPECT_EQ(t.priority, 500u);
	EXPECT_TRUE(t.joinable);
	EXPECT_FALSE(t.primary);
	EXPECT_EQ(t.stack_size, 0x1000u);
	EXPECT_GE(t.stack_base, kStackRegionStart);
	EXPECT_LE(t.stack_base + t.stack_size, kStackRegionEnd);
	EXPECT_EQ(t.ctx.gpr[1], t.stack_base + t.stack_size); // r1 = stack top
	EXPECT_EQ(t.ctx.gpr[3], 0x2au);                       // r3 = thread arg
	EXPECT_EQ(t.ctx.nia, 0x600u);                         // entry point
	EXPECT_STREQ(t.name.data(), "worker");
}