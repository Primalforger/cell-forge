// sysPrxForUser module surface: process TLS bootstrap, the guest system clock,
// and the thread-id query.
//
// These are the first exports reached through an imported ELF stub rather than
// a syscall, so the tests drive the registry exactly as FarJumpTable does:
// a CallContext carrying both the guest CPU and the owning PpuKernel.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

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

std::uint32_t stw(std::uint32_t rs, std::uint32_t ra, std::uint16_t d)
{
	return (36u << 26) | (rs << 21) | (ra << 16) | d;
}

std::uint32_t std_inst(std::uint32_t rs, std::uint32_t ra, std::int32_t ds)
{
	const std::uint32_t d = (static_cast<std::uint32_t>(ds) >> 2) & 0x3fffu;
	return (62u << 26) | (rs << 21) | (ra << 16) | (d << 2);
}

std::uint32_t stb(std::uint32_t rs, std::uint32_t ra, std::uint16_t d)
{
	return (39u << 26) | (rs << 21) | (ra << 16) | d;
}

std::uint32_t lbz(std::uint32_t rt, std::uint32_t ra, std::uint16_t d)
{
	return (34u << 26) | (rt << 21) | (ra << 16) | d;
}

constexpr std::uint32_t kBlr = 0x4e800020u;

void emit_sysutil_callback(MemorySpace& mem, std::uint32_t code,
                           std::uint32_t observed, std::uint32_t calls)
{
	put32(mem.raw() + code + 0x00, li(7, observed));
	put32(mem.raw() + code + 0x04, std_inst(3, 7, 0));
	put32(mem.raw() + code + 0x08, std_inst(4, 7, 8));
	put32(mem.raw() + code + 0x0c, std_inst(5, 7, 16));
	put32(mem.raw() + code + 0x10, li(7, calls));
	put32(mem.raw() + code + 0x14, lbz(8, 7, 0));
	put32(mem.raw() + code + 0x18, addi(8, 8, 1));
	put32(mem.raw() + code + 0x1c, stb(8, 7, 0));
	put32(mem.raw() + code + 0x20, kBlr);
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

std::uint32_t rd32(const std::uint8_t* p)
{
	return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
	       (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}

void put64(std::uint8_t* p, std::uint64_t v)
{
	for (int i = 7; i >= 0; --i)
	{
		p[i] = static_cast<std::uint8_t>(v);
		v >>= 8;
	}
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
	EXPECT_EQ(mod->export_count(), 23u);

	const char* names[] = {"sys_initialize_tls", "sys_time_get_system_time",
	                       "sys_ppu_thread_get_id", "sys_ppu_thread_create",
	                       "sys_ppu_thread_exit",
	                       "sys_lwmutex_create", "sys_lwmutex_lock",
	                       "sys_lwmutex_trylock", "sys_lwmutex_unlock",
	                       "sys_lwmutex_destroy",
	                       "sys_lwcond_create", "sys_lwcond_destroy",
	                       "sys_lwcond_wait", "sys_lwcond_signal",
	                       "sys_lwcond_signal_all", "sys_process_exit",
	                       "_sys_process_atexitspawn", "_sys_process_at_Exitspawn",
	                       "_sys_heap_create_heap", "_sys_heap_delete_heap",
	                       "_sys_heap_malloc", "_sys_heap_free", "_sys_strlen"};
	for (const char* name : names)
	{
		EXPECT_NE(devs.registry().find_export("sysPrxForUser", generate_fnid(name)), nullptr)
			<< name;
	}
}

TEST(SysPrxForUser, ThreadCreateStagesTheLv2Syscall)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_sysprxforuser_exports(reg);
	PpuState s{mem};
	PpuKernel k;
	const CallContext ctx{&mem, 0, &s, &k};

	CallArgs args;
	args.set(0, 0x3000);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_ppu_thread_create", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x3000u);
	EXPECT_EQ(s.syscall, kSysPpuThreadCreate);
	EXPECT_TRUE(s.halted);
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

TEST(SysPrxForUser, LwmutexCreateFillsTheControlBlockAndRegistersTheKernelObject)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};

	// sys_lwmutex_attribute_t: protocol, recursive, name_u64 (big-endian).
	put32(mem.raw() + 0x2000, kSyncProtocolPriority);
	put32(mem.raw() + 0x2004, kSyncRecursive);
	put64(mem.raw() + 0x2008, 0x1122334455667788ull);

	DeviceRegistry reg = make_registry();
	CallArgs args;
	args.set(0, 0x3000); // sys_lwmutex_t
	args.set(1, 0x2000); // sys_lwmutex_attribute_t
	const CallContext ctx{&mem, 0, &s, &k};

	std::uint64_t result = 0xffffffffull;
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_create", args, ctx, result));
	ASSERT_EQ(result, kCellOk);

	ASSERT_EQ(k.lwmutex_count(), 1u);
	EXPECT_EQ(k.lwmutex_at(0).protocol, kSyncProtocolPriority);
	EXPECT_EQ(k.lwmutex_at(0).name, 0x1122334455667788ull);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);

	// The wrapper initializes the guest fast-path block after the kernel object
	// exists: free owner, no waiter, attribute = recursive | protocol, and the
	// pseudo-id in sleep_queue.
	EXPECT_EQ(rd32(mem.raw() + 0x3000), 0xffffffffu);
	EXPECT_EQ(rd32(mem.raw() + 0x3004), 0u);
	EXPECT_EQ(rd32(mem.raw() + 0x3008), kSyncRecursive | kSyncProtocolPriority);
	EXPECT_EQ(rd32(mem.raw() + 0x300c), 0u);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), k.lwmutex_at(0).id);
}

TEST(SysPrxForUser, LwmutexLockUnlockAndDestroyUseTheSleepQueueId)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg = make_registry();
	const CallContext ctx{&mem, 0, &s, &k};

	put32(mem.raw() + 0x2000, kSyncProtocolFifo);
	put32(mem.raw() + 0x2004, kSyncNotRecursive);

	CallArgs create_args;
	create_args.set(0, 0x3000);
	create_args.set(1, 0x2000);
	std::uint64_t result = 0xffffffffull;
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_create", create_args, ctx, result));
	ASSERT_EQ(result, kCellOk);

	CallArgs lock_args;
	lock_args.set(0, 0x3000);
	lock_args.set(1, 0);
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_lock", lock_args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_NE(k.lwmutex_at(0).owner, kLwmutexNoOwner);
	EXPECT_EQ(rd32(mem.raw() + 0x3000), k.current_thread_id());

	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_lock", lock_args, ctx, result));
	EXPECT_EQ(result, kCellEdeadlk);

	CallArgs try_args;
	try_args.set(0, 0x3000);
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_trylock", try_args, ctx, result));
	EXPECT_EQ(result, kCellEdeadlk);

	CallArgs unlock_args;
	unlock_args.set(0, 0x3000);
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_unlock", unlock_args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);
	EXPECT_EQ(rd32(mem.raw() + 0x3000), 0xffffffffu);

	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_trylock", try_args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_NE(k.lwmutex_at(0).owner, kLwmutexNoOwner);
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_unlock", unlock_args, ctx, result));
	EXPECT_EQ(result, kCellOk);

	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_destroy", unlock_args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_FALSE(k.lwmutex_at(0).alive);

	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_lock", lock_args, ctx, result));
	EXPECT_EQ(result, kCellEsrch);
}

TEST(SysPrxForUser, LwmutexCreateRejectsMalformedAttributesAndPointers)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg = make_registry();
	const CallContext ctx{&mem, 0, &s, &k};

	auto create = [&](std::uint32_t lwmutex, std::uint32_t attr,
	                  std::uint32_t protocol, std::uint32_t recursive) {
		put32(mem.raw() + 0x2000, protocol);
		put32(mem.raw() + 0x2004, recursive);
		CallArgs args;
		args.set(0, lwmutex);
		args.set(1, attr);
		std::uint64_t result = 0xffffffffull;
		EXPECT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_create", args, ctx, result));
		return static_cast<std::uint32_t>(result);
	};

	EXPECT_EQ(create(0x3000, 0x2000, kSyncProtocolFifo, 2u), kCellEinval);
	EXPECT_EQ(create(0x3000, 0x2000, 0u, kSyncNotRecursive), kCellEinval);
	EXPECT_EQ(create(0, 0x2000, kSyncProtocolFifo, kSyncNotRecursive), kCellEfault);
	EXPECT_EQ(create(0x3000, 0, kSyncProtocolFifo, kSyncNotRecursive), kCellEfault);
	EXPECT_EQ(create(0x7ffffff0, 0x2000, kSyncProtocolFifo, kSyncNotRecursive), kCellEfault);
	EXPECT_EQ(create(0x3000, 0x7ffffff0, kSyncProtocolFifo, kSyncNotRecursive), kCellEfault);
	EXPECT_EQ(k.lwmutex_count(), 0u);

	// No running CPU means no guest memory to fill, even with a kernel present.
	CallArgs args;
	args.set(0, 0x3000);
	args.set(1, 0x2000);
	const CallContext bare{&mem, 0, nullptr, &k};
	std::uint64_t result = 0xffffffffull;
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_create", args, bare, result));
	EXPECT_EQ(result, kCellEfault);
}

TEST(SysPrxForUser, ProcessExitStagesTheLv2ExitSyscall)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg = make_registry();
	CallArgs args;
	args.set(0, 42);
	const CallContext ctx{&mem, 0, &s, &k};

	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_process_exit", args, ctx, result));
	EXPECT_EQ(result, 42u);
	EXPECT_EQ(s.syscall, kSysProcessExit);
	EXPECT_TRUE(s.halted);

	// FarJumpTable publishes the handler result in r3 before the scheduler
	// services the staged syscall; mirror that here.
	s.gpr[3] = result;
	const DispatchOutcome out = k.dispatch(s);
	EXPECT_TRUE(out.handled);
	EXPECT_EQ(out.result, DispatchResult::ProcessExit);
	EXPECT_EQ(k.exit_code(), 42);
}

TEST(SysPrxForUser, ProcessExitReachedThroughAnImportStubEndsTheRun)
{
	MemorySpace mem;
	DeviceRegistry reg = make_registry();
	cellforge::ppu::FarJumpTable table(reg);
	table.add_export(0x1000, "sysPrxForUser", generate_fnid("sys_process_exit"));

	PpuKernel k;
	PpuState s{mem};
	s.nia = 0x1000;
	s.far_jumps = &table;
	s.gpr[3] = 42;
	const KernelRunResult r = k.run(s, 16);
	EXPECT_TRUE(r.exited) << "illegal=" << r.illegal << " pc=" << r.illegal_pc
	                      << " halted=" << r.halted << " deadlock=" << r.deadlock
	                      << " unhandled=" << r.unhandled_syscall << " steps=" << r.steps;
	EXPECT_EQ(r.exit_code, 42);
}

TEST(SysPrxForUser, ProcessExitFaultsWithoutAKernelOrCpu)
{
	MemorySpace mem;
	DeviceRegistry reg = make_registry();
	CallArgs args;
	args.set(0, 0);
	std::uint64_t result = 0xffffffffull;

	const CallContext no_kernel{&mem, 0, nullptr, nullptr};
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_process_exit", args, no_kernel, result));
	EXPECT_EQ(result, kCellEfault);

	PpuKernel k;
	PpuState s{mem};
	const CallContext no_cpu{&mem, 0, nullptr, &k};
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_process_exit", args, no_cpu, result));
	EXPECT_EQ(result, kCellEfault);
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

TEST(SysPrxForUser, FriendlyThreadCreateAllocatesPerThreadTls)
{
	MemorySpace mem;
	put32(mem.raw() + kTlsImage, 0x11223344u);

	PpuKernel k;
	PpuState s{mem};
	seed_thread(k, s);

	// Register the process TLS image, then create a child through the friendly
	// syscall. The create path must allocate a fresh block and copy the image;
	// the child must not start with r13 == 0.
	ASSERT_EQ(k.initialize_process_tls(s, kTlsImage, 4, 0x84), kCellOk);
	const std::uint64_t root_tp = s.gpr[13];

	s.gpr[3] = kTidOut + 8;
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
	ASSERT_EQ(s.gpr[3], kCellOk);
	ASSERT_EQ(k.thread_count(), 2u);

	const PpuVirtualThread& child = k.thread_at(1);
	ASSERT_NE(child.tls_ea, 0u);
	EXPECT_NE(child.tls_ea, k.thread_at(0).tls_ea);
	EXPECT_EQ(child.tls_ea % 16, 0u);
	EXPECT_EQ(child.tls_size, kTlsThreadPointerOffset);
	EXPECT_TRUE(child.tls_external);
	EXPECT_EQ(child.ctx.gpr[13],
	          static_cast<std::uint64_t>(child.tls_ea) + kTlsThreadPointerOffset);
	EXPECT_NE(child.ctx.gpr[13], root_tp);

	for (std::uint32_t i = 0; i < kTlsSysAreaSize; ++i)
	{
		ASSERT_EQ(mem.raw()[child.tls_ea + i], 0) << "system area byte " << i;
	}
	EXPECT_EQ(mem.raw()[child.tls_ea + kTlsSysAreaSize + 0], 0x11);
	EXPECT_EQ(mem.raw()[child.tls_ea + kTlsSysAreaSize + 1], 0x22);
	EXPECT_EQ(mem.raw()[child.tls_ea + kTlsSysAreaSize + 2], 0x33);
	EXPECT_EQ(mem.raw()[child.tls_ea + kTlsSysAreaSize + 3], 0x44);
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

TEST(SysFs, RegistersTheSampleImportSurfaceByFnid)
{
	cellforge::EmulatedDevices devs;
	const cellforge::device::Module* mod = devs.registry().find_module("sys_fs");
	ASSERT_NE(mod, nullptr);
	EXPECT_EQ(mod->export_count(), 10u);

	const char* names[] = {"cellFsOpen", "cellFsRead", "cellFsWrite",
	                       "cellFsClose", "cellFsLseek", "cellFsFstat"};
	const std::uint32_t nids[] = {0x718bf5f8u, 0x4d5ff8e2u, 0xecdcf2abu,
	                              0x2cb51f0du, 0xa397d042u, 0xef3efa34u};
	for (std::size_t i = 0; i < 6; ++i)
	{
		EXPECT_EQ(generate_fnid(names[i]), nids[i]) << names[i];
		EXPECT_NE(devs.registry().find_export("sys_fs", nids[i]), nullptr)
			<< names[i];
	}

	const char* extended[] = {"cellFsStat", "cellFsMkdir", "cellFsFsync",
	                          "cellFsFtruncate"};
	for (const char* name : extended)
	{
		const std::uint32_t nid = generate_fnid(name);
		EXPECT_NE(devs.registry().find_export("sys_fs", nid), nullptr)
			<< name;
	}
}

TEST(SysFs, CellFsRoundTripThroughThePrxWrappers)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg;
	register_sys_fs_exports(reg);
	const CallContext ctx{&mem, 0, &s, &k};

	constexpr std::uint32_t kPath = 0x1000;
	constexpr std::uint32_t kData = 0x1100;
	constexpr std::uint32_t kReadBuf = 0x1200;
	constexpr std::uint32_t kFdOut = 0x1300;
	constexpr std::uint32_t kNwrite = 0x1310;
	constexpr std::uint32_t kNread = 0x1320;
	constexpr std::uint32_t kPos = 0x1330;
	constexpr std::uint32_t kStat = 0x1400;

	const char path[] = "/sample.bin";
	for (std::size_t i = 0; i < sizeof(path); ++i)
	{
		mem.raw()[kPath + i] = static_cast<std::uint8_t>(path[i]);
	}
	mem.raw()[kData + 0] = 'a';
	mem.raw()[kData + 1] = 'b';
	mem.raw()[kData + 2] = 'c';

	std::uint64_t result = 0;
	CallArgs open_args;
	open_args.set(0, kPath);
	open_args.set(1, static_cast<std::uint32_t>(kFsOCreat | kFsORdwr));
	open_args.set(2, kFdOut);
	open_args.set(3, 0);
	open_args.set(4, 0);
	ASSERT_TRUE(reg.call("sys_fs", "cellFsOpen", open_args, ctx, result));
	ASSERT_EQ(result, kCellOk);
	const std::uint32_t fd = rd32(mem.raw() + kFdOut);

	CallArgs write_args;
	write_args.set(0, fd);
	write_args.set(1, kData);
	write_args.set(2, 3);
	write_args.set(3, kNwrite);
	ASSERT_TRUE(reg.call("sys_fs", "cellFsWrite", write_args, ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + kNwrite), 3u);

	CallArgs seek_args;
	seek_args.set(0, fd);
	seek_args.set(1, 0);
	seek_args.set(2, kFsSeekSet);
	seek_args.set(3, kPos);
	ASSERT_TRUE(reg.call("sys_fs", "cellFsLseek", seek_args, ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + kPos), 0u);

	CallArgs read_args;
	read_args.set(0, fd);
	read_args.set(1, kReadBuf);
	read_args.set(2, 3);
	read_args.set(3, kNread);
	ASSERT_TRUE(reg.call("sys_fs", "cellFsRead", read_args, ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + kNread), 3u);
	EXPECT_EQ(mem.raw()[kReadBuf + 0], 'a');
	EXPECT_EQ(mem.raw()[kReadBuf + 1], 'b');
	EXPECT_EQ(mem.raw()[kReadBuf + 2], 'c');

	CallArgs fstat_args;
	fstat_args.set(0, fd);
	fstat_args.set(1, kStat);
	ASSERT_TRUE(reg.call("sys_fs", "cellFsFstat", fstat_args, ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + kStat + 36), 3u);

	CallArgs close_args;
	close_args.set(0, fd);
	ASSERT_TRUE(reg.call("sys_fs", "cellFsClose", close_args, ctx, result));
	ASSERT_EQ(result, kCellOk);
	ASSERT_TRUE(reg.call("sys_fs", "cellFsClose", close_args, ctx, result));
	EXPECT_EQ(result, kCellEbadf);
}

TEST(CellSysutil, RegistersTheSampleImportSurfaceByFnid)
{
	cellforge::EmulatedDevices devs;
	const cellforge::device::Module* mod = devs.registry().find_module("cellSysutil");
	ASSERT_NE(mod, nullptr);
	EXPECT_EQ(mod->export_count(), 27u);

	const char* names[] = {"cellVideoOutConfigure", "cellVideoOutGetState",
	                       "cellSysutilRegisterCallback",
	                       "cellSysutilUnregisterCallback",
	                       "cellVideoOutGetResolution",
	                       "cellVideoOutGetNumberOfDevice"};
	const std::uint32_t nids[] = {0x0bae8772u, 0x887572d5u, 0x9d98afa0u,
	                              0x02ff3c1bu, 0xe558748du, 0x75bbb672u};
	for (std::size_t i = 0; i < 6; ++i)
	{
		EXPECT_EQ(generate_fnid(names[i]), nids[i]) << names[i];
		EXPECT_NE(devs.registry().find_export("cellSysutil", nids[i]), nullptr)
			<< names[i];
	}
	EXPECT_NE(devs.registry().find_export("cellSysutil",
	                                      generate_fnid("cellSysutilCheckCallback")),
	          nullptr);
}

TEST(CellSysutil, VideoOutStateResolutionAndConfigure)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg;
	register_cell_sysutil_exports(reg);
	const CallContext ctx{&mem, 0, &s, &k};

	constexpr std::uint32_t kState = 0x1000;
	constexpr std::uint32_t kResolution = 0x1100;
	constexpr std::uint32_t kConfig = 0x1200;

	std::uint64_t result = 0;
	CallArgs count_args;
	count_args.set(0, 0);
	ASSERT_TRUE(reg.call("cellSysutil", "cellVideoOutGetNumberOfDevice",
	                     count_args, ctx, result));
	EXPECT_EQ(result, 1u);
	count_args.set(0, 1);
	ASSERT_TRUE(reg.call("cellSysutil", "cellVideoOutGetNumberOfDevice",
	                     count_args, ctx, result));
	EXPECT_EQ(result, 0u);

	CallArgs state_args;
	state_args.set(0, 0);
	state_args.set(1, 0);
	state_args.set(2, kState);
	ASSERT_TRUE(reg.call("cellSysutil", "cellVideoOutGetState", state_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(mem.raw()[kState + 0], kCellVideoOutOutputStateEnabled);
	EXPECT_EQ(mem.raw()[kState + 1], kCellVideoOutColorSpaceRgb);
	EXPECT_EQ(mem.raw()[kState + 8], kCellVideoOutResolution720);
	EXPECT_EQ(mem.raw()[kState + 9], kCellVideoOutScanModeProgressive);
	EXPECT_EQ(mem.raw()[kState + 10], 0u);
	EXPECT_EQ(mem.raw()[kState + 11], kCellVideoOutAspect16x9);
	EXPECT_EQ(rd32(mem.raw() + kState + 12), kCellVideoOutRefreshRate5994Hz);

	CallArgs res_args;
	res_args.set(0, kCellVideoOutResolution720);
	res_args.set(1, kResolution);
	ASSERT_TRUE(reg.call("cellSysutil", "cellVideoOutGetResolution", res_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + kResolution), (1280u << 16) | 720u);

	// The sample asks for 720p with AUTO aspect and a 1280*4 pitch.
	mem.raw()[kConfig + 0] = kCellVideoOutResolution720;
	mem.raw()[kConfig + 1] = 0;
	mem.raw()[kConfig + 2] = kCellVideoOutAspectAuto;
	put32(mem.raw() + kConfig + 12, 1280u * 4u);
	CallArgs config_args;
	config_args.set(0, 0);
	config_args.set(1, kConfig);
	config_args.set(2, 0);
	config_args.set(3, 0);
	ASSERT_TRUE(reg.call("cellSysutil", "cellVideoOutConfigure", config_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(k.video_out_resolution_id(), kCellVideoOutResolution720);
	EXPECT_EQ(k.video_out_aspect(), kCellVideoOutAspect16x9);
	EXPECT_EQ(k.video_out_pitch(), 1280u * 4u);

	// AUTO aspect is resolved to the actual output aspect on the next query.
	ASSERT_TRUE(reg.call("cellSysutil", "cellVideoOutGetState", state_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);
	EXPECT_EQ(mem.raw()[kState + 11], kCellVideoOutAspect16x9);
}

TEST(CellSysutil, CallbackSlotsAndValidation)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg;
	register_cell_sysutil_exports(reg);
	const CallContext ctx{&mem, 0, &s, &k};

	std::uint64_t result = 0;
	CallArgs args;
	args.set(0, 2);
	args.set(1, 0x1234u);
	args.set(2, 0x5678u);
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilRegisterCallback", args,
	                     ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(k.sysutil_callback(2), 0x1234u);
	EXPECT_EQ(k.sysutil_callback_userdata(2), 0x5678u);

	args.set(0, 4);
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilRegisterCallback", args,
	                     ctx, result));
	EXPECT_EQ(result, kCellSysutilErrorValue);

	// Configure rejects a zero pitch, matching RPCS3.
	constexpr std::uint32_t kConfig = 0x1200;
	mem.raw()[kConfig + 0] = kCellVideoOutResolution720;
	CallArgs config_args;
	config_args.set(0, 0);
	config_args.set(1, kConfig);
	config_args.set(2, 0);
	config_args.set(3, 0);
	ASSERT_TRUE(reg.call("cellSysutil", "cellVideoOutConfigure", config_args,
	                     ctx, result));
	EXPECT_EQ(result, kCellVideoOutErrorParameterOutOfRange);
}

TEST(CellSysutil, CheckCallbackDispatchesQueuedSystemCommands)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg;
	register_cell_sysutil_exports(reg);
	const CallContext ctx{&mem, 0, &s, &k};

	constexpr std::uint32_t kCb0 = 0x2000;
	constexpr std::uint32_t kCb3 = 0x2100;
	constexpr std::uint32_t kObs0 = 0x6000;
	constexpr std::uint32_t kObs3 = 0x6100;
	constexpr std::uint32_t kCalls0 = 0x6200;
	constexpr std::uint32_t kCalls3 = 0x6204;
	emit_sysutil_callback(mem, kCb0, kObs0, kCalls0);
	emit_sysutil_callback(mem, kCb3, kObs3, kCalls3);

	std::uint64_t result = 0;
	CallArgs reg_args;
	reg_args.set(0, 0);
	reg_args.set(1, kCb0);
	reg_args.set(2, 0x1111u);
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilRegisterCallback", reg_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);
	reg_args.set(0, 3);
	reg_args.set(1, kCb3);
	reg_args.set(2, 0x3333u);
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilRegisterCallback", reg_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);

	constexpr std::uint64_t kParam = 0xaabbccdd11223344ull;
	EXPECT_EQ(k.sysutil_send_system_cmd(kCellSysutilRequestExitGame, kParam), 2u);
	EXPECT_EQ(k.sysutil_pending_callback_count(), 2u);
	reg_args.set(1, 0);
	reg_args.set(2, 0);
	reg_args.set(0, 0);
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilUnregisterCallback", reg_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);

	CallArgs check_args;
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilCheckCallback", check_args,
	                     ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(k.sysutil_callback_read_count(), 2u);
	EXPECT_EQ(k.sysutil_pending_callback_count(), 0u);
	EXPECT_EQ(mem.raw()[kCalls0], 1u);
	EXPECT_EQ(mem.raw()[kCalls3], 1u);
	EXPECT_EQ(rdu64(mem.raw() + kObs0), kCellSysutilRequestExitGame);
	EXPECT_EQ(rdu64(mem.raw() + kObs0 + 8), kParam);
	EXPECT_EQ(rdu64(mem.raw() + kObs0 + 16), 0x1111u);
	EXPECT_EQ(rdu64(mem.raw() + kObs3), kCellSysutilRequestExitGame);
	EXPECT_EQ(rdu64(mem.raw() + kObs3 + 8), kParam);
	EXPECT_EQ(rdu64(mem.raw() + kObs3 + 16), 0x3333u);

	std::fill(mem.raw() + kObs3, mem.raw() + kObs3 + 24, 0);
	std::fill(mem.raw() + kCalls3, mem.raw() + kCalls3 + 1, 0);
	EXPECT_EQ(k.sysutil_send_system_cmd(kCellSysutilSystemMenuOpen, 0x56), 1u);
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilCheckCallback", check_args,
	                     ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(k.sysutil_callback_read_count(), 3u);
	EXPECT_EQ(mem.raw()[kCalls0], 1u);
	EXPECT_EQ(mem.raw()[kCalls3], 1u);
	EXPECT_EQ(rdu64(mem.raw() + kObs3), kCellSysutilSystemMenuOpen);
	EXPECT_EQ(rdu64(mem.raw() + kObs3 + 8), 0x56u);
	EXPECT_EQ(rdu64(mem.raw() + kObs3 + 16), 0x3333u);
}

TEST(CellSysutil, SystemCommandQueueValidatesDrawingPairs)
{
	PpuKernel k;
	EXPECT_EQ(k.sysutil_send_system_cmd(kCellSysutilDrawingEnd, 0),
	          kCellSysutilErrorValue);
	EXPECT_EQ(k.sysutil_send_system_cmd(kCellSysutilDrawingBegin, 0), 0u);
	EXPECT_EQ(k.sysutil_send_system_cmd(kCellSysutilDrawingBegin, 0),
	          kCellSysutilErrorBusy);
	EXPECT_EQ(k.sysutil_send_system_cmd(kCellSysutilDrawingEnd, 0), 0u);
	EXPECT_EQ(k.sysutil_send_system_cmd(kCellSysutilDrawingEnd, 0),
	          kCellSysutilErrorValue);
}

TEST(CellSysutil, HostProducersEmitLifecycleCommands)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg;
	register_cell_sysutil_exports(reg);
	const CallContext ctx{&mem, 0, &s, &k};

	constexpr std::uint32_t kCb = 0x2000;
	constexpr std::uint32_t kObs = 0x6000;
	constexpr std::uint32_t kCalls = 0x6200;
	emit_sysutil_callback(mem, kCb, kObs, kCalls);

	std::uint64_t result = 0;
	CallArgs reg_args;
	reg_args.set(0, 0);
	reg_args.set(1, kCb);
	reg_args.set(2, 0x77u);
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilRegisterCallback", reg_args,
	                     ctx, result));
	ASSERT_EQ(result, kCellOk);

	CallArgs check_args;
	const auto expect_delivered = [&](std::uint64_t status) {
		std::fill(mem.raw() + kObs, mem.raw() + kObs + 24, 0);
		mem.raw()[kCalls] = 0;
		EXPECT_TRUE(reg.call("cellSysutil", "cellSysutilCheckCallback", check_args,
		                     ctx, result));
		EXPECT_EQ(result, kCellOk);
		EXPECT_EQ(mem.raw()[kCalls], 1u);
		EXPECT_EQ(rdu64(mem.raw() + kObs), status);
		EXPECT_EQ(rdu64(mem.raw() + kObs + 8), 0u);
		EXPECT_EQ(rdu64(mem.raw() + kObs + 16), 0x77u);
	};

	EXPECT_EQ(k.sysutil_host_drawing_begin(), 1u);
	EXPECT_TRUE(k.sysutil_host_drawing_active());
	EXPECT_EQ(k.sysutil_host_drawing_begin(), kCellOk);
	EXPECT_EQ(k.sysutil_pending_callback_count(), 1u);
	expect_delivered(kCellSysutilDrawingBegin);

	EXPECT_EQ(k.sysutil_host_open_system_menu(), 1u);
	EXPECT_TRUE(k.sysutil_host_menu_active());
	EXPECT_EQ(k.sysutil_host_open_system_menu(), kCellOk);
	expect_delivered(kCellSysutilSystemMenuOpen);

	EXPECT_EQ(k.sysutil_host_close_system_menu(), 1u);
	EXPECT_FALSE(k.sysutil_host_menu_active());
	EXPECT_FALSE(k.sysutil_host_drawing_active());
	EXPECT_EQ(k.sysutil_pending_statuses(),
	          (std::vector<std::uint64_t>{kCellSysutilSystemMenuClose,
	                                      kCellSysutilDrawingEnd}));
	EXPECT_EQ(k.sysutil_pending_callback_count(), 2u);
	mem.raw()[kCalls] = 0;
	EXPECT_TRUE(reg.call("cellSysutil", "cellSysutilCheckCallback", check_args,
	                     ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(mem.raw()[kCalls], 2u);
	EXPECT_EQ(rdu64(mem.raw() + kObs), kCellSysutilDrawingEnd);

	EXPECT_EQ(k.sysutil_host_request_exit_game(), 1u);
	EXPECT_TRUE(k.sysutil_host_exit_requested());
	EXPECT_EQ(k.sysutil_host_request_exit_game(), kCellOk);
	expect_delivered(kCellSysutilRequestExitGame);
}

TEST(CellSysutil, HostProducersSkipUnobservedEvents)
{
	PpuKernel k;
	EXPECT_EQ(k.sysutil_host_drawing_begin(), kCellOk);
	EXPECT_EQ(k.sysutil_host_open_system_menu(), kCellOk);
	EXPECT_EQ(k.sysutil_host_request_exit_game(), kCellOk);
	EXPECT_FALSE(k.sysutil_host_drawing_active());
	EXPECT_FALSE(k.sysutil_host_menu_active());
	EXPECT_FALSE(k.sysutil_host_exit_requested());
	EXPECT_EQ(k.sysutil_pending_callback_count(), 0u);
}

TEST(CellSysutil, CallbackDescriptorsUseTheCallerToc)
{
	MemorySpace mem;
	PpuKernel k;
	PpuState s{mem};
	DeviceRegistry reg;
	register_cell_sysutil_exports(reg);
	const CallContext ctx{&mem, 0, &s, &k};

	constexpr std::uint32_t kCode = 0x2000;
	constexpr std::uint32_t kOpd = 0x30118;
	constexpr std::uint32_t kToc = 0x38140;
	constexpr std::uint32_t kObs = 0x6000;
	constexpr std::uint32_t kCalls = 0x6200;
	emit_sysutil_callback(mem, kCode, kObs, kCalls);
	put32(mem.raw() + kOpd, kCode);
	put32(mem.raw() + kOpd + 4, kToc);
	s.gpr[2] = kToc;

	ASSERT_EQ(k.cell_sysutil_register_callback(0, kOpd, 0), kCellOk);
	ASSERT_EQ(k.sysutil_host_drawing_begin(), 1u);

	std::uint64_t result = 0;
	CallArgs check_args;
	ASSERT_TRUE(reg.call("cellSysutil", "cellSysutilCheckCallback", check_args,
	                     ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(mem.raw()[kCalls], 1u);
	EXPECT_EQ(rdu64(mem.raw() + kObs), kCellSysutilDrawingBegin);
}

TEST(CellSpurs, AttributeInitializeWritesXdrLayout)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs args;
	args.set(0, 0x4000);
	args.set(1, 1);
	args.set(2, 0x460000);
	args.set(3, 6);
	args.set(4, 0x100);
	args.set(5, 0x200);
	args.set(6, 1);

	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursAttributeInitialize", args,
	                     ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x4000), 1u);
	EXPECT_EQ(rd32(mem.raw() + 0x4004), 0x460000u);
	EXPECT_EQ(rd32(mem.raw() + 0x4008), 6u);
	EXPECT_EQ(rd32(mem.raw() + 0x400c), 0x100u);
	EXPECT_EQ(rd32(mem.raw() + 0x4010), 0x200u);
	EXPECT_EQ(mem.raw()[0x4014], 1u);
	EXPECT_EQ(rd32(mem.raw() + 0x4015), 0u);

	args.set(0, 0);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursAttributeInitialize", args,
	                     ctx, result));
	EXPECT_EQ(result, 0x80410711u);
}

TEST(CellSpurs, InitializeUsesDefaultAttribute)
{
	constexpr std::uint32_t kSpurs = 0x8000;
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs args;
	args.set(0, kSpurs);
	args.set(1, 6);
	args.set(2, 0x100);
	args.set(3, 0x200);
	args.set(4, 1);

	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursInitialize", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + kSpurs + 0xda0), 0u);
	EXPECT_EQ(rd32(mem.raw() + kSpurs + 0xda4), 0u);
	EXPECT_EQ(mem.raw()[kSpurs + 0x76], 6u);
	EXPECT_EQ(rd32(mem.raw() + kSpurs + 0xd80), 0x00000001u);
	EXPECT_EQ(rd32(mem.raw() + kSpurs + 0xd84), 0x100u);
	EXPECT_EQ(rd32(mem.raw() + kSpurs + 0xd88), 0x200u);
	EXPECT_EQ(mem.raw()[kSpurs + 0x74], 0x80u);

	args.set(1, 0);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursInitialize", args, ctx, result));
	EXPECT_EQ(result, 0x80410702u);
}

TEST(CellSpurs, CreateTasksetInitializesContext)
{
	constexpr std::uint32_t kSpurs = 0x8000;
	constexpr std::uint32_t kTaskset = 0x10000;
	constexpr std::uint32_t kPriority = 0x20000;
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	for (int i = 0; i < 8; ++i)
	{
		mem.raw()[kPriority + i] = static_cast<std::uint8_t>(i + 1);
	}

	CallArgs args;
	args.set(0, kSpurs);
	args.set(1, kTaskset);
	args.set(2, 0x1122334455667788ull);
	args.set(3, kPriority);
	args.set(4, 8);

	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursCreateTaskset", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + kTaskset + 0x60), kSpurs);
	EXPECT_EQ(rdu64(mem.raw() + kTaskset + 0x68), 0x1122334455667788ull);
	EXPECT_EQ(mem.raw()[kTaskset + 0x70], 0u);
	EXPECT_EQ(mem.raw()[kTaskset + 0x72], 0x80u);
	EXPECT_EQ(rd32(mem.raw() + kTaskset + 0x74), 1u);
	EXPECT_EQ(rd32(mem.raw() + kTaskset + 0x1890), 6400u);

	args.set(1, kTaskset + 1);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursCreateTaskset", args, ctx, result));
	EXPECT_EQ(result, 0x80410910u);
}

TEST(CellSpurs, LfQueueInitializeWritesQueueLayout)
{
	constexpr std::uint32_t kQueue = 0x10000;
	constexpr std::uint32_t kBuffer = 0x20000;
	constexpr std::uint32_t kSignal = 0x30000;
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs args;
	args.set(0, kSignal);
	args.set(1, kQueue);
	args.set(2, kBuffer);
	args.set(3, 64);
	args.set(4, 8);
	args.set(5, 3);

	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueueInitialize", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + kQueue + 0x10), 64u);
	EXPECT_EQ(rd32(mem.raw() + kQueue + 0x14), 8u);
	EXPECT_EQ(rdu64(mem.raw() + kQueue + 0x18), kBuffer | 1u);
	EXPECT_EQ(rd32(mem.raw() + kQueue + 0x20), 0xffffffffu);
	EXPECT_EQ(rd32(mem.raw() + kQueue + 0x24), 3u);
	EXPECT_EQ(rd32(mem.raw() + kQueue + 0x28), 0xffffffffu);
	EXPECT_EQ(mem.raw()[kQueue + 0x30], 0xffu);
	EXPECT_EQ(mem.raw()[kQueue + 0x31], 0xffu);
	EXPECT_EQ(mem.raw()[kQueue + 0x50], 0xffu);
	EXPECT_EQ(mem.raw()[kQueue + 0x51], 0xffu);
	EXPECT_EQ(rdu64(mem.raw() + kQueue + 0x70), kSignal);

	args.set(5, 4);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueueInitialize", args, ctx, result));
	EXPECT_EQ(result, 0x80410902u);
}

TEST(CellSpurs, LfQueuePushBodyCopiesEntryAndAdvancesTail)
{
	constexpr std::uint32_t kQueue = 0x10000;
	constexpr std::uint32_t kBuffer = 0x20000;
	constexpr std::uint32_t kSignal = 0x30000;
	constexpr std::uint32_t kRing = 0x40000;
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs setup;
	setup.set(0, kSignal);
	setup.set(1, kQueue);
	setup.set(2, kRing);
	setup.set(3, 16);
	setup.set(4, 4);
	setup.set(5, 2);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueueInitialize", setup, ctx, result));
	ASSERT_EQ(result, kCellOk);

	for (int i = 0; i < 16; ++i)
	{
		mem.raw()[kBuffer + i] = static_cast<std::uint8_t>(0xa0 + i);
	}

	CallArgs args;
	args.set(0, kQueue);
	args.set(1, kBuffer);
	args.set(2, 0);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueuePushBody", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	for (int i = 0; i < 16; ++i)
	{
		EXPECT_EQ(mem.raw()[kRing + i], static_cast<std::uint8_t>(0xa0 + i));
	}
	EXPECT_EQ(mem.raw()[kQueue + 0xf], 1u);
	EXPECT_EQ(mem.raw()[kQueue + 9], 1u);

	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueuePushBody", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(mem.raw()[kRing + 16], 0xa0u);
	EXPECT_EQ(mem.raw()[kQueue + 0xf], 2u);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueuePushBody", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueuePushBody", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	args.set(2, 1);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueuePushBody", args, ctx, result));
	EXPECT_EQ(result, 0x8041090au);
}

TEST(CellSpurs, LfQueuePopBodyCopiesEntryAndAdvancesTail)
{
	constexpr std::uint32_t kQueue = 0x10000;
	constexpr std::uint32_t kBuffer = 0x20000;
	constexpr std::uint32_t kSignal = 0x30000;
	constexpr std::uint32_t kRing = 0x40000;
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs setup;
	setup.set(0, kSignal);
	setup.set(1, kQueue);
	setup.set(2, kRing);
	setup.set(3, 16);
	setup.set(4, 4);
	setup.set(5, 1);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueueInitialize", setup, ctx, result));
	ASSERT_EQ(result, kCellOk);
	mem.raw()[kQueue + 9] = 1u;
	for (int i = 0; i < 16; ++i)
	{
		mem.raw()[kRing + i] = static_cast<std::uint8_t>(0x50 + i);
	}

	CallArgs args;
	args.set(0, kQueue);
	args.set(1, kBuffer);
	args.set(2, 0);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueuePopBody", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	for (int i = 0; i < 16; ++i)
	{
		EXPECT_EQ(mem.raw()[kBuffer + i], static_cast<std::uint8_t>(0x50 + i));
	}
	EXPECT_EQ(mem.raw()[kQueue + 7], 1u);
	EXPECT_EQ(mem.raw()[kQueue + 1], 1u);

	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursLFQueuePopBody", args, ctx, result));
	EXPECT_EQ(result, 0x80410901u);
}

TEST(CellSpurs, CreateTaskInitializesTaskInfo)
{
	constexpr std::uint32_t kSpurs = 0x8000;
	constexpr std::uint32_t kTaskset = 0x10000;
	constexpr std::uint32_t kPriority = 0x20000;
	constexpr std::uint32_t kElf = 0x30000;
	constexpr std::uint32_t kContext = 0x40000;
	constexpr std::uint32_t kPattern = 0x50000;
	constexpr std::uint32_t kArgument = 0x60000;
	constexpr std::uint32_t kTaskId = 0x70000;
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	for (int i = 0; i < 8; ++i)
	{
		mem.raw()[kPriority + i] = static_cast<std::uint8_t>(i + 1);
	}
	for (int i = 0; i < 16; ++i)
	{
		mem.raw()[kArgument + i] = static_cast<std::uint8_t>(0xa0 + i);
		mem.raw()[kPattern + i] = static_cast<std::uint8_t>(0x10 + i);
	}

	CallArgs setup;
	setup.set(0, kSpurs);
	setup.set(1, kTaskset);
	setup.set(2, 0x1122334455667788ull);
	setup.set(3, kPriority);
	setup.set(4, 8);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursCreateTaskset", setup, ctx, result));
	ASSERT_EQ(result, kCellOk);

	CallArgs args;
	args.set(0, kTaskset);
	args.set(1, kTaskId);
	args.set(2, kElf);
	args.set(3, kContext);
	args.set(4, 0x1800u);
	args.set(5, kPattern);
	args.set(6, kArgument);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursCreateTask", args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + kTaskId), 0u);
	EXPECT_EQ(rd32(mem.raw() + kTaskset + 0x20), 0x80000000u);
	EXPECT_EQ(rd32(mem.raw() + kTaskset + 0x30), 0x80000000u);
	EXPECT_EQ(rdu64(mem.raw() + kTaskset + 0x80 + 0x10), kElf);
	EXPECT_EQ(rdu64(mem.raw() + kTaskset + 0x80 + 0x18), kContext | 2u);
	for (int i = 0; i < 16; ++i)
	{
		EXPECT_EQ(mem.raw()[kTaskset + 0x80 + i], static_cast<std::uint8_t>(0xa0 + i));
		EXPECT_EQ(mem.raw()[kTaskset + 0x80 + 0x20 + i], static_cast<std::uint8_t>(0x10 + i));
	}

	args.set(3, kContext + 1);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursCreateTask", args, ctx, result));
	EXPECT_EQ(result, 0x80410910u);
}

TEST(CellSpurs, JobChainAttributeInitializeReadsStackArguments)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	PpuState cpu{mem};
	cpu.gpr[1] = 0x8000;
	const CallContext ctx{&mem, 0, &cpu, nullptr};

	constexpr std::uint32_t kAttr = 0x4000;
	constexpr std::uint32_t kPriorities = 0x4100;
	for (int i = 0; i < 8; ++i)
	{
		mem.raw()[kPriorities + i] = 7;
	}
	put64(mem.raw() + 0x8070, 1);
	put64(mem.raw() + 0x8078, 10);
	put64(mem.raw() + 0x8080, 11);
	put64(mem.raw() + 0x8088, 1);
	put64(mem.raw() + 0x8090, 0x200);
	put64(mem.raw() + 0x8098, 3);

	CallArgs args;
	args.set(0, 2);
	args.set(1, 0x460000);
	args.set(2, kAttr);
	args.set(3, 0x4200);
	args.set(4, 0x100);
	args.set(5, 8);
	args.set(6, kPriorities);
	args.set(7, 2);

	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursJobChainAttributeInitialize",
	                     args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x00), 2u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x04), 0x460000u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x08), 0x4200u);
	EXPECT_EQ(mem.raw()[kAttr + 0x0c], 1u);
	EXPECT_EQ(mem.raw()[kAttr + 0x0e], 0u);
	EXPECT_EQ(mem.raw()[kAttr + 0x0f], 8u);
	for (int i = 0; i < 8; ++i)
	{
		EXPECT_EQ(mem.raw()[kAttr + 0x10 + i], 7u);
	}
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x18), 2u);
	EXPECT_EQ(mem.raw()[kAttr + 0x1c], 1u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x20), 10u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x24), 11u);
	EXPECT_EQ(mem.raw()[kAttr + 0x28], 1u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x2c), 0x200u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x30), 3u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x34), 0u);
	EXPECT_EQ(rd32(mem.raw() + kAttr + 0x38), 0u);
	EXPECT_EQ(mem.raw()[kAttr + 0x3c], 0u);

	args.set(2, 0);
	ASSERT_TRUE(reg.call("cellSpurs", "_cellSpursJobChainAttributeInitialize",
	                     args, ctx, result));
	EXPECT_EQ(result, 0x80410a11u);
}

TEST(CellSpurs, JobChainAttributeSetters)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs args;
	args.set(0, 0x4000);
	args.set(1, 0x4100);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobChainAttributeSetName",
	                     args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x4038), 0x4100u);

	EXPECT_TRUE(reg.call("cellSpurs", "cellSpursJobChainAttributeSetHaltOnError",
	                     args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x4034), 1u);

	EXPECT_TRUE(reg.call("cellSpurs",
	                     "cellSpursJobChainAttributeSetJobTypeMemoryCheck", args,
	                     ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(mem.raw()[0x403c], 1u);

	args.set(0, 0x4004);
	EXPECT_TRUE(reg.call("cellSpurs",
	                     "cellSpursJobChainAttributeSetJobTypeMemoryCheck", args,
	                     ctx, result));
	EXPECT_EQ(result, 0x80410a10u);
}

TEST(CellSpurs, CreateJobChainWithAttributeStoresState)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	mem.raw()[0x4000] = 0;
	mem.raw()[0x4001] = 0;
	mem.raw()[0x4002] = 0;
	mem.raw()[0x4003] = 2;
	mem.raw()[0x4004] = 0;
	mem.raw()[0x4005] = 0x46;
	mem.raw()[0x4006] = 0;
	mem.raw()[0x4007] = 0;
	mem.raw()[0x4008] = 0;
	mem.raw()[0x4009] = 0;
	mem.raw()[0x400a] = 0x42;
	mem.raw()[0x400b] = 0;
	mem.raw()[0x400c] = 1;
	mem.raw()[0x400d] = 0;
	mem.raw()[0x400e] = 0;
	mem.raw()[0x400f] = 8;
	mem.raw()[0x4028] = 1;
	mem.raw()[0x402c] = 0;
	mem.raw()[0x402d] = 0;
	mem.raw()[0x402e] = 2;
	mem.raw()[0x402f] = 0;
	mem.raw()[0x4030] = 0;
	mem.raw()[0x4031] = 0;
	mem.raw()[0x4032] = 0;
	mem.raw()[0x4033] = 3;

	CallArgs args;
	args.set(0, 0x6000);
	args.set(1, 0x7000);
	args.set(2, 0x4000);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursCreateJobChainWithAttribute",
	                     args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x7000), 0x4200u);
	EXPECT_EQ(mem.raw()[0x7028], 3u);
	EXPECT_EQ(mem.raw()[0x702c], 0xa0u);
	EXPECT_EQ(mem.raw()[0x702d], 2u);
	EXPECT_EQ(mem.raw()[0x7070], 0u);
	EXPECT_EQ(mem.raw()[0x7071], 8u);
	EXPECT_EQ(mem.raw()[0x7072], 1u);
	EXPECT_EQ(rd32(mem.raw() + 0x7074), 0u);
	EXPECT_EQ(rdu64(mem.raw() + 0x7078), 0x6000u);
	EXPECT_EQ(rd32(mem.raw() + 0x7090), 0x460000u);
	EXPECT_EQ(mem.raw()[0x7094], 0u);

	CallArgs id_args;
	id_args.set(0, 0x7000);
	id_args.set(1, 0x4100);
	EXPECT_TRUE(reg.call("cellSpurs", "cellSpursGetJobChainId", id_args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x4100), 0u);

	args.set(1, 0x7001);
	EXPECT_TRUE(reg.call("cellSpurs", "cellSpursCreateJobChainWithAttribute",
	                     args, ctx, result));
	EXPECT_EQ(result, 0x80410a10u);
}

TEST(CellSpurs, RunJobChainValidatesTheChain)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	mem.raw()[0x7000 + 0x2d] = 2;
	put32(mem.raw() + 0x7000 + 0x74, 3);

	CallArgs args;
	args.set(0, 0x7000);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursRunJobChain", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);

	mem.raw()[0x7000 + 0x2d] = 1;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursRunJobChain", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x80410a09u);

	mem.raw()[0x7000 + 0x2d] = 2;
	put32(mem.raw() + 0x7000 + 0x74, 32);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursRunJobChain", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x80410a02u);

	args.set(0, 0x7001);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursRunJobChain", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x80410a10u);

	args.set(0, 0);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursRunJobChain", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x80410a11u);
}

TEST(CellSpurs, JobGuardInitializeStoresState)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs args;
	args.set(0, 0x7000);
	args.set(1, 0x7100);
	args.set(2, 5);
	args.set(3, 2);
	args.set(4, 1);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardInitialize", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x7100), 0u);
	EXPECT_EQ(rd32(mem.raw() + 0x7104), 5u);
	EXPECT_EQ(rd32(mem.raw() + 0x7108), 5u);
	EXPECT_EQ(rd32(mem.raw() + 0x710c), 0x7000u);
	EXPECT_EQ(rd32(mem.raw() + 0x7110), 2u);
	EXPECT_EQ(rd32(mem.raw() + 0x7120), 1u);
	EXPECT_EQ(rd32(mem.raw() + 0x7130), 0u);

	args.set(1, 0x7101);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardInitialize", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x80410a10u);
}

TEST(CellSpurs, JobGuardNotifyConsumesCreditsAndResetRestoresThem)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_spurs_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	put32(mem.raw() + 0x7104, 2);
	put32(mem.raw() + 0x7108, 2);

	CallArgs args;
	args.set(0, 0x7100);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardNotify", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x7104), 1u);

	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardNotify", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x7104), 0u);

	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardNotify", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x8041070fu);

	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardReset", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x7104), 2u);

	args.set(0, 0x7101);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardNotify", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x80410a10u);

	args.set(0, 0);
	ASSERT_TRUE(reg.call("cellSpurs", "cellSpursJobGuardReset", args, ctx,
	                     result));
	EXPECT_EQ(result, 0x80410a11u);
}

TEST(CellGcmSys, AcceptsDisplayHandlers)
{
	MemorySpace mem;
	DeviceRegistry reg;
	register_cell_gcm_sys_exports(reg);
	const CallContext ctx{&mem, 0, nullptr, nullptr};

	CallArgs args;
	args.set(0, 0x12345678);
	std::uint64_t result = 0;
	ASSERT_TRUE(reg.call("cellGcmSys", "cellGcmSetUserHandler", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
	ASSERT_TRUE(reg.call("cellGcmSys", "cellGcmSetVBlankHandler", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
	ASSERT_TRUE(reg.call("cellGcmSys", "cellGcmSetFlipHandler", args, ctx,
	                     result));
	EXPECT_EQ(result, kCellOk);
}