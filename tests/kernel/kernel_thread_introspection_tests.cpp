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
// (same set / encodings as kernel_thread_tests.cpp so Slice X introspection
// behavior tests can be assembled in guest RAM the exact same way.)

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

// sc (lev=0) -- `sc` syscall instruction.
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
	return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
	       (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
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

// Writes a C string (with NUL) at `ea` in guest RAM.
void guest_string(MemorySpace& mem, std::uint32_t ea, const char* text)
{
	std::size_t i = 0;
	for (; text[i] != '\0'; i++)
	{
		mem.raw()[ea + static_cast<std::uint32_t>(i)] = static_cast<std::uint8_t>(text[i]);
	}
	mem.raw()[ea + static_cast<std::uint32_t>(i)] = 0;
}

} // namespace

// ---------------------------------------------------------------------------
// sys_ppu_thread_get_join_state (46)
// ---------------------------------------------------------------------------
//
// Mirrors RPCS3 `sys_ppu_thread_get_join_state(s32* isjoinable)`: reports the
// joinable state of the CALLING thread -- 1 if it was created joinable and not
// yet detached/joined, 0 otherwise. EFAULT with a null/invalid isjoinable
// pointer. CellForge always exposes the root (thread 0) as not joinable.

TEST(ThreadIntrospection, JoinableChildReportsJoinStateOne)
{
	// Root creates a joinable child that asks about its own join state
	// (should be 1) and stores it at 0x3000 before exiting 5. Root joins and
	// exits with the joined value (5). The join-state value written by the
	// syscall is then read back from 0x3000.
	MemorySpace mem;
	program(mem, 0x200, {
		li(3, 0x3000), li(11, kSysPpuThreadGetJoinState), sc_inst(),
		li(3, 5), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		li(3, 0x2008), li(4, 0x200), li(5, 9), li(6, 400), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x2008), li(4, 0x2010), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x2010), li(11, kSysProcessExit), sc_inst(),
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
	EXPECT_EQ(r.syscall_id, kSysProcessExit);
	EXPECT_EQ(r.exit_code, 5);
	EXPECT_EQ(rdu32(mem.raw() + 0x3000), 1u); // child was joinable
	EXPECT_TRUE(k.thread_at(1).exited);
	EXPECT_EQ(k.thread_at(1).exit_value, 5);
}

TEST(ThreadIntrospection, RootReportsJoinStateZero)
{
	// The root / primary thread is never joinable in CellForge, so asking
	// about the calling (root) thread's join state reports 0.
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x2000), li(11, kSysPpuThreadGetJoinState), sc_inst(),
		li(3, 0x2000), lwz(3, 0, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(r.exit_code, 0); // root join-state 0 -> get_join_state succeeded
	EXPECT_EQ(rdu32(mem.raw() + 0x2000), 0u);
}

TEST(ThreadIntrospection, GetJoinStateNullPointerFaults)
{
	// isjoinable == NULL must return EFAULT instead of writing anywhere.
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0), li(11, kSysPpuThreadGetJoinState), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEfault));
}

// ---------------------------------------------------------------------------
// sys_ppu_thread_rename (56)
// ---------------------------------------------------------------------------
//
// Mirrors RPCS3 `sys_ppu_thread_rename(u32 id, const char* name)`: renames a
// live, non-exited thread. ESRCH if the id does not match a live thread;
// EFAULT if the name pointer is invalid. The new name is stored (bounded).

TEST(ThreadIntrospection, RenameUpdatesThreadName)
{
	MemorySpace mem;
	guest_string(mem, 0x3000, "renamed");
	program(mem, 0x200, {li(3, 5), li(11, kSysPpuThreadExit), sc_inst()});
	program(mem, 0x100, {
		li(3, 0x2008), li(4, 0x200), li(5, 9), li(6, 400), li(7, 0x1000), lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, 0x2008), li(4, 0x3000), li(11, kSysPpuThreadRename), sc_inst(),
		ld(3, 0, 0x2008), li(4, 0x2010), li(11, kSysPpuThreadJoin), sc_inst(),
		ld(3, 0, 0x2010), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 128);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 5);
	EXPECT_STREQ(k.thread_at(1).name.data(), "renamed");
}

TEST(ThreadIntrospection, RenameMissingThreadFaults)
{
	// A non-existent thread id yields ESRCH even with a valid name pointer.
	MemorySpace mem;
	guest_string(mem, 0x3000, "nobody");
	program(mem, 0x100, {
		li(3, 0x99), li(4, 0x3000), li(11, kSysPpuThreadRename), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEsrch));
}

TEST(ThreadIntrospection, RenameNullNameFaults)
{
	// A valid, live thread (the root, id 0) with a null name pointer must
	// return EFAULT rather than rename anything.
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0), li(4, 0), li(11, kSysPpuThreadRename), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEfault));
}

// ---------------------------------------------------------------------------
// sys_ppu_thread_recover_page_fault (57)
// ---------------------------------------------------------------------------
//
// Mirrors RPCS3 `sys_ppu_thread_recover_page_fault(u32 id)`: in CellForge no
// thread is ever suspended on a page fault, so a valid live thread always
// returns CELL_OK (nothing to recover); missing id -> ESRCH.

TEST(ThreadIntrospection, RecoverPageFaultOkForLiveThread)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0), li(11, kSysPpuThreadRecoverPageFault), sc_inst(), // root
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 0); // CELL_OK
}

TEST(ThreadIntrospection, RecoverPageFaultMissingThreadFaults)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x99), li(11, kSysPpuThreadRecoverPageFault), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEsrch));
}

// ---------------------------------------------------------------------------
// sys_ppu_thread_get_page_fault_context (58)
// ---------------------------------------------------------------------------
//
// Mirrors RPCS3 `sys_ppu_thread_get_page_fault_context(u32 id, icontext_t*)`:
// CellForge has no page-fault suspension machinery, so a valid live thread
// reports EINVAL and the icontext out-param is left untouched. Missing id is
// still ESRCH (thread exists check comes first).

TEST(ThreadIntrospection, GetPageFaultContextEinvalForLiveThread)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0), li(4, 0x4000), li(11, kSysPpuThreadGetPageFaultContext), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEinval));
	// The icontext out-param must not have been written.
	for (std::size_t i = 0; i < 8; i++)
	{
		EXPECT_EQ(mem.raw()[0x4000 + i], 0u);
	}
}

TEST(ThreadIntrospection, GetPageFaultContextMissingThreadFaults)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x99), li(4, 0x4000), li(11, kSysPpuThreadGetPageFaultContext), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEsrch));
}
