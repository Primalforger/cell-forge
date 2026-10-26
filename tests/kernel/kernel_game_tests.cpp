#include <cstdint>
#include <cstring>
#include <vector>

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

std::uint32_t lwz(std::uint32_t rt, std::uint32_t ra, std::int16_t d)
{
	return (32u << 26) | (rt << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
}

std::uint32_t stw(std::uint32_t rs, std::uint32_t ra, std::int16_t d)
{
	return (36u << 26) | (rs << 21) | (ra << 16) | (static_cast<std::uint32_t>(d) & 0xffffu);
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

// Writes a sys_exit2_param (+0x28 = `args_ea`) into guest memory at `ea`
// (host-side, big-endian, mirroring the LV2 `sys_exit2_param` layout).
void put_exit2_param(MemorySpace& mem, std::uint32_t ea, std::uint64_t args_ea)
{
	be64(mem.raw() + ea + 0x00, 0x85ull); // x0
	be64(mem.raw() + ea + 0x08, 0x30ull); // this_size
	be64(mem.raw() + ea + 0x10, 0ull);    // next_size
	be64(mem.raw() + ea + 0x18, 0ull);    // prio
	be64(mem.raw() + ea + 0x20, 0ull);    // flags
	be64(mem.raw() + ea + 0x28, args_ea); // args
}

} // namespace

// ---------------------------------------------------------------------------
// Registration: the exitspawn + sys_game families (slice S5)
// ---------------------------------------------------------------------------

TEST(GameSyscallTable, ExitspawnFamilyRegistered)
{
	for (const std::uint32_t id : {5u, 14u, 19u, 22u, 23u, 26u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing syscall " << id;
		EXPECT_TRUE(e->implemented) << "unimplemented syscall " << id;
	}
	const SyscallEntry* e = syscall_lookup(kSysProcessExit2);
	ASSERT_TRUE(e != nullptr);
	EXPECT_EQ(e->name, "_sys_process_exit2");
	EXPECT_EQ(e->nargs, 4u);

	const SyscallEntry* legacy = syscall_lookup(kSysProcessExitLegacy);
	ASSERT_TRUE(legacy != nullptr);
	EXPECT_EQ(legacy->name, "_sys_process_exit");
	EXPECT_EQ(legacy->nargs, 3u);
}

TEST(GameSyscallTable, GameFamilyRegistered)
{
	for (const std::uint32_t id : {372u, 373u, 374u, 375u, 376u, 383u, 410u, 411u, 412u})
	{
		const SyscallEntry* e = syscall_lookup(id);
		ASSERT_TRUE(e != nullptr) << "missing syscall " << id;
		EXPECT_TRUE(e->implemented) << "unimplemented syscall " << id;
	}
}

// ---------------------------------------------------------------------------
// Process no-op stubs and the legacy exit alias (mirrors RPCS3 stubs)
// ---------------------------------------------------------------------------

TEST(ProcessExtras, StubNoOpsReturnCellOk)
{
	MemorySpace mem;
	PpuKernel k;
	for (const std::uint32_t id : {kSysProcessDetachChild, kSysProcessKill, kSysProcessWaitForChild2})
	{
		PpuState c{mem};
		setup_syscall(c, id);
		ASSERT_TRUE(k.dispatch(c).handled) << "unhandled " << id;
		EXPECT_EQ(c.gpr[3], kCellOk) << "syscall " << id;
	}
}

TEST(ProcessExtras, LegacyExitAliasEndsRootRun)
{
	// li(3, 0x55); li(11, 22); sc: _sys_process_exit behaves exactly like id 3.
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x55), li(11, kSysProcessExitLegacy), sc_inst(),
	});
	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;

	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 0x55);
}

// ---------------------------------------------------------------------------
// sys_process_is_spu_lock_line_reservation_address (14)
// ---------------------------------------------------------------------------

TEST(IsSpuLockLine, FlagsValidated)
{
	MemorySpace mem;
	PpuKernel k;
	for (const std::uint64_t flags : {0ull, 0x1ull, 0x8ull, 0x10ull})
	{
		PpuState c{mem};
		c.gpr[3] = 0x1000;
		c.gpr[4] = flags;
		setup_syscall(c, kSysProcessIsSpuLockLineReservationAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEinval) << "flags 0x" << std::hex << flags;
	}
}

TEST(IsSpuLockLine, RegionRules)
{
	MemorySpace mem;
	PpuKernel k;
	struct Case
	{
		std::uint32_t addr;
		std::uint64_t flags;
		std::uint32_t want;
	};
	const Case cases[] = {
		{0x00001000u, kSysMemAccessRightSpuThr, kCellOk},     // main memory
		{0x10000000u, kSysMemAccessRightSpuThr, kCellOk},     // main memory
		{0x20000000u, kSysMemAccessRightRawSpu, kCellOk},     // user / sys_memory
		{0xC0000000u, kSysMemAccessRightSpuThr, kCellOk},     // rsx local memory
		{0xE0000000u, kSysMemAccessRightSpuThr, kCellOk},     // raws/spu mmio
		{0xF0000000u, kSysMemAccessRightSpuThr, kCellOk},     // private spu mmio (non-raw ok)
		{0xF0000000u, kSysMemAccessRightRawSpu, kCellEperm},  // raw may not touch private mmio
		{0xF0000000u, kSysMemAccessRightSpuThr | kSysMemAccessRightRawSpu, kCellEperm},
		{0xD0000000u, kSysMemAccessRightSpuThr, kCellEperm},  // ppu stack area
		{0x30000000u, kSysMemAccessRightSpuThr, kCellEinval}, // sys_vm: unmapped here
		{0xFFFFFFFFu, kSysMemAccessRightSpuThr, kCellEinval}, // 0xf => non-raw ok
	};
	for (const Case& cse : cases)
	{
		PpuState c{mem};
		c.gpr[3] = cse.addr;
		c.gpr[4] = cse.flags;
		setup_syscall(c, kSysProcessIsSpuLockLineReservationAddress);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], cse.want) << "addr 0x" << std::hex << cse.addr;
	}
}

// ---------------------------------------------------------------------------
// _sys_process_exit2 (26): argument validation and exitspawn
// ---------------------------------------------------------------------------

TEST(ProcessExit2, BadArgPointerFaults)
{
	MemorySpace mem;
	PpuKernel k;
	for (const std::uint32_t arg : {0u, 0xffffffffu})
	{
		PpuState c{mem};
		c.gpr[3] = 0;
		c.gpr[4] = arg;
		c.gpr[5] = kSysExit2ParamSize;
		setup_syscall(c, kSysProcessExit2);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEfault) << "arg 0x" << std::hex << arg;
	}
}

TEST(ProcessExit2, ShortArgSizeIsEinval)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	c.gpr[3] = 0;
	c.gpr[4] = 0x2000;
	c.gpr[5] = kSysExit2ParamSize - 1;
	setup_syscall(c, kSysProcessExit2);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEinval);
}

TEST(ProcessExit2, NullArgsListFaults)
{
	MemorySpace mem;
	PpuKernel k;
	put_exit2_param(mem, 0x2000, 0);
	PpuState c{mem};
	c.gpr[3] = 0;
	c.gpr[4] = 0x2000;
	c.gpr[5] = kSysExit2ParamSize;
	setup_syscall(c, kSysProcessExit2);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEfault);
}

TEST(ProcessExit2, UnterminatedArgTableIsEinval)
{
	MemorySpace mem;
	PpuKernel k;
	put_exit2_param(mem, 0x2000, 0x2080);
	be64(mem.raw() + 0x2080, 0x2090); // a string pointer...
	be64(mem.raw() + 0x2088, 0x2098); // ...then never a NUL within the cap zone
	be64(mem.raw() + 0x2090, 0x1111111111111111ull); // not valid guest memory
	PpuState c{mem};
	c.gpr[3] = 0;
	c.gpr[4] = 0x2000;
	c.gpr[5] = kSysExit2ParamSize;
	setup_syscall(c, kSysProcessExit2);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellEinval);
}

TEST(ProcessExit2, EmptyArgvBehavesLikeProcessExit)
{
	MemorySpace mem;
	PpuKernel k;
	put_exit2_param(mem, 0x2000, 0x2080);
	be64(mem.raw() + 0x2080, 0); // empty argv: plain process exit

	PpuState c{mem};
	c.gpr[3] = 0x17; // status
	c.gpr[4] = 0x2000;
	c.gpr[5] = kSysExit2ParamSize;
	setup_syscall(c, kSysProcessExit2);
	const DispatchOutcome out = k.dispatch(c);
	ASSERT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::ProcessExit);
	EXPECT_EQ(k.exit_code(), 0x17);
}

TEST(ProcessExit2, EmptyArgvInRunExitsWithStatus)
{
	MemorySpace mem;
	program(mem, 0x100, {
		li(3, 0x42), li(4, 0x2000), li(5, kSysExit2ParamSize), li(6, 0),
		li(11, kSysProcessExit2), sc_inst(),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(), // not reached
	});
	put_exit2_param(mem, 0x2000, 0x2080);
	be64(mem.raw() + 0x2080, 0);

	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	const KernelRunResult r = k.run(st, 64);
	ASSERT_TRUE(r.exited);
	EXPECT_EQ(r.exit_code, 0x42);
}

TEST(ProcessExit2, MissingImageReportsEnoent)
{
	MemorySpace mem;
	PpuKernel k;
	put_exit2_param(mem, 0x2000, 0x2080);
	be64(mem.raw() + 0x2080, 0x2090); // argv[0]
	be64(mem.raw() + 0x2088, 0);      // argv terminator
	std::memcpy(mem.raw() + 0x2090, "/no/such.EBOOT", 16);

	PpuState c{mem};
	c.gpr[3] = 0;
	c.gpr[4] = 0x2000;
	c.gpr[5] = kSysExit2ParamSize;
	setup_syscall(c, kSysProcessExit2);
	const DispatchOutcome out = k.dispatch(c);
	ASSERT_TRUE(out.handled);
	EXPECT_EQ(c.gpr[3], kCellEnoent);
	EXPECT_EQ(out.result, DispatchResult::Continue); // caller keeps running
	EXPECT_EQ(k.process_count(), 0u);                // no reboot happened
}

TEST(ProcessExit2, InvalidImageReportsEnoent)
{
	MemorySpace mem;
	PpuKernel k;
	// Seed "/junk.EBOOT" with non-ELF bytes through the fs syscalls.
	{
		PpuState c{mem};
		c.gpr[3] = 0x2000;
		c.gpr[4] = kFsOCreat | kFsOWronly;
		c.gpr[5] = 0x2100;
		c.gpr[6] = 0;
		c.gpr[7] = 0;
		c.gpr[8] = 0;
		setup_syscall(c, kSysFsOpen);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		std::memcpy(mem.raw() + 0x2000, "/junk.EBOOT", 12);
	}
	{
		PpuState c{mem};
		mem.raw()[0x2200] = 0x01; // not an ELF magic
		mem.raw()[0x2201] = 0x02;
		mem.raw()[0x2202] = 0x03;
		c.gpr[3] = 1; // descriptor 1
		c.gpr[4] = 0x2200;
		c.gpr[5] = 3;
		c.gpr[6] = 0x2300;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
	put_exit2_param(mem, 0x2400, 0x2480);
	be64(mem.raw() + 0x2480, 0x2490);
	be64(mem.raw() + 0x2488, 0);
	std::memcpy(mem.raw() + 0x2490, "/junk.EBOOT", 12);

	PpuState c{mem};
	c.gpr[3] = 0;
	c.gpr[4] = 0x2400;
	c.gpr[5] = kSysExit2ParamSize;
	c.gpr[6] = 0;
	setup_syscall(c, kSysProcessExit2);
	const DispatchOutcome out = k.dispatch(c);
	ASSERT_TRUE(out.handled);
	EXPECT_EQ(c.gpr[3], kCellEnoent);
	EXPECT_EQ(out.result, DispatchResult::Continue);
	EXPECT_EQ(k.process_count(), 0u);
}

TEST(ProcessExit2, RebootBootsVfsImageAndContinuesRun)
{
	MemorySpace mem;
	// The "next" program: increments u32 at 0x3300 once, exits 0x63.
	const auto next = build_elf(0x3000, 0x3000, {
		li(5, 0x3300),
		lwz(3, 5, 0), addi(3, 3, 1), stw(3, 5, 0),
		li(3, 0x63), li(11, kSysProcessExit), sc_inst(),
	});
	const std::int16_t elf_size = static_cast<std::int16_t>(next.size());

	// Root program: seeds "/next.EBOOT" into the synthetic VFS via
	// fs_open(O_CREAT) + fs_write, then reboots into it via exit2.
	program(mem, 0x100, {
		li(3, 0x2400),                              // path
		li(4, kFsOCreat | kFsOWronly),              // flags = 0x41
		li(5, 0x2300),                              // fd out
		li(6, 0), li(7, 0), li(8, 0),
		li(11, kSysFsOpen), sc_inst(),
		li(3, 0x2300), lwz(3, 3, 0),                // fd from out-param
		lis(4, 0x0010),                             // buf = 0x00100000 (embedded copy)
		li(5, elf_size),
		li(6, 0x2310),                              // nwrite out
		li(11, kSysFsWrite), sc_inst(),
		li(3, 0x2300), lwz(3, 3, 0),
		li(11, kSysFsClose), sc_inst(),
		li(3, 0), li(4, 0x2200), li(5, kSysExit2ParamSize), li(6, 0),
		li(11, kSysProcessExit2), sc_inst(),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(), // unreachable after reboot
	});

	// Guest data: exit2 param + argv table + "/next.EBOOT", the fs path, and
	// the embedded ELF copy that fs_write pushes into the VFS.
	put_exit2_param(mem, 0x2200, 0x2280);
	be64(mem.raw() + 0x2280, 0x2290); // argv[0]
	be64(mem.raw() + 0x2288, 0);      // argv terminator
	std::memcpy(mem.raw() + 0x2290, "/next.EBOOT", 12);
	std::memcpy(mem.raw() + 0x2400, "/next.EBOOT", 12);
	std::memcpy(mem.raw() + 0x100000, next.data(), next.size());

	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	const KernelRunResult r = k.run(st, 4096);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_FALSE(r.illegal);
	ASSERT_FALSE(r.unhandled_syscall);
	EXPECT_EQ(r.exit_code, 0x63);    // the rebooted image's exit code
	EXPECT_EQ(rd32(mem.raw() + 0x3300), 1u); // the new program ran exactly once

	// After the reboot the kernel holds a single fresh primary process whose
	// image reflects the boot target.
	ASSERT_EQ(k.process_count(), 1u);
	EXPECT_EQ(k.process_at(0).pid, 1u);
	EXPECT_EQ(k.process_at(0).image, "/next.EBOOT");
	ASSERT_EQ(k.thread_count(), 1u);
	EXPECT_TRUE(k.thread_at(0).primary);
	EXPECT_EQ(k.thread_at(0).pid, 1u);
}

TEST(ProcessExit2, RebootDropFdsButKeepsVfs)
{
	// A second program boots through a file written by the first; the same run
	// must serve both - the "HDD" persists across the in-kernel reboot.
	MemorySpace mem;
	const auto next = build_elf(0x3000, 0x3000, {
		li(3, 0x63), li(11, kSysProcessExit), sc_inst(),
	});
	const std::int16_t elf_size = static_cast<std::int16_t>(next.size());
	program(mem, 0x100, {
		li(3, 0x2400), li(4, kFsOCreat | kFsOWronly), li(5, 0x2300),
		li(6, 0), li(7, 0), li(8, 0),
		li(11, kSysFsOpen), sc_inst(),
		li(3, 0x2300), lwz(3, 3, 0),
		lis(4, 0x0010), li(5, elf_size), li(6, 0x2310),
		li(11, kSysFsWrite), sc_inst(),
		li(3, 0), li(4, 0x2200), li(5, kSysExit2ParamSize), li(6, 0),
		li(11, kSysProcessExit2), sc_inst(),
		li(3, 0x41), li(11, kSysProcessExit), sc_inst(),
	});
	put_exit2_param(mem, 0x2200, 0x2280);
	be64(mem.raw() + 0x2280, 0x2290);
	be64(mem.raw() + 0x2288, 0);
	std::memcpy(mem.raw() + 0x2290, "/second.EBOOT", 13);
	std::memcpy(mem.raw() + 0x2400, "/second.EBOOT", 13);
	std::memcpy(mem.raw() + 0x100000, next.data(), next.size());

	PpuState st{mem};
	st.nia = 0x100;
	PpuKernel k;
	const KernelRunResult r = k.run(st, 4096);
	ASSERT_TRUE(r.exited);
	EXPECT_FALSE(r.deadlock);
	EXPECT_EQ(r.exit_code, 0x63);
	EXPECT_EQ(k.process_at(0).image, "/second.EBOOT");
}

// ---------------------------------------------------------------------------
// _sys_game_* services (slicess S5)
// ---------------------------------------------------------------------------

TEST(GameWatchdog, StartStopClearStateMachine)
{
	MemorySpace mem;
	PpuKernel k;
	EXPECT_FALSE(k.watchdog_active());
	EXPECT_EQ(k.watchdog_timeout(), 0ull);

	// Idle clear is EABORT (nothing armed to reset).
	{
		PpuState c{mem};
		setup_syscall(c, kSysGameWatchdogClear);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEabort);
	}

	// Start(1000) scales ms -> ns and 64-aligns (1000*1e6 == 64-aligned).
	{
		PpuState c{mem};
		c.gpr[3] = 1000;
		setup_syscall(c, kSysGameWatchdogStart);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_TRUE(k.watchdog_active());
		EXPECT_EQ(k.watchdog_timeout(), 1000ull * 1000000ull);
	}

	// Re-arm while active is EABORT.
	{
		PpuState c{mem};
		c.gpr[3] = 2000;
		setup_syscall(c, kSysGameWatchdogStart);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEabort);
		EXPECT_EQ(k.watchdog_timeout(), 1000ull * 1000000ull); // state unchanged
	}

	// Clear while active drains the timer and returns OK (still armed).
	{
		PpuState c{mem};
		setup_syscall(c, kSysGameWatchdogClear);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_TRUE(k.watchdog_active());
	}

	// Stop disarms; a following clear trips EABORT again.
	{
		PpuState c{mem};
		setup_syscall(c, kSysGameWatchdogStop);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_FALSE(k.watchdog_active());
	}
	{
		PpuState c{mem};
		setup_syscall(c, kSysGameWatchdogClear);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEabort);
	}
}

TEST(GameSystemSwVersion, RootGate)
{
	MemorySpace mem;
	PpuKernel k;
	EXPECT_FALSE(k.root_permission());
	EXPECT_EQ(k.system_sw_version(), 0ull);

	// Without root the setter is ENOSYS and state stays untouched.
	{
		PpuState c{mem};
		c.gpr[3] = 0x5a5a000000000000ull;
		setup_syscall(c, kSysGameSetSystemSwVersion);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEnosys);
		EXPECT_EQ(k.system_sw_version(), 0ull);
	}
	{
		PpuState c{mem};
		setup_syscall(c, kSysGameGetSystemSwVersion);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], 0ull);
	}

	// The getter is ungated; with root granted the setter records the value.
	k.set_root_permission(true);
	EXPECT_TRUE(k.root_permission());
	{
		PpuState c{mem};
		c.gpr[3] = 0x4b11'0000'0000ull;
		setup_syscall(c, kSysGameSetSystemSwVersion);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(k.system_sw_version(), 0x4b11'0000'0000ull);
	}
	{
		PpuState c{mem};
		setup_syscall(c, kSysGameGetSystemSwVersion);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], 0x4b11'0000'0000ull);
	}
}

TEST(GameTemperature, NullFuncNoOp)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	setup_syscall(c, kSysGameGetTemperature);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
}

TEST(GameBoardStorage, DefaultsToFfThenReadWrite)
{
	MemorySpace mem;
	PpuKernel k;
	const auto& stored = k.board_storage();
	EXPECT_EQ(stored.size(), 16u);
	for (std::size_t i = 0; i < stored.size(); i++)
	{
		EXPECT_EQ(stored[i], 0xFFu);
	}

	// Initial read surfaces the 0xFF default with a zero status byte.
	{
		PpuState c{mem};
		c.gpr[3] = 0x2000;
		c.gpr[4] = 0x2010;
		setup_syscall(c, kSysGameBoardStorageRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(mem.raw()[0x2010], 0u); // status byte
		for (std::size_t i = 0; i < 16; i++)
		{
			EXPECT_EQ(mem.raw()[0x2000 + i], 0xFFu) << "byte " << i;
		}
	}

	// Write a pattern; read it back.
	{
		PpuState c{mem};
		for (std::size_t i = 0; i < 16; i++)
		{
			mem.raw()[0x2200 + i] = static_cast<std::uint8_t>(0x20 + i);
		}
		c.gpr[3] = 0x2200;
		c.gpr[4] = 0x2210;
		setup_syscall(c, kSysGameBoardStorageWrite);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		EXPECT_EQ(mem.raw()[0x2210], 0u);
	}
	{
		PpuState c{mem};
		c.gpr[3] = 0x2300;
		c.gpr[4] = 0x2310;
		setup_syscall(c, kSysGameBoardStorageRead);
		ASSERT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		for (std::size_t i = 0; i < 16; i++)
		{
			EXPECT_EQ(mem.raw()[0x2300 + i], static_cast<std::uint8_t>(0x20 + i)) << "byte " << i;
		}
		EXPECT_EQ(mem.raw()[0x2310], 0u);
	}
}

TEST(GameBoardStorage, BadPointersFault)
{
	MemorySpace mem;
	PpuKernel k;
	for (const std::uint32_t id : {kSysGameBoardStorageRead, kSysGameBoardStorageWrite})
	{
		for (const std::uint32_t bad : {0u, 0xffffffffu})
		{
			PpuState c{mem};
			c.gpr[3] = bad;
			c.gpr[4] = 0x2000;
			setup_syscall(c, id);
			ASSERT_TRUE(k.dispatch(c).handled);
			EXPECT_EQ(c.gpr[3], kCellEfault) << "syscall " << id << " buffer";
		}
		{
			PpuState c{mem};
			c.gpr[3] = 0x2000;
			c.gpr[4] = 0;
			setup_syscall(c, id);
			ASSERT_TRUE(k.dispatch(c).handled);
			EXPECT_EQ(c.gpr[3], kCellEfault) << "syscall " << id << " status";
		}
		// A buffer that is valid for a single byte but too small for the
		// 16-byte window faults (the window overruns the top of main RAM).
		{
			PpuState c{mem};
			const std::uint32_t edge = 0x0ffffff9u; // byte-window straddles RAM end
			c.gpr[3] = edge;
			c.gpr[4] = 0x2000;
			setup_syscall(c, id);
			ASSERT_TRUE(k.dispatch(c).handled);
			EXPECT_EQ(c.gpr[3], kCellEfault) << "syscall " << id << " short buffer";
		}
	}
}

TEST(GameRtcStatus, WritesZero)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState c{mem};
	c.gpr[3] = 0x2000;
	setup_syscall(c, kSysGameGetRtcStatus);
	ASSERT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2000), 0u);

	PpuState d{mem};
	d.gpr[3] = 0;
	setup_syscall(d, kSysGameGetRtcStatus);
	ASSERT_TRUE(k.dispatch(d).handled);
	EXPECT_EQ(d.gpr[3], kCellEfault);
}