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

void put64(std::uint8_t* p, std::uint64_t v)
{
	for (int i = 0; i < 8; i++)
	{
		p[i] = static_cast<std::uint8_t>(v >> (8 * (7 - i)));
	}
}

std::uint64_t rd64(const std::uint8_t* p)
{
	std::uint64_t v = 0;
	for (int i = 0; i < 8; i++)
	{
		v = (v << 8) | p[i];
	}
	return v;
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

// Prepares a sys_prx_start_stop_module_option_t at `ea` (size + cmd + res).
void put_start_stop_opt(std::uint8_t* p, std::uint64_t cmd, std::uint64_t res,
                        std::uint64_t size = 0x20)
{
	put64(p, size);       // size
	put64(p + 8, cmd);    // cmd
	put64(p + 0x18, res); // res
}

std::uint32_t start_module(PpuKernel& k, MemorySpace& mem, std::uint32_t id,
                           std::uint32_t opt_ea)
{
	PpuState c{mem};
	c.gpr[3] = id;
	c.gpr[4] = 0;
	c.gpr[5] = opt_ea;
	setup_syscall(c, kSysPrxStartModule);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t stop_module(PpuKernel& k, MemorySpace& mem, std::uint32_t id,
                          std::uint32_t opt_ea)
{
	PpuState c{mem};
	c.gpr[3] = id;
	c.gpr[4] = 0;
	c.gpr[5] = opt_ea;
	setup_syscall(c, kSysPrxStopModule);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t unload_module(PpuKernel& k, MemorySpace& mem, std::uint32_t id,
                            std::uint32_t opt_ea = 0)
{
	PpuState c{mem};
	c.gpr[3] = id;
	c.gpr[4] = 0;
	c.gpr[5] = opt_ea;
	setup_syscall(c, kSysPrxUnloadModule);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t prx_get_module_list(PpuKernel& k, MemorySpace& mem, std::uint64_t flags,
                                  std::uint32_t info_ea)
{
	PpuState c{mem};
	c.gpr[3] = flags;
	c.gpr[4] = info_ea;
	setup_syscall(c, kSysPrxGetModuleList);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t prx_get_module_info(PpuKernel& k, MemorySpace& mem, std::uint32_t id,
                                  std::uint32_t opt_ea)
{
	PpuState c{mem};
	c.gpr[3] = id;
	c.gpr[4] = 0;
	c.gpr[5] = opt_ea;
	setup_syscall(c, kSysPrxGetModuleInfo);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t prx_get_module_id_by_name(PpuKernel& k, MemorySpace& mem,
                                        std::uint32_t name_ea, std::uint32_t opt_ea = 0)
{
	PpuState c{mem};
	c.gpr[3] = name_ea;
	c.gpr[4] = 0;
	c.gpr[5] = opt_ea;
	setup_syscall(c, kSysPrxGetModuleIdByName);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t prx_object_count(PpuKernel& k, MemorySpace& mem, std::uint32_t out_ea)
{
	PpuState c{mem};
	c.gpr[3] = kSysPrxObject;
	c.gpr[4] = out_ea;
	setup_syscall(c, kSysProcessGetNumberOfObject);
	EXPECT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	return rd32(mem.raw() + out_ea);
}

std::uint32_t open_dir(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                       std::uint32_t fd_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = fd_ea;
	setup_syscall(c, kSysFsOpendir);
	EXPECT_TRUE(k.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	return rd32(mem.raw() + fd_ea);
}

std::uint32_t get_module_id_by_address(PpuKernel& k, MemorySpace& mem, std::uint32_t addr)
{
	PpuState c{mem};
	c.gpr[3] = addr;
	setup_syscall(c, kSysPrxGetModuleIdByAddress);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t load_module_by_fd(PpuKernel& k, MemorySpace& mem, std::uint32_t fd,
                                std::uint64_t offset, std::uint64_t flags)
{
	PpuState c{mem};
	c.gpr[3] = fd;
	c.gpr[4] = offset;
	c.gpr[5] = flags;
	setup_syscall(c, kSysPrxLoadModuleByFd);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t load_module_on_memcontainer_by_fd(PpuKernel& k, MemorySpace& mem,
                                                std::uint32_t fd, std::uint64_t offset,
                                                std::uint64_t mem_ct, std::uint64_t flags)
{
	PpuState c{mem};
	c.gpr[3] = fd;
	c.gpr[4] = offset;
	c.gpr[5] = mem_ct;
	c.gpr[6] = flags;
	setup_syscall(c, kSysPrxLoadModuleOnMemcontainerByFd);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t load_module_on_memcontainer(PpuKernel& k, MemorySpace& mem,
                                          std::uint32_t path_ea, std::uint64_t mem_ct,
                                          std::uint64_t flags)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = mem_ct;
	c.gpr[5] = flags;
	setup_syscall(c, kSysPrxLoadModuleOnMemcontainer);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t load_module_list(PpuKernel& k, MemorySpace& mem, std::int32_t count,
                               std::uint32_t path_list, std::uint64_t flags,
                               std::uint32_t id_list)
{
	PpuState c{mem};
	c.gpr[3] = static_cast<std::uint32_t>(count);
	c.gpr[4] = path_list;
	c.gpr[5] = flags;
	c.gpr[7] = id_list;
	setup_syscall(c, kSysPrxLoadModuleList);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t load_module_list_on_memcontainer(PpuKernel& k, MemorySpace& mem,
                                               std::int32_t count, std::uint32_t path_list,
                                               std::uint64_t mem_ct, std::uint64_t flags,
                                               std::uint32_t id_list)
{
	PpuState c{mem};
	c.gpr[3] = static_cast<std::uint32_t>(count);
	c.gpr[4] = path_list;
	c.gpr[5] = mem_ct;
	c.gpr[6] = flags;
	c.gpr[8] = id_list;
	setup_syscall(c, kSysPrxLoadModuleListOnMemcontainer);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t get_ppu_guid(PpuKernel& k, MemorySpace& mem)
{
	PpuState c{mem};
	setup_syscall(c, kSysPrxGetPpuGuid);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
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

TEST(SyscallTable, PrxLifecycleRegisteredAndImplemented)
{
	const SyscallEntry* e = syscall_lookup(kSysPrxStartModule);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_start_module";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_start_module");
	EXPECT_EQ(e->nargs, 3);

	e = syscall_lookup(kSysPrxStopModule);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_stop_module";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_stop_module");
	EXPECT_EQ(e->nargs, 3);

	e = syscall_lookup(kSysPrxUnloadModule);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_unload_module";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_unload_module");
	EXPECT_EQ(e->nargs, 3);

	e = syscall_lookup(kSysPrxGetModuleList);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_get_module_list";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_get_module_list");
	EXPECT_EQ(e->nargs, 2);

	e = syscall_lookup(kSysPrxGetModuleInfo);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_get_module_info";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_get_module_info");
	EXPECT_EQ(e->nargs, 3);

	e = syscall_lookup(kSysPrxGetModuleIdByName);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_get_module_id_by_name";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_get_module_id_by_name");
	EXPECT_EQ(e->nargs, 3);

	e = syscall_lookup(kSysPrxStart);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_start";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_start");
	EXPECT_EQ(e->nargs, 0);

	e = syscall_lookup(kSysPrxStop);
	ASSERT_TRUE(e != nullptr) << "missing entry for _sys_prx_stop";
	EXPECT_TRUE(e->implemented);
	EXPECT_EQ(e->name, "_sys_prx_stop");
	EXPECT_EQ(e->nargs, 0);
}

TEST(DispatchPrx, StartModule)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "mod.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	const std::uint32_t id = static_cast<std::uint32_t>(load_module(k, mem, 0x1000, 0, 0));

	// Phase 1 (cmd 1): OK, enters STARTING, reports entry 0 (no entry points).
	put_start_stop_opt(mem.raw() + 0x3000, 1, 0);
	EXPECT_EQ(start_module(k, mem, id, 0x3000), kCellOk);
	EXPECT_EQ(rd64(mem.raw() + 0x3010), 0ull);
	EXPECT_EQ(k.prx_module_at(0).state, kPrxStateStarting);

	// Phase 2 (cmd 2, SYS_PRX_RESIDENT): commits STARTED.
	put_start_stop_opt(mem.raw() + 0x3040, 2, 0);
	EXPECT_EQ(start_module(k, mem, id, 0x3040), kCellOk);
	EXPECT_EQ(k.prx_module_at(0).state, kPrxStateStarted);

	// Re-starting a started module and cmd 2 outside STARTING both fail.
	put_start_stop_opt(mem.raw() + 0x3080, 1, 0);
	EXPECT_EQ(start_module(k, mem, id, 0x3080), kCellPrxErrorError);
	put_start_stop_opt(mem.raw() + 0x30c0, 2, 0);
	EXPECT_EQ(start_module(k, mem, id, 0x30c0), kCellPrxErrorError);

	// id 0 / missing option / unknown id / wild option.
	EXPECT_EQ(start_module(k, mem, 0, 0x3000), kCellEinval);
	EXPECT_EQ(start_module(k, mem, id, 0), kCellEinval);
	EXPECT_EQ(start_module(k, mem, kPrxModuleIdBase + 77, 0x3000), kCellEsrch);
	EXPECT_EQ(start_module(k, mem, id, 0x7ffffff0), kCellEfault);

	// Unknown commands are rejected.
	put_start_stop_opt(mem.raw() + 0x3100, 3, 0);
	EXPECT_EQ(start_module(k, mem, id, 0x3100), kCellPrxErrorError);

	// A start entry reporting SYS_PRX_NO_RESIDENT unloads the module and
	// returns the entry's result (1), exactly as RPCS3 does.
	putstr(mem, 0x1020, "gone.sprx");
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	const std::uint32_t id2 = static_cast<std::uint32_t>(load_module(k, mem, 0x1020, 0, 0));
	put_start_stop_opt(mem.raw() + 0x3140, 1, 0);
	EXPECT_EQ(start_module(k, mem, id2, 0x3140), kCellOk);
	put_start_stop_opt(mem.raw() + 0x3180, 2, 1);
	EXPECT_EQ(start_module(k, mem, id2, 0x3180), 1u);
	EXPECT_FALSE(k.prx_module_at(1).alive);
	EXPECT_EQ(k.prx_module_at(1).state, kPrxStateDestroyed);
	EXPECT_EQ(prx_object_count(k, mem, 0x2080), 1u); // only mod.sprx is live
}

TEST(DispatchPrx, StopModule)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "s.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	const std::uint32_t id = static_cast<std::uint32_t>(load_module(k, mem, 0x1000, 0, 0));

	// Stopping an initialized module is NOT_STARTED.
	put_start_stop_opt(mem.raw() + 0x3000, 1, 0);
	EXPECT_EQ(stop_module(k, mem, id, 0x3000), kCellPrxErrorNotStarted);

	// Unknown id is ESRCH; a null option is EINVAL; a wild option faults.
	EXPECT_EQ(stop_module(k, mem, kPrxModuleIdBase + 9, 0x3000), kCellEsrch);
	EXPECT_EQ(stop_module(k, mem, id, 0), kCellEinval);
	EXPECT_EQ(stop_module(k, mem, id, 0x7ffffff0), kCellEfault);

	// Stopping a module still in STARTING is an internal error.
	put_start_stop_opt(mem.raw() + 0x3040, 1, 0);
	EXPECT_EQ(start_module(k, mem, id, 0x3040), kCellOk);
	put_start_stop_opt(mem.raw() + 0x3080, 1, 0);
	EXPECT_EQ(stop_module(k, mem, id, 0x3080), kCellPrxErrorError);

	// Complete the start, then run the two stop phases.
	put_start_stop_opt(mem.raw() + 0x30c0, 2, 0);
	EXPECT_EQ(start_module(k, mem, id, 0x30c0), kCellOk);
	put_start_stop_opt(mem.raw() + 0x3100, 1, 0);
	EXPECT_EQ(stop_module(k, mem, id, 0x3100), kCellOk);
	EXPECT_EQ(k.prx_module_at(0).state, kPrxStateStopping);
	EXPECT_EQ(rd64(mem.raw() + 0x3110), 0ull); // stop entry (none)

	// A second phase 1 while stopping is ALREADY_STOPPING.
	put_start_stop_opt(mem.raw() + 0x3140, 1, 0);
	EXPECT_EQ(stop_module(k, mem, id, 0x3140), kCellPrxErrorAlreadyStopping);

	// Phase 2 commits STOPPED.
	put_start_stop_opt(mem.raw() + 0x3180, 2, 0);
	EXPECT_EQ(stop_module(k, mem, id, 0x3180), kCellOk);
	EXPECT_EQ(k.prx_module_at(0).state, kPrxStateStopped);

	// Stopping a stopped module is ALREADY_STOPPED; cmd 2 without STOPPING
	// fails; SYS_PRX_NO_RESIDENT on phase 2 is CAN_NOT_STOP.
	put_start_stop_opt(mem.raw() + 0x31c0, 1, 0);
	EXPECT_EQ(stop_module(k, mem, id, 0x31c0), kCellPrxErrorAlreadyStopped);
	put_start_stop_opt(mem.raw() + 0x3200, 2, 0);
	EXPECT_EQ(stop_module(k, mem, id, 0x3200), kCellPrxErrorError);
	put_start_stop_opt(mem.raw() + 0x3240, 2, 1);
	EXPECT_EQ(stop_module(k, mem, id, 0x3240), kCellPrxErrorCanNotStop);

	// cmd 4 (report stop entry) and cmd 8 (disable stop) on a STARTED module.
	putstr(mem, 0x1020, "s2.sprx");
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	const std::uint32_t id3 = static_cast<std::uint32_t>(load_module(k, mem, 0x1020, 0, 0));
	put_start_stop_opt(mem.raw() + 0x3280, 1, 0);
	EXPECT_EQ(start_module(k, mem, id3, 0x3280), kCellOk);
	put_start_stop_opt(mem.raw() + 0x32c0, 2, 0);
	EXPECT_EQ(start_module(k, mem, id3, 0x32c0), kCellOk);
	put_start_stop_opt(mem.raw() + 0x3300, 4, 0);
	EXPECT_EQ(stop_module(k, mem, id3, 0x3300), kCellOk);
	EXPECT_EQ(k.prx_module_at(1).state, kPrxStateStarted);
	EXPECT_EQ(rd64(mem.raw() + 0x3310), 0ull);
	put_start_stop_opt(mem.raw() + 0x3340, 8, 0);
	EXPECT_EQ(stop_module(k, mem, id3, 0x3340), kCellOk);
	EXPECT_EQ(k.prx_module_at(1).state, kPrxStateStarted);

	// Unknown commands are rejected.
	put_start_stop_opt(mem.raw() + 0x3380, 9, 0);
	EXPECT_EQ(stop_module(k, mem, id3, 0x3380), kCellPrxErrorError);
}

TEST(DispatchPrx, UnloadModule)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "a.sprx");
	putstr(mem, 0x1020, "b.sprx");
	putstr(mem, 0x1040, "c.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	(void)open_file(k, mem, 0x1040, kFsOCreat | kFsORdwr, 0x2008);
	const std::uint32_t a = static_cast<std::uint32_t>(load_module(k, mem, 0x1000, 0, 0));
	const std::uint32_t b = static_cast<std::uint32_t>(load_module(k, mem, 0x1020, 0, 0));
	const std::uint32_t c = static_cast<std::uint32_t>(load_module(k, mem, 0x1040, 0, 0));

	// An initialized module unloads; the record dies and introspection drops it.
	EXPECT_EQ(unload_module(k, mem, b, 0), kCellOk);
	EXPECT_FALSE(k.prx_module_at(1).alive);
	EXPECT_EQ(k.prx_module_at(1).state, kPrxStateDestroyed);
	EXPECT_EQ(prx_object_count(k, mem, 0x2010), 2u);

	// Unloading again reports UNKNOWN_MODULE (withdrawn).
	EXPECT_EQ(unload_module(k, mem, b, 0), kCellPrxErrorUnknownModule);

	// A started module is NOT_REMOVABLE; after stopping it unloads.
	put_start_stop_opt(mem.raw() + 0x3000, 1, 0);
	EXPECT_EQ(start_module(k, mem, a, 0x3000), kCellOk);
	put_start_stop_opt(mem.raw() + 0x3040, 2, 0);
	EXPECT_EQ(start_module(k, mem, a, 0x3040), kCellOk);
	EXPECT_EQ(unload_module(k, mem, a, 0), kCellPrxErrorNotRemovable);
	put_start_stop_opt(mem.raw() + 0x3080, 1, 0);
	EXPECT_EQ(stop_module(k, mem, a, 0x3080), kCellOk);
	put_start_stop_opt(mem.raw() + 0x30c0, 2, 0);
	EXPECT_EQ(stop_module(k, mem, a, 0x30c0), kCellOk);
	EXPECT_EQ(unload_module(k, mem, a, 0), kCellOk);
	EXPECT_FALSE(k.prx_module_at(0).alive);

	// Unknown ids are UNKNOWN_MODULE too; only c remains live.
	EXPECT_EQ(unload_module(k, mem, kPrxModuleIdBase + 50, 0), kCellPrxErrorUnknownModule);
	EXPECT_EQ(c, kPrxModuleIdBase + 2);
	EXPECT_EQ(prx_object_count(k, mem, 0x2020), 1u);
}

TEST(DispatchPrx, GetModuleList)
{
	MemorySpace mem;
	PpuKernel k;

	// Without the 0x2 flag nothing happens (count field untouched).
	put64(mem.raw() + 0x3000, 0x20);
	put32(mem.raw() + 0x3010, 0x11223344); // count
	EXPECT_EQ(prx_get_module_list(k, mem, 0x1, 0x3000), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), 0x11223344u);

	// A null info pointer faults.
	EXPECT_EQ(prx_get_module_list(k, mem, 0x2, 0), kCellEfault);

	// A wrong option size is ignored (RPCS3 TODO: returns OK).
	put64(mem.raw() + 0x3000, 0x18);
	put32(mem.raw() + 0x3010, 0x55667788);
	EXPECT_EQ(prx_get_module_list(k, mem, 0x2, 0x3000), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), 0x55667788u);
	put64(mem.raw() + 0x3000, 0x20);

	putstr(mem, 0x1000, "m1.sprx");
	putstr(mem, 0x1020, "m2.sprx");
	putstr(mem, 0x1040, "m3.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	(void)open_file(k, mem, 0x1040, kFsOCreat | kFsORdwr, 0x2008);
	(void)load_module(k, mem, 0x1000, 0, 0);
	(void)load_module(k, mem, 0x1020, 0, 0);
	(void)load_module(k, mem, 0x1040, 0, 0);

	// max = 2 caps the copy; count reports the written number.
	put32(mem.raw() + 0x300c, 2);
	put32(mem.raw() + 0x3014, 0x2100);
	EXPECT_EQ(prx_get_module_list(k, mem, 0x2, 0x3000), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), 2u);
	EXPECT_EQ(rd32(mem.raw() + 0x2100), kPrxModuleIdBase);
	EXPECT_EQ(rd32(mem.raw() + 0x2104), kPrxModuleIdBase + 1);

	// max = 0 copies nothing but clears count.
	put32(mem.raw() + 0x300c, 0);
	EXPECT_EQ(prx_get_module_list(k, mem, 0x2, 0x3000), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), 0u);

	// A full listing returns all live ids ascending.
	put32(mem.raw() + 0x300c, 16);
	EXPECT_EQ(prx_get_module_list(k, mem, 0x2, 0x3000), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), 3u);
	EXPECT_EQ(rd32(mem.raw() + 0x2100), kPrxModuleIdBase);
	EXPECT_EQ(rd32(mem.raw() + 0x2104), kPrxModuleIdBase + 1);
	EXPECT_EQ(rd32(mem.raw() + 0x2108), kPrxModuleIdBase + 2);

	// Unloaded modules disappear from the listing.
	(void)unload_module(k, mem, kPrxModuleIdBase + 1, 0);
	put32(mem.raw() + 0x300c, 16);
	EXPECT_EQ(prx_get_module_list(k, mem, 0x2, 0x3000), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), 2u);
	EXPECT_EQ(rd32(mem.raw() + 0x2100), kPrxModuleIdBase);
	EXPECT_EQ(rd32(mem.raw() + 0x2104), kPrxModuleIdBase + 2);
}

TEST(DispatchPrx, GetModuleListHideLibLv2)
{
	MemorySpace mem;
	PpuKernel k;

	// liblv2.sprx loads like any module but is hidden from listings (RPCS3).
	putstr(mem, 0x1000, kSysPrxLibLv2Path);
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)load_module(k, mem, 0x1000, 0, 0);
	putstr(mem, 0x1020, "game.sprx");
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	(void)load_module(k, mem, 0x1020, 0, 0);

	put64(mem.raw() + 0x3000, 0x20);
	put32(mem.raw() + 0x300c, 16);
	put32(mem.raw() + 0x3014, 0x2100);
	EXPECT_EQ(prx_get_module_list(k, mem, 0x2, 0x3000), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3010), 1u);
	EXPECT_EQ(rd32(mem.raw() + 0x2100), kPrxModuleIdBase + 1);
}

TEST(DispatchPrx, GetModuleInfo)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "/games/mod.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	const std::uint32_t id = static_cast<std::uint32_t>(load_module(k, mem, 0x1000, 0, 0));

	// Missing option / info pointers fault; wrong sizes are EINVAL.
	EXPECT_EQ(prx_get_module_info(k, mem, id, 0), kCellEfault);
	put64(mem.raw() + 0x3000, 0x8);
	EXPECT_EQ(prx_get_module_info(k, mem, id, 0x3000), kCellEinval);
	put64(mem.raw() + 0x3000, 0x10);
	put32(mem.raw() + 0x3008, 0); // info pointer null
	EXPECT_EQ(prx_get_module_info(k, mem, id, 0x3000), kCellEfault);
	put32(mem.raw() + 0x3008, 0x4000);
	put64(mem.raw() + 0x4000, 0x40); // unknown info size
	EXPECT_EQ(prx_get_module_info(k, mem, id, 0x3000), kCellEinval);

	// Unknown ids are UNKNOWN_MODULE.
	put64(mem.raw() + 0x4000, 0x48);
	EXPECT_EQ(prx_get_module_info(k, mem, kPrxModuleIdBase + 31, 0x3000),
	          kCellPrxErrorUnknownModule);

	// Happy v1 (0x48): name + truncated path, no entry points or segments.
	put32(mem.raw() + 0x4000 + 0x38, 0x5000); // filename
	put32(mem.raw() + 0x4000 + 0x3c, 512);    // filename_size
	put32(mem.raw() + 0x4000 + 0x40, 0x6000); // segments (ignored, none)
	put32(mem.raw() + 0x4000 + 0x44, 7);      // segments_num (reset to 0)
	EXPECT_EQ(prx_get_module_info(k, mem, id, 0x3000), kCellOk);
	EXPECT_STREQ(reinterpret_cast<const char*>(mem.raw() + 0x4008), "mod.sprx");
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x28), 0u); // modattribute
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x2c), 0u); // start_entry
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x30), 0u); // stop_entry
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x34), 0u); // all_segments_num
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x44), 0u); // segments_num reset
	EXPECT_STREQ(reinterpret_cast<const char*>(mem.raw() + 0x5000), "/games/mod.sprx");

	// v2 (0x58) additionally zeroes the exports/imports region.
	put64(mem.raw() + 0x4000, 0x58);
	put32(mem.raw() + 0x4000 + 0x38, 0); // no filename this time
	put32(mem.raw() + 0x4000 + 0x3c, 0);
	put32(mem.raw() + 0x4000 + 0x48, 0xdeadbeef); // exports_addr
	put32(mem.raw() + 0x4000 + 0x4c, 0xdeadbeef); // exports_size
	put32(mem.raw() + 0x4000 + 0x50, 0xdeadbeef); // imports_addr
	put32(mem.raw() + 0x4000 + 0x54, 0xdeadbeef); // imports_size
	EXPECT_EQ(prx_get_module_info(k, mem, id, 0x3000), kCellOk);
	EXPECT_STREQ(reinterpret_cast<const char*>(mem.raw() + 0x4008), "mod.sprx");
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x48), 0u);
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x4c), 0u);
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x50), 0u);
	EXPECT_EQ(rd32(mem.raw() + 0x4000 + 0x54), 0u);

	// An unloaded module is unknown to the info query.
	(void)unload_module(k, mem, id, 0);
	EXPECT_EQ(prx_get_module_info(k, mem, id, 0x3000), kCellPrxErrorUnknownModule);
}

TEST(DispatchPrx, GetModuleIdByName)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "alpha.sprx");
	putstr(mem, 0x1020, "beta.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	(void)load_module(k, mem, 0x1000, 0, 0);
	const std::uint32_t beta = static_cast<std::uint32_t>(load_module(k, mem, 0x1020, 0, 0));

	putstr(mem, 0x1040, "alpha.sprx");
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x1040, 0), kPrxModuleIdBase);
	putstr(mem, 0x1060, "beta.sprx");
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x1060, 0), beta);

	// Misses: unknown name, empty string, bad pointers, wrong case.
	putstr(mem, 0x1080, "nope.sprx");
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x1080, 0), kCellPrxErrorUnknownModule);
	putstr(mem, 0x10a0, "");
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x10a0, 0), kCellPrxErrorUnknownModule);
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0, 0), kCellEinval);
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x7ffffff0, 0), kCellEinval);
	putstr(mem, 0x10c0, "ALPHA.sprx");
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x10c0, 0), kCellPrxErrorUnknownModule);

	// Unloaded modules are not found.
	(void)unload_module(k, mem, beta, 0);
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x1060, 0), kCellPrxErrorUnknownModule);
	EXPECT_EQ(prx_get_module_id_by_name(k, mem, 0x1040, 0), kPrxModuleIdBase);
}

TEST(DispatchPrx, StartStopNoArgHelpers)
{
	MemorySpace mem;
	PpuKernel k;

	PpuState start{mem};
	setup_syscall(start, kSysPrxStart);
	EXPECT_TRUE(k.dispatch(start).handled);
	EXPECT_EQ(start.gpr[3], kCellOk);

	PpuState stop{mem};
	setup_syscall(stop, kSysPrxStop);
	EXPECT_TRUE(k.dispatch(stop).handled);
	EXPECT_EQ(stop.gpr[3], kCellOk);
}

TEST(SyscallTable, PrxLoadVariantsRegisteredAndImplemented)
{
	struct Entry
	{
		SyscallId id;
		const char* name;
		unsigned nargs;
	};

	const Entry entries[] = {
		{kSysPrxGetModuleIdByAddress, "_sys_prx_get_module_id_by_address", 1},
		{kSysPrxLoadModuleByFd, "_sys_prx_load_module_by_fd", 4},
		{kSysPrxLoadModuleOnMemcontainerByFd, "_sys_prx_load_module_on_memcontainer_by_fd", 5},
		{kSysPrxLoadModuleList, "_sys_prx_load_module_list", 5},
		{kSysPrxLoadModuleListOnMemcontainer, "_sys_prx_load_module_list_on_memcontainer", 6},
		{kSysPrxGetPpuGuid, "sys_prx_get_ppu_guid", 0},
		{kSysPrxLoadModuleOnMemcontainer, "_sys_prx_load_module_on_memcontainer", 4},
	};

	for (const Entry& e : entries)
	{
		const SyscallEntry* found = syscall_lookup(e.id);
		SCOPED_TRACE(e.name);
		ASSERT_TRUE(found != nullptr) << "missing entry for syscall " << e.id;
		EXPECT_TRUE(found->implemented);
		EXPECT_EQ(found->name, e.name);
		EXPECT_EQ(found->nargs, e.nargs);
	}
}

TEST(DispatchPrx, GetModuleIdByAddress)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "m.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)load_module(k, mem, 0x1000, 0, 0);

	// CellForge registers segment-less HLE modules, so no address can ever map
	// back to a module (RPCS3 returns UNKNOWN_MODULE for an uncovered address).
	EXPECT_EQ(get_module_id_by_address(k, mem, 0), kCellPrxErrorUnknownModule);
	EXPECT_EQ(get_module_id_by_address(k, mem, 0x10000), kCellPrxErrorUnknownModule);
	EXPECT_EQ(get_module_id_by_address(k, mem, 0x3f00000), kCellPrxErrorUnknownModule);
	EXPECT_EQ(k.prx_module_count(), 1u);
}

TEST(DispatchPrx, LoadModuleByFd)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "/m/mod.sprx");
	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);

	// offset 0 loads the descriptor's file with basename + recorded path.
	EXPECT_EQ(load_module_by_fd(k, mem, fd, 0, 0), kPrxModuleIdBase);
	ASSERT_EQ(k.prx_module_count(), 1u);
	EXPECT_EQ(k.prx_module_at(0).name, "mod.sprx");
	EXPECT_EQ(k.prx_module_at(0).path, "/m/mod.sprx");

	// A nonzero offset names the module "<name>_x<offset>" (RPCS3 file view).
	EXPECT_EQ(load_module_by_fd(k, mem, fd, 0x14e, 0), kPrxModuleIdBase + 1);
	ASSERT_EQ(k.prx_module_count(), 2u);
	EXPECT_EQ(k.prx_module_at(1).name, "mod.sprx_x14e");
	EXPECT_EQ(k.prx_module_at(1).path, "/m/mod.sprx_x14e");

	// Suffix hex is lowercase with no leading zeros (offset 0xabc -> "abc").
	EXPECT_EQ(load_module_by_fd(k, mem, fd, 0xabc, 0), kPrxModuleIdBase + 2);
	ASSERT_EQ(k.prx_module_count(), 3u);
	EXPECT_EQ(k.prx_module_at(2).name, "mod.sprx_xabc");
	EXPECT_EQ(k.prx_module_at(2).path, "/m/mod.sprx_xabc");

	// Missing or unknown descriptors are EBADF.
	EXPECT_EQ(load_module_by_fd(k, mem, fd + 100, 0, 0), kCellEbadf);
	EXPECT_EQ(load_module_by_fd(k, mem, 0, 0, 0), kCellEbadf);

	// A directory descriptor is not a file -> EBADF.
	putstr(mem, 0x1040, "/d");
	EXPECT_EQ(mkdir_status(k, mem, 0x1040), kCellOk);
	const std::uint32_t dir_fd = open_dir(k, mem, 0x1040, 0x2010);
	EXPECT_EQ(load_module_by_fd(k, mem, dir_fd, 0, 0), kCellEbadf);
	EXPECT_EQ(k.prx_module_count(), 3u);

	// Flags still validated (same as load_module): invalid bits EINVAL,
	// fixed-address alone ENOSYS.
	EXPECT_EQ(load_module_by_fd(k, mem, fd, 0, 0x10), kCellEinval);
	EXPECT_EQ(load_module_by_fd(k, mem, fd, 0, kSysPrxLoadModuleFlagsFixedAddr), kCellEnosys);
	EXPECT_EQ(k.prx_module_count(), 3u);
}

TEST(DispatchPrx, LoadModuleOnMemcontainer)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "c.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);

	// mem_ct is ignored; the module registers from path with flags from r5.
	EXPECT_EQ(load_module_on_memcontainer(k, mem, 0x1000, 0xdeadbeef, 0), kPrxModuleIdBase);
	ASSERT_EQ(k.prx_module_count(), 1u);
	EXPECT_EQ(k.prx_module_at(0).name, "c.sprx");

	// Flags still validated; the container argument never matters.
	EXPECT_EQ(load_module_on_memcontainer(k, mem, 0x1000, 1, 0x10), kCellEinval);
	EXPECT_EQ(load_module_on_memcontainer(k, mem, 0x1000, 2, kSysPrxLoadModuleFlagsFixedAddr),
	          kCellEnosys);
	EXPECT_EQ(k.prx_module_count(), 1u);

	// The shared load checks still apply: missing file ENOENT, empty path
	// EINVAL, null pointer EFAULT.
	putstr(mem, 0x1020, "nope.sprx");
	EXPECT_EQ(load_module_on_memcontainer(k, mem, 0x1020, 3, 0), kCellEnoent);
	putstr(mem, 0x1040, "");
	EXPECT_EQ(load_module_on_memcontainer(k, mem, 0x1040, 4, 0), kCellEinval);
	EXPECT_EQ(load_module_on_memcontainer(k, mem, 0, 5, 0), kCellEfault);
}

TEST(DispatchPrx, LoadModuleOnMemcontainerByFd)
{
	MemorySpace mem;
	PpuKernel k;
	putstr(mem, 0x1000, "/dz/mod.sprx");
	const std::uint32_t fd = open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);

	// mem_ct (r5) is ignored; flags come from r6.
	EXPECT_EQ(load_module_on_memcontainer_by_fd(k, mem, fd, 0, 0x9, 0), kPrxModuleIdBase);
	ASSERT_EQ(k.prx_module_count(), 1u);
	EXPECT_EQ(k.prx_module_at(0).name, "mod.sprx");

	// Offset views and errors behave exactly like the by_fd variant.
	EXPECT_EQ(load_module_on_memcontainer_by_fd(k, mem, fd, 0x2, 0xde, 0), kPrxModuleIdBase + 1);
	ASSERT_EQ(k.prx_module_count(), 2u);
	EXPECT_EQ(k.prx_module_at(1).name, "mod.sprx_x2");

	EXPECT_EQ(load_module_on_memcontainer_by_fd(k, mem, fd + 5, 0, 0, 0), kCellEbadf);
	EXPECT_EQ(load_module_on_memcontainer_by_fd(k, mem, fd, 0, 0, 0x10), kCellEinval);
	EXPECT_EQ(load_module_on_memcontainer_by_fd(k, mem, fd, 0x2, 0, kSysPrxLoadModuleFlagsFixedAddr),
	          kCellEnosys);
	EXPECT_EQ(k.prx_module_count(), 2u);
}

TEST(DispatchPrx, LoadModuleList)
{
	MemorySpace mem;
	PpuKernel k;

	putstr(mem, 0x1000, "a.sprx");
	putstr(mem, 0x1020, "b.sprx");
	putstr(mem, 0x1040, "c.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	(void)open_file(k, mem, 0x1040, kFsOCreat | kFsORdwr, 0x2008);

	put32(mem.raw() + 0x3000, 0x1100);
	put32(mem.raw() + 0x3004, 0x1120);
	put32(mem.raw() + 0x3008, 0x1140);
	putstr(mem, 0x1100, "a.sprx");
	putstr(mem, 0x1120, "b.sprx");
	putstr(mem, 0x1140, "c.sprx");

	// Invalid flags leave the id list untouched (EINVAL / ENOSYS).
	put32(mem.raw() + 0x3100, 0xaabbccdd);
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3000, 0x10, 0x3100), kCellEinval);
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3000, kSysPrxLoadModuleFlagsFixedAddr, 0x3100),
	          kCellEnosys);
	EXPECT_EQ(rd32(mem.raw() + 0x3100), 0xaabbccddu);
	EXPECT_EQ(k.prx_module_count(), 0u);

	// Non-positive counts load nothing.
	EXPECT_EQ(load_module_list(k, mem, 0, 0x3000, 0, 0x3100), kCellOk);
	EXPECT_EQ(load_module_list(k, mem, -1, 0x3000, 0, 0x3100), kCellOk);
	EXPECT_EQ(k.prx_module_count(), 0u);

	// Unreadable id list faults.
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3000, 0, 0x7ffffff0), kCellEfault);

	// Happy path: ids written in order.
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3000, 0, 0x3200), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3200), kPrxModuleIdBase);
	EXPECT_EQ(rd32(mem.raw() + 0x3204), kPrxModuleIdBase + 1);
	EXPECT_EQ(rd32(mem.raw() + 0x3208), kPrxModuleIdBase + 2);
	ASSERT_EQ(k.prx_module_count(), 3u);
	EXPECT_EQ(k.prx_module_at(0).name, "a.sprx");
	EXPECT_EQ(k.prx_module_at(1).name, "b.sprx");
	EXPECT_EQ(k.prx_module_at(2).name, "c.sprx");
}

TEST(DispatchPrx, LoadModuleListRollback)
{
	MemorySpace mem;
	PpuKernel k;

	putstr(mem, 0x1000, "a.sprx");
	putstr(mem, 0x1020, "b.sprx");
	putstr(mem, 0x1040, "c.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);
	(void)open_file(k, mem, 0x1040, kFsOCreat | kFsORdwr, 0x2008);

	auto list = [&](std::uint32_t pl_ea, std::uint32_t il_ea,
	                const char* p1, const char* p2, const char* p3) {
		putstr(mem, 0x1100, p1);
		putstr(mem, 0x1120, p2);
		putstr(mem, 0x1140, p3);
		put32(mem.raw() + pl_ea, 0x1100);
		put32(mem.raw() + pl_ea + 4, 0x1120);
		put32(mem.raw() + pl_ea + 8, 0x1140);
	};

	// Unloaded records stay in the table as tombstones, so liveness (not
	// prx_module_count) is what rollback must restore.
	// [a.sprx, /missing.sprx, c.sprx]: the missing path fails, the module
	// loaded before it is rolled back, and the whole id list turns to -1.
	list(0x3000, 0x3200, "a.sprx", "/missing.sprx", "c.sprx");
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3000, 0, 0x3200), kCellEnoent);
	EXPECT_EQ(prx_object_count(k, mem, 0x3300), 0u);
	EXPECT_FALSE(k.prx_module_at(0).alive);
	EXPECT_EQ(rd32(mem.raw() + 0x3200), 0xffffffffu);
	EXPECT_EQ(rd32(mem.raw() + 0x3204), 0xffffffffu);
	EXPECT_EQ(rd32(mem.raw() + 0x3208), 0xffffffffu);

	// An empty path string midway (EINVAL) also rolls back.
	list(0x3010, 0x3210, "a.sprx", "", "c.sprx");
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3010, 0, 0x3210), kCellEinval);
	EXPECT_EQ(prx_object_count(k, mem, 0x3304), 0u);
	EXPECT_FALSE(k.prx_module_at(1).alive);
	EXPECT_EQ(rd32(mem.raw() + 0x3210), 0xffffffffu);

	// A null path pointer in the list (EFAULT) rolls back too.
	putstr(mem, 0x1100, "a.sprx");
	putstr(mem, 0x1120, "b.sprx");
	put32(mem.raw() + 0x3020, 0x1100);
	put32(mem.raw() + 0x3024, 0);
	put32(mem.raw() + 0x3028, 0x1120);
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3020, 0, 0x3220), kCellEfault);
	EXPECT_EQ(prx_object_count(k, mem, 0x3308), 0u);
	EXPECT_FALSE(k.prx_module_at(2).alive);
	EXPECT_FALSE(k.prx_module_at(3).alive);
	EXPECT_EQ(rd32(mem.raw() + 0x3220), 0xffffffffu);

	// A clean list still loads; ids continue from the register counter past the
	// rolled-back attempts (each failed attempt registered exactly one module
	// before stopping at its failing element).
	list(0x3030, 0x3230, "a.sprx", "b.sprx", "c.sprx");
	EXPECT_EQ(load_module_list(k, mem, 3, 0x3030, 0, 0x3230), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3230), kPrxModuleIdBase + 3);
	EXPECT_EQ(rd32(mem.raw() + 0x3234), kPrxModuleIdBase + 4);
	EXPECT_EQ(rd32(mem.raw() + 0x3238), kPrxModuleIdBase + 5);
	ASSERT_EQ(k.prx_module_count(), 6u);
	EXPECT_EQ(k.prx_module_at(0).name, "a.sprx");
	EXPECT_EQ(k.prx_module_at(1).name, "a.sprx");
	EXPECT_EQ(k.prx_module_at(2).name, "a.sprx");
	EXPECT_EQ(k.prx_module_at(3).name, "a.sprx");
	EXPECT_EQ(k.prx_module_at(4).name, "b.sprx");
	EXPECT_EQ(k.prx_module_at(5).name, "c.sprx");
	EXPECT_EQ(prx_object_count(k, mem, 0x330c), 3u);
	for (std::size_t i = 0; i < 6; i++)
	{
		EXPECT_EQ(k.prx_module_at(i).alive, i >= 3) << "index " << i;
	}
}

TEST(DispatchPrx, LoadModuleListOnMemcontainer)
{
	MemorySpace mem;
	PpuKernel k;

	putstr(mem, 0x1000, "a.sprx");
	putstr(mem, 0x1020, "b.sprx");
	(void)open_file(k, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	(void)open_file(k, mem, 0x1020, kFsOCreat | kFsORdwr, 0x2004);

	put32(mem.raw() + 0x3000, 0x1100);
	put32(mem.raw() + 0x3004, 0x1120);
	putstr(mem, 0x1100, "a.sprx");
	putstr(mem, 0x1120, "b.sprx");

	// mem_ct (r5) is ignored; flags from r6; id_list from r8.
	EXPECT_EQ(load_module_list_on_memcontainer(k, mem, 2, 0x3000, 0x7, 0, 0x3200), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x3200), kPrxModuleIdBase);
	EXPECT_EQ(rd32(mem.raw() + 0x3204), kPrxModuleIdBase + 1);
	ASSERT_EQ(k.prx_module_count(), 2u);

	// Flags validated (EINVAL / ENOSYS) with the id list untouched.
	put32(mem.raw() + 0x3210, 0x11223344);
	EXPECT_EQ(load_module_list_on_memcontainer(k, mem, 2, 0x3000, 0x7, 0x10, 0x3210),
	          kCellEinval);
	EXPECT_EQ(load_module_list_on_memcontainer(k, mem, 2, 0x3000, 0x7,
	                                           kSysPrxLoadModuleFlagsFixedAddr, 0x3210),
	          kCellEnosys);
	EXPECT_EQ(rd32(mem.raw() + 0x3210), 0x11223344u);
	EXPECT_EQ(k.prx_module_count(), 2u);

	// Rollback still applies through the memcontainer delegate.
	putstr(mem, 0x1140, "/missing.sprx");
	put32(mem.raw() + 0x3008, 0x1140);
	EXPECT_EQ(load_module_list_on_memcontainer(k, mem, 3, 0x3000, 0x7, 0, 0x3220),
	          kCellEnoent);
	EXPECT_EQ(rd32(mem.raw() + 0x3220), 0xffffffffu);
	EXPECT_EQ(rd32(mem.raw() + 0x3224), 0xffffffffu);
	EXPECT_EQ(rd32(mem.raw() + 0x3228), 0xffffffffu);

	// Only the two modules from the earlier successful list stay live.
	ASSERT_EQ(k.prx_module_count(), 4u);
	EXPECT_TRUE(k.prx_module_at(0).alive);
	EXPECT_TRUE(k.prx_module_at(1).alive);
	EXPECT_FALSE(k.prx_module_at(2).alive);
	EXPECT_FALSE(k.prx_module_at(3).alive);
	EXPECT_EQ(prx_object_count(k, mem, 0x3300), 2u);
}

TEST(DispatchPrx, GetPpuGuid)
{
	MemorySpace mem;
	PpuKernel k;
	EXPECT_EQ(get_ppu_guid(k, mem), kCellOk);
}