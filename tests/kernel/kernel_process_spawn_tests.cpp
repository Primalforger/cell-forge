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

std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t stw(std::uint32_t rs, std::uint32_t ra, std::int16_t d)
{
	return (36u << 26) | (rs << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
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

void be16(std::uint8_t* p, std::uint16_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 8);
	p[1] = static_cast<std::uint8_t>(v);
}

void be32(std::uint8_t* p, std::uint32_t v)
{
	put32(p, v);
}

void be64(std::uint8_t* p, std::uint64_t v)
{
	for (int i = 7; i >= 0; i--)
	{
		p[i] = static_cast<std::uint8_t>(v);
		v >>= 8;
	}
}

// Minimal big-endian ELF64 ET_EXEC (EM_PPC64) with a single PT_LOAD holding
// `words` at `vaddr` and optional trailing BSS -- enough for ppu_load_elf.
std::vector<std::uint8_t> build_elf(std::uint32_t entry, std::uint32_t vaddr,
                                    std::initializer_list<std::uint32_t> words,
                                    std::uint32_t bss = 0)
{
	std::vector<std::uint8_t> b(64 + 56);
	b[0] = 0x7f;
	b[1] = 'E';
	b[2] = 'L';
	b[3] = 'F';
	b[4] = 2; // ELFCLASS64
	b[5] = 2; // big-endian
	b[6] = 1;
	be16(b.data() + 16, 2);  // ET_EXEC
	be16(b.data() + 18, 21); // EM_PPC64
	be32(b.data() + 20, 1);  // e_version
	be64(b.data() + 24, entry);
	be64(b.data() + 32, 64); // e_phoff
	be16(b.data() + 54, 56); // e_phentsize
	be16(b.data() + 56, 1);  // e_phnum
	std::uint8_t* ph = b.data() + 64;
	const std::uint32_t filesz = static_cast<std::uint32_t>(words.size()) * 4;
	be32(ph + 0, 1);     // PT_LOAD
	be32(ph + 4, 5);     // R+X
	be64(ph + 8, 120);   // p_offset: payload after the 64+56 headers
	be64(ph + 16, vaddr);
	be64(ph + 24, vaddr);
	be64(ph + 32, filesz);
	be64(ph + 40, filesz + bss);
	const std::size_t pos = b.size();
	b.resize(pos + filesz);
	std::size_t i = 0;
	for (std::uint32_t w : words)
	{
		be32(b.data() + pos + i, w);
		i += 4;
	}
	return b;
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

// ---------------------------------------------------------------------------
// _sys_process_spawn (slice S2)
// ---------------------------------------------------------------------------

TEST(ProcessSpawn, RegisteredAndImplemented)
{
	const SyscallEntry* e = syscall_lookup(kSysProcessSpawn);
	ASSERT_TRUE(e != nullptr);
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_process_spawn");
	EXPECT_EQ(e->nargs, 7u);
}

TEST(ProcessSpawn, ArgValidation)
{
	MemorySpace mem;
	PpuKernel k;
	k.set_spawn_image(build_elf(0x1000, 0x1000, {li(3, 0), sc_inst()}), "probe");

	// Null pid_out -> EFAULT.
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = 600;
		setup_syscall(c, kSysProcessSpawn);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
	// Out-of-range priority -> EINVAL.
	for (const std::int32_t bad : {-1, 4000})
	{
		PpuState c{mem};
		c.gpr[3] = 0x2000;
		c.gpr[4] = static_cast<std::uint32_t>(bad);
		setup_syscall(c, kSysProcessSpawn);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval);
	}
	EXPECT_EQ(k.process_count(), 0u);
}

TEST(ProcessSpawn, MissingImageReportsEnoent)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	c.gpr[3] = 0x2000;
	c.gpr[4] = 600;
	setup_syscall(c, kSysProcessSpawn);
	const DispatchOutcome out = k.dispatch(c);
	ASSERT_TRUE(out.handled);
	EXPECT_EQ(c.gpr[3], kCellEnoent);
	EXPECT_EQ(k.process_count(), 0u);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 0u); // pid_out untouched
}

TEST(ProcessSpawn, InvalidImageReportsEnoent)
{
	MemorySpace mem;
	PpuKernel k;
	// A bogus (non-ELF) payload cannot be loaded.
	k.set_spawn_image(std::vector<u8>{1, 2, 3}, "bad");
	PpuState c{mem};
	c.gpr[3] = 0x2000;
	c.gpr[4] = 600;
	setup_syscall(c, kSysProcessSpawn);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEnoent);
	EXPECT_EQ(k.process_count(), 0u);
}

TEST(ProcessSpawn, BareDispatchCreatesRecordAndChildThread)
{
	MemorySpace mem;
	PpuKernel k;
	k.set_spawn_image(build_elf(0x1000, 0x1000, {
		li(3, 0), li(11, kSysPpuThreadExit), sc_inst(),
	}), "dolly");

	PpuState c{mem};
	c.gpr[3] = 0x2000;
	c.gpr[4] = 600;
	setup_syscall(c, kSysProcessSpawn);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 2u); // first child: root is pid 1

	ASSERT_EQ(k.process_count(), 1u);
	EXPECT_EQ(k.process_at(0).pid, 2u);
	EXPECT_EQ(k.process_at(0).parent_pid, 1u);
	EXPECT_TRUE(k.process_at(0).alive);
	EXPECT_EQ(k.process_at(0).image, "dolly");

	ASSERT_EQ(k.thread_count(), 1u);
	const PpuVirtualThread& ch = k.thread_at(0);
	EXPECT_EQ(ch.pid, 2u);
	EXPECT_TRUE(ch.primary);
	EXPECT_EQ(ch.ctx.nia, 0x1000u);
	EXPECT_EQ(ch.stack_size, kPrimaryStackSize);
	EXPECT_GT(ch.ctx.gpr[1], ch.stack_base); // fresh primary stack pointer
	EXPECT_FALSE(k.has_spawn_image());       // image consumed on spawn
}

TEST(ProcessSpawn, ChildRunsInSharedMemory)
{
	MemorySpace mem;
// Child: increments the shared u32 counter at 0x2100, exits 0.
	const auto child = build_elf(0x1000, 0x1000, {
		li(5, 0x2100),
		lwz(3, 5, 0), addi(3, 3, 1), stw(3, 5, 0),
		li(3, 0), li(11, kSysPpuThreadExit), sc_inst(),
	});
	// Root: spawns the child, yields, exits 0x41.
	program(mem, 0x100, {
		li(3, 0x2030), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		std_inst(3, 0, 0x2038),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "counter");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x41);
	EXPECT_EQ(rdu64(mem.raw() + 0x2038), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rd32(mem.raw() + 0x2100), 1u); // child incremented shared RAM

	ASSERT_EQ(k.process_count(), 2u);
	EXPECT_EQ(k.process_at(1).pid, 2u);
	EXPECT_EQ(k.process_at(1).parent_pid, 1u);
	EXPECT_FALSE(k.process_at(1).alive); // child primary exited
	EXPECT_EQ(k.process_at(1).exit_status, 0);
	// Thread pids distinguish the two processes after the run.
	EXPECT_EQ(k.thread_at(0).pid, 1u);
	EXPECT_EQ(k.thread_at(1).pid, 2u);
}

TEST(ProcessSpawn, ChildGetsOwnPid)
{
	MemorySpace mem;
	const auto child = build_elf(0x1000, 0x1000, {
		li(11, kSysProcessGetpid), sc_inst(),
		std_inst(3, 0, 0x2110),
		li(3, 0), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(11, kSysProcessGetpid), sc_inst(),
		std_inst(3, 0, 0x2120),
		li(3, 0x2130), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "self-identity");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(rdu64(mem.raw() + 0x2120), 1ull); // root keeps pid 1
	EXPECT_EQ(rdu64(mem.raw() + 0x2110), 2ull); // child sees pid 2
}

TEST(ProcessSpawn, ChildProcessExitKillsOnlyChild)
{
	MemorySpace mem;
	// Child calls _sys_process_exit(0x33): its process must terminate without
	// ending the root's run.
	const auto child = build_elf(0x1000, 0x1000, {
		li(3, 0x33), li(11, kSysProcessExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2030), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "exiter");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x41); // root still controls the run exit
ASSERT_EQ(k.process_count(), 2u);
	EXPECT_FALSE(k.process_at(1).alive);
	EXPECT_EQ(k.process_at(1).exit_status, 0x33);
}

TEST(ProcessWait, ImmediateDeadChildReportsStatus)
{
	MemorySpace mem;
	// Child exits 0x33 via _sys_process_exit before the root waits.
	const auto child = build_elf(0x1000, 0x1000, {
		li(3, 0x33), li(11, kSysProcessExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(), // child runs and exits 0x33
		// wait_for_child(2, &0x2040, 0) -> immediate report of 0x33
		li(3, 2), li(4, 0x2040), li(5, 0), li(11, kSysProcessWaitForChild), sc_inst(),
		std_inst(3, 0, 0x2050),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "quick-exit");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x41);
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2040), 0x33ull); // reported exit status
	EXPECT_FALSE(k.process_at(1).alive);
	EXPECT_EQ(k.process_at(1).exit_status, 0x33);
}

TEST(ProcessWait, BlocksUntilChildDiesAndWritesStatus)
{
	MemorySpace mem;
	// Child exits 0x22; the root blocks in wait_for_child until it dies.
	const auto child = build_elf(0x1000, 0x1000, {
		li(3, 0x22), li(11, kSysProcessExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		// No yield: the root parks in wait_for_child and the child still runs.
		li(3, 2), li(4, 0x2040), li(5, 0), li(11, kSysProcessWaitForChild), sc_inst(),
		std_inst(3, 0, 0x2050),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "blocker");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, 0x41);
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2040), 0x22ull); // wakeup wrote the status
	EXPECT_FALSE(k.process_at(1).alive);
	EXPECT_EQ(k.process_at(1).exit_status, 0x22);
}

TEST(ProcessWait, NonChildReportedEperm)
{
	MemorySpace mem;
	// Child (pid 2) waits on the root process (pid 1): not its child -> EPERM.
	const auto child = build_elf(0x1000, 0x1000, {
		li(3, 1), li(4, 0x2200), li(5, 0), li(11, kSysProcessWaitForChild), sc_inst(),
		std_inst(3, 0, 0x2210),
		li(3, 0x42), li(11, kSysProcessExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "smart");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0x41);
	EXPECT_EQ(rdu64(mem.raw() + 0x2210), static_cast<std::uint64_t>(kCellEperm));
}

TEST(ProcessWait, BadStatusPointerFaults)
{
	MemorySpace mem;
	const auto child = build_elf(0x1000, 0x1000, {
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 2), li(4, -1), li(5, 0), li(11, kSysProcessWaitForChild), sc_inst(), // 0xFFFFFFFF: past RAM
		std_inst(3, 0, 0x2050),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "pauser");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0x41);
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), static_cast<std::uint64_t>(kCellEfault));
}

TEST(ProcessWait, NullStatusPointerAllowed)
{
	MemorySpace mem;
	const auto child = build_elf(0x1000, 0x1000, {
		li(3, 0x15), li(11, kSysProcessExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2000), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 2), li(4, 0), li(5, 0), li(11, kSysProcessWaitForChild), sc_inst(),
		std_inst(3, 0, 0x2050),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "nowait");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0x41);
	EXPECT_EQ(rdu64(mem.raw() + 0x2050), static_cast<std::uint64_t>(kCellOk));
	EXPECT_FALSE(k.process_at(1).alive);
	EXPECT_EQ(k.process_at(1).exit_status, 0x15);
}

TEST(ProcessGuid, ParamsfoNoTitleReportsEnoent)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	c.gpr[3] = 0x2000;
	setup_syscall(c, kSysProcessGetParamsfo);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEnoent);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 0u); // buffer untouched
}

TEST(ProcessGuid, ParamsfoReportsConfiguredTitle)
{
	MemorySpace mem;
	PpuKernel k;
	k.set_title_id("BLUS30001");
	PpuState c{mem};
	c.gpr[3] = 0x2000;
	setup_syscall(c, kSysProcessGetParamsfo);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	EXPECT_EQ(mem.raw()[0x2000], 0); // offset 0 stays zeroed
	EXPECT_EQ(mem.raw()[0x2001], 'B');
	EXPECT_EQ(mem.raw()[0x2009], '1');
	EXPECT_EQ(mem.raw()[0x200A], 0); // 9-byte cap, rest zeroed
	EXPECT_EQ(mem.raw()[0x203F], 0); // tail of the 0x40 buffer
}

TEST(ProcessGuid, ParamsfoBadBufferFaults)
{
	MemorySpace mem;
	PpuKernel k;
	for (const std::uint32_t bad : {0u, 0xffffffffu})
	{
		PpuState c{mem};
		c.gpr[3] = bad;
		setup_syscall(c, kSysProcessGetParamsfo);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault);
	}
}

TEST(ProcessGuid, PpuGuidReportsPid)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	c.gpr[3] = 0x2040;
	setup_syscall(c, kSysProcessGetPpuGuid);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2040), 1ull); // bare kernel's own pid
}

TEST(ProcessGuid, PpuGuidBadPointerFaults)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	c.gpr[3] = 0;
	setup_syscall(c, kSysProcessGetPpuGuid);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEfault);
}

TEST(ProcessGuid, IdentitiesDuringRun)
{
	MemorySpace mem;
	// Child reads paramsfo (title configured) and its own ppu guid.
	const auto child = build_elf(0x1000, 0x1000, {
		li(3, 0x2300), li(11, kSysProcessGetParamsfo), sc_inst(),
		std_inst(3, 0, 0x2310),
		li(3, 0x2320), li(11, kSysProcessGetPpuGuid), sc_inst(),
		std_inst(3, 0, 0x2330),
		li(3, 0), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		// root ppu guid before spawning: pid 1
		li(3, 0x2200), li(11, kSysProcessGetPpuGuid), sc_inst(),
		std_inst(3, 0, 0x2210),
		li(3, 0x2000), li(4, kDefaultThreadPriority), li(5, 0), li(6, 0), li(7, 0), li(8, 0), li(9, 0),
		li(11, kSysProcessSpawn), sc_inst(),
		li(11, kSysPpuThreadYield), sc_inst(),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_spawn_image(child, "guid");
	k.set_title_id("PS3TEST01");

	const KernelRunResult r = k.run(st, 512);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0x41);
	EXPECT_EQ(rdu64(mem.raw() + 0x2200), 1ull); // root guid = pid 1
	EXPECT_EQ(rdu64(mem.raw() + 0x2320), 2ull); // child guid = pid 2
	EXPECT_EQ(rdu64(mem.raw() + 0x2330), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(rdu64(mem.raw() + 0x2310), static_cast<std::uint64_t>(kCellOk));
	EXPECT_EQ(mem.raw()[0x2301], 'P');
	EXPECT_EQ(mem.raw()[0x2309], '1');
	EXPECT_EQ(mem.raw()[0x230A], 0);
}
