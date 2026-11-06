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
	EXPECT_EQ(mod->export_count(), 10u);

	const char* names[] = {"sys_initialize_tls", "sys_time_get_system_time",
	                       "sys_ppu_thread_get_id", "sys_lwmutex_create",
	                       "sys_lwmutex_lock", "sys_lwmutex_unlock",
	                       "sys_lwmutex_destroy", "sys_process_exit",
	                       "_sys_process_atexitspawn", "_sys_process_at_Exitspawn"};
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

	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_lock", lock_args, ctx, result));
	EXPECT_EQ(result, kCellEbusy);

	CallArgs unlock_args;
	unlock_args.set(0, 0x3000);
	ASSERT_TRUE(reg.call("sysPrxForUser", "sys_lwmutex_unlock", unlock_args, ctx, result));
	EXPECT_EQ(result, kCellOk);
	EXPECT_EQ(k.lwmutex_at(0).owner, kLwmutexNoOwner);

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
	EXPECT_EQ(mod->export_count(), 6u);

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
	EXPECT_EQ(mod->export_count(), 4u);

	const char* names[] = {"cellVideoOutConfigure", "cellVideoOutGetState",
	                       "cellSysutilRegisterCallback",
	                       "cellVideoOutGetResolution"};
	const std::uint32_t nids[] = {0x0bae8772u, 0x887572d5u, 0x9d98afa0u,
	                              0xe558748du};
	for (std::size_t i = 0; i < 4; ++i)
	{
		EXPECT_EQ(generate_fnid(names[i]), nids[i]) << names[i];
		EXPECT_NE(devs.registry().find_export("cellSysutil", nids[i]), nullptr)
			<< names[i];
	}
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
