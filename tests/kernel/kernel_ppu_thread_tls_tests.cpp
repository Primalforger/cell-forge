// PPU thread TLS syscall tests (slice: syscalls 60, 61)
//
// Exercises the old-SDK per-thread TLS family:
//   60 sys_ppu_thread_initialize_tls(segment_addr, tls_addr)
//   61 sys_ppu_thread_destroy_tls(tls_addr)
// against kernel.cpp's PpuKernel. Semantics mirror the old-SDK surface that
// already gives CellForge its atexit syscalls (54/55/59): a per-thread block
// is carved from the user heap with a zeroed 0x30-byte system area followed
// by a copy of the process TLS image (PT_TLS filesz) and zeroed BSS (memsz);
// r13 points at the image (block + 0x30) while the area is live, init hands
// the block base back through the out-param, and destroy frees a matching
// block for its own thread. Re-init is CELL_EAGAIN; the freed block is the
// first-fit candidate for the next allocation.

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

// --- big-endian PPU instruction helpers (same encodings as the atexit suite) -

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

std::uint32_t stdu(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2) | 1u; // DS form select 01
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

TEST(SyscallTable, PpuThreadTlsSyscallsRegisteredAndImplemented)
{
	MemorySpace mem;
	PpuKernel k;

	// A bare kernel (no scheduler table) must refuse both TLS syscalls, since
	// their handlers read threads_[current_].
	for (std::uint32_t id : {kSysPpuThreadInitializeTls, kSysPpuThreadDestroyTls})
	{
		PpuState bare{mem};
		setup_syscall(bare, id);
		EXPECT_FALSE(k.dispatch(bare).handled);
	}

	// Seed the scheduler table so the handlers have a current thread.
	PpuState c{mem};
	friendly_create(c, 0x4000, 0x200, 300, 0x1000, 0x10000000);
	ASSERT_TRUE(k.dispatch(c).handled);
	ASSERT_EQ(k.thread_count(), 1u);

	for (std::uint32_t id : {kSysPpuThreadInitializeTls, kSysPpuThreadDestroyTls})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_NE(e, nullptr);
		EXPECT_TRUE(e->implemented);
		PpuState d{mem};
		setup_syscall(d, id);
		ASSERT_TRUE(k.dispatch(d).handled);
	}
	// Signature shapes: initialize(segment_addr, tls_addr), destroy(tls_addr).
	EXPECT_EQ(syscall_lookup(kSysPpuThreadInitializeTls)->nargs, 2u);
	EXPECT_EQ(syscall_lookup(kSysPpuThreadDestroyTls)->nargs, 1u);
}

// ---------------------------------------------------------------------------
// Validation: no TLS image, null argument, double init
// ---------------------------------------------------------------------------

TEST(PpuThreadTls, InitializeWithoutProcessTlsFaultsEinval)
{
	// No set_process_tls() was called, so the kernel has no image to copy.
	MemorySpace mem;
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadInitializeTls), sc_inst(),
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
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).tls_ea, 0u);
}

TEST(PpuThreadTls, InitializeNullSegmentFaultsEinval)
{
	MemorySpace mem;
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0), li(4, 0x4010), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_process_tls(4, 8);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEinval));
	EXPECT_EQ(k.thread_at(0).tls_ea, 0u);
}

TEST(PpuThreadTls, InitializeNullOutPointerFaultsEfault)
{
	MemorySpace mem;
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_process_tls(4, 8);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEfault));
	EXPECT_EQ(k.thread_at(0).tls_ea, 0u);
}

TEST(PpuThreadTls, DoubleInitializeFailsEagain)
{
	MemorySpace mem;
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		li(3, 0x4000), li(4, 0x4018), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_process_tls(4, 8);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, static_cast<std::int32_t>(kCellEagain));

	// The second call failed before touching its out-param: it stays 0, and
	// the first block is still the thread's live area.
	EXPECT_EQ(rdu64(mem.raw() + 0x4018), 0u);
	const std::uint32_t block = static_cast<std::uint32_t>(rdu64(mem.raw() + 0x4010));
	EXPECT_NE(block, 0u);
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).tls_ea, block);
	EXPECT_EQ(k.thread_at(0).tls_size, 0x40u);
}

// ---------------------------------------------------------------------------
// Happy path: image copy, r13, out-param
// ---------------------------------------------------------------------------

TEST(PpuThreadTls, InitializeCopiesImageAndPointsR13)
{
	MemorySpace mem;
	put32(mem.raw() + 0x4000, 0x11223344); // TLS image (4 of 8 bytes)
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		li(4, 0x4018), stw(13, 4, 0), // record the thread pointer through r13
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_process_tls(4, 8);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_FALSE(r.step_limit);
	EXPECT_EQ(r.exit_code, 0);

	const std::uint32_t block = static_cast<std::uint32_t>(rdu64(mem.raw() + 0x4010));
	EXPECT_NE(block, 0u);
	EXPECT_EQ(block, block & ~15u); // 16-aligned
	EXPECT_GE(block, kUserAllocStart);

	// r13 visible to the guest during the run was block + system area.
	EXPECT_EQ(rdu32(mem.raw() + 0x4018), block + kTlsSysAreaSize);

	// System area zeroed; image copied to block + 0x30; BSS zeroed after.
	EXPECT_EQ(rdu32(mem.raw() + block), 0u);
	EXPECT_EQ(rdu32(mem.raw() + block + 0x2c), 0u);
	EXPECT_EQ(rdu32(mem.raw() + block + kTlsSysAreaSize), 0x11223344u);
	EXPECT_EQ(rdu32(mem.raw() + block + kTlsSysAreaSize + 4), 0u);

	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).tls_ea, block);
	EXPECT_EQ(k.thread_at(0).tls_size, 0x40u); // align16(0x30 + 8)
	EXPECT_EQ(k.thread_at(0).ctx.gpr[13], static_cast<std::uint64_t>(block) + kTlsSysAreaSize);
}

// ---------------------------------------------------------------------------
// Destroy (61)
// ---------------------------------------------------------------------------

TEST(PpuThreadTls, DestroyRejectsForeignBlock)
{
	MemorySpace mem;
	put32(mem.raw() + 0x4000, 0x11223344);
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		// No live area yet: destroying null is EINVAL (recorded in slot 0).
		li(3, 0), li(11, kSysPpuThreadDestroyTls), sc_inst(),
		li(4, 0x4030), stw(3, 4, 0),
		// Initialize, then destroy block+16 (a foreign address): EINVAL.
		li(3, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		ld(3, 0, 0x4010), li(4, 16), add(3, 3, 4), li(11, kSysPpuThreadDestroyTls), sc_inst(),
		li(4, 0x4034), stw(3, 4, 0),
		// The matching block frees cleanly (slot 2 gets CELL_OK).
		ld(3, 0, 0x4010), li(11, kSysPpuThreadDestroyTls), sc_inst(),
		li(4, 0x4038), stw(3, 4, 0),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_process_tls(4, 8);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 0);
	EXPECT_EQ(rdu32(mem.raw() + 0x4030), kCellEinval);
	EXPECT_EQ(rdu32(mem.raw() + 0x4034), kCellEinval);
	EXPECT_EQ(rdu32(mem.raw() + 0x4038), kCellOk);

	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).tls_ea, 0u);
	EXPECT_EQ(k.thread_at(0).tls_size, 0u);
	EXPECT_EQ(k.thread_at(0).ctx.gpr[13], 0u); // thread pointer reset
}

TEST(PpuThreadTls, DestroyFreedBlockIsReallocatedFirstFit)
{
	MemorySpace mem;
	put32(mem.raw() + 0x4000, 0x11223344);
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		ld(3, 0, 0x4010), li(11, kSysPpuThreadDestroyTls), sc_inst(),
		li(3, 0x4000), li(4, 0x4018), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_process_tls(4, 8);

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 0);

	// Destroy returned the block to the heap; the next init gets it back.
	EXPECT_EQ(rdu64(mem.raw() + 0x4018), rdu64(mem.raw() + 0x4010));
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_EQ(k.thread_at(0).tls_ea,
	    static_cast<std::uint32_t>(rdu64(mem.raw() + 0x4018)));
	EXPECT_EQ(k.thread_at(0).tls_size, 0x40u);
}

// ---------------------------------------------------------------------------
// Create-time TLS preset (_sys_ppu_thread_create, 52)
// ---------------------------------------------------------------------------

// Installs a ppu_thread_param_t {u64 entry; u32 tls} at `ea` and drives the
// stop/start/join lifecycle from the root program at 0x100.
void install_param(MemorySpace& mem, std::uint32_t ea, std::uint32_t entry,
    std::uint32_t tls)
{
	put32(mem.raw() + ea, 0);
	put32(mem.raw() + ea + 4, entry);
	put32(mem.raw() + ea + 8, tls);
}

TEST(PpuThreadTls, CreatePresetTlsSetsChildR13)
{
	// Child created via 52 with param->tls = 0x9000 must start with r13 =
	// 0x9000 (recorded by the child and kept in the thread state), and the
	// area must be marked external so sys 61 can never free it.
	MemorySpace mem;
	install_param(mem, 0x4400, 0x600, 0x9000);
	program(mem, 0x600, {
		li(4, 0x4020), stw(13, 4, 0), // record r13 (TLS pointer) in guest RAM
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0x4400), li(5, 0), li(6, 0), li(7, 10), li(8, 0x1000),
		li(9, 1), li(10, 0), li(11, kSysPpuThreadCreateDebug), sc_inst(),
		ld(3, 0, 0x4000), li(11, kSysPpuThreadStart), sc_inst(),
		ld(3, 0, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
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
	EXPECT_EQ(r.exit_code, 0);
	EXPECT_EQ(rdu64(mem.raw() + 0x4010), 7u);        // joined child value

	EXPECT_EQ(rdu32(mem.raw() + 0x4020), 0x9000u);   // child saw r13 = TLS ptr

	ASSERT_EQ(k.thread_count(), 2u);
	const PpuVirtualThread& child = k.thread_at(1);
	EXPECT_TRUE(child.exited);
	EXPECT_EQ(child.tls_ea, 0x9000u);
	EXPECT_EQ(child.tls_size, 0u);
	EXPECT_TRUE(child.tls_external);
	EXPECT_EQ(child.ctx.gpr[13], 0x9000u);
	const PpuVirtualThread& root = k.thread_at(0);
	EXPECT_EQ(root.tls_ea, 0u);
	EXPECT_FALSE(root.tls_external);
}

TEST(PpuThreadTls, CreatePresetTlsCannotBeDestroyed)
{
	// A preset TLS area belongs to the creator, so the child's destroy_tls on
	// its own r13 value must be CELL_EINVAL and leave the area untouched.
	MemorySpace mem;
	install_param(mem, 0x4400, 0x600, 0x9000);
	program(mem, 0x600, {
		li(3, 0x9000), li(11, kSysPpuThreadDestroyTls), sc_inst(),
		li(4, 0x4020), stw(3, 4, 0), // record the result
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0x4400), li(5, 0), li(6, 0), li(7, 10), li(8, 0x1000),
		li(9, 1), li(10, 0), li(11, kSysPpuThreadCreateDebug), sc_inst(),
		ld(3, 0, 0x4000), li(11, kSysPpuThreadStart), sc_inst(),
		ld(3, 0, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 0);

	EXPECT_EQ(rdu32(mem.raw() + 0x4020), kCellEinval); // refused, area kept

	ASSERT_EQ(k.thread_count(), 2u);
	const PpuVirtualThread& child = k.thread_at(1);
	EXPECT_TRUE(child.exited);
	EXPECT_EQ(child.tls_ea, 0x9000u);
	EXPECT_TRUE(child.tls_external);
	EXPECT_EQ(child.ctx.gpr[13], 0x9000u);
}

TEST(PpuThreadTls, CreateWithoutTlsAllowsRuntimeInitAndDestroy)
{
	// A null param->tls leaves the child free to run the normal 60/61 pair
	// (tls_external defaults false): it initializes its own area and frees it.
	MemorySpace mem;
	put32(mem.raw() + 0x4000, 0x11223344);
	install_param(mem, 0x4400, 0x600, 0);
	program(mem, 0x600, {
		li(3, 0x4000), li(4, 0x4010), li(11, kSysPpuThreadInitializeTls), sc_inst(),
		ld(3, 0, 0x4010), li(11, kSysPpuThreadDestroyTls), sc_inst(),
		li(3, 7), li(11, kSysPpuThreadExit), sc_inst(),
	});
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, 0x4000), li(4, 0x4400), li(5, 0), li(6, 0), li(7, 10), li(8, 0x1000),
		li(9, 1), li(10, 0), li(11, kSysPpuThreadCreateDebug), sc_inst(),
		ld(3, 0, 0x4000), li(11, kSysPpuThreadStart), sc_inst(),
		ld(3, 0, 0x4000), li(4, 0x4018), li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0), li(11, kSysProcessExit), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	k.set_process_tls(4, 8);

	const KernelRunResult r = k.run(st, 256);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	EXPECT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 0);

	// init carved a block (rdu64 at 0x4010), destroy returned it to the heap,
	// and the child reset its TLS state.
	const std::uint32_t block = static_cast<std::uint32_t>(rdu64(mem.raw() + 0x4010));
	EXPECT_GE(block, kUserAllocStart);
	ASSERT_EQ(k.thread_count(), 2u);
	const PpuVirtualThread& child = k.thread_at(1);
	EXPECT_TRUE(child.exited);
	EXPECT_EQ(child.tls_ea, 0u);
	EXPECT_EQ(child.tls_size, 0u);
	EXPECT_FALSE(child.tls_external);
	EXPECT_EQ(child.ctx.gpr[13], 0u);
}