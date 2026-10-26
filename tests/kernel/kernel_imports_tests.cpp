// sysPrxForUser module surface: process TLS bootstrap, the guest system clock,
// and the thread-id query.
//
// These are the first exports reached through an imported ELF stub rather than
// a syscall, so the tests drive the registry exactly as FarJumpTable does:
// a CallContext carrying both the guest CPU and the owning PpuKernel.

#include <cstddef>
#include <cstdint>
#include <initializer_list>

#include <gtest/gtest.h>

#include "../../src/device/device_registry.h"
#include "../../src/device/fnid.h"
#include "../../src/emulator/devices.h"
#include "../../src/kernel/imports.h"
#include "../../src/kernel/kernel.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/far_jump.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::device::CallArgs;
using cellforge::device::CallContext;
using cellforge::device::DeviceRegistry;
using cellforge::device::generate_fnid;
using cellforge::memory::MemorySpace;
using cellforge::ppu::PpuState;

namespace {

constexpr std::uint32_t kTidOut = 0x4000;
constexpr std::uint32_t kTlsImage = 0x5000;

void put32(std::uint8_t* p, std::uint32_t v)
{
	p[0] = static_cast<std::uint8_t>(v >> 24);
	p[1] = static_cast<std::uint8_t>(v >> 16);
	p[2] = static_cast<std::uint8_t>(v >> 8);
	p[3] = static_cast<std::uint8_t>(v);
}

std::uint32_t addi(std::uint32_t rt, std::uint32_t ra, std::int16_t imm)
{
	return (14u << 26) | (rt << 21) | (ra << 16) |
	       (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t li(std::uint32_t rt, std::int16_t imm)
{
	return addi(rt, 0, imm);
}

std::uint32_t lis(std::uint32_t rt, std::int16_t imm)
{
	return (15u << 26) | (rt << 21) | (static_cast<std::uint32_t>(imm) & 0xffffu);
}

std::uint32_t stdu(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2) | 1u;
}

std::uint32_t ld(std::uint32_t rt, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (58u << 26) | (rt << 21) | (ra << 16) | (d << 2);
}

std::uint32_t sc_inst()
{
	return 17u << 26;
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

std::uint64_t rdu64(const std::uint8_t* p)
{
	std::uint64_t v = 0;
	for (std::size_t i = 0; i < 8; ++i)
	{
		v = (v << 8) | p[i];
	}
	return v;
}

// Seeds the scheduler table through the friendly create syscall, leaving
// threads_[0] with a non-zero id (the bare-kernel path this suite uses).
void seed_thread(PpuKernel& k, PpuState& s)
{
	s.gpr[3] = kTidOut;
	s.gpr[4] = 0x200;
	s.gpr[5] = 0;
	s.gpr[6] = 300;
	s.gpr[7] = 0x1000;
	s.gpr[8] = 0x10000000;
	s.gpr[9] = 0;
	s.gpr[11] = kSysPpuThreadCreate;
	s.syscall = kSysPpuThreadCreate;
	s.halted = true;
	ASSERT_TRUE(k.dispatch(s).handled);
	ASSERT_EQ(k.thread_count(), 1u);
}

DeviceRegistry make_registry()
{
	DeviceRegistry reg;
	register_sysprxforuser_exports(reg);
	return reg;
}

} // namespace

TEST(SysPrxForUser, RegistersTheNarrowExportSurfaceByFnid)
{
	cellforge::EmulatedDevices devs;
	const cellforge::device::Module* mod =
		devs.registry().find_module("sysPrxForUser");
	ASSERT_NE(mod, nullptr);
	EXPECT_EQ(mod->export_count(), 3u);

	const char* names[] = {"sys_initialize_tls", "sys_time_get_system_time",
	                       "sys_ppu_thread_get_id"};
	for (const char* name : names)
	{
		EXPECT_NE(devs.registry().find_export("sysPrxForUser", generate_fnid(name)), nullptr)
			<< name;
	}
}

TEST(SysPrxForUser, SystemTimeReturnsMicrosecondsFromTheKernelClock)
{
	MemorySpace mem;
	PpuKernel k;
	k.set_clock([](std::uint64_t& sec, std::uint64_t& nsec) {
		sec = 12;
		nsec = 3'456'789;
	});

	DeviceRegistry reg = make_registry();
	const CallContext ctx{&mem, 0, nullptr, &k};
	std::uint64_t result = 0;

	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_time_get_system_time", CallArgs{}, ctx, result));
	EXPECT_EQ(result, 12'003'456ull);
}

TEST(SysPrxForUser, ThreadIdWritesTheExecutingChildThreadId)
{
	// The export is reached the way guest code reaches it: the child starts on
	// an intercepted address and continues at entry + 4 with r3 set. Child
	// thread ids start at 1, so a zero here would mean the handler reported the
	// kernel default rather than the thread that is actually running.
	MemorySpace mem;
	DeviceRegistry reg = make_registry();
	cellforge::ppu::FarJumpTable table(reg);
	table.add_export(0x1000, "sysPrxForUser", generate_fnid("sys_ppu_thread_get_id"));

	// Main: create a joinable child whose r3 already holds the u64
	// out-pointer, wait for it, then let the primary thread exit. A primary
	// thread exit ends the whole run, so the join is what keeps the child's
	// module call inside this boot.
	program(mem, 0x100, {
		stdu(1, 1, -0x4000),
		li(3, kTidOut), li(4, 0x1000), li(5, 0x4200), li(6, 300), li(7, 0x1000),
		lis(8, 0x1000), li(9, 0),
		li(11, kSysPpuThreadCreate), sc_inst(),
		ld(3, 0, kTidOut), li(4, 0),
		li(11, kSysPpuThreadJoin), sc_inst(),
		li(3, 0), li(11, kSysPpuThreadExit), sc_inst(),
	});
	// Child: the call returns here, then the child leaves the scheduler.
	program(mem, 0x1004, {
		li(3, 0),
		li(11, kSysPpuThreadExit), sc_inst(),
	});

	PpuKernel k;
	PpuState s{mem};
	s.nia = 0x100;
	s.far_jumps = &table;
	const KernelRunResult r = k.run(s, 64);
	EXPECT_TRUE(r.exited) << "illegal=" << r.illegal << " pc=" << r.illegal_pc
	                      << " halted=" << r.halted << " deadlock=" << r.deadlock
	                      << " unhandled=" << r.unhandled_syscall << " steps=" << r.steps;
	EXPECT_FALSE(r.illegal);
	EXPECT_EQ(rdu64(mem.raw() + 0x4200), 1u);
}

TEST(SysPrxForUser, ThreadIdFaultsWithoutAKernel)
{
	MemorySpace mem;
	DeviceRegistry reg = make_registry();
	CallArgs args;
	args.set(0, 0x4200);
	const CallContext ctx{&mem, 0, nullptr, nullptr};
	std::uint64_t result = 0xffffffffull;

	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_ppu_thread_get_id", args, ctx, result));
	EXPECT_EQ(result, kCellEfault);
	EXPECT_EQ(rdu64(mem.raw() + 0x4200), 0u);
}

TEST(SysPrxForUser, InitializeTlsBuildsThePpc64ThreadPointerLayout)
{
	MemorySpace mem;
	put32(mem.raw() + kTlsImage, 0x11223344u);

	PpuKernel k;
	PpuState s{mem};
	seed_thread(k, s);

	DeviceRegistry reg = make_registry();
	CallArgs args;
	args.set(0, 1); // main thread id
	args.set(1, kTlsImage);
	args.set(2, 4);
	args.set(3, 0x84);
	const CallContext ctx{&mem, 0, &s, &k};

	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_initialize_tls", args, ctx, result));
	ASSERT_EQ(result, kCellOk);

	// r13 is the PPC64 thread pointer: static TLS variables live at negative
	// offsets from it, so the image starts 0x7000 below and 0x30 further back
	// sits the per-thread system area.
	ASSERT_GE(s.gpr[13], static_cast<std::uint64_t>(kTlsThreadPointerOffset));
	const std::uint32_t block = static_cast<std::uint32_t>(s.gpr[13] - kTlsThreadPointerOffset);
	ASSERT_TRUE(mem.valid(block, 1));

	EXPECT_EQ(block % 16, 0u);
	EXPECT_EQ(k.thread_at(0).tls_ea, block);
	EXPECT_EQ(k.thread_at(0).tls_size, kTlsThreadPointerOffset);
	EXPECT_FALSE(k.thread_at(0).tls_external);

	// The 0x30-byte system area is zeroed, the PT_TLS image is copied right
	// after it, and the BSS tail stays zero.
	for (std::uint32_t i = 0; i < kTlsSysAreaSize; ++i)
	{
		ASSERT_EQ(mem.raw()[block + i], 0) << "system area byte " << i;
	}
	EXPECT_EQ(mem.raw()[block + kTlsSysAreaSize + 0], 0x11);
	EXPECT_EQ(mem.raw()[block + kTlsSysAreaSize + 1], 0x22);
	EXPECT_EQ(mem.raw()[block + kTlsSysAreaSize + 2], 0x33);
	EXPECT_EQ(mem.raw()[block + kTlsSysAreaSize + 3], 0x44);
	for (std::uint32_t i = 4; i < 0x84; ++i)
	{
		ASSERT_EQ(mem.raw()[block + kTlsSysAreaSize + i], 0) << "BSS byte " << i;
	}

	// A second call is a quiet success and must not move the thread pointer.
	const std::uint64_t tp = s.gpr[13];
	EXPECT_EQ(k.initialize_process_tls(s, kTlsImage, 4, 0x84), kCellOk);
	EXPECT_EQ(s.gpr[13], tp);
}

TEST(SysPrxForUser, InitializeTlsRejectsAMalformedImage)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	seed_thread(k, s);

	EXPECT_EQ(k.initialize_process_tls(s, 0, 4, 0x84), kCellEfault);
	EXPECT_EQ(k.initialize_process_tls(s, kTlsImage, 0x10, 4), kCellEinval);
	EXPECT_EQ(s.gpr[13], 0u);
}
