#include <cstddef>
#include <cstdint>
#include <string>

#include <gtest/gtest.h>

#include "../../src/kernel/kernel.h"
#include "../../src/kernel/vfs.h"
#include "../../src/memory/memory_space.h"
#include "../../src/ppu/state.h"

using namespace cellforge::kernel;
using cellforge::memory::MemorySpace;
using cellforge::ppu::PpuState;

namespace {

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

std::uint32_t open_status(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                          std::int32_t flags, std::uint32_t fd_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = static_cast<std::uint32_t>(flags);
	c.gpr[5] = fd_ea;
	setup_syscall(c, kSysFsOpen);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t open_fd(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                      std::int32_t flags, std::uint32_t fd_ea)
{
	EXPECT_EQ(open_status(k, mem, path_ea, flags, fd_ea), kCellOk);
	return rd32(mem.raw() + fd_ea);
}

std::uint32_t stat_status(PpuKernel& k, MemorySpace& mem, std::uint32_t path_ea,
                          std::uint32_t stat_ea)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = stat_ea;
	setup_syscall(c, kSysFsStat);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t path_status(PpuKernel& k, MemorySpace& mem, std::uint32_t id,
                          std::uint32_t path_ea, std::uint64_t arg = 0)
{
	PpuState c{mem};
	c.gpr[3] = path_ea;
	c.gpr[4] = arg;
	setup_syscall(c, id);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

std::uint32_t two_path_status(PpuKernel& k, MemorySpace& mem, std::uint32_t id,
                              std::uint32_t from_ea, std::uint32_t to_ea)
{
	PpuState c{mem};
	c.gpr[3] = from_ea;
	c.gpr[4] = to_ea;
	setup_syscall(c, id);
	EXPECT_TRUE(k.dispatch(c).handled);
	return static_cast<std::uint32_t>(c.gpr[3]);
}

} // namespace

TEST(VirtualStorage, Canonicalize)
{
	std::string out;
	std::string error;
	EXPECT_TRUE(VirtualStorage::canonicalize("/dev_hdd0//game/./x/../y/", out, error));
	EXPECT_EQ(out, "/dev_hdd0/game/y");
	EXPECT_TRUE(error.empty());

	EXPECT_TRUE(VirtualStorage::canonicalize("game/./save", out, error));
	EXPECT_EQ(out, "game/save");

	EXPECT_TRUE(VirtualStorage::canonicalize("/", out, error));
	EXPECT_EQ(out, "/");

	EXPECT_TRUE(VirtualStorage::canonicalize("", out, error));
	EXPECT_TRUE(out.empty());

	EXPECT_FALSE(VirtualStorage::canonicalize("a/../../b", out, error));
	EXPECT_EQ(error, "path escapes its root");
	EXPECT_FALSE(VirtualStorage::canonicalize("/../b", out, error));
}

TEST(VirtualStorage, MountValidation)
{
	VirtualStorage storage;
	EXPECT_FALSE(storage.mount("dev_hdd0", "/dev_hdd0", false));
	EXPECT_FALSE(storage.mount("/dev_hdd0", "dev_hdd0", false));
	EXPECT_FALSE(storage.mount("/", "/dev_hdd0", false));
	EXPECT_FALSE(storage.mount("/dev_hdd0", "", false));
	EXPECT_FALSE(storage.mount("/dev_hdd0", "/dev_hdd0/game", false));
	EXPECT_EQ(storage.mount_count(), 0u);

	EXPECT_TRUE(storage.mount("/app_home", "/dev_hdd0/game/TEST00001", false));
	EXPECT_EQ(storage.mount_count(), 1u);
	EXPECT_TRUE(storage.mount("/app_home", "/dev_hdd0/game/TEST00002", true));
	EXPECT_EQ(storage.mount_count(), 1u);
	EXPECT_EQ(storage.mount_at(0).source_root, "/dev_hdd0/game/TEST00002");
	EXPECT_TRUE(storage.mount_at(0).read_only);

	EXPECT_TRUE(storage.mount("/dev_bdvd", "/dev_hdd0/disc", true));
	EXPECT_EQ(storage.mount_count(), 2u);
}

TEST(VirtualStorage, ResolveAliasesAndComposedReadOnly)
{
	VirtualStorage storage;
	ASSERT_TRUE(storage.mount("/dev_hdd0", "/dev_hdd0", false));
	ASSERT_TRUE(storage.mount("/app_home", "/dev_hdd0/game/TEST00001", false));
	ASSERT_TRUE(storage.mount("/dev_bdvd", "/dev_hdd0/disc", true));
	ASSERT_TRUE(storage.mount("/alias", "/dev_bdvd/PS3_GAME", false));

	ResolvedStoragePath r = storage.resolve("/app_home/save.dat");
	ASSERT_TRUE(r.valid);
	ASSERT_TRUE(r.mounted);
	EXPECT_FALSE(r.read_only);
	EXPECT_EQ(r.mount_root, "/app_home");
	EXPECT_EQ(r.path, "/dev_hdd0/game/TEST00001/save.dat");

	r = storage.resolve("/alias/PARAM.SFO");
	ASSERT_TRUE(r.valid);
	ASSERT_TRUE(r.mounted);
	EXPECT_TRUE(r.read_only);
	EXPECT_EQ(r.mount_root, "/alias");
	EXPECT_EQ(r.path, "/dev_bdvd/PS3_GAME/PARAM.SFO");

	r = storage.resolve("/unmounted/file");
	ASSERT_TRUE(r.valid);
	EXPECT_FALSE(r.mounted);
	EXPECT_FALSE(r.read_only);
	EXPECT_EQ(r.path, "/unmounted/file");

	r = storage.resolve("/dev_hdd0/../../escape");
	EXPECT_FALSE(r.valid);
	EXPECT_EQ(r.error, "path escapes its root");
}

TEST(VirtualStorage, ResolvesDiscRelativeGamePaths)
{
	VirtualStorage storage;
	ASSERT_TRUE(storage.mount("/dev_bdvd", "/dev_hdd0/disc", true));

	const ResolvedStoragePath r =
	    storage.resolve("disc:data/system/celshade.tex.xfbin");
	ASSERT_TRUE(r.valid);
	ASSERT_TRUE(r.mounted);
	EXPECT_TRUE(r.read_only);
	EXPECT_EQ(r.mount_root, "/dev_bdvd");
	EXPECT_EQ(r.path,
	          "/dev_hdd0/disc/PS3_GAME/USRDIR/data/system/celshade.tex.xfbin");

	const ResolvedStoragePath absolute = storage.resolve("DISC:/data/system/a.bin");
	ASSERT_TRUE(absolute.valid);
	EXPECT_EQ(absolute.path, "/dev_hdd0/disc/PS3_GAME/USRDIR/data/system/a.bin");
}

TEST(KernelStorage, DefaultMountTable)
{
	PpuKernel kernel;
	ASSERT_EQ(kernel.storage().mount_count(), 2u);
	EXPECT_EQ(kernel.storage().mount_at(0).guest_root, "/dev_hdd0");
	EXPECT_EQ(kernel.storage().mount_at(0).source_root, "/dev_hdd0");
	EXPECT_FALSE(kernel.storage().mount_at(0).read_only);
	EXPECT_EQ(kernel.storage().mount_at(1).guest_root, "/dev_bdvd");
	EXPECT_EQ(kernel.storage().mount_at(1).source_root, "/dev_bdvd");
	EXPECT_TRUE(kernel.storage().mount_at(1).read_only);
}

TEST(KernelStorage, AppHomeAliasSharesHddBacking)
{
	MemorySpace mem;
	PpuKernel kernel;
	ASSERT_TRUE(kernel.mount_storage("/app_home", "/dev_hdd0/game/TEST00001", false));

	putstr(mem, 0x1000, "/app_home/save.dat");
	EXPECT_EQ(open_status(kernel, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000), kCellOk);

	putstr(mem, 0x1100, "/dev_hdd0/game/TEST00001/save.dat");
	EXPECT_EQ(stat_status(kernel, mem, 0x1100, 0x2100), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2100), static_cast<std::uint32_t>(kFsSIfreg | 0666));

	putstr(mem, 0x1200, "/dev_hdd0/game/TEST00001");
	EXPECT_EQ(stat_status(kernel, mem, 0x1200, 0x2100), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2100), static_cast<std::uint32_t>(kFsSIfdir | 0777));
}

TEST(KernelStorage, BdvdAliasIsReadOnly)
{
	MemorySpace mem;
	PpuKernel kernel;

	putstr(mem, 0x1000, "/dev_hdd0/disc/PS3_GAME/PARAM.SFO");
	const std::uint32_t fd = open_fd(kernel, mem, 0x1000, kFsOCreat | kFsORdwr, 0x2000);
	ASSERT_TRUE(kernel.mount_storage("/dev_bdvd", "/dev_hdd0/disc", true));

	putstr(mem, 0x1100, "/dev_bdvd/PS3_GAME/PARAM.SFO");
	EXPECT_EQ(stat_status(kernel, mem, 0x1100, 0x2100), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2100), static_cast<std::uint32_t>(kFsSIfreg | 0666));

	const std::uint32_t ro_fd = open_fd(kernel, mem, 0x1100, kFsORdwr, 0x2004);
	{
		PpuState c{mem};
		c.gpr[3] = ro_fd;
		c.gpr[4] = 0x3000;
		c.gpr[5] = 1;
		c.gpr[6] = 0x2010;
		setup_syscall(c, kSysFsWrite);
		ASSERT_TRUE(kernel.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellEbadf);
		EXPECT_EQ(rdu64(mem.raw() + 0x2010), 0ull);
	}

	putstr(mem, 0x1200, "/dev_bdvd/PS3_GAME/missing.dat");
	EXPECT_EQ(open_status(kernel, mem, 0x1200, kFsOCreat | kFsORdwr, 0x2008), kCellEperm);
	EXPECT_EQ(path_status(kernel, mem, kSysFsTruncate, 0x1100), kCellErofs);
	EXPECT_EQ(path_status(kernel, mem, kSysFsMkdir, 0x1200, 0755), kCellErofs);
	EXPECT_EQ(path_status(kernel, mem, kSysFsRmdir, 0x1100), kCellErofs);
	EXPECT_EQ(path_status(kernel, mem, kSysFsUnlink, 0x1100), kCellErofs);
	EXPECT_EQ(path_status(kernel, mem, kSysFsUtime, 0x1100, 0x3000), kCellErofs);

	putstr(mem, 0x1300, "/dev_hdd0/out.dat");
	EXPECT_EQ(two_path_status(kernel, mem, kSysFsRename, 0x1100, 0x1300), kCellErofs);

	{
		PpuState c{mem};
		c.gpr[3] = fd;
		setup_syscall(c, kSysFsClose);
		ASSERT_TRUE(kernel.dispatch(c).handled);
		EXPECT_EQ(c.gpr[3], kCellOk);
	}
}

TEST(KernelStorage, RejectsTraversalAndNestedMountSources)
{
	MemorySpace mem;
	PpuKernel kernel;

	EXPECT_FALSE(kernel.mount_storage("/dev_hdd0", "/dev_hdd0/alternate", false));
	EXPECT_FALSE(kernel.mount_storage("dev_hdd0", "/dev_hdd0", false));

	putstr(mem, 0x1000, "/../../escape");
	EXPECT_EQ(open_status(kernel, mem, 0x1000, kFsORdonly, 0x2000), kCellEinval);
}

TEST(VirtualStorage, RejectsHostPaths)
{
	VirtualStorage storage;
	ASSERT_TRUE(storage.mount("/dev_hdd0", "/dev_hdd0", false));

	for (const char* path : {"C:\\Windows\\win.ini", "C:/Windows/win.ini",
	                         "\\\\server\\share\\file", "dir\\file"})
	{
		const ResolvedStoragePath r = storage.resolve(path);
		EXPECT_FALSE(r.valid) << path;
		EXPECT_EQ(r.error, "host paths are not allowed") << path;
	}
}

TEST(KernelStorage, LazySeedFileMaterializesOnRead)
{
	MemorySpace mem;
	PpuKernel kernel;
	int reads = 0;
	StorageSeed seed;
	seed.entries.push_back(StorageSeedEntry{"/dev_hdd0/game/TEST00001/USRDIR", {}, 0, true});
	seed.entries.push_back(
		StorageSeedEntry{"/dev_hdd0/game/TEST00001/USRDIR/data.bin", "PS3_GAME/USRDIR/data.bin",
		                 5, false});
	seed.read_file = [&reads](std::string_view source, std::vector<std::uint8_t>& out,
	                           std::string&) {
		EXPECT_EQ(source, "PS3_GAME/USRDIR/data.bin");
		reads++;
		out = {'h', 'e', 'l', 'l', 'o'};
		return true;
	};
	kernel.set_storage_seed(std::move(seed));

	putstr(mem, 0x1000, "/dev_hdd0/game/TEST00001/USRDIR/data.bin");
	ASSERT_EQ(stat_status(kernel, mem, 0x1000, 0x2000), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2000 + 36), 5ull);
	EXPECT_EQ(reads, 0);

	const std::uint32_t fd = open_fd(kernel, mem, 0x1000, kFsORdonly, 0x2010);
	PpuState c{mem};
	c.gpr[3] = fd;
	c.gpr[4] = 0x3000;
	c.gpr[5] = 3;
	c.gpr[6] = 0x2020;
	setup_syscall(c, kSysFsRead);
	ASSERT_TRUE(kernel.dispatch(c).handled);
	EXPECT_EQ(c.gpr[3], kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2020), 3ull);
	EXPECT_EQ(reads, 1);
	EXPECT_EQ(mem.raw()[0x3000], 'h');
	EXPECT_EQ(mem.raw()[0x3001], 'e');
	EXPECT_EQ(mem.raw()[0x3002], 'l');
}

TEST(KernelStorage, SnapshotPreservesWrites)
{
	MemorySpace mem;
	PpuKernel first;
	ASSERT_TRUE(first.seed_storage_file("/dev_hdd0/game/TEST00001/save.dat",
	                                    {'a', 'b', 'c'}));

	putstr(mem, 0x1000, "/dev_hdd0/game/TEST00001/save.dat");
	const std::uint32_t fd = open_fd(first, mem, 0x1000, kFsORdwr, 0x2000);
	mem.raw()[0x3000] = 'Z';
	PpuState write{mem};
	write.gpr[3] = fd;
	write.gpr[4] = 0x3000;
	write.gpr[5] = 1;
	write.gpr[6] = 0x2010;
	setup_syscall(write, kSysFsWrite);
	ASSERT_TRUE(first.dispatch(write).handled);
	ASSERT_EQ(write.gpr[3], kCellOk);

	const StorageSeed snapshot = first.storage_snapshot();
	PpuKernel second;
	second.set_storage_seed(snapshot);

	const std::uint32_t second_fd = open_fd(second, mem, 0x1000, kFsORdonly, 0x2020);
	PpuState read{mem};
	read.gpr[3] = second_fd;
	read.gpr[4] = 0x3100;
	read.gpr[5] = 3;
	read.gpr[6] = 0x2030;
	setup_syscall(read, kSysFsRead);
	ASSERT_TRUE(second.dispatch(read).handled);
	EXPECT_EQ(read.gpr[3], kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2030), 3ull);
	EXPECT_EQ(mem.raw()[0x3100], 'Z');
	EXPECT_EQ(mem.raw()[0x3101], 'b');
	EXPECT_EQ(mem.raw()[0x3102], 'c');
}

TEST(KernelStorage, TitleStorageMapsAppHome)
{
	MemorySpace mem;
	PpuKernel kernel;
	ASSERT_TRUE(kernel.configure_title_storage("BLUS12345"));
	ASSERT_TRUE(kernel.seed_storage_file("/dev_hdd0/game/BLUS12345/USRDIR/save.dat",
	                                     {4, 5, 6}));
	ASSERT_TRUE(kernel.seed_storage_file("/dev_bdvd/PS3_GAME/USRDIR/data.bin", {7, 8}));

	putstr(mem, 0x1000, "/app_home/save.dat");
	ASSERT_EQ(stat_status(kernel, mem, 0x1000, 0x2000), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2000 + 36), 3ull);

	putstr(mem, 0x1100, "/dev_bdvd/PS3_GAME/USRDIR/data.bin");
	ASSERT_EQ(stat_status(kernel, mem, 0x1100, 0x2100), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2100 + 36), 2ull);

	putstr(mem, 0x1200, "/dev_hdd0/game/BLUS12345");
	ASSERT_EQ(stat_status(kernel, mem, 0x1200, 0x2200), kCellOk);
	EXPECT_EQ(rd32(mem.raw() + 0x2200), static_cast<std::uint32_t>(kFsSIfdir | 0777));
}

TEST(KernelStorage, DiscRelativePathOpensDiscFile)
{
	MemorySpace mem;
	PpuKernel kernel;
	ASSERT_TRUE(kernel.seed_storage_file("/dev_bdvd/PS3_GAME/USRDIR/data.bin", {7, 8}));

	putstr(mem, 0x1000, "disc:data.bin");
	ASSERT_EQ(stat_status(kernel, mem, 0x1000, 0x2000), kCellOk);
	EXPECT_EQ(rdu64(mem.raw() + 0x2000 + 36), 2ull);
	EXPECT_EQ(open_status(kernel, mem, 0x1000, kFsORdonly, 0x2100), kCellOk);
}


