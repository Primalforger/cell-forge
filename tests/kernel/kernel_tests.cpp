#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/ppu/loader.h"
#include "../../src/ppu/state.h"
#include "../../src/memory/memory_space.h"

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

std::uint32_t sc_inst()
{
	return 17u << 26; // lev = 0
}

// tw 31, r0, r0 -> always traps (signed compare TO=31).
std::uint32_t tw_trap()
{
	return 0x7fe00008u;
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
// Registry scaffold
// ---------------------------------------------------------------------------

TEST(SyscallTable, KnownEntriesRegistered)
{
	EXPECT_TRUE(syscall_lookup(1) != nullptr);
	EXPECT_TRUE(syscall_lookup(3) != nullptr);
	EXPECT_TRUE(syscall_lookup(145) != nullptr);
	EXPECT_TRUE(syscall_lookup(147) != nullptr);
	EXPECT_TRUE(syscall_lookup(402) != nullptr);
	EXPECT_TRUE(syscall_lookup(403) != nullptr);

	const SyscallEntry* e = syscall_lookup(1);
	EXPECT_EQ(e->name, "sys_process_getpid");
	EXPECT_TRUE(e->implemented);

	e = syscall_lookup(3);
	EXPECT_EQ(e->name, "sys_process_exit");
	EXPECT_TRUE(e->implemented);

	e = syscall_lookup(147);
	EXPECT_EQ(e->name, "sys_time_get_timebase_frequency");
	EXPECT_TRUE(e->implemented);
}

TEST(SyscallTable, UnknownIdReturnsNull)
{
	EXPECT_EQ(syscall_lookup(0), nullptr);
	EXPECT_EQ(syscall_lookup(0xffffffffu), nullptr);
	EXPECT_EQ(syscall_lookup(500), nullptr);
}

TEST(SyscallTable, SortedAscendingById)
{
	for (std::size_t i = 1; i < syscall_table_size(); i++)
	{
		EXPECT_GT(syscall_table()[i].id, syscall_table()[i - 1].id) << "table order at " << i;
	}
}

TEST(SyscallTable, AllRegisteredEntriesImplemented)
{
	// Every registered syscall is now implemented (slice T finished the last
	// stub, sys_prx_load_module). Unknown ids return nullptr.
	for (std::size_t i = 0; i < syscall_table_size(); i++)
	{
		EXPECT_TRUE(syscall_table()[i].implemented) << "stub remains at id "
		                                            << syscall_table()[i].id;
	}
	EXPECT_EQ(syscall_lookup(480)->name, "sys_prx_load_module");
	EXPECT_TRUE(syscall_lookup(480)->implemented);
}

// ---------------------------------------------------------------------------
// Dispatch (LV2 semantics; return value lands in r3)
// ---------------------------------------------------------------------------

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

TEST(SyscallTable, ThreadSyscallsRegisteredAndImplemented)
{
	for (const u32 id : {41u, 42u, 43u, 44u, 45u, 46u, 56u, 57u, 58u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing entry for id " << id;
		EXPECT_TRUE(e->implemented) << "id " << id << " not implemented";
	}
	EXPECT_EQ(syscall_lookup(41)->name, "sys_ppu_thread_create");
	EXPECT_EQ(syscall_lookup(42)->name, "sys_ppu_thread_exit");
	EXPECT_EQ(syscall_lookup(43)->name, "sys_ppu_thread_yield");
	EXPECT_EQ(syscall_lookup(44)->name, "sys_ppu_thread_join");
	EXPECT_EQ(syscall_lookup(45)->name, "sys_ppu_thread_detach");
	EXPECT_EQ(syscall_lookup(46)->name, "sys_ppu_thread_get_join_state");
	EXPECT_EQ(syscall_lookup(56)->name, "sys_ppu_thread_rename");
	EXPECT_EQ(syscall_lookup(57)->name, "sys_ppu_thread_recover_page_fault");
	EXPECT_EQ(syscall_lookup(58)->name, "sys_ppu_thread_get_page_fault_context");
}

TEST(SyscallTable, DebugPpuExceptionHandlerIsAStub)
{
	const SyscallEntry* e = syscall_lookup(988);
	ASSERT_NE(e, nullptr);
	EXPECT_EQ(e->name, "sys_dbg_ppu_exception_handler");
	EXPECT_TRUE(e->implemented);
}

TEST(Dispatch, DebugPpuExceptionHandlerReturnsCellOk)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	setup_syscall(st, kSysDbgPpuExceptionHandler);
	st.gpr[3] = 0x1234;

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);
}

TEST(Dispatch, GetpidReturnsConfiguredPid)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	k.set_pid(0x42);
	setup_syscall(st, kSysProcessGetpid);

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], static_cast<std::uint64_t>(0x42u));
	// dispatch itself never advances nia / touches halted.
	EXPECT_EQ(st.nia, 0u);
	EXPECT_TRUE(st.halted);
}

TEST(Dispatch, ProcessExitRecordsStatus)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	setup_syscall(st, kSysProcessExit);
	st.gpr[3] = 42;

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::ProcessExit);
	EXPECT_EQ(k.exit_code(), 42);
}

TEST(Dispatch, ProcessExitNegativeStatusSignExtends)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	setup_syscall(st, kSysProcessExit);
	st.gpr[3] = static_cast<std::uint64_t>(-1);

	EXPECT_EQ(k.dispatch(st).result, DispatchResult::ProcessExit);
	EXPECT_EQ(k.exit_code(), -1);
}

TEST(Dispatch, TimebaseFrequencyIs79800000)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	setup_syscall(st, kSysTimeGetTimebaseFrequency);

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kTimebaseFrequency);
	EXPECT_EQ(kTimebaseFrequency, 79'800'000ull); // Cell PPE timebase, 79.8 MHz
}

namespace {

void fixed_now(cellforge::kernel::u64& sec, cellforge::kernel::u64& nsec)
{
	sec = 0x1122334455667788ull;
	nsec = 0xaabbccddeeff0011ull;
}

} // namespace

TEST(Dispatch, CurrentTimeWritesBigEndianOutParams)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	k.set_clock(fixed_now);
	st.gpr[3] = 0x1000; // sec out-param
	st.gpr[4] = 0x1008; // nsec out-param
	setup_syscall(st, kSysTimeGetCurrentTime);

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(st.gpr[3], kCellOk);

	const std::uint8_t* sec = mem.raw() + 0x1000;
	const std::uint8_t* nsec = mem.raw() + 0x1008;
	const std::uint8_t exp_sec[] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
	const std::uint8_t exp_nsec[] = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x00, 0x11};
	EXPECT_EQ(std::memcmp(sec, exp_sec, 8), 0);
	EXPECT_EQ(std::memcmp(nsec, exp_nsec, 8), 0);
}

TEST(Dispatch, CurrentTimeBadPointerFaults)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	k.set_clock(fixed_now);
	st.gpr[3] = static_cast<std::uint64_t>(MemorySpace::kRamSize); // out of main RAM
	st.gpr[4] = 0x1000;
	setup_syscall(st, kSysTimeGetCurrentTime);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEfault);
}

TEST(Dispatch, TtyWriteDeliversBytesToConsole)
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
	st.gpr[4] = 0x2000;
	st.gpr[5] = 5;
	st.gpr[6] = 0x3000; // written-count out-param
	setup_syscall(st, kSysTtyWrite);

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(sink.str(), "hello");
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3000), 5u); // big-endian byte count
}

TEST(Dispatch, TtyWriteBadBufferFaults)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	k.set_console(nullptr);
	st.gpr[4] = 0x20000000; // beyond main RAM
	st.gpr[5] = 5;
	setup_syscall(st, kSysTtyWrite);

	ASSERT_TRUE(k.dispatch(st).handled);
	EXPECT_EQ(st.gpr[3], kCellEfault);
}

TEST(Dispatch, TtyReadReportsNoInput)
{
	MemorySpace mem;
	PpuState st{mem};
	PpuKernel k;
	st.gpr[6] = 0x4000; // nread out-param
	setup_syscall(st, kSysTtyRead);

	const DispatchOutcome out = k.dispatch(st);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(st.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x4000), 0u); // no input available
}

// ---------------------------------------------------------------------------
// Kernel-driven run loop
// ---------------------------------------------------------------------------

TEST(Run, ProgramExitsWithStatus)
{
	MemorySpace mem;
	program(mem, 0x100, {li(3, 7), li(11, 3), sc_inst()});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	EXPECT_TRUE(r.exited);
	EXPECT_FALSE(r.halted);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(r.exit_code, 7);
	EXPECT_EQ(r.syscall_id, kSysProcessExit);
	EXPECT_EQ(r.steps, 3u); // li, li, sc
}

TEST(Run, UnknownSyscallHalts)
{
	MemorySpace mem;
	program(mem, 0x100, {li(11, 0x270f), sc_inst()});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	EXPECT_FALSE(r.exited);
	EXPECT_TRUE(r.halted);
	EXPECT_TRUE(r.unhandled_syscall);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.syscall_id, 0x270fu);
	EXPECT_EQ(r.steps, 2u);
}

TEST(Run, ResumesAfterGetpidAndExits)
{
	MemorySpace mem;
	// getpid -> returns pid in r3 (thread resumes after the sc); then
	// overwrite r3, exit with 9.
	program(mem, 0x100, {li(11, kSysProcessGetpid), li(3, 9), li(11, kSysProcessExit), sc_inst()});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_pid(0xbad);

	const KernelRunResult r = k.run(st, 64);
	EXPECT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 9);
	EXPECT_EQ(r.steps, 4u); // getpid li, r3 li, exit li, exit sc
}

TEST(Run, TrapAfterSyscallIsNotRedispatched)
{
	MemorySpace mem;
	// A serviced getpid resumes at 0x108, where `tw 31,r0,r0` traps. The run
	// loop must report a plain halt instead of re-dispatching anything (the
	// stale syscall id must not leak into a second dispatch).
	program(mem, 0x100, {li(11, kSysProcessGetpid), sc_inst(), tw_trap(), li(11, 3), sc_inst()});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	EXPECT_FALSE(r.exited);
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.syscall_id, kSysProcessGetpid); // last attempted syscall
	EXPECT_EQ(r.steps, 3u);                     // getpid li, getpid sc, tw
}

TEST(Run, StepLimitIsRespected)
{
	MemorySpace mem;
	// Infinite loop (b r0) forever; budget 1000 must be respected.
	program(mem, 0x100, {(0x48000000u) /* b . */});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 1000);
	EXPECT_TRUE(r.step_limit);
	EXPECT_FALSE(r.exited);
	EXPECT_EQ(r.steps, 1000u);
}

TEST(Run, ZeroSyscallIdIsPlainHalt)
{
	// `sc` with r11 == 0 is not a serviced syscall (id 0 is undefined): the run
	// loop reports a plain halt rather than an unhandled-syscall fault.
	MemorySpace mem;
	program(mem, 0x100, {sc_inst()});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	EXPECT_TRUE(r.halted);
	EXPECT_FALSE(r.exited);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.syscall_id, 0u);
	EXPECT_EQ(r.steps, 1u);
}

TEST(Run, HostTickIsStepGated)
{
	// An infinite loop exercises the step gate rather than an early exit. The
	// first slice calls the host; the next call is only allowed after the
	// interval, so a 65k-step run sees exactly two calls.
	MemorySpace mem;
	program(mem, 0x100, {(0x48000000u) /* b . */});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	int calls = 0;
	k.set_host_tick([&calls] { ++calls; });

	const KernelRunResult r = k.run(st, kHostTickStepInterval + 10);
	EXPECT_TRUE(r.step_limit);
	EXPECT_EQ(r.steps, kHostTickStepInterval + 10);
	EXPECT_EQ(calls, 2);
}

TEST(KernelBoot, HomebrewThroughLoaderExitsWith42)
{
	// Load the real homebrew fixture (tests/ppu/data/homebrew.elf: computes
	// 6*7, then sys_process_exit) and run it under the kernel service layer.
	// Cross-checks the loader + kernel pipeline against the interpreter-only
	// expectations in PpuElfLoader.RunsHomebrewToSyscall.
	std::ifstream f(std::string(CELLFORGE_PPU_TEST_DATA_DIR) + "/homebrew.elf", std::ios::binary);
	ASSERT_TRUE(f.good());
	std::vector<std::uint8_t> elf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	ASSERT_FALSE(elf.empty());

	MemorySpace mem;
	PpuState st{mem};
	const auto load = cellforge::ppu::ppu_load_elf(st, elf.data(), elf.size());
	ASSERT_TRUE(load.ok);

	PpuKernel k;
	const KernelRunResult r = k.run(st, 64);
	EXPECT_TRUE(r.exited);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 42);
	EXPECT_EQ(r.syscall_id, kSysProcessExit);
	EXPECT_EQ(r.steps, 5u);
}