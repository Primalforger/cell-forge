// PPU thread atexit-hook completion tests (slice: syscalls 54, 55, 59)
//
// Exercises the thread atexit family:
//   54 sys_ppu_thread_atexitspawn    (hook launches a dedicated thread)
//   55 sys_ppu_thread_atexitregister (hook runs inline on the exiting thread)
//   59 sys_ppu_thread_atexitunregister (drop hooks matching func+flags)
// against kernel.cpp's PpuKernel. Semantics mirror rpcs3 `ppu_thread` atexit
// hooks: a fixed 8-slot table per thread (full -> CELL_EAGAIN, null func ->
// CELL_EINVAL), LIFO drain on sys_ppu_thread_exit, inline hooks resumed
// through a 2-word `li r11, EXIT; sc` trampoline planted on the exiting
// thread's stack, spawn hooks pushed as fresh (parent-priority) runnable
// threads. The original exit value always wins over any hook return value.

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

std::uint64_t rdu64(const std::uint8_t* p)
{
	std::uint64_t v = 0;
	for (std::size_t i = 0; i < 8; i++)
	{
		v = (v << 8) | p[i];
	}
	return v;
}

std::uint32_t rdu32(const std::uint8_t* p)
{
	return (static_cast<std::uint32_t>(p[0]) << 24) |
	       (static_cast<std::uint32_t>(p[1]) << 16) |
	       (static_cast<std::uint32_t>(p[2]) << 8) |
	       static_cast<std::uint32_t>(p[3]);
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

std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t stw(std::uint32_t rs, std::uint32_t ra, std::int16_t d)
{
	return (36u << 26) | (rs << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t ori(std::uint32_t ra, std::uint32_t rs, std::uint16_t imm)
{
	return (24u << 26) | (ra << 21) | (rs << 16) | imm;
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

std::uint32_t blr()
{
	return 0x4E800020u;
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

// Friendly (sys 41) create: writes the child tid to `tid_out` as a guest u64
// and leaves the child runnable at `entry` with the given priority.
void friendly_create(PpuState& c, std::uint32_t tid_out, std::uint32_t entry,
    std::uint32_t prio, std::uint32_t stacksize, std::uint32_t joinable)
{
	c.gpr[3] = tid_out;
	c.gpr[4] = entry;
	c.gpr[5] = 0;
	c.gpr[6] = prio;
	c.gpr[7] = stacksize;
	c.gpr[8] = joinable;
	c.gpr[9] = 0;
	setup_syscall(c, kSysPpuThreadCreate);
}

} // namespace

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

TEST(SyscallTable, PpuThreadAtexitSyscallsRegisteredAndImplemented)
{
	MemorySpace mem;
	PpuKernel k;

	// Seed the scheduler table (the atexit handlers read threads_[current_]);
	// the friendly create leaves one runnable thread in it.
	PpuState c{mem};
	friendly_create(c, 0x4000, 0x200, 300, 0x1000, 0x10000000);
	ASSERT_TRUE(k.dispatch(c).handled);
	ASSERT_EQ(k.thread_count(), 1u);

	const std::uint32_t ids[] = {
	    kSysPpuThreadAtexitSpawn,
	    kSysPpuThreadAtexitRegister,
	    kSysPpuThreadAtexitUnregister,
	};
	for (std::uint32_t id : ids)
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_NE(e, nullptr);
		EXPECT_TRUE(e->implemented);
		PpuState d{mem};
		setup_syscall(d, id);
		ASSERT_TRUE(k.dispatch(d).handled);
	}
	// Signature shapes: spawn(func, arg, flags), register(func, arg, flags),
	// unregister(func, flags).
	EXPECT_EQ(syscall_lookup(kSysPpuThreadAtexitSpawn)->nargs, 3u);
	EXPECT_EQ(syscall_lookup(kSysPpuThreadAtexitRegister)->nargs, 3u);
	EXPECT_EQ(syscall_lookup(kSysPpuThreadAtexitUnregister)->nargs, 2u);
}

// ---------------------------------------------------------------------------
// Validation: null func, full table
// ---------------------------------------------------------------------------

TEST(PpuThreadAtexit, RegisterNullFuncFaultsEinval)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0), li(4, 0), li(5, 0), li(11, kSysPpuThreadAtexitRegister), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEinval));
	EXPECT_EQ(k.thread_at(0).atexit_.size(), 0u); // nothing registered
}

TEST(PpuThreadAtexit, SpawnNullFuncFaultsEinval)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0), li(4, 0), li(5, 0), li(11, kSysPpuThreadAtexitSpawn), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEinval));
	EXPECT_EQ(k.thread_count(), 1u); // nothing registered, nothing spawned
}

TEST(PpuThreadAtexit, FullTableOverflowsEagain)
{
	// 8 registers fill the table; the 9th (a spawn) must fail with EAGAIN.
	// Root quits via sys_process_exit, which does not drain atexit hooks.
	MemorySpace mem;
	std::uint8_t* ram = mem.raw();
	std::uint32_t at = 0x100;
	for (std::uint32_t i = 0; i < kMaxAtexitHandlers; i++)
	{
		put32(ram + at, li(3, 0x200)); at += 4;
		put32(ram + at, li(4, static_cast<std::int16_t>(i))); at += 4;
		put32(ram + at, li(5, 0)); at += 4;
		put32(ram + at, li(11, kSysPpuThreadAtexitRegister)); at += 4;
		put32(ram + at, sc_inst()); at += 4;
	}
	put32(ram + at, li(3, 0x200)); at += 4;
	put32(ram + at, li(4, 0)); at += 4;
	put32(ram + at, li(5, 0)); at += 4;
	put32(ram + at, li(11, kSysPpuThreadAtexitSpawn)); at += 4;
	put32(ram + at, sc_inst()); at += 4;
	put32(ram + at, li(11, kSysProcessExit)); at += 4;
	put32(ram + at, sc_inst());
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEagain));
	EXPECT_EQ(k.thread_count(), 1u);            // no spawn thread was created
	EXPECT_EQ(k.thread_at(0).atexit_.size(), kMaxAtexitHandlers);
}

// ---------------------------------------------------------------------------
// Inline hooks: run at exit, drain LIFO, preserve the original exit value
// ---------------------------------------------------------------------------

TEST(PpuThreadAtexit, InlineHookRunsAtExitAndPreservesExitValue)
{
	// Root pushes a frame (the primary's initial r1 is the RAM top, just past
	// the region the kernel may write), then registers func 0x200 as an inline
	// hook and exits with 41. The hook writes a magic marker and returns; the
	// process must still exit with the original 41, not the hook's return.
	MemorySpace mem;
	program(mem, 0x200, {
		lis(5, 0x1234), addi(5, 5, 0x5678), // marker value 0x12345678
		li(4, 0x4008),
		stw(5, 4, 0),
		blr(),
	});
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x200), li(4, 0), li(5, 0), li(11, kSysPpuThreadAtexitRegister), sc_inst(),
		li(3, 41), li(11, kSysPpuThreadExit), sc_inst(),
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
	EXPECT_EQ(r.exit_code, 41);
	EXPECT_EQ(rdu32(mem.raw() + 0x4008), 0x12345678u); // hook did run
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_TRUE(k.thread_at(0).exited);
	EXPECT_EQ(k.thread_at(0).exit_value, 41); // original value kept
}

TEST(PpuThreadAtexit, InlineHooksDrainLifo)
{
	// Register the same func twice (arg 10 then 20); LIFO drain must run the
	// *later* hook first, so seq[0] = 20 and seq[1] = 10. Each hook appends
	// its arg to a sequence buffer and bumps a shared counter.
	MemorySpace mem;
	put32(mem.raw() + 0x4030, 0); // seq index
	program(mem, 0x200, {
		li(4, 0x4030),       // &count
		lwz(5, 4, 0),        // count
		add(6, 5, 5),        // 2*count
		add(6, 6, 6),        // 4*count (byte stride)
		addi(8, 6, 0x4000),  // &seq[count]
		stw(3, 8, 0),        // seq[count] = arg
		addi(5, 5, 1),
		stw(5, 4, 0),        // count++
		blr(),
	});
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x200), li(4, 10), li(5, 0), li(11, kSysPpuThreadAtexitRegister), sc_inst(),
		li(3, 0x200), li(4, 20), li(5, 0), li(11, kSysPpuThreadAtexitRegister), sc_inst(),
		li(3, 0), li(11, kSysPpuThreadExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0);
	EXPECT_EQ(rdu32(mem.raw() + 0x4000), 20u); // LIFO: 20 ran first
	EXPECT_EQ(rdu32(mem.raw() + 0x4004), 10u);
	EXPECT_EQ(rdu32(mem.raw() + 0x4030), 2u);
}

TEST(PpuThreadAtexit, MisalignedStackDropsInlineHook)
{
	// The kernel cannot safely plant the return trampoline when sp is
	// misaligned, so it must drop the hook (best-effort) rather than launch
	// it; the exit still completes with the original value.
	MemorySpace mem;
	program(mem, 0x200, {
		lis(5, 0x1234), addi(5, 5, 0x5678),
		li(4, 0x4008),
		stw(5, 4, 0),
		blr(),
	});
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x200), li(4, 0), li(5, 0), li(11, kSysPpuThreadAtexitRegister), sc_inst(),
		addi(1, 1, -1), // now sp & 3 == 0x3
		li(3, 9), li(11, kSysPpuThreadExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 9);
	EXPECT_EQ(rdu32(mem.raw() + 0x4008), 0u); // hook never ran
	EXPECT_EQ(k.thread_at(0).exit_value, 9);
}

// ---------------------------------------------------------------------------
// Unregistration (59)
// ---------------------------------------------------------------------------

TEST(PpuThreadAtexit, UnregisterSkipsMatchingHooks)
{
	// Two hooks with distinct func+flags. Unregistering func A (flags 0) must
	// leave only B to run at exit: A's marker stays 0, B's is set.
	MemorySpace mem;
	program(mem, 0x200, {
		lis(5, 0x1111), addi(5, 5, 0x2222),
		li(4, 0x4008),
		stw(5, 4, 0),
		blr(),
	});
	program(mem, 0x400, {
		lis(5, 0x3333), addi(5, 5, 0x4444),
		li(4, 0x400c),
		stw(5, 4, 0),
		blr(),
	});
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x200), li(4, 0), li(5, 0), li(11, kSysPpuThreadAtexitRegister), sc_inst(),
		li(3, 0x400), li(4, 0), li(5, 1), li(11, kSysPpuThreadAtexitRegister), sc_inst(),
		li(3, 0x200), li(4, 0), li(11, kSysPpuThreadAtexitUnregister), sc_inst(),
		li(3, 0), li(11, kSysPpuThreadExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0);
	EXPECT_EQ(rdu32(mem.raw() + 0x4008), 0u);          // A was unregistered
	EXPECT_EQ(rdu32(mem.raw() + 0x400c), 0x33334444u); // B ran
}

// ---------------------------------------------------------------------------
// Spawn hooks (54): a dedicated thread launched at exit
// ---------------------------------------------------------------------------

TEST(PpuThreadAtexit, SpawnHookLaunchesDedicatedThread)
{
	// A joinable child (priority 10) registers a spawn hook and exits with 5.
	// The hook launches a fresh thread that inherits the child's priority, so
	// it is scheduled ahead of the (prioritized 100) root; the spawned thread
	// writes a marker and exits with 7, then the root resumes, joins the child
	// and exits the process with the child's 5.
	MemorySpace mem;
	program(mem, 0x600, {
		lis(3, 0xdead), ori(3, 3, 0xbeef),
		li(4, 0x3000),
		stw(3, 4, 0),
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x400, {
		li(3, 0x600), li(4, 0), li(5, 0), li(11, kSysPpuThreadAtexitSpawn), sc_inst(),
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, 0x400), li(5, 0), li(6, 10), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x2000), li(4, 0x2010), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x2010), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(r.exit_code, 5);
	EXPECT_EQ(rdu64(mem.raw() + 0x2010), 5u); // joined child value

	// The spawned thread ran to completion before the process ended.
	EXPECT_EQ(rdu32(mem.raw() + 0x3000), 0xdeadbeefu);
	ASSERT_EQ(k.thread_count(), 3u); // root, child, atexit thread
	const PpuVirtualThread& child = k.thread_at(1);
	EXPECT_TRUE(child.exited);
	EXPECT_EQ(child.exit_value, 5);
	const PpuVirtualThread& spawned = k.thread_at(2);
	EXPECT_TRUE(spawned.exited);
	EXPECT_EQ(spawned.exit_value, 7);
	EXPECT_STREQ(spawned.name.data(), "atexit");
	EXPECT_EQ(spawned.stack_size, kAtexitSpawnStackSize);
}