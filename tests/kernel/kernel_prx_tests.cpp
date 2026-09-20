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

void putstr(MemorySpace& mem, std::uint32_t ea, const char* s)
{
	std::size_t i = 0;
	for (; s[i] != '\0'; i++)
	{
		mem.raw()[ea + i] = static_cast<std::uint8_t>(s[i]);
	}
	mem.raw()[ea + i] = 0;
}

void setup_syscall(PpuState& st, std::uint32_t id)
{
	st.gpr[11] = id;
	st.syscall = id;
	st.halted = true;
}

std::uint32_t mkdir_status(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                           std::int32_t mode = 0700)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = static_cast<std::uint32_t>(mode);
	setup_syscall(c, kSysFsMkdir);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t open_file(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                        std::int32_t flags, std::uint32_t fd_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = static_cast<std::uint32_t>(flags);
	c.gpr[5] = fd_ea;
	setup_syscall(c, kSysFsOpen);
	EXPECT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	return rd32(mem.raw() + fd_ea);
}

std::int32_t load_module(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                         std::uint64_t flags, std::uint32_t opt_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = flags;
	c.gpr[5] = opt_ea;
	setup_syscall(c, kSysPrxLoadModule);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::int32_t>(c.gpr[3]);
}

} // namespace

TEST(SyscallTable, PrxSyscallRegisteredAndImplemented)
{
	const SyscallEntry* e = syscall_lookup(kSysPrxLoadModule);
	ASSERT_TRUE(e != nullptr) << "missing entry for sys_prx_load_module";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "sys_prx_load_module");
	EXPECT_EQ(e->nargs, 3);
}

TEST(DispatchPrx, LoadModule)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "mod.sprx");
	putstr(mem, 0x1040, "/moddir");
	putstr(mem, 0x1060, "");

	const std::uint32_t root_fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)root_fd;
	EXPECT_EQ(mkdir_status(k, mem, 0x1040), kCellOk);

	putstr(mem, 0x10c0, "/nested");
	EXPECT_EQ(mkdir_status(k, mem, 0x10c0), kCellOk);
	putstr(mem, 0x10e0, "/nested/other.sprx");
	const std::uint32_t nested_fd = open_file(k, mem, 0x10e0, kFsOCreat | kFsORdwr, 0x2004);
	(void)nested_fd;

	// A VFS file loads with basename + full path recorded and the id returned.
	const std::int32_t id = load_module(k, mem, 0x10e0, 0, 0);
	if (id <= 0)
	{
		FAIL() << "load_module returned a non-positive id";
	}
	else
	{
		EXPECT_EQ(k.prx_module_count(), 1u);
		const KernelPrxModule& m = k.prx_module_at(0);
		EXPECT_EQ(m.id, static_cast<std::uint32_t>(id));
		EXPECT_EQ(m.name, "other.sprx");
		EXPECT_EQ(m.path, "/nested/other.sprx");
	}

	// pOpt is ignored (RPCS3 passes it `/*pOpt*/`): even wild pointers load.
	EXPECT_GE(load_module(k, mem, 0x1000, 0, 0x7ffffff0), kPrxModuleIdBase);
	EXPECT_GE(load_module(k, mem, 0x1000, 0, 0x1100), kPrxModuleIdBase);
	EXPECT_EQ(k.prx_module_count(), 3u);

	// Missing files are ENOENT; directories are EISDIR.
	putstr(mem, 0x1200, "/missing.sprx");
	EXPECT_EQ(load_module(k, mem, 0x1200, 0, 0), kCellEnoent);
	EXPECT_EQ(load_module(k, mem, 0x1040, 0, 0), kCellEisdir);

	// Bad path buffers: empty -> EINVAL, null/wild -> EFAULT.
	EXPECT_EQ(load_module(k, mem, 0x1060, 0, 0), kCellEinval);
	putstr(mem, 0x1220, "/still-here.sprx");
	(void)open_file(k, mem, 0x1220, kFsOCreat | kFsORdwr, 0x2010);
	EXPECT_EQ(load_module(k, mem, 0, 0, 0), kCellEfault);
	EXPECT_EQ(load_module(k, mem, 0x7ffffff0, 0, 0), kCellEfault);

	// Flags: bits outside FIXEDADDR are EINVAL, FIXEDADDR alone is ENOSYS.
	EXPECT_EQ(load_module(k, mem, 0x1000, 0x10, 0), kCellEinval);
	EXPECT_EQ(load_module(k, mem, 0x1000, 0x3, 0), kCellEinval);
	EXPECT_EQ(load_module(k, mem, 0x1000, kSysPrxLoadModuleFlagsFixedAddr, 0), kCellEnosys);
}

TEST(DispatchPrx, LoadModuleIds)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "a.sprx");
	putstr(mem, 0x1020, "b.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);

	// Ids start at RPCS3's lv2_prx::id_base and count upward; each call
	// registers a fresh module (RPCS3 allocates a new lv2_prx per call).
	EXPECT_EQ(load_module(k, mem, 0x1000, 0, 0), kPrxModuleIdBase);
	EXPECT_EQ(load_module(k, mem, 0x1020, 0, 0), kPrxModuleIdBase + 1);
	EXPECT_EQ(load_module(k, mem, 0x1000, 0, 0), kPrxModuleIdBase + 2);

	// Accessors stay in lockstep with the registry.
	ASSERT_EQ(k.prx_module_count(), 3u);
	EXPECT_EQ(k.prx_module_at(1).name, "b.sprx");
	EXPECT_EQ(k.prx_module_at(2).id, kPrxModuleIdBase + 2);
}

TEST(DispatchPrx, ObjectIntrospection)
{
	MemorySpace mem;
	PpuKernel k;

	auto count = [&](std::uint32_t ea) {
		PpuState c{mem};
		c.gpr[3] = kSysPrxObject;
		c.gpr[4] = ea;
		setup_syscall(c, kSysProcessGetNumberOfObject);
		EXPECT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
		return rd32(mem.raw() + ea);
	};
	auto get_ids = [&](std::uint32_t buf_ea, std::uint32_t size, std::uint32_t set_ea) {
		PpuState c{mem};
		c.gpr[3] = kSysPrxObject;
		c.gpr[4] = buf_ea;
		c.gpr[5] = size;
		c.gpr[6] = set_ea;
		setup_syscall(c, kSysProcessGetId);
		EXPECT_TRUE(k.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	};

	// Empty registry: 0 modules, no ids.
	EXPECT_EQ(count(0x2000), 0u);
	get_ids(0x2100, 16, 0x2200);
	EXPECT_EQ(rd32(mem.raw() + 0x2200), 0u);

	putstr(mem, 0x1000, "m1.sprx");
	putstr(mem, 0x1020, "m2.sprx");
	putstr(mem, 0x1040, "m3.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2004);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2008);
	(void)open_file(k, mem, 0x1040, kFsOCreat | kFsORdwr, 0x200c);

	EXPECT_GE(load_module(k, mem, 0x1000, 0, 0), kPrxModuleIdBase);
	EXPECT_GE(load_module(k, mem, 0x1020, 0, 0), kPrxModuleIdBase);
	EXPECT_GE(load_module(k, mem, 0x1040, 0, 0), kPrxModuleIdBase);

	EXPECT_EQ(count(0x2030), 3u);
	get_ids(0x2130, 16, 0x2230);
	EXPECT_EQ(rd32(mem.raw() + 0x2130), kPrxModuleIdBase);
	EXPECT_EQ(rd32(mem.raw() + 0x2134), kPrxModuleIdBase + 1);
	EXPECT_EQ(rd32(mem.raw() + 0x2138), kPrxModuleIdBase + 2);
	EXPECT_EQ(rd32(mem.raw() + 0x2230), 3u);

	// A short buffer truncates the copy and reports the real count; `size` is
	// a count of entries, not bytes (RPCS3 caps at `max(size, 1)` entries).
	get_ids(0x2140, 2, 0x2240);
	EXPECT_EQ(rd32(mem.raw() + 0x2140), kPrxModuleIdBase);
	EXPECT_EQ(rd32(mem.raw() + 0x2144), kPrxModuleIdBase + 1);
	EXPECT_EQ(rd32(mem.raw() + 0x2148), 0x00000000u); // untouched beyond the cap
	EXPECT_EQ(rd32(mem.raw() + 0x2240), 2u);
}